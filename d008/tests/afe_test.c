#include "../afe.h"
#include "../dvc_bus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t status, alarm, clear_mask, fet_status, cadc_ctrl, watchdog;
static int32_t test_cc2;
static uint32_t setup_ms;
static unsigned camz_writes;
static bool camz_stuck;
static uint8_t first_settings[3], sc_setting;
static unsigned settings_written, alarm_writes;
static bool alarm_read_ok=true;
static unsigned startup_waits;
static uint16_t therm[]={0x4650,0x2710,0x2710,0x2710,0x2710};
static uint8_t failed_block=0xff, gp123_mode, measure_mode;

bool dvc_read(uint8_t reg, uint8_t *data, uint8_t length)
{
    if (reg==failed_block) return false;
    memset(data,0,length);
    if (reg==0 && length==7) {
        data[0]=alarm;
        data[1]=status;
        uint32_t bits=(uint32_t)test_cc2&0xfffffu;
        data[4]=bits>>12; data[5]=bits>>4; data[6]=(bits<<4)|fet_status;
    } else if (reg==0x55 && length==1) data[0]=cadc_ctrl;
    else if (reg==0x77 && length==1) data[0]=watchdog;
    else if (reg==0 && length==1) {
        data[0]=alarm;
        return alarm_read_ok;
    } else if (reg==0x06 && length==1) {
        data[0]=fet_status;
    } else if (reg==0x0f && length==10) {
        for (unsigned i=0;i<5;++i) {
            data[2*i]=therm[i]>>8;
            data[2*i+1]=(uint8_t)therm[i];
        }
    } else if (reg==0x7e && length==1) {
        data[0]=0x9c;
    } else if (reg>=0x1d && reg<=0x4c) {
        for (unsigned i=0;i<length;i+=2) data[i]=0x7d; /* 3,200 mV。 */
    }
    return true;
}

bool dvc_write(uint8_t reg, const uint8_t *data, uint8_t length)
{
    if (reg==0x55 && length==1) {
        assert(data[0]&1);
        ++camz_writes;
        cadc_ctrl=camz_stuck?data[0]:data[0]&~1u;
        return true;
    }
    assert(reg==0 && length==1);
    ++alarm_writes;
    clear_mask=(uint8_t)~data[0];
    return true;
}

bool dvc_set(uint8_t reg, uint8_t value, uint8_t mask)
{
    if (settings_written<sizeof(first_settings)) first_settings[settings_written]=reg;
    ++settings_written;
    if (reg==0x51) assert(value==0 && mask==0xff);
    if (reg==0x62) {assert(mask==0x7f); sc_setting=value;}
    if (reg==0x63) assert(value==0x20 && mask==0xff);
    if (reg==0x55) cadc_ctrl=value;
    if (reg==0x77) watchdog=value;
    if (reg==0x74) {assert(mask==0xff); gp123_mode=value;}
    if (reg==0x6d) {assert(mask==0x3f && !(value&4)); measure_mode=value;}
    return true;
}

DvcStartupResult dvc_startup_off(DvcStartup *startup)
{
    if (startup_waits) {
        --startup_waits;
        startup->retrying=true;
        return DVC_STARTUP_WAIT;
    }
    assert(dvc_set(0x51,0,0xff));
    return DVC_STARTUP_OK;
}

static AfeResult setup_step(void)
{
    setup_ms+=25;
    return afe_setup_step(setup_ms);
}

