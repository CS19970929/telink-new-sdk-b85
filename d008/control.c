#include "control.h"

#define BIT_OF(i) (1u << (i))
enum { HW_ALARMS = COV|CUV|OCD|OCC|SCD };

void control_gap(Control *p)
{
    p->pending[0]=p->pending[1]=p->pending[2]=0;
    p->voltage_recovering=0;
}

void control_acknowledged(Control *p, uint8_t ack, uint8_t alarms)
{
    /* 重配可能清掉 AFE 的易失告警。只在获得恢复证据并读回后释放锁存。 */
    p->hw_faults = (p->hw_faults & ~ack) | (alarms & HW_ALARMS);
}

uint16_t control_third(const Control *p)
{
    uint16_t flags=p->latched;
    if (p->hw_faults&COV) flags|=BIT_OF(OV);
    if (p->hw_faults&CUV) flags|=BIT_OF(UV);
    if (p->hw_faults&OCC) flags|=BIT_OF(CHARGE_OC);
    if (p->hw_faults&(OCD|SCD)) flags|=BIT_OF(DISCHARGE_OC);
    return flags;
}

static void check_limits(Control *p,const Config *c,const int32_t value[SOC_LOW],
                         unsigned recoverable,uint32_t ms)
{
    /* Control 在目标上可能未按半字对齐，先更新栈上的保护位再按成员写回。 */
    uint16_t flags[3]={p->alarm[0],p->alarm[1],p->latched};
    for (unsigned i=0;i<SOC_LOW;++i) {
        const unsigned bit=BIT_OF(i);
        const Limit *limits=&c->sw[i];
        bool low=limit_low(i);
        const uint16_t threshold[]={limits->alarm1,limits->alarm2,limits->trip};
        for (unsigned level=0;level<3;++level) {
            bool trip=low?value[i]<=threshold[level]:value[i]>=threshold[level];
            if (trip) {
                if (!(p->pending[level]&bit)) {
                    p->pending[level]|=bit;
                    p->since[i][level]=ms;
                }
                if (ms-p->since[i][level]>=limits->delay_ms) flags[level]|=bit;
            } else {
                p->pending[level]&=~bit;
                bool recover=low?value[i]>=limits->release:value[i]<=limits->release;
                if (level<2 || (recover && (recoverable&bit))) flags[level]&=~bit;
            }
        }
    }
    p->alarm[0]=flags[0];
    p->alarm[1]=flags[1];
    p->latched=flags[2];
}

