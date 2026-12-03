#include "../control.h"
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

static void remote_permissions(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    assert(control_sample(&state,c,&s,0,3,false).drive==0x0f);
    assert(control_sample(&state,c,&s,200,DISCHARGE,false).drive==0x0c);
    s.calibrated_ma=s.ma=320;
    assert(control_sample(&state,c,&s,400,DISCHARGE,false).drive==0x0c);
    s.calibrated_ma=s.ma=321;
    Outputs out=control_sample(&state,c,&s,600,DISCHARGE,false);
    assert(out.drive==0x0f && out.reverse_modes==0x03);
    s.calibrated_ma=s.ma=0;
    assert(control_sample(&state,c,&s,800,DISCHARGE,false).drive==0x0c);
    s.min_mv=499;
    assert(control_sample(&state,c,&s,1000,DISCHARGE,false).drive==0);
    s.min_mv=3200;
    assert(control_sample(&state,c,&s,1200,0,false).drive==0);
    s.calibrated_ma=s.ma=-1000;
    out=control_sample(&state,c,&s,1400,CHARGE,false);
    assert(out.drive==0x0f && out.reverse_modes==0x0c);
    s.calibrated_ma=s.ma=0;
    assert(control_sample(&state,c,&s,1600,CHARGE,false).drive==0x03);
}

static void software_protection(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.max_mv=3650;
    assert(control_sample(&state,c,&s,0,3,false).drive==0x0f);
    assert(control_sample(&state,c,&s,1000,3,false).drive==0x0e);
    s.calibrated_ma=s.ma=1000;
    Outputs out=control_sample(&state,c,&s,1200,3,false);
    assert(out.full_trip && out.drive==0x0f && out.reverse_modes==0x03);
    s.calibrated_ma=s.ma=0;
    out=control_sample(&state,c,&s,1400,3,false);
    assert(out.full_trip && out.drive==0x0e);
    s.max_mv=3550;
    assert(control_sample(&state,c,&s,1600,3,false).drive==0x0f);
}

static void warning_levels(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.max_mv=3500;
    assert(control_sample(&state,c,&s,0,3,false).drive==15);
    assert(control_sample(&state,c,&s,999,3,false).drive==15);
    assert(!state.alarm[0] && !state.alarm[1]);
    s.max_mv=3600;
    assert(control_sample(&state,c,&s,1000,3,false).drive==15);
    assert((state.alarm[0]&1) && !(state.alarm[1]&1) && !state.latched);
    assert(control_sample(&state,c,&s,2000,3,false).drive==15);
    assert((state.alarm[1]&1) && !state.latched);
    s.max_mv=3400;
    s.min_mv=2900;
    control_sample(&state,c,&s,2200,3,false);
    assert(control_sample(&state,c,&s,3200,3,false).drive==15);
    assert((state.alarm[0]&3)==2 && (state.alarm[1]&3)==2 && !state.latched);
    s.min_mv=3200;
    control_sample(&state,c,&s,3400,3,false);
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
            control_sample(&p,c,&s,ms,3,false);
            control_sample(&p,c,&s,ms+limit->delay_ms-1,3,false);
            assert(!(*flags&bit));
            Outputs out=control_sample(&p,c,&s,ms+limit->delay_ms,3,false);
            assert(*flags&bit);
            if (level<2) assert(!(p.latched&bit));
            else if (i==MOS_HOT || i==CELL_DELTA) assert(!out.drive);
            ms+=limit->delay_ms+200;
        }
        set_limit_value(&s,i,limit->release);
        if (i==CHARGE_OC) s.calibrated_ma=s.ma=1000;
        if (i==DISCHARGE_OC) s.calibrated_ma=s.ma=-1000;
        control_sample(&p,c,&s,ms,3,false);
        assert(!(p.latched&bit));
    }
}

