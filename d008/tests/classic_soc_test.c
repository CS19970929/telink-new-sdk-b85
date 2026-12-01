#include "soc_classic.h"
#include "parameters.h"
#include <assert.h>
#include <stdio.h>

static void step(SocEstimate *soc,const OtherParameters *o,CellInfoReport *r,uint32_t *tick,
                 bool valid,bool uv,bool ov)
{
    *tick+=SAMPLE_TICKS;
    Soc_Sample(soc,o,r,*tick,valid,uv,ov);
}

static void acceleration(const OtherParameters *o,int32_t ma,unsigned mv,unsigned start,unsigned seconds)
{
    SocEstimate soc;
    Soc_Init(&soc,200);
    Soc_SetPercent(&soc,start);
    CellInfoReport r={.ma=ma,.u16VCellMax=mv,.u16VCellMin=mv};
    uint32_t tick=UINT32_MAX-500;
    step(&soc,o,&r,&tick,true,false,false);
    const uint64_t initial=soc.value.remaining_uas;
    for (unsigned i=1;i<seconds*5;++i) step(&soc,o,&r,&tick,true,false,false);
    uint64_t expected=initial-(int64_t)ma*(seconds*5-1)*200;
    assert(soc.value.remaining_uas==expected);
    step(&soc,o,&r,&tick,true,false,false);
    expected=initial-(int64_t)ma*seconds*1000;
    uint64_t full=200*UINT64_C(360000000), amount=full/100;
    expected=ma>0 ? expected-amount : expected+amount;
    if (seconds==10 && ma<0 && expected>95*amount) expected=95*amount;
    if (seconds==10 && ma>0 && expected<5*amount) expected=5*amount;
    assert(soc.value.remaining_uas==expected);
    assert(soc.value.discharge_remainder_uas==(ma>0 ? (uint64_t)ma*1000*seconds : 0));
    r.ma=0;
    for (unsigned i=0;i<60;++i) step(&soc,o,&r,&tick,true,false,false);
    assert(soc.value.remaining_uas==expected-ma*100);
}

int main(void)
{
    BmsParameters p;
    Parameters_Defaults(&p);
    const OtherParameters *o=&p.OtherElement;
    SocEstimate soc;
    Soc_Init(&soc,200);
    assert(Soc_Percent(&soc)==50 && Soc_RemainingCentiAh(&soc)==1000);
    acceleration(o,-500,o->u16Soc_V_100-50,94,10);
    acceleration(o,-500,o->u16Soc_V_100,50,4);
    acceleration(o,-500,o->u16Soc_V_100,96,8);
    acceleration(o,-500,o->u16Soc_V_100+50,50,2);
    acceleration(o,500,o->u16Soc_V_0+50,6,10);
    acceleration(o,500,o->u16Soc_V_0,50,4);
    acceleration(o,500,o->u16Soc_V_0,4,8);
    acceleration(o,500,o->u16Soc_V_0-50,50,2);

    CellInfoReport r={.ma=1000,.u16VCellMax=3300,.u16VCellMin=3300};
    uint32_t tick=0;
    step(&soc,o,&r,&tick,true,false,false);
    step(&soc,o,&r,&tick,true,true,false);
    assert(soc.value.remaining_uas==0 && soc.value.discharge_remainder_uas==200000);
    step(&soc,o,&r,&tick,true,false,false);
    assert(soc.value.remaining_uas==0 && soc.value.discharge_remainder_uas==400000);
    r.ma=-1000;
    step(&soc,o,&r,&tick,true,false,false);
    assert(soc.value.remaining_uas==0 && soc.value.discharge_remainder_uas==450000);
    step(&soc,o,&r,&tick,true,false,false);
    assert(soc.value.remaining_uas==200000);
    r.ma=0;
    step(&soc,o,&r,&tick,true,false,true);
    assert(Soc_Percent(&soc)==100);
    Soc_SetPercent(&soc,37);
    step(&soc,o,&r,&tick,true,false,true);
    assert(Soc_Percent(&soc)==37);
    r.ma=-500;
    step(&soc,o,&r,&tick,true,false,false);
    step(&soc,o,&r,&tick,false,true,true);
    r.ma=0;
    step(&soc,o,&r,&tick,true,false,true);
    assert(Soc_Percent(&soc)==37 && soc.omitted_ticks==2u*SAMPLE_TICKS);

    Soc_Init(&soc,1);
    r.ma=100000;
    tick=0;
    for (unsigned i=0;i<19;++i) step(&soc,o,&r,&tick,true,false,false);
    assert(soc.value.cycles==1 && soc.value.discharge_remainder_uas==72000000);
    assert(Soc_Percent(&soc)==0);
    Soc_SetPercent(&soc,63);
    Soc_SetCycles(&soc,500);
    assert(Soc_Soh(&soc)==90);
    SocRecord saved=soc.value;
    assert(Soc_Restore(&soc,&saved,10000));
    assert(Soc_Percent(&soc)==63 && soc.value.cycles==500 && !soc.meter.started);
    r.ma=-1500000;
    Soc_SetPercent(&soc,100);
    step(&soc,o,&r,&tick,true,false,false);
    step(&soc,o,&r,&tick,true,false,false);
    assert(Soc_Percent(&soc)==100 && Soc_RemainingCentiAh(&soc)==UINT16_MAX);
    saved.remaining_uas=UINT64_MAX;
    assert(!Soc_Restore(&soc,&saved,1));
    puts("PASS Classic SOC: all bands, real cycles, protection edges, gaps, resize and limits");
    return 0;
}
