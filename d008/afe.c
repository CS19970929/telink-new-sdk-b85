#include "afe.h"
#include "dvc_bus.h"
#include "dvc_regs.h"
#include <string.h>

enum {
    ADC_DONE = DVC_STATUS_CC2_DONE | DVC_STATUS_VADC_DONE,
    CELL_MIN_MV = 500, CELL_MAX_MV = 4800,
    PACK_MIN_MV = 8000, PACK_MAX_MV = 120000
};

/* 冷启动使用局部配置。运行中恢复才使用这一份临时进度。 */
typedef struct {
    AfeProfile protection;
    uint32_t cell_mask;
    uint8_t pump;
} InitConfig;

typedef enum {
    RUNTIME_START, RUNTIME_SCD_DELAY, RUNTIME_SCD_THRESHOLD,
    RUNTIME_BALANCE, RUNTIME_MOS, RUNTIME_GP_CADC,
    RUNTIME_CELLS, RUNTIME_VADC, RUNTIME_VOLTAGE,
    RUNTIME_OC1, RUNTIME_OC2, RUNTIME_FINISH
} RuntimeStep;

/* 两种运行期事件共用一个进度；冷启动不占用此状态。 */
static struct {
    InitConfig target;
    AfeProfile previous;
    DvcStartup startup;
    RuntimeStep step;
    bool valid, protection_only;
} runtime;

volatile uint8_t afe_error_reg = 0xFF;
volatile AfeSetupError afe_error_reason = AFE_SETUP_ERR_NONE;
volatile bool afe_zero_failed;

static uint8_t seen, progress, drive_cache;
static bool outputs_known, activity_started;
static uint32_t activity_ms, balance_cache, balance_ms;
static uint16_t rpu;
#if D008_ENABLE_ZERO_CALIBRATION
static enum { ZERO_IDLE, ZERO_BEFORE, ZERO_CAMZ, ZERO_FIRST, ZERO_SECOND } zero_stage;
static uint32_t zero_started_ms, zero_poll_ms;
static int32_t zero_first_ma;
enum { ZERO_TIMEOUT_MS=1500, ZERO_POLL_MS=20, ZERO_MAX_MA=1500, ZERO_SPREAD_MA=200 };
#endif
static const uint32_t ntc_ohms[] = {
    248277, 182221, 135452, 101898, 77523, 59606, 46290, 36290, 28704, 22897, 18410, 14916,
    12171, 10000, 8269, 6881, 5759, 4847, 4101, 3488, 2981, 2559, 2207, 1912,
    1662, 1451, 1272, 1118, 987, 874, 776, 692, 618, 554
}; /* 10 kΩ，B3435，−40 到 125 °C，每 5 °C。 */

static uint16_t be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static bool temperature(uint16_t gp, uint16_t ref, uint16_t *value)
{
    if (!gp || gp >= ref || ref < 15000 || ref > 21000) return false;
    uint32_t ohms = (uint32_t)gp * rpu / (ref - gp);
    unsigned count = sizeof(ntc_ohms)/sizeof(ntc_ohms[0]);
    if (ohms > ntc_ohms[0] || ohms < ntc_ohms[count-1]) return false;
    for (unsigned i = 1; i < count; ++i) {
        if (ohms >= ntc_ohms[i]) {
            *value = (i-1)*50 + (ntc_ohms[i-1]-ohms)*50/(ntc_ohms[i-1]-ntc_ohms[i]);
            return true;
        }
    }
    return false;
}

static uint8_t voltage_delay(uint16_t ms)
{
    return ms < 1000 ? (ms-200)/100 : 7+ms/1000;
}

/* 写入失败或读回不符共用一个诊断码：dvc_set 已负责两者的核验。 */
static bool record_error(uint8_t reg, AfeSetupError reason)
{
    afe_error_reg = reg;
    afe_error_reason = reason;
    return false;
}

static AfeResult setup_error(uint8_t reg, AfeSetupError reason)
{
    record_error(reg, reason);
    return AFE_ERROR;
}

