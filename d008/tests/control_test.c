#include "../afe.h"
#include <assert.h>
#include <stdio.h>

static Sample healthy_sample(void)
{
    Sample s={0};
    s.sum_mv=16u*3200u;
    s.min_mv=s.max_mv=3200;
    for (unsigned i=0;i<16;++i) s.mv[i]=3200;
    for (unsigned i=0;i<NTC_COUNT;++i) s.temp_x10[i]=650;
    return s;
}

static bool new_conversion=true;
static bool load_tracking;
static uint32_t load_start;
static Outputs test_sample(Control *p,const Config *c,const Sample *s,uint32_t ms,
                           uint8_t allowed,bool qualified,bool load_removed)
{
    AfeSafety safety={0};
    if (qualified) {
        safety.automatic=true;
        if (s->calibrated_ma>320) safety.reverse=CHARGE;
        else if (s->calibrated_ma<-320) safety.reverse=DISCHARGE;
    }
    if (qualified && load_removed && !(s->fet&DISCHARGE) && !safety.reverse) {
        if (!load_tracking) {load_tracking=true;load_start=ms;}
    } else load_tracking=false;
    if (new_conversion && qualified) {
        safety.oc_release=safety.reverse;
        if (load_tracking && ms-load_start>=1000) safety.oc_release|=DISCHARGE;
    }
    Outputs out=control_sample(p,c,s,ms,allowed,safety.oc_release);
    afe_plan_outputs(&out,safety);
    return out;
}

static void remote_permissions(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    assert(test_sample(&state,c,&s,0,3,true,false).drive==0x0f);
    assert(test_sample(&state,c,&s,200,DISCHARGE,true,false).drive==0x0c);
    s.calibrated_ma=s.ma=320;
    assert(test_sample(&state,c,&s,400,DISCHARGE,true,false).drive==0x0c);
    s.calibrated_ma=s.ma=321;
    Outputs out=test_sample(&state,c,&s,600,DISCHARGE,true,false);
    assert(out.drive==0x0f && out.reverse_modes==0x03);
    assert(test_sample(&state,c,&s,800,DISCHARGE,false,false).drive==0x0c);
    s.min_mv=499;
    assert(test_sample(&state,c,&s,1000,DISCHARGE,true,false).drive==0);
    s.min_mv=3200;
    assert(test_sample(&state,c,&s,1200,0,true,false).drive==0);
    s.calibrated_ma=s.ma=-1000;
    out=test_sample(&state,c,&s,1400,CHARGE,true,false);
    assert(out.drive==0x0f && out.reverse_modes==0x0c);
    s.calibrated_ma=s.ma=0;
    assert(test_sample(&state,c,&s,1600,CHARGE,true,false).drive==0x03);
}

static void software_protection(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.max_mv=3650;
    assert(test_sample(&state,c,&s,0,3,true,false).drive==0x0f);
    assert(test_sample(&state,c,&s,1000,3,true,false).drive==0x0e);
    s.calibrated_ma=s.ma=1000;
    Outputs out=test_sample(&state,c,&s,1200,3,true,false);
    assert(out.full_trip && out.drive==0x0f && out.reverse_modes==0x03);
    out=test_sample(&state,c,&s,1400,3,false,false);
    assert(out.full_trip && out.drive==0x0c);
    s.max_mv=3550;
    assert(test_sample(&state,c,&s,1600,3,true,false).drive==0x0f);
}

static void warning_levels(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.max_mv=3500;
    assert(test_sample(&state,c,&s,0,3,true,false).drive==15);
    assert(test_sample(&state,c,&s,999,3,true,false).drive==15);
    assert(!state.alarm[0] && !state.alarm[1]);
    s.max_mv=3600;
    assert(test_sample(&state,c,&s,1000,3,true,false).drive==15);
    assert((state.alarm[0]&1) && !(state.alarm[1]&1) && !state.latched);
    assert(test_sample(&state,c,&s,2000,3,true,false).drive==15);
    assert((state.alarm[1]&1) && !state.latched);
    s.max_mv=3400;
    s.min_mv=2900;
    test_sample(&state,c,&s,2200,3,true,false);
    assert(test_sample(&state,c,&s,3200,3,true,false).drive==15);
    assert((state.alarm[0]&3)==2 && (state.alarm[1]&3)==2 && !state.latched);
    s.min_mv=3200;
    test_sample(&state,c,&s,3400,3,true,false);
    assert(!(state.alarm[0]&3) && !(state.alarm[1]&3));
}

static void set_limit_value(Sample *s,unsigned limit,unsigned value)
{
    switch (limit) {
    case OV: s->max_mv=value; break;
    case UV: s->min_mv=value; break;
    case PACK_OV: case PACK_UV: s->sum_mv=value*10; break;
    case CHARGE_OC: s->calibrated_ma=s->ma=-(int32_t)value*100; break;
    case DISCHARGE_OC: s->calibrated_ma=s->ma=(int32_t)value*100; break;
    case CHARGE_HOT: case DISCHARGE_HOT: case CHARGE_COLD: case DISCHARGE_COLD:
        s->temp_x10[NTC_BAT1]=s->temp_x10[NTC_BAT2]=value;
        break;
    case MOS_HOT: s->temp_x10[NTC_MOS]=value; break;
    case CELL_DELTA: s->min_mv=2600; s->max_mv=2600+value; break;
    default: assert(0);
    }
}