static void short_circuit_recovery(const Config *c)
{
    Control state={0};
    Sample s=healthy_sample();
    s.alarms=1;
    assert(control_sample(&state,c,&s,0,3,false).drive==0);
    control_sample_interrupted(&state);
    s=healthy_sample();  /* AFE 重配置后告警寄存器可为 0。 */
    assert(control_sample(&state,c,&s,200,3,false).drive==0);
    s.calibrated_ma=s.ma=-1000;
    /* 正常读取同一 CADC 转换值不需要另一个新鲜度状态。 */
    Outputs out=control_sample(&state,c,&s,800,3,false);
    assert(out.drive==0 && out.ack==1);
    control_acknowledged(&state,out.ack,1);  /* 已发清除但 AFE 仍报故障。 */
    s.calibrated_ma=s.ma=0;
    assert(control_sample(&state,c,&s,1000,3,true).ack==0);
    assert(control_sample(&state,c,&s,1800,3,true).ack==0);
    out=control_sample(&state,c,&s,2000,3,true);
    assert(out.drive==0 && out.ack==1);
    control_acknowledged(&state,out.ack,0);
    assert(control_sample(&state,c,&s,2200,3,false).drive==0x0f);

    /* 负载仍在时，零电流和等待超过解除时间也不能清除短路。 */
    s.alarms=1;
    for (uint32_t ms=2400;ms<=5600;ms+=200) {
        out=control_sample(&state,c,&s,ms,3,false);
        assert(out.drive==0 && out.ack==0);
    }
}

static void balance_stats(Sample *s, unsigned cells)
{
    s->min_mv=UINT16_MAX; s->max_mv=0; s->sum_mv=0;
    for (unsigned i=0;i<cells;++i) {
        if (s->mv[i]<s->min_mv) s->min_mv=s->mv[i];
        if (s->mv[i]>s->max_mv) s->max_mv=s->mv[i];
        s->sum_mv+=s->mv[i];
    }
}

static void balance_rotation(const Config *c)
{
    Sample s=healthy_sample();
    for (unsigned i=0;i<16;++i) s.mv[i]=3400;
    const uint16_t high[]={3495,3460,3490,3461,3485,3462,3480,3463,3475,3464};
    for (unsigned i=0;i<10;++i) s.mv[i]=high[i];
    balance_stats(&s,16);
    s.ma=s.calibrated_ma=-200;
    Control p={0};
    /* 即使全局最高电压均在奇数组，偶数组仍得到完整的 5 s 窗口。 */
    for (uint32_t ms=0;ms<20000;ms+=200) {
        uint32_t expected=(ms/5000)&1u ? 0x2a8u : 0x55u;
        Outputs out=control_sample(&p,c,&s,ms,3,false);
        assert(out.balance==expected && !(out.balance & (out.balance<<1)));
        assert(out.drive==15);
    }

    /* 保留跨组回差；达到停止压差则清除，必须重新达到开启压差。 */
    p=(Control){0};
    for (unsigned i=0;i<16;++i) s.mv[i]=3400;
    s.mv[0]=s.mv[1]=3450; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,0,3,false).balance==1);
    assert(control_sample(&p,c,&s,4999,3,false).balance==1);
    assert(control_sample(&p,c,&s,5000,3,false).balance==2);
    s.mv[0]=3431; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,10000,3,false).balance==1);
    s.mv[0]=3430; balance_stats(&s,16);
    assert(!control_sample(&p,c,&s,10200,3,false).balance);
    s.mv[0]=3431; balance_stats(&s,16);
    assert(!control_sample(&p,c,&s,10400,3,false).balance);
    s.mv[1]=3431; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,15000,3,false).balance==2);
    s.ma=s.calibrated_ma=0;
    assert(!control_sample(&p,c,&s,15200,3,false).balance);
    s.ma=s.calibrated_ma=-200;
    assert(!control_sample(&p,c,&s,15400,3,false).balance);
    s.mv[1]=3450; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,15600,3,false).balance==2);

    /* 采样中断不重置轮换时序；停止条件优先于均衡。 */
    p=(Control){0};
    s.mv[0]=3450; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,0,3,false).balance==1);
    control_sample_interrupted(&p);
    assert(control_sample(&p,c,&s,5000,3,false).balance==2);
    s.temp_x10[NTC_MOS]=1000;
    assert(!control_sample(&p,c,&s,5200,3,false).balance);
    s.temp_x10[NTC_MOS]=901;
    assert(!control_sample(&p,c,&s,5400,3,false).balance);
    s.temp_x10[NTC_MOS]=900;
    assert(control_sample(&p,c,&s,5600,3,false).balance==2);
    assert(!control_sample(&p,c,&s,5800,DISCHARGE,false).balance);
    Config disabled=*c; disabled.balance_on=0;
    assert(!control_sample(&p,&disabled,&s,6000,3,false).balance);

    /* 单组没有候选时仍正常切换；毫秒计数回绕不破坏 5 s 窗口。 */
    p=(Control){0};
    s.mv[0]=3400; balance_stats(&s,16);
    assert(!control_sample(&p,c,&s,0,3,false).balance);
    assert(control_sample(&p,c,&s,5000,3,false).balance==2);
    p=(Control){.balance_phase_ms=UINT32_MAX-1999u};
    s.mv[0]=3450; balance_stats(&s,16);
    assert(control_sample(&p,c,&s,2999,3,false).balance==1);
    assert(control_sample(&p,c,&s,3000,3,false).balance==2);

    /* 23S/24S 的最高有效串位，不得选中未装串位。 */
    for (unsigned cells=23;cells<=24;++cells) {
        Config large; config_defaults(&large,cells,false);
        s=healthy_sample(); p=(Control){0};
        for (unsigned i=0;i<24;++i) s.mv[i]=3400;
        s.mv[22]=3450; s.mv[23]=3460; balance_stats(&s,cells);
        s.ma=s.calibrated_ma=-200;
        assert(control_sample(&p,&large,&s,0,3,false).balance==(1ul<<22));
        assert(control_sample(&p,&large,&s,5000,3,false).balance==(cells==24 ? 1ul<<23 : 0));
    }
}

