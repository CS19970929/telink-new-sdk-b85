#include "registers.h"
#include "history.h"
#include <string.h>

uint16_t rtu_crc(const uint8_t *p,unsigned n)
{
    uint16_t crc=65535;
    while (n--) {
        crc^=*p++;
        for (unsigned b=0;b<8;++b) crc=(crc>>1)^((crc&1)?0xa001:0);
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
    if (reg==0x1102 || ((reg==0x2f12 || reg==0x2f13) && count==1 && !be(data)))
        return register_write(s,reg,count,data,ms);
    if (writer && writer!=s) return 6;
    if (!writer) write_since=ms;
    else if (ms-write_since>=WRITE_REPLY_MS) {writer=NULL;return 6;}
    else if (ms-write_attempt_ms<WRITE_RETRY_MS) return RTU_PENDING;
    write_attempt_ms=ms;
    unsigned result=register_write(s,reg,count,data,ms);
    writer=result==RTU_PENDING ? s : NULL;
    return result;
}

static unsigned maintenance(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    unsigned cmd=p[2], length=4;
    out[2]=cmd; out[3]=0;
    if (cmd==1) {
        if (n!=9 || memcmp(p+3,"AFEH",4)) out[3]=2;
        else {
            if (!++s->generation) ++s->generation;
            s->token=s->generation; s->opened_ms=ms; s->received=0; s->staging_sn=false;
            put(out+4,s->token); put(out+6,60); out[8]=2; put(out+9,0x1124); length=11;
        }
    } else if (n<7 || (cmd!=5 && n!=7)) out[3]=1;
    else if (!s->token || be(p+3)!=s->token) out[3]=2;
    else {
        s->opened_ms=ms;
        if (cmd==2 || cmd==4) {put(out+4,s->token); put(out+6,60); length=8;}
        else if (cmd==3) {s->token=0; s->received=0; s->staging_sn=false;}
        else if (cmd==5) {
            if (n<10 || !p[6] || p[6]>11 || n!=9u+p[6] || p[5]!=s->received ||
                p[6]+s->received>sizeof(s->frame)) out[3]=1;
            else {
                memcpy(s->frame+s->received,p+7,p[6]); s->received+=p[6];
                s->fragment_ms=ms; put(out+4,s->token); out[6]=s->received; length=7;
            }
        } else if (cmd==6) {
            const uint8_t header[]={1,0x10,0x25,0,0,35,70};
            if (s->received!=sizeof(s->frame) || memcmp(s->frame,header,sizeof(header)) ||
                rtu_crc(s->frame,sizeof(s->frame))) out[3]=1;
            else {
                unsigned result=write_request(s,0x2500,35,s->frame+7,ms);
                if (result==RTU_PENDING) return RTU_PENDING;
                if (result) out[3]=4;
            }
            s->received=0;
        } else out[3]=3;
    }
    if (out[3]) s->received=0;
    return finish(out,length);
}

/* 调用者为每个物理链路提供独立会话及 256 字节应答空间。 */
unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    if (n<4 || n>256 || p[0]>1 || rtu_crc(p,n)) return 0;
    if (s->token && ms-s->opened_ms>=60000) {s->token=0; s->received=0; s->staging_sn=false;}
    if (s->received && ms-s->fragment_ms>5000) s->received=0;
    unsigned op=p[1], error=1, length=0;
    out[0]=p[0]; out[1]=op;
    if (op==0x7f && p[0]) {memcpy(out,p,n); return n;}
    if (op==0x42) return p[0] && n>=5?maintenance(s,p,n,out,ms):0;
    if (n>=8) {
        unsigned reg=be(p+2), count=op==6?1:be(p+4);
        if (op==3 && p[0]) {
            error=3;
            if (n==8 && count && count<=125 && reg+count<=65536u) {
                bool effective=reg>=0x2563 || reg+count<=0x2540 || device_refresh_hw();
                out[2]=2*count; length=3+2*count; error=0;
                for (unsigned i=0;i<count;++i) {
                    uint16_t value=0;
                    if (reg==0xc008 && count<=100) {
                        if (i<history_count() && !history_at(i,&value)) {error=4; break;}
                    } else if (!effective && reg+i>=0x2540 && reg+i<0x2563) value=0xffff;
                    else if (!register_read(s,reg+i,&value)) {error=2; break;}
                    put(out+3+2*i,value);
                }
            }
        } else if (op==6 || op==16) {
            error=3;
            if ((op==6 && n==8) || (op==16 && count && count<=123 && reg+count<=65536u &&
                n==9+count*2 && p[6]==count*2)) {
                /* 广播保留给普通参数，SOC、功率控制和休眠只接受单播。 */
                if (!p[0] && (s->token || reg==0x1005 || reg==0x2319 || reg==0x2e10 || reg==0x1102 || (reg<0x2f18 && reg+count>0x2f10))) return 0;
                const uint8_t *data=p+(op==6?4:7);
                error=write_request(s,reg,count,data,ms);
                if (error==RTU_PENDING) return RTU_PENDING;
                ++s->sequence; s->result=error;
                memcpy(out,p,6); length=6;
            }
        }
    }
    if (!p[0]) return 0;
    if (error) {out[1]=op|0x80; out[2]=error; length=3;}
    return finish(out,length);
}
