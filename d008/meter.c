#include "meter.h"

enum { TRAPEZOID_DIVISOR = 2 * TICKS_PER_MS };

uint32_t bms_time(BmsTime *time, uint32_t tick)
{
    uint32_t elapsed = tick - time->last_tick;
    time->last_tick = tick;
    time->ms += elapsed / TICKS_PER_MS;
    time->sub_ms_ticks += elapsed % TICKS_PER_MS;
    if (time->sub_ms_ticks >= TICKS_PER_MS) {
        time->sub_ms_ticks -= TICKS_PER_MS;
        ++time->ms;
    }
    return time->ms;
}

uint32_t phase_periods(uint32_t now, uint32_t *phase, uint32_t interval)
{
    uint32_t periods = (now - *phase) / interval;
    *phase += periods * interval;
    return periods;
}

uint32_t sample_periods(uint32_t now, uint32_t *phase)
{
    return phase_periods(now, phase, SAMPLE_TICKS);
}

static uint64_t discharge_area(int32_t previous, int32_t current, uint32_t dt)
{
    if (previous >= 0 && current >= 0)
        return ((uint64_t)previous + current) * dt;
    if (previous <= 0 && current <= 0) return 0;

    /* 过零区间只累计正半个梯形。先拆商和余数，避免平方后乘 tick 溢出。 */
    uint32_t positive = previous > 0 ? previous : current;
    uint32_t negative = previous < 0 ? -(int64_t)previous : -(int64_t)current;
    uint32_t span = positive + negative;
    uint64_t rectangle = (uint64_t)positive * dt;
    return (rectangle / span) * positive +
           ((rectangle % span) * positive + span / 2u) / span;
}

int64_t meter_sample(Meter *meter, uint32_t now, int32_t ma, bool valid,
                     uint32_t *missing_ticks)
{
    uint32_t dt = now - meter->last_tick;
    int64_t delta = 0;
    *missing_ticks = 0;
    meter->discharged_uas = 0;
    if (meter->started) {
        if (valid && meter->last_valid && dt <= MAX_MEASURED_GAP) {
            int64_t scaled = ((int64_t)ma + meter->last_ma) * dt + meter->remainder;
            delta = scaled / TRAPEZOID_DIVISOR;
            meter->remainder = scaled - delta * TRAPEZOID_DIVISOR;
            uint64_t discharge = discharge_area(meter->last_ma, ma, dt) + meter->discharge_remainder;
            meter->discharged_uas = discharge / TRAPEZOID_DIVISOR;
            meter->discharge_remainder = discharge % TRAPEZOID_DIVISOR;
        } else {
            *missing_ticks = dt;
        }
    }
    meter->started = true;
    meter->last_tick = now;
    meter->last_valid = valid;
    meter->last_ma = ma;
    return delta;
}
