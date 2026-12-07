#include "sif.h"
#include <string.h>

static void le(uint8_t *p,unsigned value) {p[0]=value; p[1]=value>>8;}
/* 一线通故障代码及优先级：与 Modbus/AFE 位掩码不同。 */
enum { SIF_FAULT_NONE=0, SIF_FAULT_DISCHARGE_OC=1, SIF_FAULT_CHARGE_COLD=3,
       SIF_FAULT_CHARGE_HOT=4, SIF_FAULT_DISCHARGE_HOT=5, SIF_FAULT_UV=6,
       SIF_FAULT_OV=7, SIF_FAULT_CHARGE_OC=8, SIF_FAULT_DISCHARGE_COLD=9 };
static uint8_t fault_code(const Device *d)
{
    unsigned f=d->control.latched, a=d->control.hw_faults|d->sample.alarms;
    if (f&(1u<<DISCHARGE_COLD)) return SIF_FAULT_DISCHARGE_COLD;
    if ((f&(1u<<CHARGE_OC)) || (a&OCC)) return SIF_FAULT_CHARGE_OC;
    if ((f&((1u<<OV)|(1u<<PACK_OV))) || (a&COV)) return SIF_FAULT_OV;
    if ((f&((1u<<UV)|(1u<<PACK_UV))) || (a&CUV)) return SIF_FAULT_UV;
    if (f&(1u<<DISCHARGE_HOT)) return SIF_FAULT_DISCHARGE_HOT;
    if (f&(1u<<CHARGE_HOT)) return SIF_FAULT_CHARGE_HOT;
    if (f&(1u<<CHARGE_COLD)) return SIF_FAULT_CHARGE_COLD;
    if ((f&(1u<<DISCHARGE_OC)) || (a&(OCD|SCD))) return SIF_FAULT_DISCHARGE_OC;
    return SIF_FAULT_NONE;
}
/* A.4：已有保护优先，再异常报警、预警。只映射状态，不改变保护动作。
 * 二级软件报警不等同于一级过流保护，不能仅凭报警上报 DOC1P。 */