static AfeProfile protection_encode(const Config *config)
{
    AfeProfile profile;
    uint16_t ov_code = config->hw_ov_mv - 500u;
    uint16_t uv_code = config->hw_uv_mv;

    /* 一级过流：0.25 mV/档；由实际分流器换算，不硬编码电流档位。 */
    profile.ocd1_threshold = dvc_threshold_steps(config->hw_d1_a10, DVC_OC1_STEP_UV, SHUNT_UOHM);
    profile.occ1_threshold = dvc_threshold_steps(config->hw_c1_a10, DVC_OC1_STEP_UV, SHUNT_UOHM);
    profile.ocd1_delay = config->hw_d1_ms / 8u - 1u;
    profile.occ1_delay = config->hw_c1_ms / 8u - 1u;

    /* 二级过流：4 mV/档，阈值码从零开始，bit6 为使能。 */
    profile.ocd2_threshold = DVC_FAST_ENABLE |
        (dvc_threshold_steps(config->hw_d2_a10, DVC_OC2_STEP_UV, SHUNT_UOHM) - 1u);
    profile.occ2_threshold = DVC_FAST_ENABLE |
        (dvc_threshold_steps(config->hw_c2_a10, DVC_OC2_STEP_UV, SHUNT_UOHM) - 1u);
    profile.ocd2_delay = config->hw_d2_ms / 4u - 1u;
    profile.occ2_delay = config->hw_c2_ms / 4u - 1u;

    /* 短路：10 mV/档，延时 7.81 us/档。 */
    profile.scd_threshold = DVC_FAST_ENABLE |
        dvc_threshold_steps(config->hw_sc_a10, DVC_SCD_STEP_UV, SHUNT_UOHM);
    profile.scd_delay = config->hw_sc_us * 100u / 781u;

    /* 电压阈值 12 位；第二个寄存器低四位为延时。 */
    profile.ov_high = ov_code >> 4;
    profile.ov_low_delay = ((ov_code & 0x0Fu) << 4) | voltage_delay(config->hw_ov_ms);
    profile.uv_high = uv_code >> 4;
    profile.uv_low_delay = ((uv_code & 0x0Fu) << 4) | voltage_delay(config->hw_uv_ms);
    return profile;
}

static bool verify_profile_reg(uint8_t reg, uint8_t actual, uint8_t expected, uint8_t mask)
{
    if ((actual ^ expected) & mask)
        return record_error(reg, AFE_SETUP_ERR_PROFILE_MISMATCH);
    return true;
}

bool afe_read_profile(const Config *config, AfeProfile *out)
{
    AfeProfile actual;
    AfeProfile expected = protection_encode(config);
    uint8_t current[DVC_REG_SCD_D - DVC_REG_OCD1_T + 1];
    uint8_t voltage[DVC_REG_UV_L_DELAY - DVC_REG_OV_H + 1];

    /* 保留两次连续读；0x5D 无业务字段，不参与核对。 */
    if (!dvc_read(DVC_REG_OCD1_T, current, sizeof(current)))
        return record_error(DVC_REG_OCD1_T, AFE_SETUP_ERR_READ);
    if (!dvc_read(DVC_REG_OV_H, voltage, sizeof(voltage)))
        return record_error(DVC_REG_OV_H, AFE_SETUP_ERR_READ);

    actual.ocd1_threshold = current[DVC_REG_OCD1_T - DVC_REG_OCD1_T];
    actual.occ1_threshold = current[DVC_REG_OCC1_T - DVC_REG_OCD1_T];
    actual.ocd1_delay = current[DVC_REG_OCD1_D - DVC_REG_OCD1_T];
    actual.occ1_delay = current[DVC_REG_OCC1_D - DVC_REG_OCD1_T];
    actual.ocd2_threshold = current[DVC_REG_OCD2_T - DVC_REG_OCD1_T];
    actual.occ2_threshold = current[DVC_REG_OCC2_T - DVC_REG_OCD1_T];
    actual.ocd2_delay = current[DVC_REG_OCD2_D - DVC_REG_OCD1_T];
    actual.occ2_delay = current[DVC_REG_OCC2_D - DVC_REG_OCD1_T];
    actual.scd_threshold = current[DVC_REG_SCD_T - DVC_REG_OCD1_T];
    actual.scd_delay = current[DVC_REG_SCD_D - DVC_REG_OCD1_T];
    actual.ov_high = voltage[DVC_REG_OV_H - DVC_REG_OV_H];
    actual.ov_low_delay = voltage[DVC_REG_OV_L_DELAY - DVC_REG_OV_H];
    actual.uv_high = voltage[DVC_REG_UV_H - DVC_REG_OV_H];
    actual.uv_low_delay = voltage[DVC_REG_UV_L_DELAY - DVC_REG_OV_H];

    if (!verify_profile_reg(DVC_REG_OCD1_T, actual.ocd1_threshold, expected.ocd1_threshold, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OCC1_T, actual.occ1_threshold, expected.occ1_threshold, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OCD1_D, actual.ocd1_delay, expected.ocd1_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OCC1_D, actual.occ1_delay, expected.occ1_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OCD2_T, actual.ocd2_threshold, expected.ocd2_threshold, DVC_FAST_WRITABLE) ||
        !verify_profile_reg(DVC_REG_OCC2_T, actual.occ2_threshold, expected.occ2_threshold, DVC_FAST_WRITABLE) ||
        !verify_profile_reg(DVC_REG_OCD2_D, actual.ocd2_delay, expected.ocd2_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OCC2_D, actual.occ2_delay, expected.occ2_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_SCD_T, actual.scd_threshold, expected.scd_threshold, DVC_FAST_WRITABLE) ||
        !verify_profile_reg(DVC_REG_SCD_D, actual.scd_delay, expected.scd_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OV_H, actual.ov_high, expected.ov_high, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_OV_L_DELAY, actual.ov_low_delay, expected.ov_low_delay, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_UV_H, actual.uv_high, expected.uv_high, DVC_MASK_ALL) ||
        !verify_profile_reg(DVC_REG_UV_L_DELAY, actual.uv_low_delay, expected.uv_low_delay, DVC_MASK_ALL))
        return false;

    *out = actual;
    return true;
}

