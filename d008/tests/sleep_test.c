#include "../sleep.h"
#include "../control.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    Config c;
    config_defaults(&c,16,false);
    c.sleep_low_minutes=1; c.sleep_normal_minutes=2;
    Sample s={.min_mv=2750};
    Sleep p={0};
    /* 使用实际经过的时间，不再按调用次数计时。 */
    assert(!sleep_update(&p,&c,&s,false,0));
    for (uint32_t ms=400;ms<60000;ms+=400)
        assert(!sleep_update(&p,&c,&s,false,ms));
    assert(sleep_update(&p,&c,&s,false,60000));
    s.ma=200; assert(!sleep_update(&p,&c,&s,false,60200));
    assert(!p.elapsed[0] && !p.elapsed[1]);

    /* 短读失败不累计未观测的静置时间，长时间中断重置。 */
    p=(Sleep){0}; s.ma=0;
    assert(!sleep_update(&p,&c,&s,false,0));
    assert(!sleep_update(&p,&c,&s,false,200));
    assert(!sleep_update(&p,&c,NULL,false,400));
    assert(!sleep_update(&p,&c,&s,false,600));
    assert(p.elapsed[0]==200 && p.elapsed[1]==200);
    assert(!sleep_update(&p,&c,NULL,false,1800));
    assert(!p.elapsed[0] && !p.elapsed[1]);

    /* 无测量不能凭空制造零伏；真实零伏/低压无须等待保护确认。 */
    p=(Sleep){0};
    assert(!sleep_update(&p,&c,NULL,false,0));
    assert(!sleep_update(&p,&c,NULL,false,180000));
    s.min_mv=0; s.ma=0; s.fet=0;
    assert(!sleep_update(&p,&c,&s,false,180200));
    assert(!sleep_update(&p,&c,NULL,false,360199));
    assert(sleep_update(&p,&c,NULL,false,360200));

    /* 低压恢复清除计时，之后重新开始；无符号时间跨回绕。 */
    p=(Sleep){0}; s.min_mv=1200;
    const uint32_t start=UINT32_MAX-100u;
    assert(!sleep_update(&p,&c,&s,false,start));
    s.min_mv=3200;
    assert(!sleep_update(&p,&c,&s,false,start+179999u));
    s.min_mv=1200;
    assert(!sleep_update(&p,&c,&s,false,start+180000u));
    assert(!sleep_update(&p,&c,NULL,false,start+359999u));
    assert(sleep_update(&p,&c,NULL,false,start+360000u));

    /* 真实充电可暂缓；最后一次充电状态超过 1 s 即失效。 */
    p=(Sleep){0}; s.min_mv=2400; s.ma=-200; s.fet=CHARGE;
    for (uint32_t ms=0;ms<=180000;ms+=200)
        assert(!sleep_update(&p,&c,&s,false,ms));
    assert(!sleep_update(&p,&c,NULL,false,181000));
    assert(sleep_update(&p,&c,NULL,false,181001));
    s.ma=0; s.fet=0; s.min_mv=3200;
    assert(!sleep_update(&p,&c,&s,false,181200));

    /* 已确认总压/硬件欠压，即使没有新采样也继续真实时间计时。 */
    p=(Sleep){0};
    assert(!sleep_update(&p,&c,NULL,true,0));
    assert(!sleep_update(&p,&c,NULL,true,179999));
    assert(sleep_update(&p,&c,NULL,true,180000));
    puts("PASS sleep: wall time, raw UV, missing samples, charging expiry, recovery and wrap");
    return 0;
}
