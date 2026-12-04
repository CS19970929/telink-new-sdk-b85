#include "soc.h"
#include <stddef.h>

/* 1 dAh = 0.1 Ah = 360000000 uA·s。 */
#define UAS_PER_DAH 360000000

static int64_t capacity(const Config *c)
{
    return (int64_t)c->capacity_dah * UAS_PER_DAH;
}

enum {
    SOC_FULL=1, SOC_EMPTY=2, ENDPOINT_MS=1000, DISPLAY_STEP_MS=1000,
    ENDPOINT_DISPLAY_MS=10000, EARLY_CONFIRM_MS=10000,
    EARLY_SLOW_MS=30000, EARLY_FAST_MS=15000,
    FULL_WINDOW_MV=100, EMPTY_WINDOW_MV=150, NEAR_ENDPOINT_MV=50,
    EARLY_CURRENT_MA_PER_DAH=30, /* 0.3C；1 dAh 在 1C 时为 100 mA。 */
    EARLY_FULL_MIN_PERCENT=90, EARLY_EMPTY_MAX_PERCENT=10,
    SOC_CELL_MIN_MV=1500, SOC_CELL_MAX_MV=4500, OCV_MAX_DELTA_MV=100
};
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
    /* 格式不变：从内部电量与显示差恢复尚未完成的追赶。 */
    unsigned target=soc_percent(p,c);
    if (target!=p->state.percent)
        p->chase_direction=target>p->state.percent?SOC_FULL:SOC_EMPTY;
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

/* 只限制 SOC 校准，不限制电压保护、休眠或真实电流积分。 */
static bool voltage_usable(const Sample *s)
{
    return s->min_mv>=SOC_CELL_MIN_MV && s->max_mv<=SOC_CELL_MAX_MV &&
           s->min_mv<=s->max_mv;
}

bool soc_ocv_valid(const Sample *s)
{
    return !s->ma && voltage_usable(s) &&
           (unsigned)(s->max_mv-s->min_mv)<=OCV_MAX_DELTA_MV;
}

unsigned soc_estimate(const Config *c,const Sample *s)
{
    /* 无有效快照且不能可信查表时沿用旧分支的中性初值；
     * 显式 OCV 重估由调用者先检查资格，不把 50% 当成测量值。 */
    if (!soc_ocv_valid(s)) return 50;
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
    p->endpoint=p->pending_endpoint=p->early_direction=0;
    p->was_charging=false;
}

void soc_manual(Soc *p, const Config *c, unsigned percent, uint32_t ms)
{
    if (percent > 100) return;
    p->state.remaining_uas = capacity(c)/100 * percent;
    p->state.percent = percent; p->initialized = true;
    p->display_ms = ms;
    p->chase_direction=0;
    soc_reset_endpoint(p);
}

/* 仅在末端区间、低倍率、同一方向持续 10 s 后小步修正内部电量。
 * 修正不计入真实放电累计；正常积分、保护和最终端点均不依赖这里。 */
static void early_correct(Soc *p,const Config *c,const Sample *s,
                          const Outputs *o,int32_t ma,uint32_t ms,int64_t full)
{
    unsigned direction=0, distance=0, target=0;
    int32_t limit=(int32_t)c->capacity_dah*EARLY_CURRENT_MA_PER_DAH;
    if (voltage_usable(s) && !o->full_trip && !o->empty_trip &&
        ma>=-limit && ma<=limit && !p->endpoint) {
        if (ma<0 && s->max_mv<c->full_mv &&
            s->max_mv>=c->full_mv-FULL_WINDOW_MV) {
            direction=SOC_FULL;
            distance=c->full_mv-s->max_mv;
            target=99u-(distance*(99u-EARLY_FULL_MIN_PERCENT)+FULL_WINDOW_MV/2)/FULL_WINDOW_MV;
        } else if (ma>0 && s->min_mv>c->empty_mv &&
                   s->min_mv<=c->empty_mv+EMPTY_WINDOW_MV) {
            direction=SOC_EMPTY;
            distance=s->min_mv-c->empty_mv;
            target=1u+(distance*(EARLY_EMPTY_MAX_PERCENT-1u)+EMPTY_WINDOW_MV/2)/EMPTY_WINDOW_MV;
        }
    }
    if (direction!=p->early_direction) {
        p->early_direction=direction;
        p->early_ms=ms;
    }
    if (!direction || ms-p->early_ms<EARLY_CONFIRM_MS) return;

    unsigned period=distance<=NEAR_ENDPOINT_MV?EARLY_FAST_MS:EARLY_SLOW_MS;
    int64_t step=full*BMS_SAMPLE_MS/(100u*period);
    int64_t goal=full*target/100;
    if (direction==SOC_FULL && p->state.remaining_uas<goal) {
        int64_t gap=goal-p->state.remaining_uas;
        p->state.remaining_uas+=gap<step?gap:step;
    } else if (direction==SOC_EMPTY && p->state.remaining_uas>goal) {
        int64_t gap=p->state.remaining_uas-goal;
        p->state.remaining_uas-=gap<step?gap:step;
    }
}

