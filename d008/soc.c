#include "soc.h"
#include <stddef.h>

/* 1 dAh = 0.1 Ah = 360000000 uA·s。 */
#define UAS_PER_DAH 360000000

static int64_t capacity(const Config *c)
{
    return (int64_t)c->capacity_dah * UAS_PER_DAH;
}

enum { SOC_FULL=1, SOC_EMPTY=2, ENDPOINT_MS=1000, DISPLAY_STEP_MS=1000 };
typedef char SocLayout[(sizeof(SocSnapshot)==32 && offsetof(SocSnapshot,endpoint)==27 && offsetof(SocSnapshot,reserved)==28) ? 1 : -1];

SocSnapshot soc_snapshot(const Soc *p,const Config *c)
{
    return (SocSnapshot){p->state.remaining_uas,p->discharged_uas,p->soc_id,p->cycle_id,
                         c->capacity_dah,p->state.percent,p->endpoint,0};
}

void soc_resize(Soc *p,unsigned previous,unsigned next)
{
    if (p->initialized && previous && previous!=next)
        p->state.remaining_uas=(p->state.remaining_uas*next+previous/2)/previous;
}

bool soc_restore(Soc *p,const Config *c,const SocSnapshot *s)
{
    if (!s->capacity_dah || s->capacity_dah>10000 || s->percent>100 ||
        s->remaining_uas<0 || s->remaining_uas>(int64_t)s->capacity_dah*UAS_PER_DAH ||
        s->endpoint>SOC_EMPTY || (s->endpoint==SOC_EMPTY && s->remaining_uas) ||
        (s->endpoint==SOC_FULL && s->remaining_uas!=(int64_t)s->capacity_dah*UAS_PER_DAH)) return false;
    *p=(Soc){0};
    p->initialized=true;
    p->state.remaining_uas=s->remaining_uas;
    p->state.percent=s->percent;
    p->endpoint=s->endpoint;
    p->discharged_uas=s->discharged_uas;
    p->soc_id=s->soc_id; p->cycle_id=s->cycle_id;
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
    p->endpoint=p->pending_endpoint=0;
    p->was_charging=false;
}

void soc_manual(Soc *p, const Config *c, unsigned percent, uint32_t ms)
{
    if (percent > 100) return;
    p->state.remaining_uas = capacity(c)/100 * percent;
    p->state.percent = percent; p->initialized = true;
    p->display_ms = ms;
    soc_reset_endpoint(p);
}

void soc_sample(Soc *p, const Config *c, const Sample *s, const Outputs *o,
                bool valid, uint32_t ms)
{
    if (!valid) {
        /* 没有可靠的本轮电流，不补算未知的 200 ms；已确认端点保留。 */
        p->pending_endpoint=0;
        p->was_charging=false;
        return;
    }
    if (!p->initialized)
        soc_manual(p,c,soc_estimate(c,s),ms);

    const int64_t full=capacity(c);
    int32_t ma=s->ma;
    if (ma>-CURRENT_DEADBAND_MA && ma<CURRENT_DEADBAND_MA) ma=0;
    int64_t delta=(int64_t)ma*BMS_SAMPLE_MS;
    if (delta>0) {
        uint64_t amount=(uint64_t)delta;
        p->discharged_uas=amount>UINT64_MAX-p->discharged_uas?
            UINT64_MAX:p->discharged_uas+amount;
    }
    p->state.remaining_uas-=delta;
    if (p->state.remaining_uas>full) p->state.remaining_uas=full;
    if (p->state.remaining_uas<0) p->state.remaining_uas=0;
    if ((ma>0 && p->endpoint==SOC_FULL) || (ma<0 && p->endpoint==SOC_EMPTY))
        p->endpoint=0;

    /* 三级欠压确认直接归零，仅在保护新产生时执行，恢复充电仍能积分。 */
    bool new_uv=o->empty_trip && !p->uv_active;
    p->uv_active=o->empty_trip;
    if (new_uv) {
        p->state.remaining_uas=0;
        p->state.percent=0;
        p->endpoint=SOC_EMPTY;
        p->pending_endpoint=0;
        p->display_ms=ms;
    } else {
        /* 已经开始的端点确认允许电流归零；反向电流或电压恢复则取消。 */
        unsigned candidate=0;
        if (ma<=0 && (ma<0 || p->pending_endpoint==SOC_FULL || (p->was_charging && o->full_trip)) &&
            (s->max_mv>=c->full_mv || o->full_trip))
            candidate=SOC_FULL;
        else if (ma>=0 && (ma>0 || p->pending_endpoint==SOC_EMPTY) &&
                 s->min_mv<=c->empty_mv)
            candidate=SOC_EMPTY;
        if (candidate==p->endpoint) candidate=0;
        if (candidate!=p->pending_endpoint) {
            p->pending_endpoint=candidate;
            p->edge_ms=ms;
        }
        bool confirmed=candidate && (ms-p->edge_ms>=ENDPOINT_MS ||
                                      (candidate==SOC_FULL && o->full_trip));
        if (confirmed) {
            p->endpoint=candidate;
            p->pending_endpoint=0;
            p->state.remaining_uas=candidate==SOC_FULL?full:0;
            p->display_ms=ms;
        }
    }
    p->was_charging=ma<0;

    /* 只平滑已积分的结果，不做静置 OCV 上调。 */
    if (ms-p->display_ms<DISPLAY_STEP_MS) return;
    p->display_ms=ms;
    unsigned target=soc_percent(p,c);
    if (!p->endpoint) {
        if (!target && p->state.percent) target=1;
        if (target==100 && p->state.percent<100) target=99;
    }
    if (target>p->state.percent && ma<=0) ++p->state.percent;
    if (target<p->state.percent && ma>=0) --p->state.percent;
}
