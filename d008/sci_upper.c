#include "sci_upper.h"
#include "app.h"
#include <string.h>

#ifndef D008_BUILD_TAG
#define D008_BUILD_TAG "dev"
#endif

enum {
    ADDRESS_ERROR=1, CRC_ERROR=2, DATA_ERROR=3, COMMAND_ERROR=4,
    READ_ONLY=5, WRITE_ONLY=6, NO_PERMISSION=7,
    CONFIG_RETRY_MS=5, CONFIG_REPLY_MS=1800, TOKEN_LIFETIME_MS=60000, FRAGMENT_TIMEOUT_MS=5000
};
static const uint8_t hw_version[CLASSIC_ID_BYTES]="HS-D008-24S100A-V1";
static const uint8_t sw_version[CLASSIC_ID_BYTES]="D008-Classic-1.0-" D008_BUILD_TAG;
static RtuSession *writer;
static uint32_t write_since, last_attempt;

uint16_t rtu_crc(const uint8_t *p,unsigned n)
{
    uint16_t crc=UINT16_MAX;
    while (n--) {
        crc^=*p++;
        for (unsigned bit=0;bit<8;++bit) crc=(crc>>1)^((crc&1u)?0xa001u:0u);
    }
    return crc;
}

static uint16_t get(const uint8_t *p) {return ((uint16_t)p[0]<<8)|p[1];}
static void put(uint8_t *p,uint16_t v) {p[0]=v>>8; p[1]=v;}

static unsigned finish(uint8_t *out,unsigned n)
{
    uint16_t crc=rtu_crc(out,n);
    out[n]=crc; out[n+1]=crc>>8;
    return n+2;
}

unsigned rtu_frame_size(const uint8_t *p,unsigned n)
{
    if (n<2) return 0;
    switch (p[1]) {
    case 3: case 6: return 8;
    case 16: return n<7 ? 0 : 9u+p[6];
    case 0x42:
        if (n<3) return 0;
        if (p[2]==1) return 9;
        if (p[2]==5) return n<7 ? 0 : 9u+p[6];
        return 7;
    default: return n<4 ? 0 : n;
    }
}

static uint16_t word_at_report(unsigned i)
{
    const CellInfoReport *r=&g_stCellInfoReport;
    if (i<32) return r->u16VCell[i];
    if (i>=38 && i<48) return r->u16Temperature[i-38];
    switch (i) {
    case 32: return r->u16VCellMax;
    case 33: return r->u16VCellMin;
    case 34: return r->u16VCellMaxPosition;
    case 35: return r->u16VCellMinPosition;
    case 36: return r->u16VCellDelta;
    case 37: return r->u16VCellTotle;
    case 48: return r->u16TempMax;
    case 49: return r->u16TempMin;
    case 50: return r->u16Ichg;
    case 51: return r->u16IDischg;
    case 52: return Soc_Percent(&SOC_Enhance_Element);
    case 53: return Soc_Soh(&SOC_Enhance_Element);
    case 54: return Soc_RemainingCentiAh(&SOC_Enhance_Element);
    case 55: case 56: {
        unsigned centiah=Parameters.OtherElement.u16Soc_Ah*10ul;
        return centiah>UINT16_MAX ? UINT16_MAX : centiah;
    }
    case 57: return SOC_Enhance_Element.value.cycles;
    case 58: case 59: return Protection_WireBits(FaultState.active[i-58]);
    case 60: return Protection_WireBits(Protection_Third(&FaultState));
    case 61: return SystemStatus.balance;
    case 62: return SystemStatus.balance>>16;
    default: return 0;
    }
}

