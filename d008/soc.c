#include "soc.h"
#include <stddef.h>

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
    p->discharge_remainder=0;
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
    p->trip_known=false;
}

static void count_discharge(Soc *p,int32_t ma,uint32_t tick,bool valid)
{
    uint32_t dt=tick-p->meter.last_tick;
    if (!p->meter.started || !p->meter.last_valid || !valid || dt>MAX_MEASURED_GAP) return;
    int32_t previous=p->meter.last_ma;
    if (previous<=0 && ma<=0) return;
    uint64_t area;
    if (previous>=0 && ma>=0) area=((uint64_t)ma+(uint32_t)previous)*dt;
    else {
        /* 线性变化过零时只累计放电三角形，先除后乘以防溢出。 */
        uint32_t positive=(uint32_t)(previous>0?previous:ma);
        uint64_t span=(uint64_t)((int64_t)positive-(previous>0?ma:previous));
        uint64_t scaled=(uint64_t)positive*dt;
        uint64_t ticks=scaled/span;
        area=ticks*positive+(scaled-ticks*span)*positive/span;
    }
    area+=p->discharge_remainder;
    uint64_t amount=area/(2u*TICKS_PER_MS);
    p->discharge_remainder=area-amount*(2u*TICKS_PER_MS);
    if (amount>UINT64_MAX-p->discharged_uas) p->discharged_uas=UINT64_MAX;
    else p->discharged_uas+=amount;
}

void soc_manual(Soc *p, const Config *c, unsigned percent, uint32_t ms)
{
    if (percent > 100) return;
    p->state.remaining_uas = capacity(c)/100 * percent;
    p->state.percent = percent; p->initialized = true;
    p->meter = (Meter){0}; p->display_ms = ms;
    soc_reset_endpoint(p);
}

void soc_sample(Soc *p, const Config *c, const Sample *s, const Outputs *o,
                bool valid, bool voltage_valid, uint32_t tick, uint32_t ms)
{
    uint32_t missing;
    if (!p->initialized) {
        if (!valid || !voltage_valid) return;
        soc_manual(p,c,soc_estimate(c,s),ms);
        meter_sample(&p->meter,tick,s->ma,true,&missing);
        p->previous_trips=(o->full_trip?SOC_FULL:0)|(o->empty_trip?SOC_EMPTY:0);
        p->trip_known=true;
        return;
    }

    count_discharge(p,s->ma,tick,valid);
    int64_t delta=meter_sample(&p->meter,tick,s->ma,valid,&missing);
    const int64_t full=capacity(c);
    p->state.remaining_uas-=delta;
    if (p->state.remaining_uas>full) {p->state.remaining_uas=full;p->meter.remainder=0;}
    if (p->state.remaining_uas<0) {p->state.remaining_uas=0;p->meter.remainder=0;}

    if (!valid || !voltage_valid || missing) {
        p->pending_endpoint=p->direction=0;
        p->trip_known=false;
    }
    unsigned direction=valid ? (s->ma<0?SOC_FULL:s->ma>0?SOC_EMPTY:0) : 0;
    if (direction && p->endpoint!=direction) p->endpoint=0;
    if (valid && voltage_valid) {
        if (direction) {
            p->direction=direction;
            p->direction_ms=ms;
        } else if (ms-p->direction_ms>RECENT_DIRECTION_MS) p->direction=0;
        unsigned trips=(o->full_trip?SOC_FULL:0)|(o->empty_trip?SOC_EMPTY:0);
        unsigned rising=p->trip_known ? trips&~p->previous_trips : 0;
        p->previous_trips=trips;
        p->trip_known=true;

        /* 归零只延续已开始的确认。新保护沿也可使用最近的实际方向。 */
        unsigned candidate=direction?direction:(p->pending_endpoint==p->direction?p->direction:0);
        if (candidate==p->endpoint || (candidate==SOC_FULL && s->max_mv<c->full_mv) ||
            (candidate==SOC_EMPTY && s->min_mv>c->empty_mv)) candidate=0;
        if (candidate!=p->pending_endpoint) {
            p->pending_endpoint=candidate;
            p->edge_ms=ms;
        }
        bool endpoint_confirmed=candidate && ms-p->edge_ms>=ENDPOINT_MS;
        unsigned confirmed=endpoint_confirmed?candidate:(rising&p->direction);
        if (confirmed && confirmed!=p->endpoint) {
            p->endpoint=confirmed;
            p->pending_endpoint=0;
            p->state.remaining_uas=confirmed==SOC_FULL?full:0;
            p->meter.remainder=0;
            p->display_ms=ms;
        }
    }

    if (ms-p->display_ms<DISPLAY_STEP_MS) return;
    p->display_ms=ms;
    unsigned target=soc_percent(p,c);
    if (p->endpoint) {
        target=p->endpoint==SOC_FULL?100:0;
        direction=p->endpoint;
    } else {
        if (!target) target=1;
        if (target==100) target=99;
    }
    if (direction==SOC_FULL && target>p->state.percent) ++p->state.percent;
    if (direction==SOC_EMPTY && target<p->state.percent) --p->state.percent;
}
