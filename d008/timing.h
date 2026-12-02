#pragma once
#include <stdint.h>
#define TICKS_PER_MS 16000u
#define BMS_PERIOD_MS 200u
#define SAMPLE_TICKS (BMS_PERIOD_MS*TICKS_PER_MS)

/* 固定相位，每次仅执行一次实际采样，不补采错过的周期。 */
static inline uint32_t sample_periods(uint32_t now,uint32_t *phase)
{
    uint32_t periods=(now-*phase)/SAMPLE_TICKS;
    *phase+=periods*SAMPLE_TICKS;
    return periods;
}
