#pragma once

/* 正式镜像默认参数刷新：0 保参，1 按 Git Build ID 一次性刷新。
 * 正式构建由 build_config.json 的 refresh_defaults 传入。 */
#ifndef D008_REFRESH_DEFAULTS
#define D008_REFRESH_DEFAULTS 0
#endif
#if D008_REFRESH_DEFAULTS != 0 && D008_REFRESH_DEFAULTS != 1
#error D008_REFRESH_DEFAULTS must be 0 or 1
#endif
#ifndef D008_BUILD_ID
#define D008_BUILD_ID 0u
#endif
#ifndef D008_BUILD_DIRTY
#define D008_BUILD_DIRTY 1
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

