#include "store.h"
#include "history.h"
#include <stddef.h>
#include <string.h>

#define STORE_CRC32_POLYNOMIAL 0xedb88320u

enum { SECTOR = D008_FLASH_SECTOR_BYTES, EVENTS = D008_HISTORY_DEPTH, COMMIT = 0x3c };
static const uint32_t base[] = {D008_CONFIG_BASE,D008_SOC_BASE,D008_LOG_BASE};
/* 记录槽大小属于持久化格式，不能随意调整。 */
enum { CONFIG_SLOT_BYTES=512, SOC_SLOT_BYTES=64, LOG_SLOT_BYTES=32,
       RECORD_HEADER_BYTES=12, RECORD_SEQ_OFFSET=8, RECORD_CRC_BYTES=4,
       RECORD_OVERHEAD_BYTES=RECORD_HEADER_BYTES+RECORD_CRC_BYTES+1,
       CONFIG_V4_BYTES=offsetof(Config,ble_name_suffix),
       CONFIG_NAME_OFFSET=RECORD_HEADER_BYTES+CONFIG_V4_BYTES+RECORD_CRC_BYTES,
       CONFIG_NAME_CRC_OFFSET=CONFIG_NAME_OFFSET+D008_BLE_SUFFIX_MAX_BYTES };
typedef char ConfigNameFits[(CONFIG_NAME_CRC_OFFSET+RECORD_CRC_BYTES<CONFIG_SLOT_BYTES-1)?1:-1];
static const uint16_t stride[] = {CONFIG_SLOT_BYTES,SOC_SLOT_BYTES,LOG_SLOT_BYTES};
static const uint8_t format[] = {CONFIG_FORMAT_VERSION,SOC_FORMAT_VERSION,LOG_FORMAT_VERSION};
typedef struct {
    uint32_t sequence, latest, pending;
    uint16_t next[2], bytes;
    uint8_t trusted_sectors;
    bool ready, full_config;
} Journal;
static Journal journal[DOMAIN_COUNT];
bool store_deferred;
bool store_wrote;
static struct {uint32_t seq, addr;} recent[EVENTS];
static unsigned count;
/* 兼容 LOG V2：继续识别旧日志代，防止已清除的旧事件重新出现。 */
static uint32_t log_epoch;
static bool log_degraded;

static void put32(uint8_t *p,uint32_t n)
{
    for (unsigned i=0;i<4;++i) {p[i]=(uint8_t)n; n>>=8;}
}
static uint32_t get32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static uint32_t crc(const uint8_t *p,unsigned n)
{
    uint32_t value=UINT32_MAX;
    while (n--) {
        value ^= *p++;
        for (unsigned b=0;b<8;++b) value=(value>>1)^((0u-(value&1u))&STORE_CRC32_POLYNOMIAL);
    }
    return ~value;
}
static bool blank(const uint8_t *p,unsigned n)
{
    while (n--) if (*p++ != 0xff) return false;
    return true;
}
static bool valid(Domain d,const uint8_t *p,unsigned size)
{
    return p[0]=='D' && p[1]=='8' && p[2]==format[d] && p[3]==d &&
        p[4]==(size&255u) && p[5]==(size>>8) && p[stride[d]-1]==COMMIT &&
        get32(p+RECORD_HEADER_BYTES+size)==crc(p,RECORD_HEADER_BYTES+size);
}

/* V4 读者仍校验同一 280 B 载荷。名称位于槽内空闲尾部，共用原提交标志。 */
static void read_config_suffix(const uint8_t *slot,uint8_t *suffix)
{
    const uint8_t *stored=slot+CONFIG_NAME_OFFSET;
    if (get32(slot+CONFIG_NAME_CRC_OFFSET)==crc(stored,D008_BLE_SUFFIX_MAX_BYTES) &&
        config_ble_suffix_valid(stored))
        memcpy(suffix,stored,D008_BLE_SUFFIX_MAX_BYTES);
    else
        memset(suffix,0,D008_BLE_SUFFIX_MAX_BYTES);
}

