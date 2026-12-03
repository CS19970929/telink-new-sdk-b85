#include "control.h"
#include "dvc_regs.h"
#include <string.h>

#define BIT_OF(i) (1u << (i))
/* 与 AFE BDPT 使用同一电压门限和分流器；250 uOhm 时为 320 mA。 */
enum { REVERSE_MA = DVC_DIODE_THRESHOLD_UV * 1000u / SHUNT_UOHM,
       LOAD_RELEASE_MS = 1000, HW_ALARMS = COV|CUV|OCD|OCC|SCD };
enum { BALANCE_PHASE_MS = 5000, BALANCE_MAX_CELLS = 4, TEMP_FAULT_MS=1000,
       BALANCE_STOP_TEMP_X10=1000, BALANCE_RESUME_TEMP_X10=900,
       CELL_HARD_MIN_MV=500, CELL_HARD_MAX_MV=4800 };
/* 温度为 (°C+40)×10：均衡 60°C 停止、50°C 恢复。 */
#define BALANCE_EVEN_MASK 0xaaaaaaul
#define BALANCE_ODD_MASK 0x555555ul

void control_sample_interrupted(Control *p)
{
    p->pending[0]=p->pending[1]=p->pending[2]=0;
    p->load_seen=false;
    p->voltage_recovering=0;
}

