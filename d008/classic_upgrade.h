#pragma once
#include "flash_store.h"

/* 普通编译保持 0。专项升级每个域使用一个递增编号。 */
#ifndef D008_CONFIG_UPDATE_ID
#define D008_CONFIG_UPDATE_ID 0u
#endif
#ifndef D008_SOC_UPDATE_ID
#define D008_SOC_UPDATE_ID 0u
#endif
#ifndef D008_LOG_UPDATE_ID
#define D008_LOG_UPDATE_ID 0u
#endif

#ifndef D008_RESET_CONFIG
#define D008_RESET_CONFIG 0
#endif
#ifndef D008_APPLY_CONFIG_UPDATE
#define D008_APPLY_CONFIG_UPDATE(p) ((void)(p))
#endif
#ifndef D008_UPDATE_SOC_PERCENT
#define D008_UPDATE_SOC_PERCENT 101
#endif
#ifndef D008_UPDATE_CYCLES
#define D008_UPDATE_CYCLES UINT16_MAX
#endif

bool Classic_UpgradeConfig(BmsParameters *p);
bool Classic_UpgradeSoc(SocEstimate *soc);
bool Classic_UpgradeLog(LogImage *log);
