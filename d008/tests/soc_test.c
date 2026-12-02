#include "../soc.h"
#include <assert.h>
#include <stdio.h>

static void sample_at(Soc *p,const Config *c,const Sample *s,const Outputs *o,bool valid,uint32_t ms)
{
    soc_sample(p,c,s,o,valid,ms);
}

static void voltage_endpoints(const Config *c)
{
    Soc p={0};
    Outputs trip={0};
    Sample s={.min_mv=2600,.max_mv=c->full_mv,.sum_mv=16*3050u,.ma=-200};
    soc_manual(&p,c,86,0);
    for (unsigned ms=0;ms<=1000;ms+=200) {
        if (ms==600) s.ma=0;
        sample_at(&p,c,&s,&trip,true,ms);
        assert((soc_percent(&p,c)==100)==(ms==1000));
    }
    assert(p.state.remaining_uas==(int64_t)c->capacity_dah*360000000 && p.state.percent==86);
    s.max_mv=3300;
    for (unsigned ms=1200;ms<=5000;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(p.state.percent==90);
    SocSnapshot snapshot=soc_snapshot(&p,c);
    assert(soc_restore(&p,c,&snapshot) && p.state.percent==90 && soc_percent(&p,c)==100);
    for (unsigned ms=200;ms<=10000;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(p.state.percent==100);

    soc_manual(&p,c,12,0);
    s.max_mv=3800; s.min_mv=c->empty_mv; s.ma=200;
    for (unsigned ms=0;ms<=1000;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(!p.state.remaining_uas && p.state.percent==12);
    s.ma=0; s.min_mv=3100;
    for (unsigned ms=1200;ms<=12000;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(p.state.percent==1 && soc_percent(&p,c)==0);
    snapshot=soc_snapshot(&p,c);
    assert(soc_restore(&p,c,&snapshot));
    for (unsigned ms=200;ms<=1000;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(p.state.percent==0);
}

static void voltage_edges(const Config *c)
{
    Soc p={0};
    Outputs trip={0};
    Sample s={.min_mv=3200,.max_mv=3400,.sum_mv=16*3250u,.ma=0};
    const uint32_t t=UINT32_MAX-300;
    soc_manual(&p,c,40,t);
    sample_at(&p,c,&s,&trip,true,t);
    s.ma=-200;
    sample_at(&p,c,&s,&trip,true,t+200);
    s.ma=0;
    trip.full_trip=true;
    sample_at(&p,c,&s,&trip,true,t+400); /* 电压保护边沿和最近充电方向。 */
    assert(soc_percent(&p,c)==100 && p.state.percent==40);
    s.ma=200;
    for (unsigned ms=600;ms<=2400;ms+=200) sample_at(&p,c,&s,&trip,true,t+ms);
    assert(p.state.percent>40 && !p.endpoint && p.state.remaining_uas<(int64_t)c->capacity_dah*360000000);

    soc_manual(&p,c,40,0);
    s.ma=200;
    trip.full_trip=false;
    sample_at(&p,c,&s,&trip,true,0);
    trip.empty_trip=true;
    s.ma=0;
    sample_at(&p,c,&s,&trip,true,200);
    assert(!p.state.remaining_uas && p.state.percent==0);
    s.ma=-200;
    for (unsigned ms=400;ms<=2400;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(p.state.percent<=1 && !p.endpoint && p.state.remaining_uas>0);

    soc_manual(&p,c,50,0);
    trip.empty_trip=false;
    s.ma=-1000; s.max_mv=c->full_mv;
    sample_at(&p,c,&s,&trip,true,0);
    s.max_mv=c->full_mv-1;
    sample_at(&p,c,&s,&trip,true,200); /* 一次尖峰未确认。 */
    s.ma=0; s.max_mv=c->full_mv;
    for (unsigned ms=400;ms<=1600;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(soc_percent(&p,c)==50);
    s.ma=-200;
    sample_at(&p,c,&s,&trip,true,1800);
    sample_at(&p,c,&s,&trip,false,2000);
    s.ma=0;
    trip.full_trip=true;
    for (unsigned ms=2200;ms<=3600;ms+=200) sample_at(&p,c,&s,&trip,true,ms);
    assert(soc_percent(&p,c)==50 && !p.endpoint); /* 采样失败后，旧方向失效。 */
}

int main(void)
{
    Config c;
    config_defaults(&c,16,false);
    voltage_endpoints(&c);
    voltage_edges(&c);
    Sample startup={.min_mv=3300,.max_mv=3300,.sum_mv=16*3300};
    assert(soc_estimate(&c,&startup)==35);
    startup.ma=200;
    assert(soc_estimate(&c,&startup)==50);
    Config nmc;
    config_defaults(&nmc,20,true);
    startup=(Sample){.min_mv=3750,.max_mv=3750,.sum_mv=20*3750};
    assert(soc_estimate(&nmc,&startup)==50);
    Soc p={0};
    assert(soc_soh(&p,&c)==UINT16_MAX);
    soc_manual(&p,&c,80,0);
    const uint16_t cycles[]={0,80,81,290,499,500,501,650,799,800,65534};
    const uint16_t health[]={100,100,100,95,91,90,90,85,81,80,80};
    for (unsigned i=0;i<sizeof(cycles)/sizeof(*cycles);++i) {
        soc_set_cycles(&p,&c,cycles[i]);
        assert(soc_soh(&p,&c)==health[i] && p.state.percent==80);
    }
    p.state.remaining_uas+=1000000;
    p.soc_id=3; p.cycle_id=2;
    soc_set_cycles(&p,&c,7);
    SocSnapshot saved=soc_snapshot(&p,&c);
    c.capacity_dah=300;
    assert(soc_restore(&p,&c,&saved));
    assert(p.state.percent==80 && p.state.remaining_uas==86401500000LL);
    assert(p.discharged_uas==504000000000ULL && soc_cycles(&p,&c)==4);
    saved=soc_snapshot(&p,&c);
    assert(soc_restore(&p,&c,&saved) && p.state.remaining_uas==86401500000LL);
    soc_manual(&p,&c,60,0);
    assert(p.soc_id==3 && p.cycle_id==2 && soc_cycles(&p,&c)==4);
    soc_set_cycles(&p,&c,0);
    assert(soc_cycles(&p,&c)==0 && p.state.percent==60);
    const Sample s={.min_mv=3200,.max_mv=3200,.sum_mv=51200,.ma=1000};
    const Outputs o={0};
    int64_t start=p.state.remaining_uas;
    soc_sample(&p,&c,&s,&o,true,0);
    assert(p.discharged_uas==200000 && p.state.remaining_uas==start-200000);
    Sample charging=s; charging.ma=-1000;
    soc_sample(&p,&c,&charging,&o,true,200);
    assert(p.discharged_uas==200000 && p.state.remaining_uas==start);
    soc_sample(&p,&c,&s,&o,true,400);
    assert(p.discharged_uas==400000);
    soc_sample(&p,&c,&s,&o,false,600);
    assert(p.discharged_uas==400000);
    soc_sample(&p,&c,&s,&o,true,2400);
    assert(p.discharged_uas==600000); /* 跳过周期不补积分。 */
    Sample tiny=s; tiny.ma=199;
    soc_sample(&p,&c,&tiny,&o,true,2500);
    assert(p.discharged_uas==600000);
    p.discharged_uas=UINT64_MAX-1;
    soc_sample(&p,&c,&s,&o,true,2600);
    assert(p.discharged_uas==UINT64_MAX && soc_cycles(&p,&c)==65534);
    c.capacity_dah=10000;
    soc_manual(&p,&c,100,2600);
    soc_resize(&p,10000,1);
    assert(p.state.remaining_uas==360000000);
    puts("PASS SOC: Ah integration, endpoints, chase after zero and restart, protection edges, OCV and cycles");
}