int main(void)
{
    Config config;
    config_defaults(&config,16,false);
    failed_block=0x06;
    afe_begin(&config,false);
    assert(setup_step()==AFE_ERROR && settings_written==1 && first_settings[0]==0x51);
    failed_block=0xff;
    for (uint8_t on=1;on<=2;++on) {
        fet_status=on;
        settings_written=0;
        afe_begin(&config,false);
        assert(setup_step()==AFE_ERROR && settings_written==1);
    }
    fet_status=0;
    settings_written=0;
    alarm=1;
    status=0x50;
    startup_waits=2;
    afe_begin(&config,false);
    assert(setup_step()==AFE_WAIT && settings_written==0);
    assert(setup_step()==AFE_WAIT && settings_written==0);
    assert(setup_step()==AFE_WAIT && settings_written==1 && first_settings[0]==0x51);
    AfeResult result=AFE_WAIT;
    for (unsigned i=0;i<40 && result==AFE_WAIT;++i) result=setup_step();
    assert(result==AFE_OK && camz_writes==1 && gp123_mode==0x09 && measure_mode==0x28);
    assert(config_valid(&config) && sc_setting==0x4f);
    assert(config.sw[PACK_OV].release==5600 && config.sw[PACK_UV].release==4800);
    config.hw_sc_a10=2000; /* 设备保存的值继续进入寄存器。 */
    settings_written=0;
    afe_begin(&config,false);
    result=AFE_WAIT;
    for (unsigned i=0;i<40 && result==AFE_WAIT;++i) result=setup_step();
    assert(result==AFE_OK && camz_writes==1 && sc_setting==0x45);
    const uint8_t first_expected[]={0x51,0x62,0x63};
    assert(!memcmp(first_settings,first_expected,sizeof(first_expected)) && alarm_writes==0);

    Sample s;
    status=0x40; /* VADF，CC2 尚未完成。 */
    assert(afe_sample(&config,0,&s)==AFE_WAIT);
    status=0x10; /* CC2F，电流取得新样本。 */
    assert(afe_sample(&config,200,&s)==AFE_OK && s.current_fresh);
    status=0x40;
    assert(afe_sample(&config,400,&s)==AFE_OK && !s.current_fresh);
    assert(s.min_mv==3200 && s.max_mv==3200 && s.ma==0 && s.alarms==1);

    /* 实板 GP1 超过 V1P8。GP2～GP4 与两个单体块仍须读出。 */
    const uint16_t board_therm[]={0x45dc,0x4624,0x22c9,0x22d7,0x22be};
    memcpy(therm,board_therm,sizeof(therm));
    status=0x50;
    assert(afe_sample(&config,600,&s)==AFE_OK);
    for (unsigned i=0;i<NTC_COUNT;++i) assert(s.temp_x10[i]>600);
    assert(s.sum_mv==16u*3200u && s.mv[15]==3200);
    for (unsigned i=2;i<5;++i) {
        therm[i]=therm[0];
        assert(afe_sample(&config,800,&s)==AFE_ERROR);
        therm[i]=board_therm[i];
    }
    const uint8_t read_failures[]={0x0f,0x1d,0x2d};
    for (unsigned i=0;i<sizeof(read_failures);++i) {
        failed_block=read_failures[i];
        assert(afe_sample(&config,1000,&s)==AFE_ERROR);
    }

    failed_block=0xff;
    status=0x50;
    const int currents[]={-201,-200,-199,-1,0,1,199,200,201};
    for (unsigned i=0;i<sizeof(currents)/sizeof(*currents);++i) {
        int current=currents[i];
        config.offset_ma=-current;
        assert(afe_sample(&config,1050+i*200,&s)==AFE_OK && s.raw_ma==0 && s.calibrated_ma==current);
        assert(s.ma==(current>-200 && current<200?0:current));
    }
    config.offset_ma=0;
    status=0x40;
    assert(afe_sample(&config,2850,&s)==AFE_OK);
    assert(afe_sample(&config,4100,&s)==AFE_ERROR);
    watchdog=0xc0;
    assert(afe_sample(&config,4150,&s)==AFE_UNSAFE);
    status=0x50;
    test_cc2=2400;
    afe_begin(&config,true);
    result=AFE_WAIT;
    for (unsigned i=0;i<40 && result==AFE_WAIT;++i) result=setup_step();
    assert(result==AFE_ERROR && camz_writes==1); /* 有电流时不触发 CAMZ。 */
    test_cc2=0;
    camz_stuck=true;
    afe_begin(&config,true);
    result=AFE_WAIT;
    for (unsigned i=0;i<120 && result==AFE_WAIT;++i) result=setup_step();
    assert(result==AFE_ERROR && camz_writes==2);

    uint8_t remaining=0;
    alarm=0x41;
    assert(afe_ack(1,&remaining) && clear_mask==1 && remaining==0x41);
    alarm=0x40;
    assert(afe_ack(1,&remaining) && remaining==0x40);
    alarm_read_ok=false;
    assert(!afe_ack(1,&remaining));
    puts("PASS AFE: short-circuit setup order, MOS-off gate, latch retention, ADC freshness and W0C");
    return 0;
}
