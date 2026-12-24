#include "../afe.h"
#include "../control.h"
#include "../dvc_bus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t status, alarm, clear_mask, fet_status, cadc_ctrl, watchdog;
static int32_t test_cc2;
static uint32_t setup_ms;
uint32_t dvc_time_tick(void) {return setup_ms;}
uint32_t dvc_elapsed_ms(uint32_t tick) {return setup_ms-tick;}
static unsigned camz_writes, status_reads;
static bool camz_stuck;
#if D008_ENABLE_ZERO_CALIBRATION
static bool charger_on_wait, timed_camz, timed_stalled;
static uint32_t camz_at, next_cc2;
static unsigned camz_before;
#endif
void dvc_wait_ms(unsigned ms)
{
    setup_ms+=ms;
#if D008_ENABLE_ZERO_CALIBRATION
    if (charger_on_wait) {status=0x80;charger_on_wait=false;}
    if (timed_camz && camz_writes>camz_before && setup_ms-camz_at>=1400u) {
        cadc_ctrl&=(uint8_t)~1u;
        status=0x20;
    }
#endif
}
static uint8_t first_settings[40], sc_setting=0x40;
static uint8_t register_image[0x80];
static unsigned settings_written, alarm_writes, scd_disables;
static bool scd_stuck, scd_on_enable;
static uint8_t failed_setting=0xff;
static bool alarm_read_ok=true;
static unsigned startup_waits;
static uint16_t therm[]={0x4650,0x2710,0x2710,0x2710,0x2710};
static uint8_t failed_block=0xff, gp123_mode, measure_mode;
static unsigned wired_cells=16;

bool dvc_read(uint8_t reg, uint8_t *data, uint8_t length)
{
    if (reg==failed_block) return false;
    memset(data,0,length);
    if (reg==0 && (length==7 || length==9)) {
        data[0]=alarm;
        data[1]=status;
#if D008_ENABLE_ZERO_CALIBRATION
        if (length==7 && timed_camz && camz_writes>camz_before) {
            data[1]&=(uint8_t)~0x10u;
            if (!timed_stalled && setup_ms-camz_at>=next_cc2) {
                data[1]|=0x10;
                next_cc2+=260;
            }
        }
#endif
        uint32_t bits=(uint32_t)test_cc2&0xfffffu;
        data[4]=bits>>12; data[5]=bits>>4; data[6]=(bits<<4)|fet_status;
        if (length==9) {
            unsigned vtp=wired_cells*250u; /* 3200 mV/cell, VTP LSB 12.8 mV */
            data[7]=vtp>>8; data[8]=vtp;
        }
    } else if (reg==0x01 && length==1) {
        ++status_reads;
        data[0]=status;
    } else if (reg==0x55 && length==1) data[0]=cadc_ctrl;
    else if (reg==0x77 && length==1) data[0]=watchdog;
    else if (reg==0 && length==1) {
        data[0]=alarm;
        return alarm_read_ok;
    } else if (reg==0x06 && length==1) {
        data[0]=fet_status;
    } else if (reg==0x62 && length==1) {
        data[0]=sc_setting;
    } else if (reg==0x0f && length==10) {
        for (unsigned i=0;i<5;++i) {
            data[2*i]=therm[i]>>8;
            data[2*i+1]=(uint8_t)therm[i];
        }
    } else if (reg==0x7e && length==1) {
        data[0]=0x9c;
    } else if (reg>=0x51 && (unsigned)reg+length<=sizeof(register_image)) {
        memcpy(data,register_image+reg,length);
    } else if (reg>=0x1d && reg<=0x4c) {
        for (unsigned i=0;i<length;i+=2) {
            unsigned cell=(reg-0x1d+i)/2;
            if (cell<wired_cells && (cell<16 || (measure_mode&2u))) data[i]=0x7d;
        }
    }
    return true;
}

