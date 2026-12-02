#include "../timing.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    uint32_t phase=UINT32_MAX-1000u,now=phase;
    assert(!sample_periods(now,&phase));
    for (unsigned i=0;i<432000;++i) {
        now+=SAMPLE_TICKS;
        assert(sample_periods(now,&phase)==1);
    }
    assert(sample_periods(phase+3*SAMPLE_TICKS+7,&phase)==3);
    assert(!sample_periods(phase+7,&phase));
    puts("PASS fixed scheduler");
    return 0;
}