static void all_limits(const Config *c)
{
    for (unsigned i=0;i<SOC_LOW;++i) {
        Sample s=healthy_sample();
        Control p={0};
        unsigned bit=1u<<i;
        const Limit *limit=&c->sw[i];
        const unsigned value[]={limit->alarm1,limit->alarm2,limit->trip};
        uint32_t ms=0;
        for (unsigned level=0;level<3;++level) {
            set_limit_value(&s,i,value[level]);
            const uint16_t *flags=level<2?&p.alarm[level]:&p.latched;
            assert(!(*flags&bit));
            test_sample(&p,c,&s,ms,3,true,false);
            test_sample(&p,c,&s,ms+limit->delay_ms-1,3,true,false);
            assert(!(*flags&bit));
            Outputs out=test_sample(&p,c,&s,ms+limit->delay_ms,3,true,false);
            assert(*flags&bit);
            if (level<2) assert(!(p.latched&bit));
            else if (i==MOS_HOT || i==CELL_DELTA) assert(!out.drive);
            ms+=limit->delay_ms+200;
        }
        set_limit_value(&s,i,limit->release);
        if (i==CHARGE_OC) s.calibrated_ma=s.ma=1000;
        if (i==DISCHARGE_OC) s.calibrated_ma=s.ma=-1000;
        test_sample(&p,c,&s,ms,3,true,false);
        assert(!(p.latched&bit));
    }
}

static void short_circuit_recovery(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.alarms=1;
    assert(test_sample(&state,c,&s,0,3,true,false).drive==0);
    control_gap(&state);
    s=healthy_sample();  /* AFE 重配置后告警寄存器可为 0。 */
    assert(test_sample(&state,c,&s,200,3,true,false).drive==0);
    s.calibrated_ma=s.ma=-1000;
    assert(test_sample(&state,c,&s,400,3,false,false).ack==0);
    new_conversion=false;
    assert(test_sample(&state,c,&s,600,3,true,false).ack==0);
    new_conversion=true;
    Outputs out=test_sample(&state,c,&s,800,3,true,false);
    assert(out.drive==0 && out.ack==1);
    control_acknowledged(&state,out.ack,1);  /* 已发清除但 AFE 仍报故障。 */
    s.calibrated_ma=s.ma=0;
    assert(test_sample(&state,c,&s,1000,3,true,true).ack==0);
    assert(test_sample(&state,c,&s,1800,3,true,true).ack==0);
    out=test_sample(&state,c,&s,2000,3,true,true);
    assert(out.drive==0 && out.ack==1);
    control_acknowledged(&state,out.ack,0);
    assert(test_sample(&state,c,&s,2200,3,true,false).drive==0x0f);

    /* 负载仍在时，零电流和等待超过解除时间也不能清除短路。 */
    s.alarms=1;
    for (uint32_t ms=2400;ms<=5600;ms+=200) {
        out=test_sample(&state,c,&s,ms,3,true,false);
        assert(out.drive==0 && out.ack==0);
    }
}

int main(void)
{
    Config config;
    config_defaults(&config,16,false);
    assert(config_valid(&config));
    remote_permissions(&config);
    warning_levels(&config);
    all_limits(&config);
    Control low={0};
    control_soc(&low,&config,5,0);
    control_soc(&low,&config,5,1000);
    assert(low.alarm[0]==(1u<<SOC_LOW) && low.alarm[1]==low.alarm[0] && low.latched==low.alarm[0]);
    Sample healthy=healthy_sample();
    assert(test_sample(&low,&config,&healthy,1100,3,true,false).drive==15);
    control_soc(&low,&config,21,1200);
    control_soc(&low,&config,21,2200);
    assert(!low.alarm[0] && !low.alarm[1] && !low.latched);
    software_protection(&config);
    short_circuit_recovery(&config);
    Control balance={0};
    Sample charge=healthy_sample();
    charge.max_mv=charge.mv[0]=3450;
    charge.calibrated_ma=-199;
    assert(!test_sample(&balance,&config,&charge,0,3,true,false).balance);
    charge.ma=charge.calibrated_ma=-200;
    assert(test_sample(&balance,&config,&charge,200,3,true,false).balance==1);
    Control hw={0};
    healthy.alarms=CUV|COV|OCC|OCD|SCD;
    assert(test_sample(&hw,&config,&healthy,0,3,true,false).ack==0);
    assert((control_third(&hw)&0x33)==0x33);
    control_gap(&hw);
    healthy.alarms=0;
    assert(test_sample(&hw,&config,&healthy,200,3,true,false).ack==0);
    assert(test_sample(&hw,&config,&healthy,1199,3,true,false).ack==0);
    assert(test_sample(&hw,&config,&healthy,1200,3,true,false).ack==(CUV|COV));
    control_acknowledged(&hw,CUV|COV,CUV);
    assert((control_third(&hw)&0x33)==0x32);
    puts("PASS protection: normal drive, explicit off, reverse expiry, OV and SCD readback");
    return 0;
}
