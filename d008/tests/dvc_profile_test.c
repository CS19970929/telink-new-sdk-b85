#include "../afe.h"
#include "../dvc_bus.h"
#include "../dvc_regs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t chip[0x91];
static unsigned writes;
static unsigned reads;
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
    afe_begin(&config, true);
    for (unsigned step=0; step<30; ++step)
        assert(afe_setup_step(step)==AFE_WAIT);
    assert(afe_setup_safe() && afe_setup_step(30)==AFE_OK);
    assert(writes==30 && trace[0]==0x51 && trace[1]==0x63 && trace[2]==0x62);

    AfeProfile profile;
    assert(afe_read_profile(&config, &profile));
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
    printf("PASS DVC named profile and physical threshold conversion: %u uOhm\n",
           (unsigned)SHUNT_UOHM);
    return 0;
}