static int32_t raw_current(const uint8_t *header)
{
    int32_t cc2=((int32_t)header[4]<<12) | (header[5]<<4) | (header[6]>>4);
    if (cc2&0x80000) cc2-=0x100000;
    return cc2*625/(2*(int32_t)SHUNT_UOHM);
}

static int32_t calibrated_current(const Config *c,int32_t raw_ma)
{
    return (int32_t)(((int64_t)(raw_ma-c->offset_ma)*c->gain_ppm)/1000000);
}

#if D008_ENABLE_ZERO_CALIBRATION
static AfeResult calibrate_zero(const Config *c,uint32_t ms)
{
    uint8_t data[7], ctrl, status;
    if (zero_stage==ZERO_IDLE) {
        if (!dvc_read(DVC_REG_FET_STATUS, data, 1))
            return setup_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_READ);
        if (data[0] & DVC_FET_ALL_FEEDBACK)
            return setup_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_FET_ON);
        if (!dvc_read(DVC_REG_STATUS, &status, 1))
            return setup_error(DVC_REG_STATUS, AFE_SETUP_ERR_READ);
        /* 0x01.PD 检测到充电器时跳过手动校零，常规采样仍须取得新转换。 */
        if (status&DVC_STATUS_CHARGER) return AFE_OK;
        zero_started_ms=zero_poll_ms=ms;
        zero_stage=ZERO_BEFORE;
        return AFE_WAIT;
    }
    if (ms-zero_started_ms>=ZERO_TIMEOUT_MS)
        return setup_error(zero_stage==ZERO_CAMZ ? DVC_REG_CADC_CTRL : DVC_REG_STATUS, AFE_SETUP_ERR_ZERO_TIMEOUT);
    if (ms-zero_poll_ms<ZERO_POLL_MS) return AFE_WAIT;
    zero_poll_ms=ms;
    if (zero_stage==ZERO_CAMZ) {
        if (!dvc_read(DVC_REG_CADC_CTRL, &ctrl, 1))
            return setup_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_READ);
        if (ctrl & DVC_CADC_MANUAL_ZERO) return AFE_WAIT;
        if (!dvc_read(DVC_REG_STATUS, &status, 1))
            return setup_error(DVC_REG_STATUS, AFE_SETUP_ERR_READ);
        /* CAMZ 已完成并清除旧标志，两帧新 CC2 从这里单独计时。 */
        zero_started_ms=ms;
        zero_stage=ZERO_FIRST;
        return AFE_WAIT;
    }
    if (!dvc_read(DVC_REG_ALARM, data, sizeof(data)))
        return setup_error(DVC_REG_ALARM, AFE_SETUP_ERR_READ);
    if (data[6] & DVC_FET_ALL_FEEDBACK)
        return setup_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_FET_ON);
    if (zero_stage==ZERO_BEFORE && (data[1]&DVC_STATUS_CHARGER)) return AFE_OK;
    if (!(data[1]&DVC_STATUS_CC2_DONE)) return AFE_WAIT;
    int32_t ma=calibrated_current(c,raw_current(data));
    if (ma < -ZERO_MAX_MA || ma > ZERO_MAX_MA)
        return setup_error(DVC_REG_STATUS, AFE_SETUP_ERR_ZERO_CURRENT);
    if (zero_stage==ZERO_BEFORE) {
        /* 双 MOS 关闭且新 CC2 无明显电流，才允许芯片执行一次 CAMZ。 */
        if (!dvc_read(DVC_REG_CADC_CTRL, &ctrl, 1))
            return setup_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_READ);
        if ((ctrl & DVC_CADC_CONFIG) != DVC_CADC_CONFIG)
            return setup_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_ZERO_CONFIG);
        if (ctrl & DVC_CADC_MANUAL_ZERO) return AFE_WAIT;
        ctrl |= DVC_CADC_MANUAL_ZERO;
        if (!dvc_write(DVC_REG_CADC_CTRL, &ctrl, 1))
            return setup_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_WRITE_VERIFY);
        zero_stage=ZERO_CAMZ;
    } else if (zero_stage==ZERO_FIRST) {
        zero_first_ma=ma;
        zero_stage=ZERO_SECOND;
    } else {
        if (ma-zero_first_ma < -ZERO_SPREAD_MA || ma-zero_first_ma > ZERO_SPREAD_MA)
            return setup_error(DVC_REG_STATUS, AFE_SETUP_ERR_ZERO_SPREAD);
        return AFE_OK;
    }
    return AFE_WAIT;
}
#endif