Outputs control_sample(Control *p, const Config *c, const Sample *s, uint32_t ms,
                       uint8_t allowed, uint8_t oc_release)
{
    Outputs out = {0};
    uint16_t cold = s->temp_x10[NTC_BAT1], hot = s->temp_x10[NTC_BAT2];
    if (cold > hot) {uint16_t tmp = cold; cold = hot; hot = tmp;}
    int32_t value[SOC_LOW] = {
        s->max_mv,s->min_mv,(int32_t)s->sum_mv/10,(int32_t)s->sum_mv/10,
        -s->calibrated_ma/100,s->calibrated_ma/100,hot,cold,hot,cold,s->temp_x10[NTC_MOS],s->max_mv-s->min_mv
    };
    p->hw_faults |= s->alarms & HW_ALARMS;
    uint8_t alarms = s->alarms | p->hw_faults;
    unsigned recoverable=~(BIT_OF(CHARGE_OC)|BIT_OF(DISCHARGE_OC));
    if (oc_release&CHARGE) recoverable|=BIT_OF(CHARGE_OC);
    if (oc_release&DISCHARGE) recoverable|=BIT_OF(DISCHARGE_OC);
    check_limits(p,c,value,recoverable,ms);
    const uint8_t voltage_flags[]={COV,CUV};
    const bool recovered[]={s->max_mv<=c->hw_ov_release_mv,s->min_mv>=c->hw_uv_release_mv};
    const uint16_t recover_ms[]={c->hw_ov_release_ms,c->hw_uv_release_ms};
    for (unsigned i=0;i<2;++i) {
        unsigned flag=voltage_flags[i];
        if (!(alarms&flag) || !recovered[i]) p->voltage_recovering&=~flag;
        else {
            if (!(p->voltage_recovering&flag)) {
                p->voltage_recovering|=flag;
                p->voltage_since[i]=ms;
            }
            if (ms-p->voltage_since[i]>=recover_ms[i]) out.ack|=flag;
        }
    }
    if (oc_release&DISCHARGE) out.ack|=OCD|SCD;
    if (oc_release&CHARGE) out.ack|=OCC;
    out.ack &= alarms;
    out.full_trip = (alarms & COV) || (p->latched & (BIT_OF(OV)|BIT_OF(PACK_OV)));
    out.empty_trip = (alarms & CUV) || (p->latched & (BIT_OF(UV)|BIT_OF(PACK_UV)));

    const unsigned charge_faults = BIT_OF(OV)|BIT_OF(PACK_OV)|BIT_OF(CHARGE_OC)|
        BIT_OF(CHARGE_HOT)|BIT_OF(CHARGE_COLD);
    const unsigned discharge_faults = BIT_OF(UV)|BIT_OF(PACK_UV)|BIT_OF(DISCHARGE_OC)|
        BIT_OF(DISCHARGE_HOT)|BIT_OF(DISCHARGE_COLD);
    bool common = s->min_mv < 500 || s->max_mv > 4800 ||
        (p->latched & (BIT_OF(MOS_HOT)|BIT_OF(CELL_DELTA))) || (alarms & (IWT|SCD));
    bool chg = (allowed & CHARGE) && !(p->latched & charge_faults) && !(alarms & (OCC|COV));
    bool dsg = (allowed & DISCHARGE) && !(p->latched & discharge_faults) && !(alarms & (OCD|CUV));

    out.user_allowed=allowed;
    out.normal_allowed=common?0:((chg?CHARGE:0)|(dsg?DISCHARGE:0));
    out.force_off=common || !out.normal_allowed;

    if (hot >= 1000 || s->temp_x10[NTC_MOS] >= 1000) p->balance_hot = true;
    if (hot <= 900 && s->temp_x10[NTC_MOS] <= 900) p->balance_hot = false;
    if (c->balance_on && s->ma<0 && chg && !common && !p->balance_hot) {
        /* 每次选最高的四个合格通道，已开启的通道允许压差回差。 */
        for (unsigned slot = 0; slot < 4; ++slot) {
            unsigned best = c->cells;
            for (unsigned i = 0; i < c->cells; ++i) {
                uint32_t bit = 1ul << i;
                unsigned delta = s->mv[i]-s->min_mv;
                bool qualified = p->balance & bit ? delta > c->balance_stop_mv : delta >= c->balance_start_mv;
                if (!(out.balance & bit) && qualified && s->mv[i] >= c->balance_mv &&
                    (best == c->cells || s->mv[i] > s->mv[best])) best = i;
            }
            if (best == c->cells) break;
            out.balance |= 1ul << best;
        }
    }
    p->balance = out.balance;
    return out;
}

void control_soc(Control *p,const Config *c,unsigned percent,uint32_t ms)
{
    const Limit *l=&c->sw[SOC_LOW];
    const uint16_t trip[]={l->alarm1,l->alarm2,l->trip};
    const unsigned bit=BIT_OF(SOC_LOW);
    uint16_t flags[3] = {p->alarm[0], p->alarm[1], p->latched};
    for (unsigned level=0;level<3;++level) {
        bool active=(flags[level]&bit)!=0;
        unsigned release=l->release>trip[level]?l->release:trip[level]+1u;
        if (release>100) release=100;
        if (!trip[level]) flags[level]&=~bit;
        bool change=trip[level] && (active?percent>=release:percent<=trip[level]);
        if (!change) p->pending[level]&=~bit;
        else {
            if (!(p->pending[level]&bit)) {
                p->pending[level]|=bit;
                p->since[SOC_LOW][level]=ms;
            }
            if (ms-p->since[SOC_LOW][level]>=l->delay_ms) {
                flags[level]^=bit;
                p->pending[level]&=~bit;
            }
        }
    }
    p->alarm[0] = flags[0];
    p->alarm[1] = flags[1];
    p->latched = flags[2];
}