static uint16_t word_at_status(unsigned i)
{
    if (i>=3 && i<=8) {
        unsigned level=(i-3)/2, first=(i-3)%2*2;
        return ((uint16_t)FaultRecord_Recent(level,first)<<8)|FaultRecord_Recent(level,first+1);
    }
    switch (i) {
    case 9: return (System_ErrFlag.afe || System_ErrFlag.series) ? 0x0100 : 0;
    case 15: return System_ErrFlag.storage ? 0x0100 : 0;
    case 19: return (FaultState.hardware&OCD) ? 0x0100 : 0;
    case 20: return (FaultState.hardware&SCD) ? 1 : 0;
    case 21: return (!SystemStatus.afe_ready ? 1u : 0u) |
        ((SystemStatus.sample_ok ? g_stCellInfoReport.fet&3u : 0u)<<2) | (SystemStatus.sample_ok ? 0x0400u : 0u) |
        (SystemStatus.balance ? 0x1000u : 0u) | (SystemStatus.shutting_down ? 0x2000u : 0u);
    case 22: return (FaultState.hardware&SCD) ? 2 : 0;
    case 23: return App_FunctionStatus();
    default: return 0;
    }
}

static uint16_t word_at_lcd(unsigned i)
{
    const CellInfoReport *r=&g_stCellInfoReport;
    switch (i) {
    case 0: return 1;
    case 1: return (r->u16VCellTotle+50u)/100u;
    case 2: return r->u16Ichg ? (r->u16Ichg+5005u)/10u : (uint16_t)((5000-(int32_t)r->u16IDischg)/10);
    case 3: return (r->u16TempMax+5u)/10u;
    default: return Soc_Percent(&SOC_Enhance_Element);
    }
}

static bool range(unsigned reg,unsigned count,unsigned start,unsigned words)
{
    return reg>=start && reg-start<words && count<=words-(reg-start);
}

static bool status_address(unsigned r,unsigned *index)
{
    if (range(r,1,0xd000,63)) *index=r-0xd000;
    else if (range(r,1,0xd100,33)) *index=63+r-0xd100;
    else if (r==0xd200) *index=96;
    else return false;
    return true;
}

static unsigned read_regs(const RtuSession *s,unsigned reg,unsigned count,uint8_t *out,uint32_t ms)
{
    unsigned offset;
    if (status_address(reg,&offset) && count<=97u-offset) {
        for (unsigned i=offset;i<offset+count;++i)
            put(out+2u*(i-offset),i<63 ? word_at_report(i) : word_at_status(i-63));
        return 0;
    }
    if ((reg==0xc000 && count<=5) || (reg==0xc001 && count<=70) ||
        (reg==0xc002 && count<=48) || (reg==0xc008 && count<=CLASSIC_LOG_COUNT)) {
        for (unsigned i=0;i<count;++i) {
            uint16_t value=0;
            if (reg==0xc000) value=word_at_lcd(i);
            else if (reg==0xc001 && i%7==0) value=FaultRecord_Recent(2,i/7);
            else if (reg==0xc002) {
                const uint8_t *bytes=i<16 ? Parameters.ProductionInfor.BMS_SerialNumber :
                                     i<32 ? hw_version : sw_version;
                value=get(bytes+2u*(i%16));
            } else if (reg==0xc008) value=Log_Word(i);
            put(out+2u*i,value);
        }
        return 0;
    }
    if (range(reg,count,0x2500,46) || range(reg,count,0x2540,DVC_HW_WORDS)) {
        bool effective=reg>=0x2540;
        DvcProfile profile;
        bool available=!effective || App_ReadDvc(&profile,ms);
        uint16_t hw[DVC_HW_WORDS];
        Dvc_ProtectionWords(&Parameters,effective && available ? &profile : 0,hw);
        for (unsigned i=0;i<count;++i) {
            unsigned j=reg+i-(effective ? 0x2540u : 0x2500u);
            uint16_t value=j<DVC_HW_WORDS ? (available ? hw[j] : UINT16_MAX) :
                           j==40 ? s->token!=0 : App_DvcStatus(j);
            put(out+2u*i,value);
        }
        return 0;
    }
    if (range(reg,count,0x2000,2*KB_NUM)) {
        for (unsigned i=0;i<count;++i) {
            unsigned j=reg+i-0x2000;
            uint16_t value=j&1u ? (uint16_t)Parameters.g_i16CalibCoefB[j/2] : Parameters.g_u16CalibCoefK[j/2];
            put(out+2u*i,value);
        }
    } else if (range(reg,count,0x2100,5*LIMIT_COUNT)) {
        for (unsigned i=0;i<count;++i) {
            unsigned j=reg+i-0x2100;
            put(out+2u*i,classic_protect_word(&Parameters.PRT_E2ROMParas[j/5],j%5));
        }
    } else if (range(reg,count,0x2200,CLASSIC_COMPAT_WORDS)) {
        for (unsigned i=0;i<count;++i) put(out+2u*i,Parameters.compat[reg+i-0x2200]);
    } else if (range(reg,count,0x2300,CLASSIC_OTHER_WORDS+CLASSIC_HEAT_WORDS)) {
        for (unsigned i=0;i<count;++i) {
            unsigned j=reg+i-0x2300;
            uint16_t value=j==25 ? SOC_Enhance_Element.value.cycles : j<CLASSIC_OTHER_WORDS ?
                classic_other_word(&Parameters.OtherElement,j) : Parameters.heat[j-CLASSIC_OTHER_WORDS];
            put(out+2u*i,value);
        }
    } else if (reg==0x1005 && count==1) {
        put(out,Soc_Percent(&SOC_Enhance_Element));
    } else if (reg==0xfff0 || reg==0x1007) return WRITE_ONLY;
    else return ADDRESS_ERROR;
    return 0;
}