static bool prepare_config(const Config *config, InitConfig *init)
{
    if (!config || !config_valid(config))
        return record_error(0xFF, AFE_SETUP_ERR_CONFIG);

    init->protection = protection_encode(config);
    init->cell_mask = 0xFFFFFFu & ~((1u << config->cells) - 1u);
    init->pump = DVC_PUMP_10V;
    if (config->cells < 24)
        init->pump |= DVC_PUMP_MEASURE_MASKED;
    return true;
}

static void reset_measurement(void)
{
    seen = progress = 0;
    activity_started = false;
    outputs_known = false;
#if D008_ENABLE_ZERO_CALIBRATION
    zero_stage = ZERO_IDLE;
#endif
}

/* 普通配置写入：掩码外保留原值，写入后由 dvc_set 读回核对。 */
static bool setup_write_reg(uint8_t reg, uint8_t value, uint8_t mask)
{
    if (mask != DVC_MASK_ALL) {
        uint8_t old;
        if (!dvc_read(reg, &old, 1))
            return record_error(reg, AFE_SETUP_ERR_READ);
        value = (old & (uint8_t)~mask) | (value & mask);
    }

    if (!dvc_set(reg, value, mask))
        return record_error(reg, AFE_SETUP_ERR_WRITE_VERIFY);
    return true;
}

/* 仅处理复位默认短路档，不清除已配置的真实短路锁存。 */
static bool prepare_startup_scd(void)
{
    uint8_t scd, alarm;
    if (!dvc_read(DVC_REG_SCD_T, &scd, 1))
        return record_error(DVC_REG_SCD_T, AFE_SETUP_ERR_READ);

    if (scd & DVC_FAST_THRESHOLD_MASK)
        return true;

    /* 四路输出已确认关闭。保留原非受控位，撤销默认 SCDE。 */
    if ((scd & DVC_FAST_ENABLE) &&
        !dvc_set(DVC_REG_SCD_T, scd & (uint8_t)~DVC_FAST_ENABLE, DVC_FAST_WRITABLE))
        return record_error(DVC_REG_SCD_T, AFE_SETUP_ERR_WRITE_VERIFY);

    if (!dvc_read(DVC_REG_ALARM, &alarm, 1))
        return record_error(DVC_REG_ALARM, AFE_SETUP_ERR_READ);
    if (alarm & DVC_ALARM_SCD)
        return record_error(DVC_REG_ALARM, AFE_SETUP_ERR_SCD_LATCH);
    return true;
}

static AfeResult setup_wake(DvcStartup *startup)
{
    uint8_t fet;
    DvcStartupResult result = dvc_startup_off(startup);
    if (result == DVC_STARTUP_WAIT)
        return AFE_WAIT;
    if (result != DVC_STARTUP_OK)
        return setup_error(DVC_REG_FET_CTRL, AFE_SETUP_ERR_STARTUP);
    if (!dvc_read(DVC_REG_FET_STATUS, &fet, 1))
        return setup_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_READ);
    if (fet & DVC_FET_ALL_FEEDBACK)
        return setup_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_FET_ON);
    if (!prepare_startup_scd())
        return AFE_ERROR;
    return AFE_OK;
}

/* 以下函数为冷启动与运行时恢复共用的实际寄存器配置。
 * 写入顺序、目标值和掩码均保持旧版行为。 */
