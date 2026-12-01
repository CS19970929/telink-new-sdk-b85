#include "soc_classic.h"

#define UAS_PER_DECI_AH UINT64_C(360000000)
#define UAS_PER_CENTI_AH UINT64_C(36000000)

static uint64_t capacity(unsigned dah)
{
    return (uint64_t)dah * UAS_PER_DECI_AH;
}

static uint64_t cycle_threshold(unsigned dah)
{
    return (uint64_t)dah * (UAS_PER_DECI_AH * 4u / 5u);
}

static void accumulate_discharge(SocRecord *soc,uint64_t measured)
{
    uint64_t threshold=cycle_threshold(soc->capacity_dah);
    uint64_t sum=soc->discharge_remainder_uas+measured;
    uint64_t cycles=sum/threshold;
    soc->discharge_remainder_uas=sum-cycles*threshold;
    uint32_t total=soc->cycles+(uint32_t)cycles;
    soc->cycles=total>SOC_MAX_CYCLES ? SOC_MAX_CYCLES : total;
}

void Soc_ResetInterval(SocEstimate *soc)
{
    soc->meter=(Meter){0};
    soc->terminal_ticks=0;
    soc->terminal_seconds=0;
}

void Soc_Init(SocEstimate *soc,unsigned dah)
{
    *soc=(SocEstimate){0};
    soc->value.capacity_dah=dah;
    Soc_SetPercent(soc,50);
}

bool Soc_Valid(const SocRecord *s)
{
    return s->capacity_dah>=1 && s->capacity_dah<=10000 &&
           s->remaining_uas<=capacity(s->capacity_dah) &&
           s->discharge_remainder_uas<cycle_threshold(s->capacity_dah) &&
           s->cycles<=SOC_MAX_CYCLES;
}

bool Soc_Restore(SocEstimate *soc,const SocRecord *s,unsigned dah)
{
    if (!Soc_Valid(s)) return false;
    *soc=(SocEstimate){0};
    soc->value=*s;
    Soc_Resize(soc,dah);
    return true;
}

void Soc_SetPercent(SocEstimate *soc,unsigned percent)
{
    if (percent>100) return;
    soc->value.remaining_uas=capacity(soc->value.capacity_dah)/100u*percent;
    Soc_ResetInterval(soc);
}

void Soc_SetCycles(SocEstimate *soc,unsigned cycles)
{
    if (cycles>SOC_MAX_CYCLES) return;
    if (soc->value.cycles!=cycles) {
        soc->value.cycles=cycles;
        soc->value.discharge_remainder_uas=0;
        soc->meter.discharge_remainder=0;
    }
}

void Soc_Resize(SocEstimate *soc,unsigned dah)
{
    unsigned old=soc->value.capacity_dah;
    if (!dah || !old || dah==old) return;
    soc->value.remaining_uas=(soc->value.remaining_uas*dah+old/2u)/old;
    soc->value.capacity_dah=dah;
    accumulate_discharge(&soc->value,0);
    Soc_ResetInterval(soc);
}

unsigned Soc_Percent(const SocEstimate *soc)
{
    uint64_t full=capacity(soc->value.capacity_dah);
    if (!full) return 0;
    return (soc->value.remaining_uas*100u + full/2u)/full;
}

unsigned Soc_Soh(const SocEstimate *soc)
{
    unsigned cycles=soc->value.cycles;
    if (cycles<=80) return 100;
    if (cycles>=800) return 80;
    if (cycles<=500) return 100u-(uint32_t)(cycles-80)*10u/420u;
    return 90u-(uint32_t)(cycles-500)*10u/300u;
}

uint16_t Soc_RemainingCentiAh(const SocEstimate *soc)
{
    uint64_t centiah=soc->value.remaining_uas/UAS_PER_CENTI_AH;
    return centiah>UINT16_MAX ? UINT16_MAX : centiah;
}

static int terminal_seconds(const OtherParameters *p,const CellInfoReport *r,
                            uint64_t remaining,uint64_t step)
{
    unsigned vmax=r->u16VCellMax, vmin=r->u16VCellMin;
    unsigned full=p->u16Soc_V_100, empty=p->u16Soc_V_0;
    if (r->ma<0) {
        if (vmax>=full+50u) return -2;
        if (vmax>=full) return remaining<=95u*step ? -4 : -8;
        if (vmax+100u>=full && remaining<95u*step) return -10;
    } else if (r->ma>0) {
        if (vmin+50u<=empty) return 2;
        if (vmin<=empty) return remaining>=5u*step ? 4 : 8;
        if (vmin<=empty+100u && remaining>5u*step) return 10;
    }
    return 0;
}

static void accelerate(SocEstimate *soc, const OtherParameters *p, const CellInfoReport *r,
                       uint64_t full, uint32_t dt)
{
    uint64_t step=full/100u;
    uint64_t remaining=soc->value.remaining_uas;
    int mode=terminal_seconds(p,r,remaining,step);
    if (!mode || mode!=soc->terminal_seconds) {
        soc->terminal_seconds=mode;
        soc->terminal_ticks=0;
        return;
    }
    unsigned seconds=mode<0 ? -mode : mode;
    uint32_t duration=seconds*SECOND_TICKS;
    soc->terminal_ticks+=dt;
    if (soc->terminal_ticks<duration) return;
    soc->terminal_ticks-=duration;
    if (mode<0) {
        uint64_t limit=seconds==10 ? 95u*step : full;
        remaining+=step;
        if (remaining>limit) remaining=limit;
    } else {
        uint64_t limit=seconds==10 ? 5u*step : 0;
        remaining=remaining>step ? remaining-step : 0;
        if (remaining<limit) remaining=limit;
    }
    soc->value.remaining_uas=remaining;
}

void Soc_Sample(SocEstimate *soc,const OtherParameters *p,const CellInfoReport *r,
                uint32_t tick,bool valid,bool uv_edge,bool ov_edge)
{
    if (!soc->value.capacity_dah) return;
    uint32_t dt=tick-soc->meter.last_tick;
    bool contiguous=soc->meter.started && soc->meter.last_valid && valid && dt<=MAX_MEASURED_GAP;
    bool previous_charge=contiguous && soc->meter.last_ma<0;
    uint32_t missing;
    int64_t delta=meter_sample(&soc->meter,tick,valid ? r->ma : 0,valid,&missing);
    soc->omitted_ticks+=missing;
    if (!contiguous) {
        soc->terminal_ticks=0;
        soc->terminal_seconds=0;
        dt=0;
    }
    if (!valid) return;
    uint64_t full=capacity(soc->value.capacity_dah);
    int64_t remaining=(int64_t)soc->value.remaining_uas-delta;
    soc->value.remaining_uas=remaining<0 ? 0 : (uint64_t)remaining>full ? full : (uint64_t)remaining;
    accumulate_discharge(&soc->value,soc->meter.discharged_uas);

    if (uv_edge || (ov_edge && (r->ma<0 || previous_charge))) {
        soc->value.remaining_uas=uv_edge ? 0 : full;
        soc->terminal_ticks=0;
        soc->terminal_seconds=0;
    } else accelerate(soc,p,r,full,dt);
}
