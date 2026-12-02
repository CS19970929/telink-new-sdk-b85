#include "soc.h"
#include <stddef.h>
#include "timing.h"

static int64_t capacity(const Config *c)
{
    return (int64_t)c->capacity_dah * 360000000;
}

enum { SOC_FULL=1, SOC_EMPTY=2, ENDPOINT_MS=1000, RECENT_DIRECTION_MS=2000, DISPLAY_STEP_MS=1000 };
typedef char SocLayout[(sizeof(SocSnapshot)==32 && offsetof(SocSnapshot,endpoint)==27) ? 1 : -1];

SocSnapshot soc_snapshot(const Soc *p,const Config *c)
{
    return (SocSnapshot){p->state.remaining_uas,p->discharged_uas,p->soc_id,p->cycle_id,
                         c->capacity_dah,p->state.percent,p->endpoint,p->factory_id};
}

void soc_resize(Soc *p,unsigned previous,unsigned next)
{
    if (p->initialized && previous && previous!=next)
        p->state.remaining_uas=(p->state.remaining_uas*next+previous/2)/previous;
}

bool soc_restore(Soc *p,const Config *c,const SocSnapshot *s)
{
    if (!s->capacity_dah || s->capacity_dah>10000 || s->percent>100 ||
        s->remaining_uas<0 || s->remaining_uas>(int64_t)s->capacity_dah*360000000 ||
        s->endpoint>SOC_EMPTY || (s->endpoint==SOC_EMPTY && s->remaining_uas) ||
        (s->endpoint==SOC_FULL && s->remaining_uas!=(int64_t)s->capacity_dah*360000000)) return false;
    *p=(Soc){0};
    p->initialized=true;
    p->state.remaining_uas=s->remaining_uas;
    p->state.percent=s->percent;
    p->endpoint=s->endpoint;
    p->discharged_uas=s->discharged_uas;
    p->soc_id=s->soc_id; p->cycle_id=s->cycle_id; p->factory_id=s->factory_id;
    soc_resize(p,s->capacity_dah,c->capacity_dah);
    return true;
}

uint16_t soc_cycles(const Soc *p,const Config *c)
{
    if (!p->initialized || !c->capacity_dah) return UINT16_MAX;
    uint64_t cycles=p->discharged_uas/(uint64_t)capacity(c);
    return cycles>=UINT16_MAX?UINT16_MAX-1:(uint16_t)cycles;
}

uint16_t soc_soh(const Soc *p,const Config *c)
{
    uint16_t cycles=soc_cycles(p,c);
    if (cycles==UINT16_MAX) return UINT16_MAX;
    if (cycles<=80) return 100;
    if (cycles>=800) return 80;
    if (cycles<=500) return 100u-(uint32_t)(cycles-80)*10u/420u;
    return 90u-(uint32_t)(cycles-500)*10u/300u;
}

void soc_set_cycles(Soc *p,const Config *c,unsigned cycles)
{
    p->discharged_uas=(uint64_t)capacity(c)*cycles;
}

unsigned soc_estimate(const Config *c,const Sample *s)
{
    static const struct OcvPoint {uint16_t mv; uint8_t percent;} lfp[]={
        {2800,0},{3000,2},{3100,5},{3200,10},{3250,15},{3280,25},{3300,35},{3315,45},
        {3330,55},{3340,65},{3350,75},{3370,85},{3400,95},{3450,98},{3500,100}
    }, nmc[]={
        {3000,0},{3300,5},{3450,10},{3550,20},{3650,30},{3700,40},{3750,50},{3800,60},
        {3850,70},{3900,80},{4000,90},{4100,96},{4180,100}
    };
    if (s->ma || s->min_mv<1500 || s->max_mv>4500 || s->max_mv-s->min_mv>100) return 50;
    unsigned average=s->sum_mv/c->cells;
    const struct OcvPoint *curve=c->nmc?nmc:lfp;
    unsigned count=c->nmc?sizeof(nmc)/sizeof(*nmc):sizeof(lfp)/sizeof(*lfp);
    if (average<=curve[0].mv) return 0;
    for (unsigned i=1;i<count;++i) {
        if (average>curve[i].mv) continue;
        unsigned span=curve[i].mv-curve[i-1].mv;
        return curve[i-1].percent+(average-curve[i-1].mv)*(curve[i].percent-curve[i-1].percent)/span;
    }
    return 100;
}