/* 冷启动和故障恢复强制写入；在线改参仅写实际改变的受控位。 */
static bool write_protection(uint8_t reg, uint8_t value, uint8_t old, uint8_t mask, bool force)
{
    return (!force && !((value ^ old) & mask)) || setup_write_reg(reg, value, mask);
}

static bool configure_scd_delay(const AfeProfile *p, const AfeProfile *old)
{
    return write_protection(DVC_REG_SCD_D, p->scd_delay,
                            old ? old->scd_delay : 0, DVC_MASK_ALL, old == NULL);
}

static bool configure_scd_threshold(const AfeProfile *p, const AfeProfile *old)
{
    return write_protection(DVC_REG_SCD_T, p->scd_threshold,
                            old ? old->scd_threshold : 0, DVC_FAST_WRITABLE, old == NULL);
}

static bool configure_balance_off(void)
{
    return setup_write_reg(DVC_REG_BALANCE_H, 0, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_BALANCE_M, 0, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_BALANCE_L, 0, DVC_MASK_ALL);
}

static bool configure_mos(void)
{
    /* I2C 看门狗 4s、保持 V3P3、放电/充电屏蔽及 80uV 续流。 */
    return setup_write_reg(DVC_REG_WATCHDOG, DVC_WDT_CONFIG, DVC_WDT_WRITABLE) &&
           setup_write_reg(DVC_REG_DSG_MASK, DVC_DSG_MASK_CONFIG, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_CHG_MASK, DVC_CHG_MASK_CONFIG, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_DIODE_CTRL, DVC_DIODE_CONFIG, DVC_MASK_ALL);
}

static bool configure_gp_cadc(void)
{
    /* GP1 高阻，GP2/3/4 NTC，GP5/6 低边 CHG/DSG，开启 CADC。 */
    return setup_write_reg(DVC_REG_GP123, DVC_GP123_CONFIG, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_GP456, DVC_GP456_CONFIG, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_CADC_CTRL, DVC_CADC_CONFIG, DVC_CADC_WRITABLE);
}

static bool configure_cells(uint32_t mask)
{
    /* 0x6C 低四位是辅助测量屏蔽，4S 以上始终为零。 */
    return setup_write_reg(DVC_REG_CELL_MASK_H, mask >> 16, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_CELL_MASK_M, mask >> 8, DVC_MASK_ALL) &&
           setup_write_reg(DVC_REG_CELL_MASK_L, mask, DVC_MASK_ALL);
}

static bool configure_vadc(uint8_t pump)
{
    /* 10V 电荷泵、关闭主动断线检测、每个 CC2 周期同步 VADC。 */
    return setup_write_reg(DVC_REG_PUMP_CTRL, pump, DVC_PUMP_WRITABLE) &&
           setup_write_reg(DVC_REG_VADC_CTRL, DVC_VADC_CONFIG, DVC_VADC_WRITABLE);
}

static bool configure_voltage(const AfeProfile *p, const AfeProfile *old)
{
    bool force = old == NULL;
    const AfeProfile *previous = force ? p : old;
    return write_protection(DVC_REG_OV_H, p->ov_high, previous->ov_high, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_OV_L_DELAY, p->ov_low_delay, previous->ov_low_delay, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_UV_H, p->uv_high, previous->uv_high, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_UV_L_DELAY, p->uv_low_delay, previous->uv_low_delay, DVC_MASK_ALL, force);
}

static bool configure_oc1(const AfeProfile *p, const AfeProfile *old)
{
    bool force = old == NULL;
    const AfeProfile *previous = force ? p : old;
    return write_protection(DVC_REG_OCD1_T, p->ocd1_threshold, previous->ocd1_threshold, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_OCC1_T, p->occ1_threshold, previous->occ1_threshold, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_OCD1_D, p->ocd1_delay, previous->ocd1_delay, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_OCC1_D, p->occ1_delay, previous->occ1_delay, DVC_MASK_ALL, force);
}

static bool configure_oc2(const AfeProfile *p, const AfeProfile *old)
{
    bool force = old == NULL;
    const AfeProfile *previous = force ? p : old;
    return write_protection(DVC_REG_OCD2_T, p->ocd2_threshold, previous->ocd2_threshold, DVC_FAST_WRITABLE, force) &&
           write_protection(DVC_REG_OCC2_T, p->occ2_threshold, previous->occ2_threshold, DVC_FAST_WRITABLE, force) &&
           write_protection(DVC_REG_OCD2_D, p->ocd2_delay, previous->ocd2_delay, DVC_MASK_ALL, force) &&
           write_protection(DVC_REG_OCC2_D, p->occ2_delay, previous->occ2_delay, DVC_MASK_ALL, force);
}