static unsigned status(FlashResult result)
{
    return result==FLASH_SAVED ? 0 : result==FLASH_WAIT ? RTU_PENDING : COMMAND_ERROR;
}

static unsigned apply(BmsParameters *p,bool cycle,uint16_t cycles,uint32_t ms)
{
    if (!Parameters_Valid(p) || (cycle && cycles>SOC_MAX_CYCLES)) return DATA_ERROR;
    return status(App_ApplyParameters(p,cycle,cycles,ms));
}

static unsigned restore_calibration(BmsParameters *p,unsigned key)
{
    unsigned first, count;
    switch (key) {
    case 0x55aa: first=0; count=32; break;
    case 0x55ab: first=VOLT_AFE1; count=1; break;
    case 0x55ac: first=VOLT_AFE2; count=1; break;
    case 0x55ad: first=VOLT_VBUS; count=1; break;
    case 0x55ae: first=MDL_TEMP1; count=10; break;
    case 0x55af: first=MDL_IDSG; count=1; break;
    case 0x55b0: first=MDL_ICHG; count=1; break;
    default: return DATA_ERROR;
    }
    for (unsigned i=first;i<first+count;++i) {
        p->g_u16CalibCoefK[i]=1024;
        p->g_i16CalibCoefB[i]=0;
    }
    return 0;
}

static unsigned command(unsigned reg,unsigned value,uint32_t ms)
{
    if (reg==0x1102 || reg==0x1103) {
        if (!value || value>32) return DATA_ERROR;
        return App_Feature(value,reg==0x1102,ms) ? 0 : COMMAND_ERROR;
    }
    if (reg==0x1100 || reg==0x1101) return COMMAND_ERROR;
    if (reg==0x1005) return value<=100 ? status(App_SetSoc(value,ms)) : DATA_ERROR;
    if (reg<0x1000 || reg>0x1007) return NO_PERMISSION;
    if (reg!=0x1000 && value!=1) return DATA_ERROR;
    if (reg==0x1001) {
        FaultRecord_Clear();
        return 0;
    }
    if (reg==0x1007) return status(App_ClearLog(ms));

    BmsParameters p=Parameters;
    if (reg==0x1000) {
        unsigned error=restore_calibration(&p,value);
        return error ? error : apply(&p,false,0,ms);
    }
    BmsParameters defaults;
    Parameters_Defaults(&defaults);
    if (reg==0x1002) {
        memcpy(p.PRT_E2ROMParas,defaults.PRT_E2ROMParas,sizeof(p.PRT_E2ROMParas));
        Parameters_PackLimits(&p);
    } else if (reg==0x1003) {
        p.OtherElement=defaults.OtherElement;
        Parameters_PackLimits(&p);
    } else if (reg==0x1004) memcpy(p.heat,defaults.heat,sizeof(p.heat));
    else if (reg==0x1006) {
        p.DVC=defaults.DVC;
        p.OtherElement.u16CS_Cur_CHGmax=defaults.OtherElement.u16CS_Cur_CHGmax;
        p.OtherElement.u16CS_Cur_DSGmax=defaults.OtherElement.u16CS_Cur_DSGmax;
        p.OtherElement.u16CBC_DelayT=defaults.OtherElement.u16CBC_DelayT;
        p.OtherElement.u16CBC_Cur_DSG=defaults.OtherElement.u16CBC_Cur_DSG;
    }
    return apply(&p,reg==0x1003,0,ms);
}

