#include "app.h"
#include "sci_upper.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

BmsParameters Parameters;
CellInfoReport g_stCellInfoReport;
SocEstimate SOC_Enhance_Element;
Protection FaultState;
BmsStatus SystemStatus;
BmsErrors System_ErrFlag;

static RtuSession link, uart;
static uint8_t req[256], rsp[256];
static uint32_t now;
static bool gate, holds, busy, refused;
static unsigned cancelled;

FlashResult App_ApplyParameters(const BmsParameters *p,bool cycle,uint16_t cycles,uint32_t ms)
{
    (void)ms;
    if (busy) return FLASH_WAIT;
    if (refused) return FLASH_FAILED;
    Parameters=*p;
    Soc_Resize(&SOC_Enhance_Element,p->OtherElement.u16Soc_Ah);
    if (cycle) Soc_SetCycles(&SOC_Enhance_Element,cycles);
    return FLASH_SAVED;
}

FlashResult App_SetSoc(unsigned percent,uint32_t ms)
{
    (void)ms;
    Soc_SetPercent(&SOC_Enhance_Element,percent);
    return FLASH_SAVED;
}

FlashResult App_ClearLog(uint32_t ms)
{
    (void)ms;
    Log_Clear(0);
    return FLASH_SAVED;
}

bool App_Feature(unsigned which,bool enabled,uint32_t ms)
{
    (void)ms;
    if (which==3) {gate=enabled;return true;}
    if (which==10 && enabled) {holds=true;return true;}
    return which==1 || which==8;
}

uint16_t App_FunctionStatus(void) {return 0x0285;}
bool App_ReadDvc(DvcProfile *p,uint32_t ms)
{
    (void)ms;
    return Dvc_EncodeProtection(&Parameters,p);
}
uint16_t App_DvcStatus(unsigned i) {return i==36;}
void App_CancelWrite(void) {++cancelled;}

static void put(uint8_t *p,unsigned v) {p[0]=v>>8;p[1]=v;}
static unsigned get(const uint8_t *p) {return ((unsigned)p[0]<<8)|p[1];}

static unsigned frame_crc(uint8_t *p,unsigned n)
{
    unsigned crc=rtu_crc(p,n);
    p[n]=crc; p[n+1]=crc>>8;
    return n+2;
}

static unsigned send(RtuSession *s,uint8_t *p,unsigned size)
{
    unsigned n=rtu_channel(s,p,size,rsp,now);
    now+=50;
    if (n && n!=RTU_PENDING) assert(!rtu_crc(rsp,n));
    return n;
}

static unsigned query(unsigned r,unsigned count)
{
    req[0]=1; req[1]=3; put(req+2,r); put(req+4,count);
    return send(&link,req,frame_crc(req,6));
}

static void check_query(unsigned r,unsigned count)
{
    assert(query(r,count)==5+2*count && rsp[0]==1 && rsp[1]==3 && rsp[2]==2*count);
}

static unsigned change(unsigned r,unsigned count,const uint16_t *words,bool single)
{
    req[0]=1; req[1]=single ? 6 : 16; put(req+2,r); put(req+4,single ? words[0] : count);
    unsigned size=6;
    if (!single) {
        req[6]=count*2;
        for (unsigned i=0;i<count;++i) put(req+7+2*i,words[i]);
        size=7+count*2;
    }
    return send(&link,req,frame_crc(req,size));
}

static void check_change(unsigned r,unsigned count,const uint16_t *words,bool single)
{
    assert(change(r,count,words,single)==8 && !memcmp(req,rsp,6));
}

static void dvc_fragment(void)
{
    uint16_t words[DVC_HW_WORDS];
    Dvc_ProtectionWords(&Parameters,0,words);
    words[22]=5500;
    assert(change(0x2500,DVC_HW_WORDS,words,false)==5 && rsp[2]==7);
    uint8_t frame[79];
    memcpy(frame,req,sizeof(frame));
    uint8_t open[]={1,0x42,1,'A','F','E','H',0,0};
    assert(send(&link,open,frame_crc(open,7))==13 && rsp[3]==0);
    unsigned token=get(rsp+4);
    for (unsigned i=0;i<sizeof(frame);i+=11) {
        unsigned count=sizeof(frame)-i;
        if (count>11) count=11;
        uint8_t msg[20]={1,0x42,5,0,0,i,count};
        put(msg+3,token); memcpy(msg+7,frame+i,count);
        assert(send(&link,msg,frame_crc(msg,7+count))==9 && rsp[3]==0 && rsp[6]==i+count);
    }
    uint8_t commit[7]={1,0x42,6};
    put(commit+3,token);
    assert(send(&link,commit,frame_crc(commit,5))==6 && rsp[3]==0);
    check_query(0x2500,46);
    assert(get(rsp+3+22*2)==5500 && get(rsp+3+40*2)==1);
    check_query(0x2540,35);
    assert(get(rsp+3+22*2)==5200);
}

