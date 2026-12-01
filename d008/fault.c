#include "fault.h"

enum { HARDWARE_ALARMS = COV|CUV|OCD|OCC|SCD, OVERCURRENT_RECOVERY_MS = 30000 };

void Protection_Gap(Protection *state)
{
    /* 间断重算确认时间，保护锁存只在有效采样中解除。 */
    state->pending[0]=state->pending[1]=state->pending[2]=0;
    state->load_tracking=state->occ_tracking=false;
    state->voltage_recovering=0;
}

static void check_limit(Protection *s,const ProtectLimit *p,unsigned group,int32_t value,uint32_t ms)
{
    bool low=limit_low(group);
    unsigned bit=FAULT_BIT(group);
    const uint16_t trigger[]={p->First,p->Second,p->Third};
    const uint16_t recover[]={p->First,p->First,p->Recover};
    for (unsigned level=0;level<3;++level) {
        bool active=(s->active[level]&bit)!=0;
        bool trip=low ? value<=trigger[level] : value>=trigger[level];
        bool release=low ? value>=recover[level] : value<=recover[level];
        bool change=active ? !trip && release : trip;
        if (!change) {
            s->pending[level]&=~bit;
            continue;
        }
        if (!(s->pending[level]&bit)) {
            s->since[group][level]=ms;
            s->pending[level]|=bit;
        }
        uint32_t delay=(uint32_t)p->Filter*10;
        if (active && level && (group==CHARGE_OC || group==DISCHARGE_OC))
            delay+=OVERCURRENT_RECOVERY_MS;
        if (ms-s->since[group][level]>=delay) {
            s->pending[level]&=~bit;
            s->active[level]^=bit;
        }
    }
}

void Protection_Update(Protection *state,const BmsParameters *p,const CellInfoReport *r,uint32_t ms)
{
    int32_t chg=-r->calibrated_ma, dsg=r->calibrated_ma;
    if (-r->raw_ma>chg) chg=-r->raw_ma;
    if (r->raw_ma>dsg) dsg=r->raw_ma;
    const int32_t values[SOC_LOW]={
        r->u16VCellMax,r->u16VCellMin,r->u16VCellTotle,r->u16VCellTotle,
        chg/100,dsg/100,r->u16TempMax,r->u16TempMin,r->u16TempMax,r->u16TempMin,
        r->u16Temperature[9],r->u16VCellDelta
    };
    state->hardware|=r->alarms&HARDWARE_ALARMS;
    for (unsigned i=0;i<SOC_LOW;++i)
        check_limit(state,&p->PRT_E2ROMParas[i],i,values[i],ms);
}

void Protection_SOC(Protection *state,const BmsParameters *p,unsigned percent,uint32_t ms)
{
    check_limit(state,&p->PRT_E2ROMParas[SOC_LOW],SOC_LOW,percent,ms);
}

uint8_t Protection_Ack(Protection *s,const BmsParameters *p,const CellInfoReport *r,
                       uint16_t raw_min_mv,uint16_t raw_max_mv,uint32_t ms,
                       uint8_t reverse_direction,bool load_removed)
{
    const uint8_t flags[]={COV,CUV};
    const DvcParameters *d=&p->DVC;
    const bool recovered[]={raw_max_mv<=d->ov_release_mv,raw_min_mv>=d->uv_release_mv};
    const uint16_t delays[]={d->ov_release_ms,d->uv_release_ms};
    uint8_t ack=0;
    for (unsigned i=0;i<2;++i) {
        unsigned bit=flags[i];
        if (!(s->hardware&bit) || !recovered[i]) {
            s->voltage_recovering&=~bit;
            continue;
        }
        if (!(s->voltage_recovering&bit)) {
            s->voltage_recovering|=bit;
            s->voltage_since[i]=ms;
        }
        if (ms-s->voltage_since[i]>=delays[i]) ack|=bit;
    }
    if (load_removed && !(r->fet&DISCHARGE) && !r->ma && !reverse_direction) {
        if (!s->load_tracking) {s->load_tracking=true; s->load_since=ms;}
    } else s->load_tracking=false;
    if (s->load_tracking && ms-s->load_since>=DVC_LOAD_RELEASE_MS) ack|=OCD|SCD;
    if ((s->hardware&OCC) && reverse_direction==DISCHARGE) {
        if (!s->occ_tracking) {s->occ_tracking=true; s->occ_since=ms;}
        if (ms-s->occ_since>=DVC_LOAD_RELEASE_MS) ack|=OCC;
    } else s->occ_tracking=false;
    return ack&s->hardware;
}