static unsigned write_regs(RtuSession *s,unsigned reg,unsigned count,const uint8_t *in,uint32_t ms)
{
    BmsParameters p=Parameters;
    if (reg>=0x2000 && reg<0x2000+2*KB_NUM && !(reg&1u)) {
        if (count!=2) return COMMAND_ERROR;
        unsigned i=(reg-0x2000)/2;
        unsigned b=get(in+2);
        p.g_u16CalibCoefK[i]=get(in);
        p.g_i16CalibCoefB[i]=b&0x8000u ? -(int16_t)(b&0x7fffu) : (int16_t)b;
    } else if (reg>=0x2100 && reg<0x2100+5*LIMIT_COUNT && (reg-0x2100)%5==0) {
        if (count!=5) return COMMAND_ERROR;
        unsigned group=(reg-0x2100)/5;
        for (unsigned i=0;i<count;++i) classic_protect_set(&p.PRT_E2ROMParas[group],i,get(in+2*i));
    } else if (reg==0x2200 || reg==0x222a || reg==0x224a) {
        unsigned words=reg==0x2200 ? 42 : reg==0x222a ? 32 : 12;
        if (count!=words) return COMMAND_ERROR;
        for (unsigned i=0;i<count;++i) p.compat[reg-0x2200+i]=get(in+2*i);
    } else if (reg==0x2300 || reg==0x2308 || reg==0x2310 || reg==0x2318 || reg==0x231c) {
        if (count!=(reg>=0x2318 ? 4u : 8u)) return COMMAND_ERROR;
        for (unsigned i=0;i<count;++i) classic_other_set(&p.OtherElement,reg-0x2300+i,get(in+2*i));
        if (p.OtherElement.u16Sys_SeriesNum!=Parameters.OtherElement.u16Sys_SeriesNum)
            Parameters_PackLimits(&p);
    } else if (reg==0x2320) {
        if (count!=CLASSIC_HEAT_WORDS) return COMMAND_ERROR;
        for (unsigned i=0;i<count;++i) p.heat[i]=get(in+2*i);
    } else if (reg==0xfff0) {
        if (!count || count>CLASSIC_ID_BYTES/2u) return DATA_ERROR;
        memset(p.ProductionInfor.BMS_SerialNumber,0,CLASSIC_ID_BYTES);
        memcpy(p.ProductionInfor.BMS_SerialNumber,in,count*2u);
    } else if (reg==0xfff1 || reg==0xfff2) return READ_ONLY;
    else if (reg==0xfffd) return COMMAND_ERROR;
    else if (reg==0x2500) {
        if (!s->token) return NO_PERMISSION;
        if (count!=DVC_HW_WORDS) return COMMAND_ERROR;
        uint16_t words[DVC_HW_WORDS];
        for (unsigned i=0;i<count;++i) words[i]=get(in+2*i);
        if (!Dvc_SetProtectionWords(&p,words)) return DATA_ERROR;
    } else if (range(reg,1,0x2540,DVC_HW_WORDS)) return READ_ONLY;
    else return COMMAND_ERROR;
    return apply(&p,reg==0x2318,reg==0x2318 ? get(in+2) : 0,ms);
}

bool rtu_priority(const uint8_t *p,unsigned n)
{
    if (n!=8 || p[0]>1 || p[1]!=6 || rtu_crc(p,n)) return false;
    unsigned reg=get(p+2), value=get(p+4);
    return (reg==0x1102 && value==10) ||
           (reg==0x1103 && (value==1 || value==3 || value==8));
}