static bool finish_registers(void)
{
    uint8_t fet, trim, status;
    if (!dvc_read(DVC_REG_FET_STATUS, &fet, 1))
        return record_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_READ);
    if (fet & DVC_FET_ALL_FEEDBACK)
        return record_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_FET_ON);
    if (!dvc_read(DVC_REG_FRT, &trim, 1))
        return record_error(DVC_REG_FRT, AFE_SETUP_ERR_READ);
    if (!dvc_read(DVC_REG_STATUS, &status, 1))
        return record_error(DVC_REG_STATUS, AFE_SETUP_ERR_READ);

    /* 内置 NTC 上拉修调；STATUS 读清，首次正常采样仍须等待新转换。 */
    rpu = 6800u + trim * 25u;
    drive_cache = 0;
    balance_cache = 0;
    outputs_known = true;
    afe_error_reg = 0xFF;
    afe_error_reason = AFE_SETUP_ERR_NONE;
    return true;
}

enum { INIT_CONFIG_BUDGET_MS = 500, INIT_ZERO_BUDGET_MS = 3500 };

static bool init_time_ok(uint32_t started, unsigned budget_ms)
{
    if (dvc_elapsed_ms(started) >= budget_ms)
        return record_error(0xFF, AFE_SETUP_ERR_TIMEOUT);
    return true;
}

/* 只在冷启动、BLE 尚未广播时调用。没有主循环初始化状态。
 * 单笔 I2C 自带超时；组间检查总预算，失败立即返回而非无限重试。 */
bool afe_init(const Config *config, AfeProfile *actual)
{
    InitConfig init;
    DvcStartup startup = {0};
    uint32_t started = dvc_time_tick();
    AfeResult result;

    reset_measurement();
    afe_zero_failed = false;
    if (!prepare_config(config, &init))
        return false;

    do {
        if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS))
            return false;
        result = setup_wake(&startup);
        if (result == AFE_ERROR)
            return false;
        if (result == AFE_WAIT)
            dvc_wait_ms(5);
    } while (result != AFE_OK);

    /* 正常启动一次执行完毕。正式短路延时必须先于短路阈值。 */
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) ||
        !configure_scd_delay(&init.protection, NULL) ||
        !configure_scd_threshold(&init.protection, NULL))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_balance_off())
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_mos())
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_gp_cadc())
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_cells(init.cell_mask))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_vadc(init.pump))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_voltage(&init.protection, NULL))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_oc1(&init.protection, NULL))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS) || !configure_oc2(&init.protection, NULL))
        return false;
    if (!init_time_ok(started, INIT_CONFIG_BUDGET_MS))
        return false;

#if D008_ENABLE_ZERO_CALIBRATION
    /* 手动校零仅在冷启动尝试。校零质量不合格可以跳过，但硬件/通信
     * 不可信或 CAMZ 仍在执行时不能假装初始化成功。 */
    uint32_t zero_start = dvc_time_tick();
    do {
        if (!init_time_ok(zero_start, INIT_ZERO_BUDGET_MS)) {
            result = AFE_ERROR;
            break;
        }
        result = calibrate_zero(config, dvc_elapsed_ms(zero_start));
        if (result == AFE_WAIT)
            dvc_wait_ms(ZERO_POLL_MS);
    } while (result == AFE_WAIT);
    if (result != AFE_OK) {
        uint8_t cadc;
        afe_zero_failed = true;
        if (afe_error_reason != AFE_SETUP_ERR_ZERO_CURRENT &&
            afe_error_reason != AFE_SETUP_ERR_ZERO_SPREAD &&
            afe_error_reason != AFE_SETUP_ERR_ZERO_TIMEOUT &&
            afe_error_reason != AFE_SETUP_ERR_TIMEOUT)
            return false;
        if (!dvc_read(DVC_REG_CADC_CTRL, &cadc, 1))
            return record_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_READ);
        if ((cadc & DVC_CADC_WRITABLE) != DVC_CADC_CONFIG)
            return record_error(DVC_REG_CADC_CTRL, AFE_SETUP_ERR_ZERO_CONFIG);
    }
#endif

    if (!finish_registers() || !afe_read_profile(config, actual))
        return false;
#if D008_ENABLE_ZERO_CALIBRATION
    return init_time_ok(zero_start, INIT_ZERO_BUDGET_MS);
#else
    return init_time_ok(started, INIT_CONFIG_BUDGET_MS);
#endif
}

