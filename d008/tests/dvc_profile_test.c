#include "../afe.h"
#include "../dvc_bus.h"
#include "../dvc_regs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t chip[0x91];
static unsigned writes;
static unsigned reads;
static uint32_t test_ms;
static bool startup_stalled;
uint32_t dvc_time_tick(void) {return test_ms;}
uint32_t dvc_elapsed_ms(uint32_t tick) {return test_ms-tick;}
void dvc_wait_ms(unsigned ms) {test_ms+=ms;}
static uint8_t trace[32];

bool dvc_read(uint8_t reg, uint8_t *data, uint8_t length)
{
    assert((unsigned)reg + length <= sizeof(chip));
    ++reads;
    memcpy(data, chip + reg, length);
    return true;
}

bool dvc_write(uint8_t reg, const uint8_t *data, uint8_t length)
{
    assert((unsigned)reg + length <= sizeof(chip));
    memcpy(chip + reg, data, length);
    return true;
}

bool dvc_set(uint8_t reg, uint8_t value, uint8_t mask)
{
    uint8_t check;
    assert(writes < sizeof(trace));
    trace[writes++] = reg;
    return dvc_write(reg, &value, 1) && dvc_read(reg, &check, 1) &&
           ((check ^ value) & mask) == 0;
}

DvcStartupResult dvc_startup_off(DvcStartup *startup)
{
    (void)startup;
    if (startup_stalled) return DVC_STARTUP_WAIT;
    return dvc_set(DVC_REG_FET_CTRL, 0, DVC_MASK_ALL) ?
           DVC_STARTUP_OK : DVC_STARTUP_ERROR;
}

static void check_range(void)
{
    /* 全部 uint16_t 输入与旧 250 uOhm 合同等价；替换分流器时按物理范围判断。 */
    for (uint32_t a10=0; a10<=UINT16_MAX; ++a10) {
        assert(dvc_threshold_valid((uint16_t)a10, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, 250)==
               (a10>=10 && a10<=2550));
        assert(dvc_threshold_valid((uint16_t)a10, DVC_OC2_STEP_UV, DVC_OC2_MAX_STEPS, 250)==
               (a10>=160 && a10<=10240));
        assert(dvc_threshold_valid((uint16_t)a10, DVC_SCD_STEP_UV, DVC_SCD_MAX_STEPS, 250)==
               (a10>=400 && a10<=25200));
        assert(dvc_threshold_steps((uint16_t)a10, DVC_OC1_STEP_UV, 250)==a10/10);
        assert(dvc_threshold_steps((uint16_t)a10, DVC_OC2_STEP_UV, 250)==a10/160);
        assert(dvc_threshold_steps((uint16_t)a10, DVC_SCD_STEP_UV, 250)==a10/400);
    }
    assert(dvc_threshold_valid(13, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, 200));
    assert(!dvc_threshold_valid(12, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, 200));
    assert(dvc_threshold_valid(3187, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, 200));
    assert(!dvc_threshold_valid(3188, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, 200));
}

int main(void)
{
    Config config;
    config_defaults(&config, 16, false);
    assert(config_valid(&config));
    check_range();

    /* 模拟已有正式 SCD 配置，避免默认档的额外一次关闭写入。 */
    chip[DVC_REG_SCD_T] = 0x41;
    chip[DVC_REG_CADC_CTRL] = 0x2c;
    chip[DVC_REG_VADC_CTRL] = 0xcd;
    chip[DVC_REG_OCC2_T] = 0x80;
    AfeProfile profile;
    assert(afe_init(&config, &profile));
    const uint8_t expected_order[] = {
        0x51,0x63,0x62,0x67,0x68,0x69,0x77,0x53,0x54,0x66,
        0x74,0x75,0x55,0x6a,0x6b,0x6c,0x6d,0x6e,0x70,0x71,
        0x72,0x73,0x59,0x5a,0x5b,0x5c,0x5e,0x5f,0x60,0x61
    };
    assert(writes==sizeof(expected_order) && !memcmp(trace,expected_order,sizeof(expected_order)));
#if SHUNT_UOHM == 250u
    assert(profile.ocd1_threshold==150 && profile.occ1_threshold==60);
    assert(profile.ocd2_threshold==0x51 && profile.occ2_threshold==0xc4);
    assert(profile.scd_threshold==0x4f);
    assert(dvc_threshold_a10((profile.ocd2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                             DVC_OC2_STEP_UV, SHUNT_UOHM)==2880);
#elif SHUNT_UOHM == 200u
    assert(profile.ocd1_threshold==120 && profile.occ1_threshold==48);
    assert(profile.ocd2_threshold==0x4e && profile.occ2_threshold==0xc3);
    assert(profile.scd_threshold==0x4c);
    assert(dvc_threshold_a10((profile.ocd2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                             DVC_OC2_STEP_UV, SHUNT_UOHM)==3000);
#else
#error This test covers the 250 and 200 uOhm builds
#endif
    assert(profile.ocd1_delay==0x0b && profile.occ1_delay==0x0b);
    assert(profile.ocd2_delay==0x18 && profile.occ2_delay==0x18 && profile.scd_delay==0x20);
    assert(profile.ov_high==0xcb && profile.ov_low_delay==0x28);
    assert(profile.uv_high==0x9c && profile.uv_low_delay==0x48);
    assert(chip[DVC_REG_CADC_CTRL]==0xa8 && chip[DVC_REG_VADC_CTRL]==0xcd);
    assert(chip[DVC_REG_CELL_MASK_H]==0xff && chip[DVC_REG_PUMP_CTRL]==0x2a);
    assert(chip[DVC_REG_DIODE_CTRL]==2);
    assert(reads>0);
    startup_stalled=true;
    uint32_t before=test_ms;
    assert(!afe_init(&config,&profile) && test_ms-before==500);
    assert(afe_error_reason==AFE_SETUP_ERR_TIMEOUT && writes==30);
    startup_stalled=false;

    /* 在线只改短路和一级放电延时，不重配固定寄存器。 */
    writes=0;
    config.hw_sc_us=272;
    config.hw_d1_ms=105;
    assert(afe_protection_begin(&config,&profile));
    AfeResult result=AFE_WAIT;
    for (unsigned i=0;i<10 && result==AFE_WAIT;++i)
        result=afe_runtime_step();
    assert(result==AFE_OK && writes==2 && trace[0]==0x63 && trace[1]==0x5b);
    assert(afe_read_profile(&config,&profile));
    assert(profile.scd_delay==34 && profile.ocd1_delay==12);

    /* 只改 MCU 恢复参数，AFE 不需要写保护字节。 */
    writes=0;
    --config.hw_ov_release_mv;
    assert(afe_protection_begin(&config,&profile));
    result=AFE_WAIT;
    for (unsigned i=0;i<10 && result==AFE_WAIT;++i)
        result=afe_runtime_step();
    assert(result==AFE_OK && writes==0 && afe_read_profile(&config,&profile));
    printf("PASS DVC named profile and physical threshold conversion: %u uOhm\n",
           (unsigned)SHUNT_UOHM);
    return 0;
}
