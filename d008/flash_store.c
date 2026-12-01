#include "flash_store.h"
#include <string.h>

enum {
    SECTOR_BYTES=4096, PAGE_BYTES=256, HEADER_BYTES=12, MARKER=0x3c, MAX_SLOT=768, PROGRAM_STEPS=4,
    DVC_SETTINGS_WORDS=14,
    CONFIG_BYTES=2*(CLASSIC_OTHER_WORDS+5*LIMIT_COUNT+2*KB_NUM+CLASSIC_COMPAT_WORDS+
                    CLASSIC_HEAT_WORDS+DVC_SETTINGS_WORDS)+CLASSIC_ID_BYTES+2+4,
    SOC_BYTES=24, LOG_BYTES=5+2*CLASSIC_LOG_COUNT, FLASH_ATTEMPTS=3
};
#define RECORD_MAGIC UINT32_C(0x31433844)

static const uint32_t starts[STORAGE_DOMAINS]={0x40000,0x44000,0x4c000};
static const uint16_t slots[STORAGE_DOMAINS]={MAX_SLOT,64,256};
static const uint16_t lengths[STORAGE_DOMAINS]={CONFIG_BYTES,SOC_BYTES,LOG_BYTES};
static const uint8_t versions[STORAGE_DOMAINS]={1,1,1};
static const uint8_t dvc_index[DVC_SETTINGS_WORDS]={2,3,4,5,6,7,8,9,11,12,13,17,18,19};

typedef struct __attribute__((aligned(4))) {
    uint32_t latest, sequence, pending;
    uint16_t next[2], written;
    bool ready;
} Journal;

static Journal journals[STORAGE_DOMAINS];
static uint8_t record[MAX_SLOT];
bool store_deferred;

static uint16_t get16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1]<<8);
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | ((uint32_t)get16(p+2)<<16);
}

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | ((uint64_t)get32(p+4)<<32);
}

static void put16(uint8_t *p,uint16_t value)
{
    p[0]=value; p[1]=value>>8;
}

static void put32(uint8_t *p,uint32_t value)
{
    put16(p,value); put16(p+2,value>>16);
}

static void put64(uint8_t *p,uint64_t value)
{
    put32(p,value); put32(p+4,value>>32);
}

static uint32_t crc32(const uint8_t *p,unsigned n)
{
    uint32_t crc=UINT32_MAX;
    for (unsigned i=0;i<n;++i) {
        crc^=p[i];
        for (unsigned bit=0;bit<8;++bit)
            crc=(crc>>1)^((0u-(crc&1u))&0xedb88320u);
    }
    return ~crc;
}

static bool blank(const uint8_t *p,unsigned n)
{
    for (unsigned i=0;i<n;++i) if (p[i]!=0xff) return false;
    return true;
}

static void encode_config(uint8_t *out,const BmsParameters *p)
{
    for (unsigned i=0;i<CLASSIC_OTHER_WORDS;++i,out+=2)
        put16(out,classic_other_word(&p->OtherElement,i));
    for (unsigned i=0;i<LIMIT_COUNT*5;++i,out+=2)
        put16(out,classic_protect_word(&p->PRT_E2ROMParas[i/5],i%5));
    for (unsigned i=0;i<KB_NUM;++i,out+=4) {
        put16(out,p->g_u16CalibCoefK[i]);
        put16(out+2,(uint16_t)p->g_i16CalibCoefB[i]);
    }
    for (unsigned i=0;i<CLASSIC_COMPAT_WORDS;++i,out+=2) put16(out,p->compat[i]);
    for (unsigned i=0;i<CLASSIC_HEAT_WORDS;++i,out+=2) put16(out,p->heat[i]);
    uint16_t hw[DVC_HW_WORDS];
    Dvc_ProtectionWords(p,0,hw);
    for (unsigned i=0;i<DVC_SETTINGS_WORDS;++i,out+=2) put16(out,hw[dvc_index[i]]);
    memcpy(out,p->ProductionInfor.BMS_SerialNumber,CLASSIC_ID_BYTES);
    put16(out+CLASSIC_ID_BYTES,p->firmware_cells);
    put32(out+CLASSIC_ID_BYTES+2,p->update_id);
}