/* 运行期故障恢复与在线改参是两个不同的业务入口，共用一次配置进度。 */
void afe_recovery_begin(const Config *config)
{
    reset_measurement();
    runtime.protection_only = false;
    runtime.valid = prepare_config(config, &runtime.target);
    runtime.startup = (DvcStartup){0};
    runtime.step = RUNTIME_START;
}

bool afe_protection_begin(const Config *config, const AfeProfile *actual)
{
    if (!actual || !prepare_config(config, &runtime.target))
        return record_error(0xFF, AFE_SETUP_ERR_CONFIG);

    reset_measurement();
    runtime.previous = *actual;
    runtime.protection_only = true;
    runtime.valid = true;
    runtime.step = RUNTIME_START;
    return true;
}

static bool check_protection_update(void)
{
    uint8_t watchdog, fet;
    if (!dvc_read(DVC_REG_WATCHDOG, &watchdog, 1))
        return record_error(DVC_REG_WATCHDOG, AFE_SETUP_ERR_READ);
    if ((watchdog & DVC_WDT_WRITABLE) != DVC_WDT_CONFIG)
        return record_error(DVC_REG_WATCHDOG, AFE_SETUP_ERR_PROFILE_MISMATCH);
    if (!dvc_read(DVC_REG_FET_STATUS, &fet, 1))
        return record_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_READ);
    if (fet & DVC_FET_ALL_FEEDBACK)
        return record_error(DVC_REG_FET_STATUS, AFE_SETUP_ERR_FET_ON);
    return true;
}

/* 仅在有运行期配置事件时调用。每次推进一个短功能组。
 * 在线改参不执行唤醒/默认 SCD 清除、固定配置或开机 CAMZ。 */
AfeResult afe_runtime_step(void)
{
    bool ok;
    const AfeProfile *p = &runtime.target.protection;
    const AfeProfile *old = runtime.protection_only ? &runtime.previous : NULL;
    if (!runtime.valid)
        return AFE_ERROR;

    switch (runtime.step) {
    case RUNTIME_START:
        if (runtime.protection_only) {
            ok = check_protection_update();
        } else {
            AfeResult result = setup_wake(&runtime.startup);
            if (result != AFE_OK)
                return result;
            ok = true;
        }
        break;
    case RUNTIME_SCD_DELAY:
        ok = configure_scd_delay(p, old);
        break;
    case RUNTIME_SCD_THRESHOLD:
        if (!configure_scd_threshold(p, old))
            return AFE_ERROR;
        /* 只修改保护参数时，直接跳过全部固定板级配置。 */
        runtime.step = runtime.protection_only ? RUNTIME_VOLTAGE : RUNTIME_BALANCE;
        return AFE_WAIT;
    case RUNTIME_BALANCE: ok = configure_balance_off(); break;
    case RUNTIME_MOS:     ok = configure_mos(); break;
    case RUNTIME_GP_CADC: ok = configure_gp_cadc(); break;
    case RUNTIME_CELLS:   ok = configure_cells(runtime.target.cell_mask); break;
    case RUNTIME_VADC:    ok = configure_vadc(runtime.target.pump); break;
    case RUNTIME_VOLTAGE: ok = configure_voltage(p, old); break;
    case RUNTIME_OC1:     ok = configure_oc1(p, old); break;
    case RUNTIME_OC2:     ok = configure_oc2(p, old); break;
    case RUNTIME_FINISH:
        if (runtime.protection_only && !check_protection_update())
            return AFE_ERROR;
        return finish_registers() ? AFE_OK : AFE_ERROR;
    default:
        return setup_error(0xFF, AFE_SETUP_ERR_CONFIG);
    }

    if (!ok)
        return AFE_ERROR;
    ++runtime.step;
    return AFE_WAIT;
}