void rtu_reset(RtuSession *s)
{
    if (writer==s) {
        writer=0;
        App_CancelWrite();
    }
    memset(s,0,sizeof(*s));
}

static unsigned write_request(RtuSession *s,unsigned op,unsigned reg,unsigned count,
                              const uint8_t *p,uint32_t ms,bool priority)
{
    if (priority) return command(reg,get(p),ms);
    if (writer && writer!=s) return COMMAND_ERROR;
    if (!writer) write_since=ms;
    else if (ms-write_since>=CONFIG_REPLY_MS) {
        writer=0; App_CancelWrite();
        return COMMAND_ERROR;
    } else if (ms-last_attempt<CONFIG_RETRY_MS) return RTU_PENDING;
    last_attempt=ms;
    unsigned result=op==6 ? command(reg,get(p),ms) : write_regs(s,reg,count,p,ms);
    writer=result==RTU_PENDING ? s : 0;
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
            s->token=s->generation; s->opened_ms=ms; s->received=0;
            put(out+4,s->token); put(out+6,60); out[8]=2; put(out+9,0x1124); length=11;
        }
    } else if (n<7 || (cmd!=5 && n!=7)) out[3]=1;
    else if (!s->token || get(p+3)!=s->token) out[3]=2;
    else {
        s->opened_ms=ms;
        if (cmd==2 || cmd==4) {put(out+4,s->token); put(out+6,60); length=8;}
        else if (cmd==3) {s->token=0; s->received=0;}
        else if (cmd==5) {
            if (n<10 || !p[6] || p[6]>11 || n!=9u+p[6] || p[5]!=s->received ||
                p[6]+s->received>sizeof(s->frame)) out[3]=1;
            else {
                memcpy(s->frame+s->received,p+7,p[6]); s->received+=p[6];
                s->fragment_ms=ms; put(out+4,s->token); out[6]=s->received; length=7;
            }
        } else if (cmd==6) {
            const uint8_t header[]={1,0x10,0x25,0,0,DVC_HW_WORDS,2*DVC_HW_WORDS};
            if (s->received!=sizeof(s->frame) || memcmp(s->frame,header,sizeof(header)) ||
                rtu_crc(s->frame,sizeof(s->frame))) out[3]=1;
            else {
                unsigned result=write_request(s,16,0x2500,DVC_HW_WORDS,s->frame+7,ms,false);
                if (result==RTU_PENDING) return RTU_PENDING;
                if (result) out[3]=4;
            }
            s->received=0;
        } else out[3]=3;
    }
    if (out[3]) s->received=0;
    return finish(out,length);
}

unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    if (n<4 || n>RTU_CAPACITY || p[0]>1) return 0;
    unsigned op=p[1], error=COMMAND_ERROR, length=0;
    out[0]=p[0]; out[1]=op;
    if (rtu_crc(p,n)) error=CRC_ERROR;
    else {
        if (s->token && ms-s->opened_ms>=TOKEN_LIFETIME_MS) {s->token=0; s->received=0;}
        if (s->received && ms-s->fragment_ms>=FRAGMENT_TIMEOUT_MS) s->received=0;
        if (op==0x7f && p[0]) {memcpy(out,p,n); return n;}
        if (op==0x42) return p[0] && n>=5 ? maintenance(s,p,n,out,ms) : 0;
        if (n>=8) {
            unsigned reg=get(p+2), count=op==6 ? 1 : get(p+4);
            if (op==3 && n==8 && count && count<=125) {
                error=read_regs(s,reg,count,out+3,ms);
                if (!error) {out[2]=count*2u; length=3+count*2u;}
            } else if ((op==6 && n==8) ||
                       (op==16 && count && count<=123 && n==9+2u*count && p[6]==2u*count)) {
                error=write_request(s,op,reg,count,p+(op==6?4:7),ms,rtu_priority(p,n));
                if (error==RTU_PENDING) return RTU_PENDING;
                if (!error) {memcpy(out,p,6); length=6;}
            }
        }
    }
    if (error) {out[1]=op|0x80u; out[2]=error; length=3;}
    return finish(out,length);
}
