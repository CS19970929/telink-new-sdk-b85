#pragma once
#include <stdint.h>
#include <stdbool.h>

/* 此装配使用 PC0/1，GP2～4 NTC，GP5/6 低边驱动，8 × 2 mΩ。 */
#define D008_HW_VERSION "HS-D008-24S100A-V1"
#define D008_BLE_NAME "BT_FD190126F03200046_007"
enum { D008_BLE_NAME_MAX_BYTES=24, D008_BLE_SUFFIX_MAX_BYTES=10 };
/* 实装分流器唯一配置入口，单位 uOhm。修改后需重新验收快保护与电流校准。 */
#ifndef SHUNT_UOHM
#define SHUNT_UOHM 250u
#endif
#if SHUNT_UOHM < 1u || SHUNT_UOHM > 65535u
#error SHUNT_UOHM must be in 1..65535
#endif
#define NO_CELL 61001u
#define CURRENT_DEADBAND_MA 200
/* 开机及 AFE 复位时的 CADC 手动校零（CAMZ）：0 跳过，1 执行。 */
#ifndef D008_ENABLE_ZERO_CALIBRATION
#define D008_ENABLE_ZERO_CALIBRATION 1
#endif
#if D008_ENABLE_ZERO_CALIBRATION != 0 && D008_ENABLE_ZERO_CALIBRATION != 1
#error D008_ENABLE_ZERO_CALIBRATION must be 0 or 1
#endif
/* 静置进入空闲省电态并关闭广播的时间；0 禁用该省电行为。 */
#ifndef D008_IDLE_ADV_OFF_MINUTES
#define D008_IDLE_ADV_OFF_MINUTES 10u
#endif
#if D008_IDLE_ADV_OFF_MINUTES > 0
#define D008_IDLE_ADV_OFF_MS (D008_IDLE_ADV_OFF_MINUTES * 60000UL)
#else
#define D008_IDLE_ADV_OFF_MS 0UL
#endif
enum { OV, UV, PACK_OV, PACK_UV, CHARGE_OC, DISCHARGE_OC, CHARGE_HOT,
       CHARGE_COLD, DISCHARGE_HOT, DISCHARGE_COLD, MOS_HOT, CELL_DELTA, SOC_LOW, LIMIT_COUNT };
typedef struct {
    uint16_t alarm1, alarm2, trip, release, delay_ms;
} Limit;
enum {
    UPDATE_CAPACITY, UPDATE_SW_OV, UPDATE_HW_SC, UPDATE_SW, UPDATE_HW, UPDATE_BALANCE,
    UPDATE_ENDPOINTS, UPDATE_CALIBRATION, UPDATE_PRODUCT, UPDATE_SLEEP, UPDATE_DEFAULTS,
    CONFIG_UPDATE_COUNT
};
typedef struct {
    uint16_t cells, nmc, capacity_dah, full_mv, empty_mv;
    Limit sw[LIMIT_COUNT];
    uint16_t hw_ov_mv, hw_uv_mv, hw_ov_ms, hw_uv_ms;
    uint16_t hw_d1_a10, hw_c1_a10, hw_d2_a10, hw_c2_a10, hw_sc_a10;
    uint16_t hw_d1_ms, hw_c1_ms, hw_d2_ms, hw_c2_ms, hw_sc_us;
    uint16_t hw_ov_release_mv, hw_ov_release_ms, hw_uv_release_mv, hw_uv_release_ms;
    uint16_t balance_on, balance_mv, balance_start_mv, balance_stop_mv;
    uint16_t sleep_low_mv, sleep_low_minutes, sleep_normal_mv, sleep_normal_minutes;
    int32_t offset_ma, gain_ppm;
    uint8_t sn[32];
    uint32_t update_id[CONFIG_UPDATE_COUNT];
    uint32_t reserved; /* CONFIG V4 原保留位：区分 Build ID 回执与旧数字回执。 */
    uint8_t ble_name_suffix[D008_BLE_SUFFIX_MAX_BYTES]; /* 零填充；空表示镜像默认名。 */
} Config;

enum { NTC_BAT1, NTC_BAT2, NTC_MOS, NTC_COUNT };
typedef struct {
    uint16_t mv[24], min_mv, max_mv, temp_x10[NTC_COUNT];
    uint32_t sum_mv;
    int32_t raw_ma, calibrated_ma, ma;
    uint8_t alarms, fet, min_index, max_index, temp_faults;
    bool charger;
} Sample;

bool limit_low(unsigned index);
bool config_ble_suffix_valid(const uint8_t suffix[D008_BLE_SUFFIX_MAX_BYTES]);
unsigned config_ble_name(const Config *c, uint8_t name[D008_BLE_NAME_MAX_BYTES+1]);
void config_defaults(Config *c, unsigned cells, bool nmc);
/* 偶数标记，不触发旧固件的奇数出厂事务。 */
#define CONFIG_BUILD_RECEIPT_TAG 0x44384202u
bool config_apply_defaults(Config *c, const Config *defaults, uint32_t build_id);
bool config_apply_updates(Config *c);
bool config_valid(const Config *c);
