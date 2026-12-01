#pragma once

/* 镜像携带的新编号随默认 CONFIG 一起提交。0 表示普通保参升级。 */
#ifndef D008_DEFAULTS_ID
#define D008_DEFAULTS_ID 0u
#endif

/* 已发布编号绑定固定值。保留需要跨版本直达的旧任务。普通固件留空。 */
// #define D008_CONFIG_UPDATES D008_UPDATE(UPDATE_CAPACITY, 1, capacity_dah, uint16_t, 300),
//                            D008_UPDATE(UPDATE_SW_OV, 1, sw[OV].trip, uint16_t, 3650),
#ifndef D008_CONFIG_UPDATES
#define D008_CONFIG_UPDATES
#endif

/* SOC 0～100 指定百分比，101 按可信静置电压初始化。 */
#ifndef D008_SOC_UPDATE_ID
#define D008_SOC_UPDATE_ID 0u
#define D008_SOC_UPDATE_PERCENT 101u
#endif
#ifndef D008_CYCLE_UPDATE_ID
#define D008_CYCLE_UPDATE_ID 0u
#define D008_CYCLE_UPDATE_COUNT 0u
#endif

#ifndef D008_LOG_CLEAR_ID
#define D008_LOG_CLEAR_ID 0u
#endif