/* 普通参数、SN 或容量写入不得重置无关保护计时。 */
void control_config_changed(Control *p,const Config *old,const Config *next)
{
    for (unsigned i=0;i<LIMIT_COUNT;++i)
        if (memcmp(&old->sw[i],&next->sw[i],sizeof(Limit)))
            for (unsigned level=0;level<3;++level) p->pending[level]&=~BIT_OF(i);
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
                         unsigned measured,unsigned recoverable,uint32_t ms)
{
    /* Control 在目标上可能未按半字对齐，先更新栈上的保护位再按成员写回。 */
    uint16_t flags[3]={p->alarm[0],p->alarm[1],p->latched};
    for (unsigned i=0;i<SOC_LOW;++i) {
        const unsigned bit=BIT_OF(i);
        if (!(measured&bit)) continue;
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

/* 奇偶均衡独立于保护确认和 MOS 驱动写入。 */
static uint32_t balance_update(Control *p,const Config *c,const Sample *s,uint32_t ms,
                               bool permitted,uint16_t hot)
{
    const unsigned bat_mask=(1u<<NTC_BAT1)|(1u<<NTC_BAT2);
    const unsigned bat_bad=s->temp_faults&bat_mask;
    const bool mos_bad=(s->temp_faults&(1u<<NTC_MOS))!=0;
    uint32_t balance=0;
    /* 按运行时间固定轮换，不因某组无候选或短暂采样中断重新从奇数组开始。 */
    uint32_t elapsed = ms-p->balance_phase_ms;
    if (elapsed >= BALANCE_PHASE_MS) {
        uint32_t periods = elapsed/BALANCE_PHASE_MS;
        p->balance_phase_ms += periods*BALANCE_PHASE_MS;
        if (periods & 1u) p->balance_even = !p->balance_even;
    }
    if ((bat_bad!=bat_mask && hot>=BALANCE_STOP_TEMP_X10) || (!mos_bad && s->temp_x10[NTC_MOS]>=BALANCE_STOP_TEMP_X10)) p->balance_hot=true;
    if (!s->temp_faults && hot<=BALANCE_RESUME_TEMP_X10 && s->temp_x10[NTC_MOS]<=BALANCE_RESUME_TEMP_X10) p->balance_hot=false;
    if (c->balance_on && s->ma<0 && permitted && !p->balance_hot && !s->temp_faults) {
        uint32_t candidates = 0;
        const uint32_t group = p->balance_even ? BALANCE_EVEN_MASK : BALANCE_ODD_MASK;
        for (unsigned i = 0; i < c->cells; ++i) {
            uint32_t bit = 1ul << i;
            unsigned delta = s->mv[i]-s->min_mv;
            bool qualified = p->balance_held & bit ? delta > c->balance_stop_mv : delta >= c->balance_start_mv;
            if (qualified && s->mv[i] >= c->balance_mv) candidates |= bit;
        }
        /* 当前组只选最高的四串；另一组保留尚未跌破停止门限的回差状态。 */
        for (unsigned slot = 0; slot < BALANCE_MAX_CELLS; ++slot) {
            unsigned best = c->cells;
            for (unsigned i = p->balance_even ? 1u : 0u; i < c->cells; i += 2) {
                uint32_t bit = 1ul << i;
                if ((candidates & bit) && !(balance & bit) &&
                    (best == c->cells || s->mv[i] > s->mv[best])) best = i;
            }
            if (best == c->cells) break;
            balance |= 1ul << best;
        }
        p->balance_held = (p->balance_held & candidates & ~group) | balance;
    } else p->balance_held = 0;
    return balance;
}

Outputs control_sample(Control *p, const Config *c, const Sample *s, uint32_t ms,
                       uint8_t allowed, bool load_removed)
{
    Outputs out = {0};
    const unsigned bat_mask=(1u<<NTC_BAT1)|(1u<<NTC_BAT2);
    const unsigned bat_bad=s->temp_faults & bat_mask;
    const unsigned bat_limits=BIT_OF(CHARGE_HOT)|BIT_OF(CHARGE_COLD)|
                              BIT_OF(DISCHARGE_HOT)|BIT_OF(DISCHARGE_COLD);
    const bool mos_bad=(s->temp_faults & (1u<<NTC_MOS))!=0;
    uint16_t cold=s->temp_x10[NTC_BAT1], hot=s->temp_x10[NTC_BAT2];
    if (bat_bad==(1u<<NTC_BAT1)) cold=hot;
    if (bat_bad==(1u<<NTC_BAT2)) hot=cold;
    if (cold>hot) {uint16_t tmp=cold; cold=hot; hot=tmp;}
    if (!s->temp_faults) {
        p->temp_seen=true;
        p->temp_bad=p->temp_fault=false;
    } else {
        if (!p->temp_bad) {p->temp_bad=true; p->temp_bad_since=ms;}
        if (ms-p->temp_bad_since>=TEMP_FAULT_MS) p->temp_fault=true;
    }
    int32_t value[SOC_LOW] = {
        s->max_mv,s->min_mv,(int32_t)s->sum_mv/10,(int32_t)s->sum_mv/10,
        -s->calibrated_ma/100,s->calibrated_ma/100,hot,cold,hot,cold,s->temp_x10[NTC_MOS],s->max_mv-s->min_mv
    };
    p->hw_faults |= s->alarms & HW_ALARMS;
    uint8_t alarms = s->alarms | p->hw_faults;
    bool reverse_charge = s->calibrated_ma < -REVERSE_MA;
    bool reverse_discharge = s->calibrated_ma > REVERSE_MA;
    if (load_removed && !(s->fet & DISCHARGE) &&
        !reverse_charge && !reverse_discharge) {
        if (!p->load_seen) {p->load_seen = true; p->load_since = ms;}
    } else p->load_seen = false;
    bool released = p->load_seen && ms-p->load_since >= LOAD_RELEASE_MS;
    unsigned recoverable=~(BIT_OF(CHARGE_OC)|BIT_OF(DISCHARGE_OC));
    if (reverse_discharge) recoverable|=BIT_OF(CHARGE_OC);
    if ((released || reverse_charge)) recoverable|=BIT_OF(DISCHARGE_OC);
    unsigned measured=BIT_OF(SOC_LOW)-1;
    if (bat_bad) recoverable&=~bat_limits;
    if (bat_bad==bat_mask) measured&=~bat_limits;
    if (mos_bad) measured&=~BIT_OF(MOS_HOT);
    /* 没有测量依据的项目不累计保护延时，也不清除已确认保护。 */
    for (unsigned level=0;level<3;++level)
        p->pending[level]&=measured|BIT_OF(SOC_LOW);
    check_limits(p,c,value,measured,recoverable,ms);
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
    if ((reverse_charge || released)) out.ack |= OCD|SCD;
    if (reverse_discharge) out.ack |= OCC;
    out.ack &= alarms;
    out.full_trip = (alarms & COV) || (p->latched & (BIT_OF(OV)|BIT_OF(PACK_OV)));
    out.empty_trip = (alarms & CUV) || (p->latched & (BIT_OF(UV)|BIT_OF(PACK_UV)));

    const unsigned charge_faults = BIT_OF(OV)|BIT_OF(PACK_OV)|BIT_OF(CHARGE_OC)|
        BIT_OF(CHARGE_HOT)|BIT_OF(CHARGE_COLD);
    const unsigned discharge_faults = BIT_OF(UV)|BIT_OF(PACK_UV)|BIT_OF(DISCHARGE_OC)|
        BIT_OF(DISCHARGE_HOT)|BIT_OF(DISCHARGE_COLD);
    /* 既有极端电压硬安全边界：真实零伏电芯禁止直接恢复充电。
     * 这不是采样有效性条件，正常三级保护和休眠仍照常运行。 */
    bool common = !p->temp_seen || p->temp_fault || s->min_mv < CELL_HARD_MIN_MV || s->max_mv > CELL_HARD_MAX_MV ||
        (p->latched & (BIT_OF(MOS_HOT)|BIT_OF(CELL_DELTA))) || (alarms & (IWT|SCD));
    bool chg = (allowed & CHARGE) && !(p->latched & charge_faults) && !(alarms & (OCC|COV));
    bool dsg = (allowed & DISCHARGE) && !(p->latched & discharge_faults) && !(alarms & (OCD|CUV));

    if (!common && (chg || dsg)) {
        /* 单侧保护可用 AFE 自主续流。上位机单关须有有效反向电流才放行。 */
        bool auto_charge = (allowed & CHARGE);
        bool auto_discharge = (allowed & DISCHARGE);
        unsigned cm = chg || reverse_discharge ? 3u : (auto_charge ? 2u : 0u);
        unsigned dm = dsg || reverse_charge ? 3u : (auto_discharge ? 2u : 0u);
        out.drive = (dm << 2) | cm;
        out.reverse_modes = ((cm && !chg) ? 0x03u : 0u) | ((dm && !dsg) ? 0x0cu : 0u);
    }

    out.balance=balance_update(p,c,s,ms,chg && !common,hot);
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