bool dvc_write(uint8_t reg, const uint8_t *data, uint8_t length)
{
    if (reg==0x55 && length==1) {
        assert(data[0]&1);
        ++camz_writes;
#if D008_ENABLE_ZERO_CALIBRATION
        camz_at=setup_ms;
        next_cc2=1660;
#endif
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
    if (reg==failed_setting) return false;
    assert(reg<sizeof(register_image));
    register_image[reg]=value;
    if (reg==0x62) {
        assert(mask==0x7f);
        sc_setting=value;
        if (!(value&0x40)) {
            ++scd_disables;
            if (!scd_stuck) alarm&=(uint8_t)~SCD;
        } else if (scd_on_enable) alarm|=SCD;
    }
    if (reg==0x63) assert(value==0x20 && mask==0xff);
    if (reg==0x55) {assert(!(value&1u)); cadc_ctrl=value;}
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
    return afe_runtime_step();
}

static AfeResult complete_setup(void)
{
    AfeResult result=AFE_WAIT;
    for (unsigned i=0;i<40 && result==AFE_WAIT;++i) result=setup_step();
    return result;
}

static void charger_wake(const Config *config)
{
    unsigned previous_camz=camz_writes;
    test_cc2=-2400;
    status=0x80; /* PD 已置位，CC2/VADC 尚未就绪。 */
    AfeProfile actual;
    assert(afe_init(config,&actual) && camz_writes==previous_camz);
    Sample sample;
    assert(afe_sample(config,0,&sample)==AFE_WAIT);
    status=0xc0;
    assert(afe_sample(config,200,&sample)==AFE_WAIT);
    status=0x90;
    assert(afe_sample(config,400,&sample)==AFE_OK);
    assert(sample.calibrated_ma==-3000 && (sample.alarms&SCD) && sample.charger);

#if D008_ENABLE_ZERO_CALIBRATION
    /* 在首个 CC2 前接入充电器，也跳过尚未触发的校零。 */
    status=0x50;
    charger_on_wait=true;
    assert(afe_init(config,&actual) && camz_writes==previous_camz);
#endif

    failed_block=0x01;
    assert(!afe_init(config,&actual) && camz_writes==previous_camz);
    failed_block=0xff;
    test_cc2=0;
}

#if D008_ENABLE_ZERO_CALIBRATION
static void post_camz_deadline(const Config *config,bool stalled)
{
    AfeProfile actual;
    status=0x50;
    camz_stuck=true;
    timed_camz=true;
    timed_stalled=stalled;
    camz_before=camz_writes;
    uint32_t before=setup_ms;
    /* CAMZ 1400ms 后自清；之后以单独预算等待两次 CC2。 */
    assert(afe_init(config,&actual));
    assert(camz_writes==camz_before+1 && afe_zero_failed==stalled);
    assert(setup_ms-before >= (stalled?2900u:1900u));
    assert(setup_ms-before < 3500u);
    timed_camz=camz_stuck=false;
}
#endif

int main(void)
{
    Config config;
    config_defaults(&config,16,false);
    failed_block=0x06;
    afe_recovery_begin(&config);
    assert(setup_step()==AFE_ERROR && settings_written==1 && first_settings[0]==0x51);
    assert(afe_error_reg==0x06 && afe_error_reason==AFE_SETUP_ERR_READ);
    failed_block=0xff;
    settings_written=0;
    alarm=SCD|COV;
    status=0x50;
    startup_waits=2;
    cadc_ctrl=0x2c;
    register_image[0x6e]=0xcd;
    register_image[0x5f]=0x80;
    afe_recovery_begin(&config);
    assert(setup_step()==AFE_WAIT && settings_written==0);
    assert(setup_step()==AFE_WAIT && settings_written==0);
    assert(setup_step()==AFE_WAIT && settings_written==2 && alarm==COV && scd_disables==1);
    assert(setup_step()==AFE_WAIT && settings_written==3);
    assert(setup_step()==AFE_WAIT && settings_written==4 && sc_setting==0x4f);
    assert(complete_setup()==AFE_OK && camz_writes==0 && gp123_mode==0x09 && measure_mode==0x2a);
    assert(config_valid(&config) && sc_setting==0x4f && alarm==COV);
    const uint8_t wake_settings[]={
        0x51,0x62,0x63,0x62,0x67,0x68,0x69,0x77,0x53,0x54,0x66,
        0x74,0x75,0x55,0x6a,0x6b,0x6c,0x6d,0x6e,0x70,0x71,0x72,
        0x73,0x59,0x5a,0x5b,0x5c,0x5e,0x5f,0x60,0x61
    };
    assert(settings_written==sizeof(wake_settings));
    assert(!memcmp(first_settings,wake_settings,sizeof(wake_settings)) && alarm_writes==0);
    assert(cadc_ctrl==0xa8 && register_image[0x6e]==0xcd && register_image[0x5f]==0xc4);
    assert(register_image[0x53]==0x50 && register_image[0x54]==0x78 && register_image[0x66]==2);
    assert(register_image[0x75]==0x7f && register_image[0x77]==0xc4);
    assert(register_image[0x6a]==0xff && register_image[0x6b]==0 && register_image[0x6c]==0);
    register_image[0x5d]=0xff; /* 保留地址不参与有效保护核对。 */
    AfeProfile profile;
    assert(afe_read_profile(&config,&profile));
    assert(profile.ocd1_threshold==0x96 && profile.occ1_threshold==0x3c);
    assert(profile.ocd1_delay==0x0b && profile.occ1_delay==0x0b);
    assert(profile.ocd2_threshold==0x51 && profile.occ2_threshold==0xc4);
    assert(profile.ocd2_delay==0x18 && profile.occ2_delay==0x18);
    assert(profile.scd_threshold==0x4f && profile.scd_delay==0x20);
    assert(profile.ov_high==0xcb && profile.ov_low_delay==0xc8);
    assert(profile.uv_high==0x9c && profile.uv_low_delay==0x48);
    assert(afe_error_reason==AFE_SETUP_ERR_NONE && afe_error_reg==0xff);
    register_image[0x71]^=1;
    assert(!afe_read_profile(&config,&profile));
    assert(afe_error_reg==0x71 && afe_error_reason==AFE_SETUP_ERR_PROFILE_MISMATCH);
    register_image[0x71]^=1;
    assert(config.sw[PACK_OV].release==5600 && config.sw[PACK_UV].release==4800);

    for (uint8_t on=1;on<=8;on<<=1) {
        fet_status=on;
        settings_written=0;
        afe_recovery_begin(&config);
        assert(setup_step()==AFE_ERROR && settings_written==1 && scd_disables==1);
    }
    fet_status=0;

    /* 已配置的短路锁存不能因重配解除。 */
    config.hw_sc_a10=2000; /* 设备保存的值继续进入寄存器。 */
    settings_written=0;
    alarm=SCD;
    afe_recovery_begin(&config);
    assert(complete_setup()==AFE_OK && camz_writes==0 && sc_setting==0x45);
    const uint8_t profile_settings[]={0x51,0x63,0x62};
    assert(!memcmp(first_settings,profile_settings,sizeof(profile_settings)));
    assert(alarm==SCD && scd_disables==1 && alarm_writes==0);

    /* 清除未确认时保持关闭。延时提交失败后可从已关闭的默认档重试。 */
    sc_setting=0x40;
    scd_stuck=true;
    afe_recovery_begin(&config);
    assert(setup_step()==AFE_ERROR && sc_setting==0);
    scd_stuck=false;
    sc_setting=0x40;
    failed_setting=0x63;
    afe_recovery_begin(&config);
    assert(setup_step()==AFE_WAIT && alarm==0 && sc_setting==0);
    assert(setup_step()==AFE_ERROR && sc_setting==0);
    assert(afe_error_reg==0x63 && afe_error_reason==AFE_SETUP_ERR_WRITE_VERIFY);
    failed_setting=0xff;

    /* 正式短路保护重新使能后出现的新 SCD 仍须进入工作采样。 */
    scd_on_enable=true;
    afe_recovery_begin(&config);
    assert(complete_setup()==AFE_OK && sc_setting==0x45 && alarm==SCD);
    assert(scd_disables==3 && alarm_writes==0);
    scd_on_enable=false;

    Sample s;
    status=0x40; /* VADF，CC2 尚未完成。 */
    assert(afe_sample(&config,0,&s)==AFE_WAIT);
    status=0x10; /* CC2F，电流取得新样本。 */
    wired_cells=23;
    assert(afe_sample(&config,100,&s)==AFE_OK && s.sum_mv==51200 && s.min_mv==3200 && s.mv[16]==0);
    wired_cells=16;
    assert(afe_sample(&config,200,&s)==AFE_OK && measure_mode==0x2a);
    status=0x40;
    assert(afe_sample(&config,400,&s)==AFE_OK);
    assert(s.min_mv==3200 && s.max_mv==3200 && s.ma==0 && s.alarms==1);

    /* 实板 GP1 超过 V1P8。GP2～GP4 与两个单体块仍须读出。 */
    const uint16_t board_therm[]={0x45dc,0x4624,0x22c9,0x22d7,0x22be};
    memcpy(therm,board_therm,sizeof(therm));
    status=0x50;
    assert(afe_sample(&config,600,&s)==AFE_OK);
    for (unsigned i=0;i<NTC_COUNT;++i) assert(s.temp_x10[i]>600);
    assert(s.sum_mv==16u*3200u && s.mv[15]==3200);
    assert(afe_ntc_trim==0x9c && afe_ntc_ref_raw==board_therm[0] && afe_ntc_gp_raw[0]==board_therm[2]);
    for (unsigned i=2;i<5;++i) {
        therm[i]=therm[0];
        assert(afe_sample(&config,800,&s)==AFE_OK && s.temp_faults==(1u<<(i-2)) && s.sum_mv==51200);
        therm[i]=board_therm[i];
    }
    failed_block=0x0f;
    assert(afe_sample(&config,1000,&s)==AFE_OK && s.temp_faults==7 && s.sum_mv==51200);
    const uint8_t read_failures[]={0x1d,0x2d};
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
    charger_wake(&config);
#if D008_ENABLE_ZERO_CALIBRATION
    AfeProfile actual;
    unsigned before_camz=camz_writes;
    status=0x50;
    test_cc2=2400;
    /* 有电流时不触发 CAMZ；正常 CADC 仍可信，允许继续正常初始化。 */
    assert(afe_init(&config,&actual) && afe_zero_failed && camz_writes==before_camz);

    test_cc2=0;
    camz_stuck=true;
    /* CAMZ 未自清，不能宣称 CADC 配置可信。冷启动有界失败，BLE 仍启动。 */
    assert(!afe_init(&config,&actual) && afe_zero_failed && camz_writes==before_camz+1);
    camz_stuck=false;
    afe_recovery_begin(&config);
    assert(complete_setup()==AFE_OK && camz_writes==before_camz+1);
    post_camz_deadline(&config,false);
    post_camz_deadline(&config,true);
#else
    /* 不校零时无需等待校零用 CC2，也不受非零电流及 CAMZ 超时影响。 */
    status=0;
    test_cc2=2400;
    camz_stuck=true;
    config.offset_ma=500; config.gain_ppm=1020000;
    AfeProfile actual;
    assert(afe_init(&config,&actual) && camz_writes==0 && !(cadc_ctrl&1u));
    assert(afe_sample(&config,0,&s)==AFE_WAIT);
    status=0x40;
    assert(afe_sample(&config,200,&s)==AFE_WAIT);
    status=0x10;
    assert(afe_sample(&config,400,&s)==AFE_OK);
    assert(s.raw_ma==3000 && s.calibrated_ma==2550 && s.ma==2550);
    assert(camz_writes==0);
    camz_stuck=false;
    config.offset_ma=0; config.gain_ppm=1000000;
    test_cc2=0;
#endif

    uint8_t remaining=0;
    alarm=0x41;
    assert(afe_ack(1,&remaining) && clear_mask==1 && remaining==0x41);
    alarm=0x40;
    assert(afe_ack(1,&remaining) && remaining==0x40);
    alarm_read_ok=false;
    assert(!afe_ack(1,&remaining));
    printf("PASS AFE: zero calibration=%d, charger wake, reset SCD cleanup, FET feedback, ADC freshness and W0C\n",
           D008_ENABLE_ZERO_CALIBRATION);
    return 0;
}