static void print_hex(const uint8_t *data,unsigned count)
{
    for (unsigned i=0;i<count;++i) printf("%02x",data[i]);
}

static void reference_vectors(void)
{
    CellInfoReport *r=&g_stCellInfoReport;
    for (unsigned i=0;i<32;++i) r->u16VCell[i]=i<16 ? 3200+i : NO_CELL;
    r->u16VCellMax=3215; r->u16VCellMin=3200; r->u16VCellMaxPosition=16;
    r->u16VCellMinPosition=1; r->u16VCellDelta=15; r->u16VCellTotle=5120;
    r->u16Temperature[0]=600; r->u16Temperature[1]=625; r->u16Temperature[9]=650;
    r->u16TempMax=625; r->u16TempMin=600; r->u16Ichg=23;
    r->fet=3;
    Soc_SetPercent(&SOC_Enhance_Element,37); Soc_SetCycles(&SOC_Enhance_Element,123);
    SystemStatus=(BmsStatus){.balance=0x80021,.afe_ready=true,.sample_ok=true};
    FaultState.active[0]=FAULT_BIT(CHARGE_HOT);
    FaultState.active[1]=FAULT_BIT(DISCHARGE_HOT);
    FaultState.active[2]=FAULT_BIT(MOS_HOT);
    FaultRecord_Edge(0,1); FaultRecord_Edge(1,2); FaultRecord_Edge(2,4);
    Log_Event(LOG_START,0); Log_Event(LOG_CELL_OV,60000);
    memcpy(Parameters.ProductionInfor.BMS_SerialNumber,"SN-CLASSIC",10);
    for (unsigned i=0;i<KB_NUM;++i) {
        Parameters.g_u16CalibCoefK[i]=1024+i; Parameters.g_i16CalibCoefB[i]=(int)i-25;
    }
    for (unsigned i=0;i<5*LIMIT_COUNT;++i)
        classic_protect_set(&Parameters.PRT_E2ROMParas[i/5],i%5,100+i);
    for (unsigned i=0;i<CLASSIC_COMPAT_WORDS-12;++i) Parameters.compat[i]=0x400+i;
    for (unsigned i=0;i<CLASSIC_OTHER_WORDS;++i)
        if (i!=24 && i!=25) classic_other_set(&Parameters.OtherElement,i,0x500+i);
    for (unsigned i=0;i<CLASSIC_HEAT_WORDS;++i) Parameters.heat[i]=0x600+i;
    const uint16_t cases[][2]={{0xd000,63},{0xd100,33},{0xd200,1},{0xd015,12},{0xd000,97},
        {0x2000,94},{0x2001,3},{0x2100,65},{0x2200,86},{0x2300,56},{0x2308,8},
        {0x2310,8},{0x2318,4},{0x231c,4},{0x2320,24},{0xc000,5},{0xc001,70},{0xc002,48},{0xc008,100}};
    for (unsigned i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        unsigned n=query(cases[i][0],cases[i][1]);
        print_hex(req,8); putchar(' '); print_hex(rsp,n); putchar('\n');
    }
}

