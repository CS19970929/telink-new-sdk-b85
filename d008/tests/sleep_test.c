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
    for (unsigned i=0;i<150;++i) assert(!sleep_update(&p,&c,&s,true,false));
    for (unsigned i=0;i<10;++i) assert(!sleep_update(&p,&c,&s,false,false));
    for (unsigned i=0;i<150;++i) assert(!sleep_update(&p,&c,&s,true,false));
    assert(sleep_update(&p,&c,&s,true,false));
    s.ma=200; assert(!sleep_update(&p,&c,&s,true,false));
    assert(!p.elapsed[0] && !p.elapsed[1]);
    p=(Sleep){0}; s.min_mv=0; s.ma=-200; s.fet=CHARGE;
    for (unsigned i=0;i<1000;++i) assert(!sleep_update(&p,&c,&s,true,true));
    s.ma=0; s.fet=0;
    assert(sleep_update(&p,&c,&s,true,true));
    s.min_mv=3200; assert(!sleep_update(&p,&c,&s,true,false));
    p=(Sleep){0}; s.min_mv=0;
    for (unsigned i=0;i<900;++i) assert(!sleep_update(&p,&c,&s,false,true));
    assert(sleep_update(&p,&c,&s,false,true));
    puts("PASS independent sleep timers: rest, communication gap, UV and recovery charge");
    return 0;
}