static void index_event(uint32_t seq,uint32_t addr)
{
    unsigned i=0;
    while (i<count && (int32_t)(seq-recent[i].seq)<0) ++i;
    if (i==EVENTS) return;
    if (count<EVENTS) ++count;
    for (unsigned j=count-1;j>i;--j) recent[j]=recent[j-1];
    recent[i].seq=seq; recent[i].addr=addr;
}

static void index_log(const uint8_t *payload,uint32_t seq,uint32_t address)
{
    uint32_t epoch=get32(payload);
    if ((int32_t)(epoch-log_epoch)>0) {
        count=0;
        log_epoch=epoch;
    }
    if (epoch==log_epoch && (payload[12] || payload[13])) index_event(seq,address);
}

static void encode(Domain d,const void *data,unsigned size,uint32_t sequence,uint8_t *slot)
{
    memset(slot,0xff,stride[d]);
    slot[0]='D'; slot[1]='8'; slot[2]=format[d]; slot[3]=d;
    slot[4]=size; slot[5]=size>>8;
    put32(slot+RECORD_SEQ_OFFSET,sequence); memcpy(slot+RECORD_HEADER_BYTES,data,size);
    put32(slot+RECORD_HEADER_BYTES+size,crc(slot,RECORD_HEADER_BYTES+size));
}

static StoreResult scan(Domain d,void *latest,unsigned size,bool validate_config)
{
    uint8_t slot[CONFIG_SLOT_BYTES];
    if ((unsigned)d>=DOMAIN_COUNT || !size || size>(unsigned)stride[d]-RECORD_OVERHEAD_BYTES) return STORE_BAD;
    Journal *j=&journal[d];
    memset(j,0,sizeof(*j)); j->bytes=size; j->full_config=validate_config;
    unsigned payload_bytes=validate_config ? CONFIG_V4_BYTES : size;
    if (d==EVENT_DATA) {
        count=0;
        log_epoch=0;
    }
    bool dirty=false;
    for (unsigned sector=0;sector<2;++sector) {
        for (unsigned off=0;off<SECTOR;off+=stride[d]) {
            uint32_t address=base[d]+sector*SECTOR+off;
            if (!nor_read(address,slot,stride[d])) {
                if (d==EVENT_DATA) count=0;
                return STORE_IO_ERROR;
            }
            if (blank(slot,stride[d])) continue;
            dirty=true; j->next[sector]=off+stride[d];
            if (!valid(d,slot,payload_bytes)) continue;
            uint32_t seq=get32(slot+RECORD_SEQ_OFFSET);
            Config candidate;
            if (validate_config) {
                memset(&candidate,0,sizeof(candidate));
                memcpy(&candidate,slot+RECORD_HEADER_BYTES,CONFIG_V4_BYTES);
                read_config_suffix(slot,candidate.ble_name_suffix);
                Config final=candidate;
                config_apply_updates(&final);
                if (!config_valid(&final) && !config_valid(&candidate)) continue;
            }
            j->trusted_sectors|=1u<<sector;
            if (d==EVENT_DATA) index_log(slot+12,seq,address);
            if (!j->latest || (int32_t)(seq-j->sequence)>0) {
                j->latest=address; j->sequence=seq;
                if (latest) memcpy(latest,validate_config?(const void *)&candidate:slot+RECORD_HEADER_BYTES,size);
            }
        }
    }
    j->ready=true;
    return j->latest ? STORE_VALID : dirty ? STORE_BAD : STORE_BLANK;
}

StoreResult store_open(Domain d,void *latest,unsigned size)
{
    return scan(d,latest,size,false);
}

StoreResult store_open_config(Config *latest)
{
    return scan(CONFIG_DATA,latest,sizeof(*latest),true);
}

bool store_available(Domain d)
{
    return journal[d].ready;
}

static bool inspect_sector(uint32_t address,bool *empty)
{
    uint8_t data[D008_FLASH_PAGE_BYTES];
    *empty=true;
    for (unsigned off=0;off<SECTOR;off+=sizeof(data)) {
        if (!nor_read(address+off,data,sizeof(data))) return false;
        if (!blank(data,sizeof(data))) *empty=false;
    }
    return true;
}