static uint8_t a133_fault_code(const Device *d)
{
    uint8_t code=fault_code(d);
    if (code) return code;
    const unsigned warning=d->control.alarm[0], alarm=d->control.alarm[1];
    if ((warning|alarm)&(1u<<DISCHARGE_OC)) code=0x22;
    if ((warning|alarm)&(1u<<CHARGE_COLD)) code=0x23;
    if (warning&(1u<<CHARGE_HOT)) code=0x24;
    if (warning&(1u<<DISCHARGE_HOT)) code=0x25;
    if ((warning|alarm)&((1u<<UV)|(1u<<PACK_UV))) code=0x26;
    if ((warning|alarm)&((1u<<OV)|(1u<<PACK_OV))) code=0x27;
    if ((warning|alarm)&(1u<<CHARGE_OC)) code=0x28;
    if ((warning|alarm)&(1u<<DISCHARGE_COLD)) code=0x29;
    if (alarm&(1u<<CHARGE_HOT)) code=0x14;
    if (alarm&(1u<<DISCHARGE_HOT)) code=0x15;
    return code;
}
static unsigned a133_temperature(bool valid,unsigned x10)
{
    return valid && x10<=1900u ? x10/10u : UINT8_MAX;
}
static unsigned a133_voltage(bool valid,unsigned mv)
{
    return valid && mv<=1000000u ? mv/100u : UINT16_MAX;
}
static unsigned a133_extreme(bool valid,unsigned mv)
{
    return valid && mv && mv<=10000u ? mv : UINT16_MAX;
}
static unsigned a133_index(bool valid,unsigned mv,unsigned index,unsigned cells)
{
    return a133_extreme(valid,mv)!=UINT16_MAX && index<cells && index<25u ?
           index+1u : UINT8_MAX;
}
unsigned sif_frame(const Device *d,bool lishen,uint8_t type,uint8_t *p)
{
    const Sample *s=&d->sample;
    bool ok=d->valid;
    bool soc_ok=ok && d->soc.initialized && d->soc.state.percent<=100;
    unsigned soc=soc_ok?d->soc.state.percent*2:UINT8_MAX;
    const unsigned bat_mask=(1u<<NTC_BAT1)|(1u<<NTC_BAT2);
    const unsigned bat_bad=s->temp_faults&bat_mask;
    unsigned hot=s->temp_x10[NTC_BAT1],cold=s->temp_x10[NTC_BAT2];
    if (bat_bad==(1u<<NTC_BAT1)) hot=cold;
    if (bat_bad==(1u<<NTC_BAT2)) cold=hot;
    if (cold>hot) {unsigned t=cold; cold=hot; hot=t;}
    int32_t a10=s->ma/100;
    unsigned current=ok && a10>=-5000 && a10<=5000 ? 5000+a10:UINT16_MAX;
    unsigned status=current==UINT16_MAX || !a10?UINT8_MAX:a10<0?1:0;
    unsigned n=0;
    memset(p,UINT8_MAX,SIF_FRAME_MAX);
    if (lishen) {
        unsigned v=(s->sum_mv+500)/1000;
        int temp=(int)(hot+5)/10-40;
        if (!soc_ok || bat_bad==bat_mask || !v || v>UINT8_MAX || temp>127) return 0;
        p[0]=0; p[1]=soc/2; p[2]=v; p[3]=(uint8_t)temp; p[4]=0;
#if D008_LISHEN_EXTENDED
        /* 单一有符号 mA，正放负充。先限制范围，避免极值取反或取整溢出。 */
        if (s->ma <= -127500 || s->ma >= 127500) p[0]=0x80;
        else p[0]=(uint8_t)((s->ma+(s->ma<0?-500:500))/1000);
        p[4]=0xc0u|fault_code(d);
#endif
        n=6;
    } else if (type==SIF_A133_STARTUP) {
        p[0]=SIF_A133_STARTUP; p[1]=SIF_A133_VERSION; p[4]=d->config.nmc?3:1;
        le(p+7,d->config.capacity_dah && d->config.capacity_dah<=10000u ? d->config.capacity_dah : UINT16_MAX);
        p[9]=soc; le(p+10,a133_voltage(ok,s->sum_mv)); le(p+12,current);
        p[14]=a133_temperature(ok && bat_bad!=bat_mask,hot);
        p[15]=a133_temperature(ok && bat_bad!=bat_mask,cold);
        p[16]=a133_temperature(ok && !(s->temp_faults&(1u<<NTC_MOS)),s->temp_x10[NTC_MOS]);
        p[17]=a133_fault_code(d); p[18]=status; n=20;
    } else if (type==SIF_A133_STATUS) {
        p[0]=type; p[1]=SIF_A133_VERSION; p[2]=29; p[3]=soc;
        le(p+4,a133_voltage(ok,s->sum_mv)); le(p+6,current);
        p[8]=a133_temperature(ok && bat_bad!=bat_mask,hot);
        p[9]=a133_temperature(ok && bat_bad!=bat_mask,cold);
        p[10]=a133_temperature(ok && !(s->temp_faults&(1u<<NTC_MOS)),s->temp_x10[NTC_MOS]);
        p[11]=a133_fault_code(d);
        /* 静置没有协议定义；保留旧版 FF 缺测约定，不宣称请求应答或互认。 */
        p[12]=status;
        unsigned cycles=soc_cycles(&d->soc,&d->config);
        le(p+14,cycles<=60000u?cycles:UINT16_MAX);
        le(p+16,a133_extreme(ok,s->max_mv)); le(p+18,a133_extreme(ok,s->min_mv));
        p[20]=a133_index(ok,s->max_mv,s->max_index,d->config.cells);
        p[21]=a133_index(ok,s->min_mv,s->min_index,d->config.cells);
        /* 客户专属算法未提供：BMS 加密状态、充电协商及结果保留缺测。 */
        p[27]=0; n=33;
    } else if (type==SIF_A133_CELLS) {
        if (d->config.cells<4 || d->config.cells>24) return 0;
        p[0]=type; p[1]=SIF_A133_VERSION; p[2]=2*d->config.cells;
        for (unsigned i=0;i<d->config.cells;++i) le(p+3+2*i,ok && s->mv[i]<=60000u?s->mv[i]:UINT16_MAX);
        n=4+p[2];
    } else if (type==SIF_A133_SERIAL) {
        unsigned size=0; bool visible=false;
        while (size<sizeof(d->config.sn) && d->config.sn[size]) {
            uint8_t ch=d->config.sn[size];
            if (ch<32 || ch>126) {visible=false; break;}
            if (ch!=32) visible=true;
            p[3+size++]=ch;
        }
        if (!visible) {size=1; p[3]=UINT8_MAX;}
        p[0]=type; p[1]=SIF_A133_VERSION; p[2]=size; n=4+size;
    } else return 0;
    unsigned sum=0;
    for (unsigned i=0;i<n-1;++i) sum+=p[i];
    p[n-1]=sum;
    return n;
}
