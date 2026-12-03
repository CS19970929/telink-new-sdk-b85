#pragma once
#include "device.h"
/* Classic / Android / UART 共用旧 Modbus 地址；LAST 含末字，END 为开区间。
 * 旧保留字及兼容字段不重新分配地址。 */
enum {
    MB_REG_BLE_NAME = 0x0100,
    MB_REG_BLE_NAME_END = 0x010c,
    MB_REG_SOC = 0x1005,
    MB_REG_SHUTDOWN = 0x1102,
    MB_REG_SW_LIMITS = 0x2100,
    MB_REG_SW_LIMITS_LAST = 0x2140,
    MB_REG_SW_LIMITS_END = 0x2141,
    MB_REG_CAPACITY = 0x2318,
    MB_REG_CYCLES = 0x2319,
    MB_REG_HW_REQUESTED = 0x2500,
    MB_REG_HW_EFFECTIVE = 0x2540,
    MB_REG_HW_EFFECTIVE_END = 0x2563,
    MB_REG_DEVICE_ID = 0x2e00,
    MB_REG_LEGACY_VERSION = 0x2e01,
    MB_REG_LEGACY_CAPABILITIES = 0x2e02,
    MB_REG_WRITE_RESULT = 0x2e03,
    MB_REG_WRITE_SEQUENCE = 0x2e04,
    MB_REG_LEGACY_SN_VERSION = 0x2e05,
    MB_REG_SN_GENERATION = 0x2e06,
    MB_REG_LEGACY_FEATURE = 0x2e07,
    MB_REG_BUSINESS_DEFAULTS = 0x2e08,
    MB_REG_BUSINESS_DEFAULTS_LAST = 0x2e0f,
    MB_REG_RESTORE_GROUP = 0x2e10,
    MB_REG_STORAGE_STATUS = 0x2e11,
    MB_REG_SOC100 = 0x2e18,
    MB_REG_SOC0 = 0x2e19,
    MB_REG_RESERVED_2E20 = 0x2e20,
    MB_REG_RESERVED_2E21 = 0x2e21,
    MB_REG_RESERVED_2E22 = 0x2e22,
    MB_REG_CURRENT_OFFSET = 0x2e24,
    MB_REG_CURRENT_CAL_LAST = 0x2e2b,
    MB_REG_SAMPLE_VALID = 0x2e2c,
    MB_REG_SAMPLE_TICK_LO = 0x2e2d,
    MB_REG_SAMPLE_TICK_HI = 0x2e2e,
    MB_REG_SN_READ = 0x2e30,
    MB_REG_SN_READ_LAST = 0x2e3f,
    MB_REG_SN_TRANSACTION = 0x2e40,
    MB_REG_SN_STAGE = 0x2e50,
    MB_REG_SN_STAGE_LAST = 0x2e5f,
    MB_REG_SN_STAGE_END = 0x2e60,
    MB_REG_BALANCE_ENABLE = 0x2e70,
    MB_REG_BALANCE_VOLTAGE = 0x2e71,
    MB_REG_BALANCE_START_DELTA = 0x2e72,
    MB_REG_BALANCE_STOP_DELTA = 0x2e73,
    MB_REG_SLEEP = 0x2e90,
    MB_REG_SLEEP_LAST = 0x2e94,
    MB_REG_SLEEP_DEFAULTS = 0x2e98,
    MB_REG_SLEEP_DEFAULTS_LAST = 0x2e9c,
    MB_REG_CHEMISTRY = 0x2ea2,
    MB_REG_MOS_ID = 0x2f10,
    MB_REG_MOS_VERSION = 0x2f11,
    MB_REG_CHARGE_ALLOWED = 0x2f12,
    MB_REG_DISCHARGE_ALLOWED = 0x2f13,
    MB_REG_MOS_FEEDBACK = 0x2f14,
    MB_REG_MOS_SAMPLE_VALID = 0x2f15,
    MB_REG_MOS_STATUS = 0x2f16,
    MB_REG_MOS_DRIVE = 0x2f17,
    MB_REG_MOS_END = 0x2f18,
    MB_REG_IDENTITY = 0xc002,
    MB_REG_HISTORY = 0xc008,
    MB_REG_IDENTITY_END = 0xc032,
    MB_REG_REPORT = 0xd000,
    MB_REG_REPORT_LAST = 0xd03e,
    MB_REG_LEGACY_STATUS = 0xd115,
    MB_REG_LEGACY_SCD = 0xd116,
    MB_REG_SUMMARY = 0xd120,
    MB_REG_SUMMARY_VERSION = 0xd121,
    MB_REG_SUMMARY_CURRENT = 0xd123,
    MB_REG_SUMMARY_LAST = 0xd12a,
};

/* 功能码、异常码、维护分片命令与共享帧限制。 */
enum {
    RTU_UNIT = 1, RTU_FC_READ = 0x03, RTU_FC_WRITE = 0x06,
    RTU_FC_WRITE_MULTIPLE = 0x10, RTU_FC_MAINTENANCE = 0x42, RTU_FC_ECHO = 0x7f,
    RTU_EXCEPTION_FLAG = 0x80,
    RTU_OK = 0, RTU_ERR_FUNCTION = 1, RTU_ERR_ADDRESS = 2,
    RTU_ERR_VALUE = 3, RTU_ERR_DEVICE = 4, RTU_ERR_BUSY = 6,
    RTU_MAX_ADU = 256, RTU_MAX_READ_WORDS = 125, RTU_MAX_WRITE_WORDS = 123,
    RTU_FIXED_REQUEST_BYTES = 8, RTU_MULTI_HEADER_BYTES = 7, RTU_MULTI_OVERHEAD = 9,
    RTU_MAINT_OPEN = 1, RTU_MAINT_RENEW = 2, RTU_MAINT_CLOSE = 3,
    RTU_MAINT_QUERY = 4, RTU_MAINT_FRAGMENT = 5, RTU_MAINT_COMMIT = 6,
    RTU_MAINT_FIXED_BYTES = 7, RTU_MAINT_OPEN_BYTES = 9,
    RTU_MAINT_FRAGMENT_MAX = 11, RTU_MAINT_LEASE_SECONDS = 60,
    RTU_MAINT_LEASE_MS = 60000, RTU_MAINT_FRAGMENT_TIMEOUT_MS = 5000,
    MB_HW_WORDS = 35, MB_HW_BLOCK_OFFSET = 64, MB_HW_MODEL = 0x1124,
    MB_SHUTDOWN_COMMAND = 0x000a
};

typedef struct {
    uint16_t token, generation, sn_generation, sn_mask, sequence;
    uint32_t opened_ms, fragment_ms, sn_ms;
    uint8_t received, frame[RTU_MULTI_OVERHEAD + MB_HW_WORDS*2], sn[32], result;
    bool staging_sn;
} RtuSession;
extern uint8_t device_address[6];
enum { RTU_PENDING = 257 }; /* 保存暂缓，调用者保留本帧并稍后重试。 */
void rtu_reset(RtuSession *session);
uint16_t rtu_crc(const uint8_t *p,unsigned n);
unsigned rtu_channel(RtuSession *session,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms);
bool register_read(const RtuSession *session,uint16_t reg,uint16_t *value);
unsigned register_write(RtuSession *session,uint16_t reg,unsigned count,const uint8_t *data,uint32_t ms);
bool device_set_allowed(uint8_t allowed,uint32_t ms);