static bool commit_body(Domain d,uint8_t *slot,uint8_t *verify)
{
    Journal *j=&journal[d];
    unsigned marker=stride[d]-1;
    uint32_t address=j->pending;
    slot[marker]=COMMIT;
    nor_write(address+marker,slot+marker,1);
    if (!nor_read(address,verify,stride[d])) {j->ready=false;return false;}
    if (memcmp(slot,verify,stride[d])) {
        /* BLE 空窗不足时，同一请求只重试提交标志。部分编程不再使用该槽。 */
        if (verify[marker]!=0xff || memcmp(slot,verify,marker)) j->pending=0;
        return false;
    }
    j->pending=0; j->latest=address; ++j->sequence;
    j->trusted_sectors|=1u<<(address>=base[d]+SECTOR);
    if (d==EVENT_DATA) index_log(slot+12,j->sequence,address);
    store_wrote=true;
    return true;
}

static bool recycle_sector(Journal *j,unsigned sector,uint32_t address)
{
    bool empty;
    if (!nor_erase(address)) {
        if (!store_deferred) j->ready=false;
        return false;
    }
    if (!inspect_sector(address,&empty)) {j->ready=false;return false;}
    if (!empty) {j->ready=false;return false;}
    j->next[sector]=0;
    j->trusted_sectors&=~(1u<<sector);
    if (j->pending>=address && j->pending-address<SECTOR) j->pending=0;
    return true;
}

bool store_prepare_space(Domain d)
{
    store_deferred=false;
    if (d!=CONFIG_DATA && d!=SOC_DATA) return false;
    Journal *j=&journal[d];
    if (!j->ready || !j->latest) return true;
    unsigned spare=j->latest<base[d]+SECTOR;
    bool full=j->next[0]>=SECTOR && j->next[1]>=SECTOR;
    bool obsolete=d==CONFIG_DATA && j->next[spare] && !(j->trusted_sectors&(1u<<spare));
    /* 空闲时轮转满区，或回收升级后仅含旧格式的备用 CONFIG 扇区。 */
    return (!full && !obsolete) || recycle_sector(j,spare,base[d]+spare*SECTOR);
}

