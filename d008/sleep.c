#include "sleep.h"
#include "meter.h"
#include "control.h"

enum { NORMAL_LOW, VERY_LOW, UV_TIMER, UV_SHUTDOWN_MS=180000, MS_PER_MINUTE=60000 };

static bool timer(Sleep *p,unsigned i,bool condition,uint32_t limit)
{
    const uint8_t bit=1u<<i;
    if (!condition) {
        p->tracking&=~bit;
        p->elapsed[i]=0;
        return false;
    }
    if (!(p->tracking&bit)) {
        p->tracking|=bit;
        p->elapsed[i]=0;
    } else if (p->elapsed[i]<limit) {
        uint32_t remaining=limit-p->elapsed[i];
        p->elapsed[i]+=remaining<BMS_SAMPLE_MS?remaining:BMS_SAMPLE_MS;
    }
    return p->elapsed[i]>=limit;
}

void sleep_reset_rest(Sleep *p)
{
    p->tracking&=~3u;
    p->elapsed[NORMAL_LOW]=p->elapsed[VERY_LOW]=0;
}

bool sleep_update(Sleep *p,const Config *c,const Sample *s,bool sampled,bool undervoltage)
{
    bool normal=false, low=false;
    if (sampled) {
        normal=timer(p,NORMAL_LOW,!s->ma && s->min_mv<=c->sleep_normal_mv,
                     (uint32_t)c->sleep_normal_minutes*(uint32_t)MS_PER_MINUTE);
        low=timer(p,VERY_LOW,!s->ma && s->min_mv<=c->sleep_low_mv,
                  (uint32_t)c->sleep_low_minutes*(uint32_t)MS_PER_MINUTE);
    }
    bool uv=timer(p,UV_TIMER,undervoltage,UV_SHUTDOWN_MS);
    /* 已有恢复充电时不关机；读失败保留最后已知的充电状态。 */
    return normal || low || (uv && !(s->ma<0 && (s->fet&CHARGE)));
}