int main(int argc,char **argv)
{
    Parameters_Defaults(&Parameters);
    Soc_Init(&SOC_Enhance_Element,200);
    if (argc==2 && !strcmp(argv[1],"--reference")) {reference_vectors();return 0;}
    for (unsigned i=0;i<47;++i) {
        const uint16_t pair[]={1024+i,0x8000+i};
        check_change(0x2000+2*i,2,pair,false);
    }
    check_query(0x2000,94);
    for (unsigned i=0;i<47;++i) {
        assert(get(rsp+3+4*i)==1024+i);
        assert(get(rsp+5+4*i)==(uint16_t)-(int)i);
    }
    for (unsigned i=0;i<13;++i) {
        unsigned reg=0x2100+5*i;
        uint16_t group[5];
        check_query(reg,5);
        for (unsigned k=0;k<5;++k) group[k]=get(rsp+3+2*k);
        group[4]=123+i;
        check_change(reg,5,group,false);
    }
    check_query(0x2100,65);
    for (unsigned i=0;i<13;++i) assert(get(rsp+3+10*i+8)==123+i);
    const uint16_t series[]={20,2,9,10};
    check_change(0x231c,4,series,false);
    check_query(0x231c,4);
    assert(get(rsp+3)==20 && get(rsp+7)==9 && Parameters.PRT_E2ROMParas[PACK_OV].Third==7300);
    const uint16_t soc[]={300,23,3540,2550};
    check_change(0x2318,4,soc,false);
    assert(Soc_Percent(&SOC_Enhance_Element)==50 && SOC_Enhance_Element.value.cycles==23);
    check_query(0x2318,4);
    assert(get(rsp+3)==300 && get(rsp+5)==23);
    const uint16_t sn[]={0x534e,0x2d31};
    check_change(0xfff0,2,sn,false);
    check_query(0xc002,48);
    assert(!memcmp(rsp+3,"SN-1\0",5) && !memcmp(rsp+67,"D008-Classic-1.0-",17));
    assert(change(0xfff1,2,sn,false)==5 && rsp[2]==5);
    assert(change(0xfff2,2,sn,false)==5 && rsp[2]==5);
    const uint16_t one=1, mos=3, sleep=10, set_soc=36, invalid=101;
    check_change(0x1005,1,&set_soc,true);
    check_query(0x1005,1); assert(get(rsp+3)==36);
    assert(change(0x1005,1,&invalid,true)==5 && rsp[2]==3);
    check_change(0x1102,1,&mos,true); assert(gate);
    check_change(0x1103,1,&mos,true); assert(!gate);
    check_change(0x1102,1,&sleep,true); assert(holds);
    assert(change(0x1102,1,&(uint16_t){7},true)==5 && rsp[2]==4);
    Log_Event(LOG_START,0);
    check_query(0xc008,100); assert(get(rsp+3)==0x0100);
    check_change(0x1007,1,&one,true);
    check_query(0xc008,100); assert(get(rsp+3)==0);
    check_query(0xd000,63); assert(get(rsp+3+2*52)==36);
    check_query(0xd100,33); check_query(0xd200,1);
    check_query(0xc000,5); check_query(0xc001,70);
    assert(query(0xc003,1)==5 && rsp[2]==1);
    assert(query(0xc008,101)==5 && rsp[2]==1);
    req[7]^=1;
    assert(send(&link,req,8)==5 && rsp[1]==0x83 && rsp[2]==2);
    req[0]=0;
    assert(send(&link,req,frame_crc(req,6))==5 && rsp[0]==0);
    check_change(0x1000,1,&(uint16_t){0x55af},true);
    assert(Parameters.g_u16CalibCoefK[MDL_IDSG]==1024 && !Parameters.g_i16CalibCoefB[MDL_IDSG]);
    check_change(0x1002,1,&one,true);
    check_change(0x1003,1,&one,true);
    check_change(0x1004,1,&one,true);
    check_change(0x1006,1,&one,true);
    assert(Parameters.OtherElement.u16Sys_SeriesNum==16);
    check_query(0x2200,86);
    uint16_t table[42];
    for (unsigned i=0;i<42;++i) table[i]=i;
    check_change(0x2200,42,table,false);
    check_query(0x2200,42);
    assert(get(rsp+3+82)==41);

    busy=true;
    assert(change(0x231c,4,series,false)==RTU_PENDING);
    uint8_t priority[]={1,6,0x11,3,0,3,0,0};
    gate=true;
    assert(send(&uart,priority,frame_crc(priority,6))==8 && !gate);
    now+=1800;
    assert(change(0x231c,4,series,false)==5 && rsp[2]==4 && cancelled==1);
    busy=false; refused=true;
    assert(change(0x231c,4,series,false)==5 && rsp[2]==4);
    assert(Parameters.OtherElement.u16Sys_SeriesNum==16);
    refused=false;
    dvc_fragment();
    puts("PASS Classic RTU: full reads, 47 K/B writes, 13 protection groups, commands and DVC fragmentation");
    return 0;
}