bool store_append_ex(Domain d,const void *data,unsigned size,bool allow_erase)
{
    uint8_t slot[CONFIG_SLOT_BYTES],verify[CONFIG_SLOT_BYTES];
    store_deferred=false;
    store_wrote=false;
    if ((unsigned)d>=DOMAIN_COUNT || !data) return false;
    Journal *j=&journal[d];
    if (!j->ready || size!=j->bytes || (d==EVENT_DATA && size!=LOG_PAYLOAD_BYTES)) return false;
    unsigned payload_bytes=j->full_config ? CONFIG_V4_BYTES : size;
    const uint8_t *suffix=j->full_config ? ((const Config *)data)->ble_name_suffix : NULL;
    if (d!=EVENT_DATA && j->latest) {
        if (!nor_read(j->latest,verify,stride[d])) {j->ready=false;return false;}
        if (!valid(d,verify,payload_bytes) || get32(verify+RECORD_SEQ_OFFSET)!=j->sequence) {
            j->ready=false;
            return false;
        }
        if (!memcmp(verify+RECORD_HEADER_BYTES,data,payload_bytes)) {
            if (!suffix) return true;
            uint8_t previous[D008_BLE_SUFFIX_MAX_BYTES];
            read_config_suffix(verify,previous);
            if (!memcmp(suffix,previous,sizeof(previous))) return true;
        }
    }
    encode(d,data,payload_bytes,j->sequence+1u,slot);
    unsigned body=RECORD_HEADER_BYTES+payload_bytes+RECORD_CRC_BYTES;
    if (suffix && suffix[0]) {
        memcpy(slot+CONFIG_NAME_OFFSET,suffix,D008_BLE_SUFFIX_MAX_BYTES);
        put32(slot+CONFIG_NAME_CRC_OFFSET,crc(suffix,D008_BLE_SUFFIX_MAX_BYTES));
        body=CONFIG_NAME_CRC_OFFSET+RECORD_CRC_BYTES;
    }
    unsigned first=body>D008_FLASH_PAGE_BYTES?D008_FLASH_PAGE_BYTES:body;
    if (j->pending) {
        if (!nor_read(j->pending,verify,stride[d])) {j->ready=false;return false;}
        if (!memcmp(slot,verify,stride[d])) return commit_body(d,slot,verify);
        if (first<body && !memcmp(slot,verify,first) && blank(verify+first,stride[d]-first)) {
            (void)nor_write(j->pending+first,slot+first,body-first);
            if (!nor_read(j->pending,verify,stride[d])) {j->ready=false;return false;}
            if (!memcmp(slot,verify,stride[d])) return commit_body(d,slot,verify);
            if (!blank(verify+first,stride[d]-first)) j->pending=0;
            return false;
        }
        j->pending=0;
    }
    unsigned sector=j->latest >= base[d]+SECTOR;
    if (j->next[sector]>=SECTOR) {
        sector^=1;
        if (j->next[sector]>=SECTOR) {
            if (!allow_erase) {store_deferred=true;return false;}
            uint32_t erase=base[d]+sector*SECTOR;
            if (!recycle_sector(j,sector,erase)) return false;
            if (d==EVENT_DATA) {
                unsigned keep=0;
                for (unsigned i=0;i<count;++i)
                    if (recent[i].addr/SECTOR!=erase/SECTOR) recent[keep++]=recent[i];
                log_degraded|=keep<count;
                count=keep;
            }
        }
    }
    uint32_t addr=base[d]+sector*SECTOR+j->next[sector];
    if (!nor_read(addr,verify,stride[d])) {j->ready=false;return false;}
    if (!blank(verify,stride[d])) {j->ready=false;return false;}
    /* 跨页时记住已回读的第一页，BLE 暂缓不消耗新槽。 */
    (void)nor_write(addr,slot,first);
    if (!nor_read(addr,verify,stride[d])) {j->ready=false;return false;}
    if (blank(verify,stride[d])) return false;
    j->next[sector]+=stride[d];
    if (memcmp(slot,verify,first) || !blank(verify+first,stride[d]-first)) return false;
    if (first<body) {
        j->pending=addr;
        (void)nor_write(addr+first,slot+first,body-first);
        if (!nor_read(addr,verify,stride[d])) {j->ready=false;return false;}
        if (memcmp(slot,verify,stride[d])) {
            if (!blank(verify+first,stride[d]-first)) j->pending=0;
            return false;
        }
    }
    j->pending=addr;
    return commit_body(d,slot,verify);
}

bool store_append(Domain d,const void *data,unsigned size)
{
    return store_append_ex(d,data,size,true);
}

StoreResult store_open_log(void)
{
    return store_open(EVENT_DATA,NULL,LOG_PAYLOAD_BYTES);
}

bool store_log_append_ex(uint16_t event, bool allow_erase)
{
    if (!event) return false;
    /* 保持 V2 的 14 字节载荷及原日志代，旧更新/出厂回执位置保留为零。 */
    uint8_t payload[LOG_PAYLOAD_BYTES]={0};
    put32(payload,log_epoch);
    payload[12]=(uint8_t)event; payload[13]=event>>8;
    return store_append_ex(EVENT_DATA,payload,sizeof(payload),allow_erase);
}

bool store_log_append(uint16_t event)
{
    return store_log_append_ex(event,true);
}

uint32_t store_log_sequence(void) {return journal[EVENT_DATA].sequence;}
bool store_log_degraded(void) {return log_degraded;}
unsigned store_events(void) {return journal[EVENT_DATA].ready?count:0;}
bool store_event_at(unsigned i,uint16_t *event)
{
    uint8_t slot[32];
    if (i>=store_events() || !event || !nor_read(recent[i].addr,slot,sizeof(slot)) ||
        !valid(EVENT_DATA,slot,LOG_PAYLOAD_BYTES) || get32(slot+12)!=log_epoch) return false;
    *event=(uint16_t)(slot[24]|slot[25]<<8);
    return true;
}
