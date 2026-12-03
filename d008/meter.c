#include "meter.h"

uint32_t sample_periods(uint32_t now, uint32_t *phase)
{
    uint32_t periods = (now - *phase) / SAMPLE_TICKS;
    *phase += periods * SAMPLE_TICKS;
    return periods;
}

