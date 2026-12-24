#pragma once
#include "soc.h"
typedef enum { CONFIG_DATA, SOC_DATA, EVENT_DATA, DOMAIN_COUNT } Domain;
/* 两扇区独立轮转；NOR 白名单和日志容量共用此处。 */
enum { D008_CONFIG_BASE=0x40000, D008_SOC_BASE=0x44000, D008_LOG_BASE=0x4c000,
       D008_FLASH_SECTOR_BYTES=4096, D008_FLASH_PAGE_BYTES=256,
       D008_DOMAIN_BYTES=8192 };
/* Telink 双 APP 槽及启动标识；业务存储只读检查，不改 OTA 逻辑。 */
#define D008_OTA_SLOT_BASE 0x20000u
#define D008_OTA_SLOT_USABLE_BYTES 0x1f000u
#define D008_OTA_WRITE_END 0x3f000u
#define D008_OTA_MAX_KIB 124
#define D008_BOOT_MARK_OFFSET 8u
#define D008_BOOT_MARK 0x544c4e4bu
enum { CONFIG_FORMAT_VERSION=4, SOC_FORMAT_VERSION=3, LOG_FORMAT_VERSION=2 };
typedef enum { STORE_BAD, STORE_BLANK, STORE_VALID, STORE_IO_ERROR } StoreResult;
StoreResult store_open(Domain domain, void *latest, unsigned size);
StoreResult store_open_config(Config *latest);
bool store_available(Domain domain);
/* 同步调用的暂缓原因由 NOR 端报告，主循环下次再试。 */
extern bool store_deferred;
extern bool store_wrote;
bool store_append(Domain domain, const void *data, unsigned size);
bool store_append_ex(Domain domain, const void *data, unsigned size, bool allow_erase);
bool store_prepare_space(Domain domain);
enum { LOG_PAYLOAD_BYTES=14 };
StoreResult store_open_log(void);
bool store_log_append(uint16_t event);
bool store_log_append_ex(uint16_t event, bool allow_erase);
uint32_t store_log_sequence(void);
bool store_log_degraded(void);
unsigned store_events(void);
bool store_event_at(unsigned newest_index, uint16_t *event);

/* 平台检查布局、真实读取、页边界和 BLE 时序。主机可替换为 NOR 故障模型。 */
bool nor_read(uint32_t addr, void *out, unsigned size);
bool nor_write(uint32_t addr, const void *data, unsigned size);
bool nor_erase(uint32_t sector);
