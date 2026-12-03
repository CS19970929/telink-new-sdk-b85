#pragma once
#include <stdint.h>
#include <stdbool.h>

#define TICKS_PER_MS 16000u
#define BMS_SAMPLE_MS 200u
#define SAMPLE_TICKS (BMS_SAMPLE_MS * TICKS_PER_MS)

/* 每个到期的主循环只取一次样，返回越过的计划周期数。 */
uint32_t sample_periods(uint32_t now, uint32_t *phase);
