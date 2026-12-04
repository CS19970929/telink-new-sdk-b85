#include "registers.h"
#include "history.h"
#include <string.h>

enum { RTU_CRC_POLYNOMIAL = 0xa001 };

uint16_t rtu_crc(const uint8_t *p,unsigned n)
{
    uint16_t crc=UINT16_MAX;
    while (n--) {
        crc^=*p++;
        for (unsigned b=0;b<8;++b) crc=(crc>>1)^((crc&1)?RTU_CRC_POLYNOMIAL:0);
    }
    return crc;
}
static uint16_t be(const uint8_t *p) {return ((unsigned)p[0]<<8)|p[1];}
static void put(uint8_t *p,unsigned v) {p[0]=v>>8; p[1]=v;}
static unsigned finish(uint8_t *p,unsigned n)
{
    unsigned crc=rtu_crc(p,n);
    p[n]=crc; p[n+1]=crc>>8;
    return n+2;
}

enum { WRITE_RETRY_MS = 10, WRITE_REPLY_MS = 1000 };
static RtuSession *writer;
static uint32_t write_since, write_attempt_ms;

void rtu_reset(RtuSession *session)
{
    if (writer==session) writer=NULL;
    memset(session,0,sizeof(*session));
}

static unsigned write_request(RtuSession *s,uint16_t reg,unsigned count,const uint8_t *data,uint32_t ms)
{
    /* 调用链在 RTU_PENDING 后保留这一帧。期间同一路不得换帧，另一路可读。 */
    /* 保护性关闭命令可越过另一链路的参数等待。 */
    if (reg==MB_REG_SHUTDOWN || ((reg==MB_REG_CHARGE_ALLOWED || reg==MB_REG_DISCHARGE_ALLOWED) && count==1 && !be(data)))
        return register_write(s,reg,count,data,ms);
    if (writer && writer!=s) return RTU_ERR_BUSY;
    if (!writer) write_since=ms;
    else if (ms-write_since>=WRITE_REPLY_MS) {writer=NULL;return RTU_ERR_BUSY;}
    else if (ms-write_attempt_ms<WRITE_RETRY_MS) return RTU_PENDING;
    write_attempt_ms=ms;
    unsigned result=register_write(s,reg,count,data,ms);
    writer=result==RTU_PENDING ? s : NULL;
    return result;
}

/* 0x42 自定义结果码与标准 Modbus 异常码独立。 */
enum { MAINT_OK=0, MAINT_BAD_FRAME=1, MAINT_BAD_TOKEN=2,
       MAINT_UNKNOWN_COMMAND=3, MAINT_WRITE_FAILED=4 };
static unsigned maintenance(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    unsigned cmd=p[2], length=4;
    out[2]=cmd; out[3]=MAINT_OK;
    if (cmd==RTU_MAINT_OPEN) {
        if (n!=RTU_MAINT_OPEN_BYTES || memcmp(p+3,"AFEH",4)) out[3]=MAINT_BAD_TOKEN;
        else {
            if (!++s->generation) ++s->generation;
            s->token=s->generation; s->opened_ms=ms; s->received=0; s->staging_sn=false;
            put(out+4,s->token); put(out+6,RTU_MAINT_LEASE_SECONDS); out[8]=2; put(out+9,MB_HW_MODEL); length=11;
        }
    } else if (n<RTU_MAINT_FIXED_BYTES || (cmd!=RTU_MAINT_FRAGMENT && n!=RTU_MAINT_FIXED_BYTES)) out[3]=MAINT_BAD_FRAME;
    else if (!s->token || be(p+3)!=s->token) out[3]=MAINT_BAD_TOKEN;
    else {
        s->opened_ms=ms;
        if (cmd==RTU_MAINT_RENEW || cmd==RTU_MAINT_QUERY) {put(out+4,s->token); put(out+6,RTU_MAINT_LEASE_SECONDS); length=8;}
        else if (cmd==RTU_MAINT_CLOSE) {s->token=0; s->received=0; s->staging_sn=false;}
        else if (cmd==RTU_MAINT_FRAGMENT) {
            if (n<10 || !p[6] || p[6]>RTU_MAINT_FRAGMENT_MAX || n!=(unsigned)RTU_MULTI_OVERHEAD+p[6] || p[5]!=s->received ||
                p[6]+s->received>sizeof(s->frame)) out[3]=MAINT_BAD_FRAME;
            else {
                memcpy(s->frame+s->received,p+7,p[6]); s->received+=p[6];
                s->fragment_ms=ms; put(out+4,s->token); out[6]=s->received; length=7;
            }
        } else if (cmd==RTU_MAINT_COMMIT) {
            const uint8_t header[]={RTU_UNIT,RTU_FC_WRITE_MULTIPLE,MB_REG_HW_REQUESTED>>8,
                MB_REG_HW_REQUESTED&0xff,0,MB_HW_WORDS,MB_HW_WORDS*2};
            if (s->received!=sizeof(s->frame) || memcmp(s->frame,header,sizeof(header)) ||
                rtu_crc(s->frame,sizeof(s->frame))) out[3]=MAINT_BAD_FRAME;
            else {
                unsigned result=write_request(s,MB_REG_HW_REQUESTED,MB_HW_WORDS,s->frame+RTU_MULTI_HEADER_BYTES,ms);
                if (result==RTU_PENDING) return RTU_PENDING;
                if (result) out[3]=MAINT_WRITE_FAILED;
            }
            s->received=0;
        } else out[3]=MAINT_UNKNOWN_COMMAND;
    }
    if (out[3]) s->received=0;
    return finish(out,length);
}