static bool decode_config(const uint8_t *in,BmsParameters *p)
{
    BmsParameters candidate={0};
    for (unsigned i=0;i<CLASSIC_OTHER_WORDS;++i,in+=2)
        classic_other_set(&candidate.OtherElement,i,get16(in));
    for (unsigned i=0;i<LIMIT_COUNT*5;++i,in+=2)
        classic_protect_set(&candidate.PRT_E2ROMParas[i/5],i%5,get16(in));
    for (unsigned i=0;i<KB_NUM;++i,in+=4) {
        candidate.g_u16CalibCoefK[i]=get16(in);
        uint16_t b=get16(in+2);
        candidate.g_i16CalibCoefB[i]=b<0x8000u ? b : (int32_t)b-65536;
    }
    for (unsigned i=0;i<CLASSIC_COMPAT_WORDS;++i,in+=2) candidate.compat[i]=get16(in);
    for (unsigned i=0;i<CLASSIC_HEAT_WORDS;++i,in+=2) candidate.heat[i]=get16(in);
    uint16_t hw[DVC_HW_WORDS];
    Dvc_ProtectionWords(&candidate,0,hw);
    for (unsigned i=0;i<DVC_SETTINGS_WORDS;++i,in+=2) hw[dvc_index[i]]=get16(in);
    memcpy(candidate.ProductionInfor.BMS_SerialNumber,in,CLASSIC_ID_BYTES);
    candidate.firmware_cells=get16(in+CLASSIC_ID_BYTES);
    candidate.update_id=get32(in+CLASSIC_ID_BYTES+2);
    if (!Dvc_SetProtectionWords(&candidate,hw) || !Parameters_Valid(&candidate)) return false;
    *p=candidate;
    return true;
}

static void encode(FlashDomain domain,const void *data,uint8_t *out)
{
    if (domain==CONFIG_DATA) encode_config(out,data);
    else if (domain==SOC_DATA) {
        const SocRecord *s=data;
        put64(out,s->remaining_uas); put64(out+8,s->discharge_remainder_uas);
        put32(out+16,s->update_id); put16(out+20,s->capacity_dah); put16(out+22,s->cycles);
    } else {
        const LogImage *log=data;
        put32(out,log->update_id);
        out[4]=log->count;
        memset(out+5,0,2*CLASSIC_LOG_COUNT);
        memcpy(out+5,log->events,2u*log->count);
    }
}

static bool decode(FlashDomain domain,const uint8_t *in,void *data)
{
    if (domain==CONFIG_DATA) return decode_config(in,data);
    if (domain==SOC_DATA) {
        SocRecord s={get64(in),get64(in+8),get32(in+16),get16(in+20),get16(in+22)};
        if (!Soc_Valid(&s)) return false;
        *(SocRecord *)data=s;
    } else {
        unsigned count=in[4];
        if (count>CLASSIC_LOG_COUNT) return false;
        for (unsigned i=0;i<count;++i) {
            uint8_t id=in[5+2*i], interval=in[6+2*i];
            if (!id || id>20 || (id==1 ? interval!=0 : !interval || interval>171 || interval==169))
                return false;
        }
        LogImage *log=data;
        log->update_id=get32(in); log->count=count;
        memcpy(log->events,in+5,sizeof(log->events));
    }
    return true;
}