void Protection_Acknowledged(Protection *state,uint8_t requested,uint8_t actual)
{
    state->hardware=(state->hardware&~requested)|(actual&HARDWARE_ALARMS);
}

uint16_t Protection_Third(const Protection *s)
{
    uint16_t bits=s->active[2];
    if (s->hardware&COV) bits|=FAULT_BIT(OV);
    if (s->hardware&CUV) bits|=FAULT_BIT(UV);
    if (s->hardware&OCC) bits|=FAULT_BIT(CHARGE_OC);
    if (s->hardware&(OCD|SCD)) bits|=FAULT_BIT(DISCHARGE_OC);
    return bits;
}

uint16_t Protection_WireBits(uint16_t active)
{
    const uint8_t positions[LIMIT_COUNT]={0,1,2,3,4,5,6,8,7,9,13,10,12};
    uint16_t result=0;
    for (unsigned i=0;i<LIMIT_COUNT;++i)
        if (active&FAULT_BIT(i)) result|=1u<<positions[i];
    return result;
}

uint8_t Protection_Drive(const Protection *s,bool enabled,uint8_t reverse_direction,uint8_t previous_drive)
{
    uint16_t active=Protection_Third(s);
    const unsigned common=FAULT_BIT(MOS_HOT)|FAULT_BIT(CELL_DELTA);
    uint16_t pending=s->pending[2]&~s->active[2];
    if (!enabled || (s->hardware&SCD) || (active&common))
        return 0;
    const unsigned charge_faults=OVERVOLTAGE|FAULT_BIT(CHARGE_OC)|FAULT_BIT(CHARGE_HOT)|FAULT_BIT(CHARGE_COLD);
    const unsigned discharge_faults=UNDERVOLTAGE|FAULT_BIT(DISCHARGE_OC)|FAULT_BIT(DISCHARGE_HOT)|FAULT_BIT(DISCHARGE_COLD);
    /* 开管前已达到三级阈值时，等待这一侧的确认计时。 */
    unsigned charge_inhibit=active, discharge_inhibit=active;
    if ((previous_drive&3u)!=3u) charge_inhibit|=pending;
    if ((previous_drive&12u)!=12u) discharge_inhibit|=pending;
    bool charge=(charge_inhibit&(charge_faults|common))==0;
    bool discharge=(discharge_inhibit&(discharge_faults|common))==0;
    if (pending&common) reverse_direction=0;
    /* 10b 由 DVC 按实时续流条件驱动，MCU 保留被保护侧关断请求和故障锁存。 */
    unsigned chg=charge ? 3 : (discharge && reverse_direction==DISCHARGE ? 2 : 0);
    unsigned dsg=discharge ? 3 : (charge && reverse_direction==CHARGE ? 2 : 0);
    return (dsg<<2)|chg;
}

bool Balance_Allowed(const Protection *s,const CellInfoReport *r,uint8_t drive)
{
    uint16_t power_faults=Protection_Third(s)&~FAULT_BIT(SOC_LOW);
    return r->ma<0 && (drive&3u)==3u && (r->fet&CHARGE) &&
           !power_faults && r->u16TempMax<1000 && r->u16Temperature[9]<1000;
}

uint32_t Balance_Select(const OtherParameters *p,const CellInfoReport *r,uint32_t previous,uint8_t *first)
{
    const unsigned count=p->u16Sys_SeriesNum;
    uint32_t selected=0;
    unsigned slots=0;
    unsigned next=*first;
    for (unsigned offset=0;offset<count && slots<4;++offset) {
        unsigned i=(*first+offset)%count;
        uint32_t bit=1ul<<i;
        uint16_t mv=r->u16VCell[i];
        unsigned delta=mv-r->u16VCellMin;
        bool within=previous&bit ? delta>p->u16Balance_CloseWindow : delta>=p->u16Balance_OpenWindow;
        if (!within || mv<p->u16Balance_OpenVoltage || ((selected<<1|selected>>1)&bit)) continue;
        selected|=bit;
        ++slots;
        next=(i+1u)%count;
    }
    *first=next;
    return selected;
}
