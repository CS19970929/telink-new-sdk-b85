#include "sleep.h"
#include "control.h"

enum { NORMAL_LOW, VERY_LOW, UV_TIMER, UV_SHUTDOWN_MS=180000,
       MS_PER_MINUTE=60000, SAMPLE_GAP_MS=1000 };

static bool rest_timer(Sleep *p,unsigned i,bool condition,uint32_t limit,uint32_t dt)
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
        p->elapsed[i]+=dt<remaining?dt:remaining;
    }
    return p->elapsed[i]>=limit;
}

void sleep_reset_rest(Sleep *p)
{
    p->tracking&=~((1u<<NORMAL_LOW)|(1u<<VERY_LOW));
    p->elapsed[NORMAL_LOW]=p->elapsed[VERY_LOW]=0;
}

bool sleep_update(Sleep *p,const Config *c,const Sample *s,bool undervoltage,uint32_t ms)
{
    /* 静置使用实际时间；短读失败暂停，长时间无证据则重置。 */
    uint32_t dt=p->sampled && s?ms-p->last_ms:0;
    if (ms-p->last_sample_ms>SAMPLE_GAP_MS) {
        sleep_reset_rest(p);
        p->charging=false;
        dt=0;
    }
    p->last_ms=ms;
    p->sampled=s!=0;
    bool normal=false, low=false;
    if (s) {
        p->last_sample_ms=ms;
        p->charging=s->ma<0 && (s->fet&CHARGE);
        /* 只接受真实读回电压，零伏/断线极端值也必须触发。
         * 失联不能证明电压恢复；直到下一次实际读回才更新证据。 */
        p->raw_uv=s->min_mv<=c->sw[UV].trip || s->min_mv<=c->hw_uv_mv ||
                  (s->alarms&CUV);
        normal=rest_timer(p,NORMAL_LOW,!s->ma && s->min_mv<=c->sleep_normal_mv,
                          (uint32_t)c->sleep_normal_minutes*MS_PER_MINUTE,dt);
        low=rest_timer(p,VERY_LOW,!s->ma && s->min_mv<=c->sleep_low_mv,
                       (uint32_t)c->sleep_low_minutes*MS_PER_MINUTE,dt);
    }
    const uint8_t bit=1u<<UV_TIMER;
    if (!(p->raw_uv || undervoltage)) p->tracking&=~bit;
    else if (!(p->tracking&bit)) {
        p->tracking|=bit;
        p->uv_since=ms;
    }
    /* 恢复充电只暂缓关机，不清除欠压计时；旧充电证据最多保留 1 s。 */
    return normal || low || ((p->tracking&bit) &&
           ms-p->uv_since>=UV_SHUTDOWN_MS && !p->charging);
}
