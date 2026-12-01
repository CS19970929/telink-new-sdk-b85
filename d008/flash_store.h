#pragma once
#include "parameters.h"
#include "soc_classic.h"

typedef enum { CONFIG_DATA, SOC_DATA, EVENT_DATA, STORAGE_DOMAINS } FlashDomain;
typedef enum { FLASH_EMPTY, FLASH_LOADED, FLASH_WAIT, FLASH_SAVED, FLASH_FAILED } FlashResult;
typedef enum { SAVE_DONE, SAVE_MORE, SAVE_WAIT, SAVE_ERROR } SaveStep;

typedef struct __attribute__((aligned(4))) {
    uint32_t update_id;
    uint8_t count;
    uint8_t events[CLASSIC_LOG_COUNT][2];
} LogImage;

FlashResult Flash_LoadConfig(BmsParameters *p);
FlashResult Flash_LoadSoc(SocRecord *soc);
FlashResult Flash_LoadLog(LogImage *log);
FlashResult Flash_SaveConfig(const BmsParameters *p);
FlashResult Flash_SaveSoc(const SocRecord *soc);
FlashResult Flash_SaveLog(const LogImage *log);
FlashResult Flash_Reclaim(FlashDomain domain);

/* NOR 窗口暂缓与实际编程失败分开处理。 */
extern bool store_deferred;
bool nor_read(uint32_t addr, void *out, unsigned size);
bool nor_write(uint32_t addr, const void *data, unsigned size);
bool nor_erase(uint32_t sector);
unsigned nor_write_chunk(void);
