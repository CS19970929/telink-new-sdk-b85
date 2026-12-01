#pragma once
#include <stdint.h>
#include <stdbool.h>

#define TICKS_PER_MS 16000u
#define SAMPLE_TICKS (200u * TICKS_PER_MS)
#define SECOND_TICKS (1000u * TICKS_PER_MS)
#define MAX_MEASURED_GAP (5u * SAMPLE_TICKS)

typedef struct __attribute__((aligned(4))) {
    uint32_t last_tick, ms, sub_ms_ticks;
} BmsTime;

typedef struct __attribute__((aligned(4))) {
    uint32_t last_tick;
    int32_t last_ma, remainder;
    uint32_t discharge_remainder;
    uint64_t discharged_uas;
    bool started, last_valid;
} Meter;

uint32_t bms_time(BmsTime *time, uint32_t tick);
uint32_t phase_periods(uint32_t now, uint32_t *phase, uint32_t interval);
uint32_t sample_periods(uint32_t now, uint32_t *phase);
/* 每个闭合区间的净放电量，单位 µA·s，充电返回负值。 */
int64_t meter_sample(Meter *meter, uint32_t now, int32_t ma, bool valid,
                     uint32_t *missing_ticks);
