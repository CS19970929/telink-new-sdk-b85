#include <assert.h>
#include <stdio.h>
#include "../meter.h"

int main(void)
{
    uint32_t phase = UINT32_MAX - 1000u, now = phase;
    assert(!sample_periods(now,&phase));
    for (unsigned i=0;i<432000;++i) {
        now+=SAMPLE_TICKS;
        assert(sample_periods(now,&phase)==1);
    }
    assert(sample_periods(phase+3u*SAMPLE_TICKS+7u,&phase)==3);
    assert(!sample_periods(phase+7u,&phase));
    puts("PASS 200 ms scheduler: 24h, wrap and missed periods");
    return 0;
}