static FlashResult load(FlashDomain domain,void *out)
{
    Journal *j=&journals[domain];
    *j=(Journal){0};
    unsigned stride=slots[domain], n=lengths[domain];
    for (unsigned sector=0;sector<2;++sector) {
        for (unsigned off=0;off+stride<=SECTOR_BYTES;off+=stride) {
            uint32_t address=starts[domain]+sector*SECTOR_BYTES+off;
            if (!nor_read(address,record,stride)) return FLASH_FAILED;
            if (blank(record,stride)) continue;
            j->next[sector]=off+stride;
            uint32_t seq=get32(record+8);
            if (record[stride-1]!=MARKER || get32(record)!=RECORD_MAGIC || record[4]!=domain ||
                record[5]!=versions[domain] || get16(record+6)!=n ||
                get32(record+HEADER_BYTES+n)!=crc32(record,HEADER_BYTES+n)) continue;
            if ((!j->latest || (int32_t)(seq-j->sequence)>0) && decode(domain,record+HEADER_BYTES,out)) {
                j->latest=address; j->sequence=seq;
            }
        }
    }
    j->ready=true;
    return j->latest ? FLASH_LOADED : FLASH_EMPTY;
}

FlashResult Flash_LoadConfig(BmsParameters *p) {return load(CONFIG_DATA,p);}
FlashResult Flash_LoadSoc(SocRecord *s) {return load(SOC_DATA,s);}
FlashResult Flash_LoadLog(LogImage *log) {return load(EVENT_DATA,log);}

static bool erase_sector(FlashDomain domain,unsigned sector)
{
    uint8_t page[PAGE_BYTES];
    uint32_t addr=starts[domain]+sector*SECTOR_BYTES;
    if (!nor_erase(addr)) return false;
    for (unsigned off=0;off<SECTOR_BYTES;off+=sizeof(page))
        if (!nor_read(addr+off,page,sizeof(page)) || !blank(page,sizeof(page))) return false;
    journals[domain].next[sector]=0;
    return true;
}

FlashResult Flash_Reclaim(FlashDomain domain)
{
    Journal *j=&journals[domain];
    unsigned stride=slots[domain];
    if (!j->ready) return FLASH_FAILED;
    if (!j->latest || j->next[0]+stride<=SECTOR_BYTES ||
        j->next[1]+stride<=SECTOR_BYTES) return FLASH_SAVED;
    unsigned spare=j->latest<starts[domain]+SECTOR_BYTES;
    if (j->pending && j->written==HEADER_BYTES+lengths[domain]+4u) return FLASH_SAVED;
    unsigned pending_sector=j->pending>=starts[domain]+SECTOR_BYTES;
    if (j->pending && pending_sector==spare) j->pending=0;
    for (unsigned attempts=0;attempts<FLASH_ATTEMPTS;++attempts) {
        store_deferred=false;
        if (erase_sector(domain,spare)) return FLASH_SAVED;
        if (store_deferred) return FLASH_WAIT;
    }
    return FLASH_FAILED;
}

typedef enum { READ_DIFFERENT, READ_EQUAL, READ_ERROR } CompareResult;

static CompareResult compare(uint32_t address,const uint8_t *expected,unsigned n)
{
    uint8_t page[PAGE_BYTES];
    while (n) {
        unsigned size=n>sizeof(page) ? sizeof(page) : n;
        if (!nor_read(address,page,size)) return READ_ERROR;
        if (memcmp(page,expected,size)) return READ_DIFFERENT;
        address+=size; expected+=size; n-=size;
    }
    return READ_EQUAL;
}

static void commit(Journal *j)
{
    j->latest=j->pending;
    j->pending=0;
    ++j->sequence;
}