unsigned soc_percent(const Soc *p,const Config *c)
{
    if (!p->initialized || !c->capacity_dah) return 0;
    const int64_t full=capacity(c);
    return (unsigned)((p->state.remaining_uas*100+full/2)/full);
}

void soc_reset_endpoint(Soc *p)
{
    p->endpoint=p->pending_endpoint=p->direction=0;
}

static void integrate(Soc *p,const Config *c,int32_t ma)
{
    if (ma>-CURRENT_DEADBAND_MA && ma<CURRENT_DEADBAND_MA) ma=0;
    int64_t delta=(int64_t)ma*BMS_PERIOD_MS;
    const int64_t full=capacity(c);
    p->state.remaining_uas-=delta;
    if (p->state.remaining_uas>full) p->state.remaining_uas=full;
    if (p->state.remaining_uas<0) p->state.remaining_uas=0;
    if (delta>0) {
        uint64_t amount=(uint64_t)delta;
        if (amount>UINT64_MAX-p->discharged_uas) p->discharged_uas=UINT64_MAX;
        else p->discharged_uas+=amount;
    }
}

void soc_manual(Soc *p, const Config *c, unsigned percent, uint32_t ms)
{
    if (percent > 100) return;
    p->state.remaining_uas = capacity(c)/100 * percent;
    p->state.percent = percent; p->initialized = true;
    p->display_ms = ms;
    soc_reset_endpoint(p);
}

void soc_sample(Soc *p,const Config *c,const Sample *s,const Outputs *o,
                bool valid,uint32_t ms)
{
    if (!valid) {
        p->pending_endpoint=p->direction=0;
        return;
    }
    if (!p->initialized) soc_manual(p,c,soc_estimate(c,s),ms);
    integrate(p,c,s->ma);

    unsigned direction=s->ma<=-CURRENT_DEADBAND_MA?SOC_FULL:
        s->ma>=CURRENT_DEADBAND_MA?SOC_EMPTY:0;
    if (direction) {
        if (p->endpoint!=direction) p->endpoint=0;
        p->direction=direction;
        p->direction_ms=ms;
    } else if (ms-p->direction_ms>RECENT_DIRECTION_MS) p->direction=0;

    unsigned trips=(o->full_trip?SOC_FULL:0)|(o->empty_trip?SOC_EMPTY:0);
    unsigned rising=trips&~p->previous_trips;
    p->previous_trips=trips;
    /* 仅真实过放保护新触发时归零；持续保护不能在恢复充电时反复清零。 */
    if (rising&SOC_EMPTY) {
        p->endpoint=SOC_EMPTY;
        p->state.remaining_uas=0;
        p->state.percent=0;
        p->pending_endpoint=0;
        p->display_ms=ms;
        return;
    }

    unsigned candidate=direction?direction:p->pending_endpoint;
    if (candidate==p->endpoint ||
        (candidate==SOC_FULL && s->max_mv<c->full_mv) ||
        (candidate==SOC_EMPTY && s->min_mv>c->empty_mv)) candidate=0;
    if (candidate!=p->pending_endpoint) {
        p->pending_endpoint=candidate;
        p->edge_ms=ms;
    }
    bool full_trip=(rising&SOC_FULL) && p->direction==SOC_FULL;
    unsigned confirmed=full_trip?SOC_FULL:
        candidate && ms-p->edge_ms>=ENDPOINT_MS?candidate:0;
    if (confirmed && confirmed!=p->endpoint) {
        p->endpoint=confirmed;
        p->pending_endpoint=0;
        p->state.remaining_uas=confirmed==SOC_FULL?capacity(c):0;
        p->display_ms=ms;
    }

    if (ms-p->display_ms<DISPLAY_STEP_MS) return;
    p->display_ms=ms;
    unsigned target=soc_percent(p,c);
    if (p->endpoint) target=p->endpoint==SOC_FULL?100:0;
    else {
        if (!target) target=1;
        if (target==100) target=99;
    }
    /* 已确认端点允许静置追赶；实际方向反转后在活动期平滑收敛，不永久卡住。 */
    if (direction || p->endpoint) {
        if (target>p->state.percent) ++p->state.percent;
        else if (target<p->state.percent) --p->state.percent;
    }
}