/* 调用者为每个物理链路提供独立会话及 256 字节应答空间。 */
unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    if (n<4 || n>RTU_MAX_ADU || p[0]>RTU_UNIT || rtu_crc(p,n)) return 0;
    if (s->token && ms-s->opened_ms>=RTU_MAINT_LEASE_MS) {s->token=0; s->received=0; s->staging_sn=false;}
    if (s->received && ms-s->fragment_ms>RTU_MAINT_FRAGMENT_TIMEOUT_MS) s->received=0;
    unsigned op=p[1], error=RTU_ERR_FUNCTION, length=0;
    out[0]=p[0]; out[1]=op;
    if (op==RTU_FC_ECHO && p[0]) {memcpy(out,p,n); return n;}
    if (op==RTU_FC_MAINTENANCE) return p[0] && n>=5?maintenance(s,p,n,out,ms):0;
    if (n>=RTU_FIXED_REQUEST_BYTES) {
        unsigned reg=be(p+2), count=op==RTU_FC_WRITE?1:be(p+4);
        if (op==RTU_FC_READ && p[0]) {
            error=RTU_ERR_VALUE;
            if (n==RTU_FIXED_REQUEST_BYTES && count && count<=RTU_MAX_READ_WORDS && reg+count<=UINT16_MAX+1u) {
                bool effective=reg>=MB_REG_HW_EFFECTIVE_END || reg+count<=MB_REG_HW_EFFECTIVE || device_refresh_hw();
                out[2]=2*count; length=3+2*count; error=RTU_OK;
                for (unsigned i=0;i<count;++i) {
                    uint16_t value=0;
                    if (reg==MB_REG_HISTORY && count<=D008_HISTORY_DEPTH) {
                        if (i<history_count() && !history_at(i,&value)) {error=RTU_ERR_DEVICE; break;}
                    } else if (!effective && reg+i>=MB_REG_HW_EFFECTIVE && reg+i<MB_REG_HW_EFFECTIVE_END) value=UINT16_MAX;
                    else if (!register_read(s,reg+i,&value)) {error=RTU_ERR_ADDRESS; break;}
                    put(out+3+2*i,value);
                }
            }
        } else if (op==RTU_FC_WRITE || op==RTU_FC_WRITE_MULTIPLE) {
            error=RTU_ERR_VALUE;
            if ((op==RTU_FC_WRITE && n==RTU_FIXED_REQUEST_BYTES) || (op==RTU_FC_WRITE_MULTIPLE && count && count<=RTU_MAX_WRITE_WORDS && reg+count<=UINT16_MAX+1u &&
                n==RTU_MULTI_OVERHEAD+count*2 && p[6]==count*2)) {
                /* 设备改名和功率相关命令只接受单播。 */
                if (!p[0] && (s->token || reg==MB_REG_BLE_NAME || reg==MB_REG_SOC || reg==MB_REG_CYCLES ||
                    reg==MB_REG_RESTORE_GROUP || reg==MB_REG_SHUTDOWN ||
                    (reg<MB_REG_MOS_END && reg+count>MB_REG_MOS_ID))) return 0;
                const uint8_t *data=p+(op==RTU_FC_WRITE?4:7);
                error=reg==MB_REG_BLE_NAME && op!=RTU_FC_WRITE_MULTIPLE
                    ? RTU_ERR_ADDRESS : write_request(s,reg,count,data,ms);
                if (error==RTU_PENDING) return RTU_PENDING;
                ++s->sequence; s->result=error;
                memcpy(out,p,6); length=6;
            }
        }
    }
    if (!p[0]) return 0;
    if (error) {out[1]=op|RTU_EXCEPTION_FLAG; out[2]=error; length=3;}
    return finish(out,length);
}