static FlashResult write_record(FlashDomain domain,unsigned body)
{
    Journal *j=&journals[domain];
    const unsigned stride=slots[domain];
    const uint32_t start=starts[domain];
    if (j->pending && j->written==body) {
        /* 提交后的回读若失败，先确认前一次提交，避免重用同一序号。 */
        uint8_t marker;
        if (!nor_read(j->pending+stride-1,&marker,1)) return FLASH_FAILED;
        if (marker==MARKER) {
            uint8_t saved[MAX_SLOT];
            if (!nor_read(j->pending,saved,body)) return FLASH_FAILED;
            if (!memcmp(saved,record,HEADER_BYTES) &&
                get32(saved+body-4)==crc32(saved,body-4)) {
                bool same=!memcmp(saved,record,body);
                commit(j);
                if (same) return FLASH_SAVED;
                put32(record+8,j->sequence+1u);
                put32(record+body-4,crc32(record,body-4));
            } else j->pending=0;
        } else if (marker!=0xff) j->pending=0;
    }
    if (j->pending) {
        CompareResult prefix=compare(j->pending,record,j->written);
        if (prefix==READ_ERROR) return FLASH_FAILED;
        if (prefix==READ_DIFFERENT) j->pending=0;
    }
    if (!j->pending) {
        unsigned sector=j->latest>=start+SECTOR_BYTES;
        if (j->next[sector]+stride>SECTOR_BYTES) sector^=1;
        if (j->next[sector]+stride>SECTOR_BYTES && !erase_sector(domain,sector))
            return store_deferred ? FLASH_WAIT : FLASH_FAILED;
        j->pending=start+sector*SECTOR_BYTES+j->next[sector];
        j->written=0;
        j->next[sector]+=stride;
    }

    for (unsigned step=0;step<PROGRAM_STEPS && j->written<body;++step) {
        unsigned n=body-j->written;
        uint32_t address=j->pending+j->written;
        unsigned chunk=nor_write_chunk();
        unsigned page_remaining=PAGE_BYTES-(address&(PAGE_BYTES-1u));
        if (chunk>page_remaining) chunk=page_remaining;
        if (n>chunk) n=chunk;
        (void)nor_write(address,record+j->written,n);
        CompareResult got=compare(address,record+j->written,n);
        if (got==READ_ERROR) return FLASH_FAILED;
        if (got!=READ_EQUAL) {
            if (store_deferred) return FLASH_WAIT;
            j->pending=0;
            return FLASH_FAILED;
        }
        j->written+=n;
    }
    if (j->written<body) return FLASH_WAIT;

    CompareResult verified=compare(j->pending,record,body);
    if (verified!=READ_EQUAL) {
        if (verified==READ_DIFFERENT) j->pending=0;
        return FLASH_FAILED;
    }
    const uint8_t marker=MARKER;
    uint32_t pos=j->pending+stride-1;
    /* 每一段正文已回读，提交标志单独编程并回读。 */
    (void)nor_write(pos,&marker,1);
    uint8_t readback;
    if (!nor_read(pos,&readback,1)) return FLASH_FAILED;
    if (readback!=MARKER) {
        if (readback==0xff && store_deferred) return FLASH_WAIT;
        j->pending=0;
        return FLASH_FAILED;
    }
    commit(j);
    return FLASH_SAVED;
}

static FlashResult save(FlashDomain domain,const void *data)
{
    Journal *j=&journals[domain];
    if (!j->ready) return FLASH_FAILED;
    unsigned n=lengths[domain];
    memset(record,0xff,slots[domain]);
    put32(record,RECORD_MAGIC); record[4]=domain; record[5]=versions[domain];
    put16(record+6,n); put32(record+8,j->sequence+1u);
    encode(domain,data,record+HEADER_BYTES);
    put32(record+HEADER_BYTES+n,crc32(record,HEADER_BYTES+n));
    for (unsigned attempt=0;attempt<FLASH_ATTEMPTS;++attempt) {
        store_deferred=false;
        FlashResult result=write_record(domain,HEADER_BYTES+n+4);
        if (result!=FLASH_FAILED) return result;
    }
    return FLASH_FAILED;
}

FlashResult Flash_SaveConfig(const BmsParameters *p)
{
    return Parameters_Valid(p) ? save(CONFIG_DATA,p) : FLASH_FAILED;
}

FlashResult Flash_SaveSoc(const SocRecord *s)
{
    return Soc_Valid(s) ? save(SOC_DATA,s) : FLASH_FAILED;
}

FlashResult Flash_SaveLog(const LogImage *log)
{
    return log->count<=CLASSIC_LOG_COUNT ? save(EVENT_DATA,log) : FLASH_FAILED;
}