int main(void)
{
    Config config;
    config_defaults(&config,16,false);
    assert(config_valid(&config));
    remote_permissions(&config);
    /* NTC 故障不清除电压保护；仅持续温度故障触发独立安全关断。 */
    Control sensor={0};
    Sample temp=healthy_sample();
    assert(control_sample(&sensor,&config,&temp,0,3,false).drive==15);
    temp.temp_faults=1;
    temp.min_mv=2400;
    assert(control_sample(&sensor,&config,&temp,200,3,false).drive==15);
    Outputs sensor_out=control_sample(&sensor,&config,&temp,1200,3,false);
    assert(sensor.temp_fault && sensor_out.empty_trip && !sensor_out.drive);
    temp.temp_faults=0;
    temp.min_mv=3200;
    assert(control_sample(&sensor,&config,&temp,1400,3,false).drive==15);
    warning_levels(&config);
    all_limits(&config);
    Control low={0};
    control_soc(&low,&config,5,0);
    control_soc(&low,&config,5,1000);
    assert(low.alarm[0]==(1u<<SOC_LOW) && low.alarm[1]==low.alarm[0] && low.latched==low.alarm[0]);
    Sample healthy=healthy_sample();
    assert(control_sample(&low,&config,&healthy,1100,3,false).drive==15);
    control_soc(&low,&config,21,1200);
    control_soc(&low,&config,21,2200);
    assert(!low.alarm[0] && !low.alarm[1] && !low.latched);
    balance_rotation(&config);
    software_protection(&config);
    short_circuit_recovery(&config);
    Control balance={0};
    Sample charge=healthy_sample();
    charge.max_mv=charge.mv[0]=3450;
    charge.calibrated_ma=-199;
    assert(!control_sample(&balance,&config,&charge,0,3,false).balance);
    charge.ma=charge.calibrated_ma=-200;
    assert(control_sample(&balance,&config,&charge,200,3,false).balance==1);
    Control hw={0};
    healthy.alarms=CUV|COV|OCC|OCD|SCD;
    assert(control_sample(&hw,&config,&healthy,0,3,false).ack==0);
    assert((control_third(&hw)&0x33)==0x33);
    control_sample_interrupted(&hw);
    healthy.alarms=0;
    assert(control_sample(&hw,&config,&healthy,200,3,false).ack==0);
    assert(control_sample(&hw,&config,&healthy,1199,3,false).ack==0);
    assert(control_sample(&hw,&config,&healthy,1200,3,false).ack==(CUV|COV));
    control_acknowledged(&hw,CUV|COV,CUV);
    assert((control_third(&hw)&0x33)==0x32);
    puts("PASS protection and balance: normal drive, explicit off, reverse expiry, OV/SCD readback, 5 s odd/even rotation");
    return 0;
}