AfeResult afe_sample(const Config *c, uint32_t ms, Sample *out)
{
    uint8_t header[9], therm[10], cells[16]; /* ALARM 至 VTP，包含 CC2 与 MOS 回读。 */
    Sample next = {0};
    uint8_t watchdog;
    /* IWT 复位后回到关闭档。此时不得沿用驱动或保护已配置的缓存。 */
    if (!dvc_read(DVC_REG_WATCHDOG,&watchdog,1)) return AFE_ERROR;
    if ((watchdog&DVC_WDT_WRITABLE)!=DVC_WDT_CONFIG) return AFE_UNSAFE;
    if (!dvc_read(DVC_REG_ALARM,header,sizeof(header))) return AFE_ERROR;
    uint8_t flags = header[1] & ADC_DONE; /* 0x01 的 VADF 与 CC2F 读清 */
    seen |= flags; progress |= flags;
    if (!activity_started || progress == ADC_DONE) {
        activity_ms = ms; activity_started = true; progress = 0;
    }
    if (ms-activity_ms >= 1200u) return AFE_ERROR;
    if (seen != ADC_DONE) return AFE_WAIT;
    if (!dvc_read(DVC_REG_NTC_REF,therm,sizeof(therm))) return AFE_ERROR;
    uint16_t ref=be16(therm);
    /* GP1 的两个字节仅随连续读包到达。 */
    for (unsigned i=0;i<NTC_COUNT;++i)
        if (!temperature(be16(therm+4+2*i),ref,&next.temp_x10[i])) return AFE_ERROR;
    next.alarms = header[0];
    next.fet = header[6] & DVC_FET_MAIN_FEEDBACK;
    next.current_fresh = (flags & DVC_STATUS_CC2_DONE) != 0;
    next.raw_ma=raw_current(header);
    next.calibrated_ma=calibrated_current(c,next.raw_ma);
    next.ma=next.calibrated_ma;
    if (next.ma > -CURRENT_DEADBAND_MA && next.ma < CURRENT_DEADBAND_MA) next.ma=0;
    next.min_mv = UINT16_MAX;
    bool complete=true;
    for (unsigned start=0;start<24;start+=8) {
        if (!dvc_read(DVC_REG_CELL1+start*2,cells,sizeof(cells))) return AFE_ERROR;
        for (unsigned j=0;j<8;++j) {
            unsigned i = start+j;
            uint16_t mv = (be16(&cells[2*j])+5u)/10u;
            bool plausible=mv>=CELL_MIN_MV && mv<=CELL_MAX_MV;
            complete&=i<c->cells?plausible:mv<CELL_MIN_MV;
            next.mv[i]=mv;
            if (!plausible) continue;
            next.cells_valid|=1ul<<i;
            next.sum_mv+=mv;
            if (mv < next.min_mv) {next.min_mv = mv; next.min_index = i;}
            if (mv > next.max_mv) {next.max_mv = mv; next.max_index = i;}
        }
    }
    if (!complete) {
        /* 电芯集合不完整时，总压采用独立采集的 VTP，LSB 为 12.8 mV。 */
        uint32_t pack_mv=((uint32_t)be16(header+7)*128u+5u)/10u;
        next.sum_mv=pack_mv>=PACK_MIN_MV && pack_mv<=PACK_MAX_MV?pack_mv:0;
    }
    *out = next;
    return complete?AFE_OK:AFE_PARTIAL;
}

bool afe_outputs(uint8_t drive, uint32_t balance, uint32_t ms)
{
    if ((!outputs_known || drive_cache != drive) && !dvc_set(DVC_REG_FET_CTRL,drive,DVC_MASK_ALL)) {
        outputs_known = false; return false;
    }
    drive_cache = drive;
    if (!outputs_known || balance != balance_cache || (balance && ms-balance_ms >= 45000)) {
        uint8_t data[] = {balance >> 16,balance >> 8,balance}, check[3];
        if (!dvc_write(DVC_REG_BALANCE_H,data,3) || !dvc_read(DVC_REG_BALANCE_H,check,3) || memcmp(data,check,3)) {
            outputs_known = false; return false;
        }
        balance_cache = balance; balance_ms = ms;
    }
    outputs_known = true;
    return true;
}

bool afe_disable_outputs(uint32_t ms)
{
    /* 请求硬关闭时忽略缓存，实际重写并读回驱动和均衡寄存器。 */
    outputs_known=false;
    return afe_outputs(0,0,ms);
}

bool afe_read_fets(uint8_t *fet)
{
    uint8_t value;
    if (!dvc_read(DVC_REG_FET_STATUS,&value,1)) return false;
    *fet=value & DVC_FET_MAIN_FEEDBACK;
    return true;
}

bool afe_confirm_off(uint32_t ms)
{
    uint8_t fet;
    return afe_disable_outputs(ms) && afe_read_fets(&fet) && !fet;
}

bool afe_ack(uint8_t flags, uint8_t *remaining)
{
    /* W0C。未确认恢复的位写 1，避免误清其他故障。 */
    uint8_t keep = (uint8_t)~flags;
    return dvc_write(DVC_REG_ALARM,&keep,1) && dvc_read(DVC_REG_ALARM,remaining,1);
}

bool afe_shutdown(void)
{
    uint8_t cmd = DVC_STATUS_SHUTDOWN;
    return dvc_write(DVC_REG_STATUS,&cmd,1);
}
