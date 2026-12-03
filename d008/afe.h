#pragma once
#include "product.h"

typedef enum { AFE_WAIT, AFE_OK, AFE_ERROR, AFE_UNSAFE } AfeResult;
/* AFE 实际寄存器字节，不是 Flash 格式；字段与手册地址一一对应。 */
typedef struct {
    uint8_t ocd1_threshold;   /* 0x59 */
    uint8_t occ1_threshold;   /* 0x5A */
    uint8_t ocd1_delay;       /* 0x5B */
    uint8_t occ1_delay;       /* 0x5C */
    uint8_t ocd2_threshold;   /* 0x5E */
    uint8_t occ2_threshold;   /* 0x5F */
    uint8_t ocd2_delay;       /* 0x60 */
    uint8_t occ2_delay;       /* 0x61 */
    uint8_t scd_threshold;    /* 0x62 */
    uint8_t scd_delay;        /* 0x63 */
    uint8_t ov_high;          /* 0x70 */
    uint8_t ov_low_delay;     /* 0x71 */
    uint8_t uv_high;          /* 0x72 */
    uint8_t uv_low_delay;     /* 0x73 */
} AfeProfile;

typedef enum {
    AFE_SETUP_ERR_NONE,
    AFE_SETUP_ERR_CONFIG,
    AFE_SETUP_ERR_STARTUP,
    AFE_SETUP_ERR_READ,
    AFE_SETUP_ERR_WRITE_VERIFY,
    AFE_SETUP_ERR_FET_ON,
    AFE_SETUP_ERR_SCD_LATCH,
    AFE_SETUP_ERR_PROFILE_MISMATCH,
    AFE_SETUP_ERR_ZERO_TIMEOUT,
    AFE_SETUP_ERR_ZERO_CURRENT,
    AFE_SETUP_ERR_ZERO_SPREAD,
    AFE_SETUP_ERR_ZERO_CONFIG,
    AFE_SETUP_ERR_TIMEOUT
} AfeSetupError;

/* 仅调试诊断，不参与 MOS 仲裁，也不修改通信协议。0xFF 表示无具体地址。 */
extern volatile uint8_t afe_error_reg;
extern volatile AfeSetupError afe_error_reason;
extern volatile uint16_t afe_ntc_ref_raw, afe_ntc_gp_raw[NTC_COUNT];
extern volatile uint8_t afe_ntc_trim;
extern volatile bool afe_zero_failed; /* 可选冷启动校零质量失败，独立于 AFE 配置结果。 */
/* 同步冷启动：只在 BLE 广播开启前调用。 */
bool afe_init(const Config *config, AfeProfile *actual);
bool afe_read_profile(const Config *c,AfeProfile *out);
/* 运行中故障恢复：按功能组推进，不执行开机 CAMZ。 */
void afe_recovery_begin(const Config *config);
/* 在线硬件保护改参：只更新变化的受控寄存器。 */
bool afe_protection_begin(const Config *config, const AfeProfile *actual);
/* 两种运行期事件共用一个短步进，不用于正常上电。 */
AfeResult afe_runtime_step(void);
bool afe_read_fets(uint8_t *fet);
bool afe_confirm_off(uint32_t ms);
AfeResult afe_sample(const Config *config, uint32_t ms, Sample *out);
bool afe_set_drive(uint8_t drive);
bool afe_set_balance(uint32_t balance,uint32_t ms);
bool afe_outputs(uint8_t drive, uint32_t balance, uint32_t ms);
bool afe_disable_outputs(uint32_t ms);
bool afe_ack(uint8_t flags, uint8_t *remaining);
bool afe_shutdown(void);