void soc_sample(Soc *p, const Config *c, const Sample *s, const Outputs *o,
                bool valid, uint32_t ms)
{
    if (!valid) {
        /* 没有可靠的本轮电流，不补算未知的 200 ms；已确认端点保留。 */
        p->pending_endpoint=p->early_direction=0;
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

    /* 可信欠压优先；明显异常电压仍执行保护/休眠，但不校准 SOC。
     * 仅在新确认时归零，持续欠压期间恢复充电仍能积分。 */
    bool usable=voltage_usable(s);
    unsigned trips=(o->full_trip?SOC_FULL:0)|(o->empty_trip?SOC_EMPTY:0);
    p->suspect_trips&=trips;
    if (!usable) p->suspect_trips|=trips;
    else {
        /* 断线产生的锁存不能在电压恢复后突然校准电量；
         * 后续确实测到保护电压时才重新认可该保护。总压单位为 10 mV。 */
        if (s->min_mv<=c->sw[UV].trip || s->min_mv<=c->hw_uv_mv ||
            s->sum_mv/10u<=c->sw[PACK_UV].trip) p->suspect_trips&=~SOC_EMPTY;
        if (s->max_mv>=c->sw[OV].trip || s->max_mv>=c->hw_ov_mv ||
            s->sum_mv/10u>=c->sw[PACK_OV].trip) p->suspect_trips&=~SOC_FULL;
    }
    bool full_trip=o->full_trip && !(p->suspect_trips&SOC_FULL);
    bool new_uv=usable && o->empty_trip && !(p->suspect_trips&SOC_EMPTY) && !p->uv_active;
    if (!o->empty_trip) p->uv_active=false;
    if (new_uv) {
        p->uv_active=true;
        p->state.remaining_uas=0;
        p->state.percent=0;
        p->endpoint=SOC_EMPTY;
        p->pending_endpoint=p->early_direction=0;
        p->chase_direction=0;
        p->display_ms=ms;
    } else {
        early_correct(p,c,s,o,ma,ms,full);
        /* 不用压差限制最终端点；异常电压和未恢复欠压不得判满。 */
        unsigned candidate=0;
        if (usable && !o->empty_trip && ma<=0 &&
            (ma<0 || p->pending_endpoint==SOC_FULL || (p->was_charging && full_trip)) &&
            (s->max_mv>=c->full_mv || full_trip))
            candidate=SOC_FULL;
        else if (usable && !o->full_trip && !o->empty_trip &&
                 ma>=0 && (ma>0 || p->pending_endpoint==SOC_EMPTY) &&
                 s->min_mv<=c->empty_mv)
            candidate=SOC_EMPTY;
        if (candidate==p->endpoint) candidate=0;
        if (candidate!=p->pending_endpoint) {
            p->pending_endpoint=candidate;
            p->edge_ms=ms;
        }
        bool confirmed=candidate && (ms-p->edge_ms>=ENDPOINT_MS ||
                                      (candidate==SOC_FULL && full_trip));
        if (confirmed) {
            p->endpoint=candidate;
            p->pending_endpoint=p->early_direction=0;
            p->state.remaining_uas=candidate==SOC_FULL?full:0;
            p->chase_direction=candidate;
            p->display_ms=ms;
        }
    }
    p->was_charging=usable && ma<0;

    /* 正常积分保持 1 s 上报节拍，端点残差单独慢速追赶实时内部值。 */
    unsigned target=soc_percent(p,c);
    if (!p->endpoint) {
        if (!target && p->state.percent) target=1;
        if (target==100 && p->state.percent<100) target=99;
    }
    unsigned direction=target>p->state.percent?SOC_FULL:
                       target<p->state.percent?SOC_EMPTY:0;
    /* 反向电流使真实目标越过显示值时，立即结束慢速追赶，
     * 避免大电流正常积分也受 10 s/1% 限制。 */
    if (p->chase_direction!=direction) p->chase_direction=0;
    unsigned period=p->chase_direction?ENDPOINT_DISPLAY_MS:DISPLAY_STEP_MS;
    if (ms-p->display_ms<period) return;
    p->display_ms=ms;
    if (direction==SOC_FULL && (p->chase_direction || ma<=0)) ++p->state.percent;
    if (direction==SOC_EMPTY && (p->chase_direction || ma>=0)) --p->state.percent;
    if (target==p->state.percent) p->chase_direction=0;
}
