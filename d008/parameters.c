#include "parameters.h"
#include <string.h>

static const uint16_t ocv_lfp[42] = {
    3336,100,3332,90,3330,80,3327,75,3316,70,3301,65,3294,60,3291,55,3290,50,3288,45,
    3286,40,3279,35,3266,30,3254,25,3236,20,3212,15,3198,10,3112,5,2526,0,1000,0,1000,0
};

static const uint16_t ocv_nmc[42] = {
    4126,100,4066,95,4011,90,3955,85,3888,80,3837,75,3793,70,3756,65,3724,60,3699,55,
    3675,50,3658,45,3632,40,3605,35,3584,30,3557,25,3535,20,3497,15,3475,10,3371,5,3136,0
};

void Parameters_PackLimits(BmsParameters *p)
{
    uint16_t cells = p->OtherElement.u16Sys_SeriesNum;
    for (unsigned group = OV; group <= UV; ++group) {
        ProtectLimit *pack = &p->PRT_E2ROMParas[group + PACK_OV];
        const ProtectLimit *cell = &p->PRT_E2ROMParas[group];
        pack->First = (uint32_t)cells * cell->First / 10u;
        pack->Second = (uint32_t)cells * cell->Second / 10u;
        pack->Third = (uint32_t)cells * cell->Third / 10u;
        pack->Recover = (uint32_t)cells * cell->Recover / 10u;
    }
}

void Parameters_Defaults(BmsParameters *p)
{
    memset(p, 0, sizeof(*p));
    OtherParameters *o = &p->OtherElement;
    bool nmc = D008_NMC != 0;
    *o = (OtherParameters){
        .u16Balance_OpenVoltage = nmc ? 4100 : 3400,
        .u16Balance_OpenWindow = 50, .u16Balance_CloseWindow = 30,
        .u16CS_Cur_CHGmax = 600, .u16CS_Cur_DSGmax = 1500,
        .u16CBC_DelayT = 2560, .u16CBC_Cur_DSG = nmc ? 2000 : 6000,
        .u16Soc_TableSelect = nmc ? 2 : 1, .u16CurLimit_Vdelta = 1000, .u16CurLimit_Cur = 30,
        .u16Sleep_VNormal = 3000, .u16Sleep_TimeNormal = 1440,
        .u16Sleep_Vlow = 2800, .u16Sleep_TimeVlow = 60,
        .u16Sleep_VirCur_Chg = 10, .u16Sleep_VirCur_Dsg = 10, .u16Sleep_RTC_WakeUpTime = 240,
        .u16Soc_Ah = D008_CAPACITY_DAH,
        .u16Soc_V_100 = nmc ? 4180 : 3550, .u16Soc_V_0 = nmc ? 3100 : 2600,
        .u16Sys_SeriesNum = D008_CELLS, .u16Sys_CS_Res = 2, .u16Sys_CS_Res_Num = 8,
        .u16Sys_PreChg_Time = 10
    };
    const ProtectLimit limits[LIMIT_COUNT] = {
        {nmc ? 4200 : 3500,nmc ? 4200 : 3600,nmc ? 4200 : 3650,nmc ? 4100 : 3550,100},
        {nmc ? 3200 : 3000,nmc ? 3100 : 2900,nmc ? 3000 : 2500,nmc ? 3100 : 2900,100},
        {0,0,0,0,100}, {0,0,0,0,100}, {300,350,400,10,10}, {1000,1100,1200,10,50},
        {800,900,950,800,100}, {450,430,400,430,100}, {900,1000,1050,900,100},
        {300,250,200,300,100}, {1150,1250,1350,1200,100}, {600,800,1000,800,100},
        {20,10,5,11,100}
    };
    memcpy(p->PRT_E2ROMParas, limits, sizeof(limits));
    Parameters_PackLimits(p);
    p->DVC = (DvcParameters){
        nmc ? 4200 : 3750,1000,nmc ? 4100 : 3550,1000,
        nmc ? 3000 : 2500,1000,nmc ? 3100 : 2900,1000,100,3000,100,100,800,100
    };
    for (unsigned i = 0; i < KB_NUM; ++i) p->g_u16CalibCoefK[i] = 1024;
    memcpy(p->compat, nmc ? ocv_nmc : ocv_lfp, sizeof(ocv_lfp));
    p->heat[0] = 400; p->heat[1] = 500; p->heat[2] = 50;
    p->heat[3] = 1100; p->heat[4] = 1000;
    p->firmware_cells = D008_CELLS;
}

static bool in_range(uint32_t value, uint32_t low, uint32_t high)
{
    return value >= low && value <= high;
}

bool limit_low(unsigned group)
{
    return group == UV || group == PACK_UV || group == CHARGE_COLD ||
           group == DISCHARGE_COLD || group == SOC_LOW;
}

uint16_t Dvc_ShuntMicroohms(const OtherParameters *p)
{
    return p->u16Sys_CS_Res_Num ? (uint32_t)p->u16Sys_CS_Res * 1000u / p->u16Sys_CS_Res_Num : 0;
}

static bool shunt_valid(const OtherParameters *o)
{
    /* PCB 有十个并联位。候选允许 8～10 个额定值一致的分流器，单粒 1～2 mΩ。 */
    return in_range(o->u16Sys_CS_Res, 1, 2) && in_range(o->u16Sys_CS_Res_Num, 8, 10);
}

static unsigned voltage_delay(unsigned ms)
{
    return ms < 1000 ? (ms - 200) / 100 : 7 + ms / 1000;
}

static uint32_t current_code(const OtherParameters *o, unsigned a10, unsigned step_uv)
{
    return (uint32_t)a10 * o->u16Sys_CS_Res * 100u / ((uint32_t)o->u16Sys_CS_Res_Num * step_uv);
}

bool Dvc_EncodeProtection(const BmsParameters *p, DvcProfile *profile)
{
    const OtherParameters *o = &p->OtherElement;
    const DvcParameters *d = &p->DVC;
    if (!shunt_valid(o) ||
        !in_range(d->ov_mv, 1501, D008_NMC ? 4300 : 3800) ||
        !in_range(d->uv_mv, 1500, 4095) ||
        d->uv_release_mv >= d->ov_release_mv || d->ov_release_mv >= d->ov_mv ||
        d->uv_release_mv <= d->uv_mv || !d->ov_release_ms || !d->uv_release_ms ||
        !in_range(d->ov_ms, 200, 8000) || !in_range(d->uv_ms, 200, 8000) ||
        !in_range(d->d1_ms, 8, 2048) || !in_range(d->c1_ms, 8, 2048) ||
        !in_range(d->d2_ms, 4, 1024) || !in_range(d->c2_ms, 4, 1024) ||
        !in_range(o->u16CBC_DelayT, 79, 2560) ||
        o->u16CS_Cur_DSGmax > 1500 || o->u16CS_Cur_CHGmax > 600 ||
        d->d2_a10 > 3000 || d->c2_a10 > 800 || o->u16CBC_Cur_DSG > 6000) return false;
    uint32_t d1 = current_code(o, o->u16CS_Cur_DSGmax, 250);
    uint32_t c1 = current_code(o, o->u16CS_Cur_CHGmax, 250);
    uint32_t d2 = current_code(o, d->d2_a10, 4000);
    uint32_t c2 = current_code(o, d->c2_a10, 4000);
    uint32_t sc = current_code(o, o->u16CBC_Cur_DSG, 10000);
    if (!in_range(d1,1,255) || !in_range(c1,1,255) || !in_range(d2,1,64) ||
        !in_range(c2,1,64) || !in_range(sc,1,63)) return false;
    uint16_t ov = d->ov_mv - 500, uv = d->uv_mv;
    *profile = (DvcProfile){
        {d1,c1,d->d1_ms/8-1,d->c1_ms/8-1,0,0x40|(d2-1),0x40|(c2-1),
         d->d2_ms/4-1,d->c2_ms/4-1,0x40|sc,o->u16CBC_DelayT*10u/781u},
        {ov>>4,(ov<<4)|voltage_delay(d->ov_ms),uv>>4,(uv<<4)|voltage_delay(d->uv_ms)}
    };
    return true;
}

bool Parameters_Valid(const BmsParameters *p)
{
    const OtherParameters *o = &p->OtherElement;
    unsigned series = o->u16Sys_SeriesNum;
    unsigned cell_max = D008_NMC ? 4300 : 3700;
    if (!in_range(series, 4, D008_NMC ? 23 : D008_MAX_CELLS) ||
        !in_range(p->firmware_cells, 4, D008_MAX_CELLS) ||
        !in_range(o->u16Soc_Ah, 1, 10000) || !in_range(o->u16Soc_V_0, 1500, cell_max) ||
        o->u16Soc_V_0 + 100u >= o->u16Soc_V_100 || o->u16Soc_V_100 > cell_max ||
        !in_range(o->u16Balance_OpenVoltage, 1000, 4500) ||
        o->u16Balance_OpenWindow <= o->u16Balance_CloseWindow || o->u16Balance_OpenWindow > 2000 ||
        !in_range(o->u16Sleep_Vlow, 1000, 4499) || o->u16Sleep_VNormal > 4500 ||
        o->u16Sleep_Vlow >= o->u16Sleep_VNormal ||
        !o->u16Sleep_TimeVlow || o->u16Sleep_TimeVlow > o->u16Sleep_TimeNormal)
        return false;
    for (unsigned i = 0; i < KB_NUM; ++i)
        if (!in_range(p->g_u16CalibCoefK[i], 512, 1536) ||
            p->g_i16CalibCoefB[i] < -30000 || p->g_i16CalibCoefB[i] > 30000)
            return false;
    const ProtectLimit *l = p->PRT_E2ROMParas;
    for (unsigned i = 0; i < LIMIT_COUNT; ++i) {
        const uint16_t min[] = {1000,1500,300,series*150u,10,10,400,0,400,0,400,10,0};
        const uint16_t max[] = {cell_max,4800,series*cell_max/10,series*480u,
            50000,50000,1650,1650,1650,1650,1650,4800,100};
        for (unsigned field = 0; field < 4; ++field)
            if (!in_range(classic_protect_word(&l[i], field), min[i], max[i])) return false;
        if (!in_range(l[i].Filter, 1, 50000)) return false;
        if (limit_low(i)) {
            if (l[i].First < l[i].Second || l[i].Second < l[i].Third || l[i].Recover <= l[i].Third)
                return false;
        } else if (l[i].First > l[i].Second || l[i].Second > l[i].Third || l[i].Recover >= l[i].Third)
            return false;
    }
    if (l[UV].Recover >= l[OV].Recover || l[PACK_UV].Recover >= l[PACK_OV].Recover)
        return false;
    bool ended = false;
    for (unsigned i = 0; i < sizeof(p->ProductionInfor.BMS_SerialNumber); ++i) {
        uint8_t c = p->ProductionInfor.BMS_SerialNumber[i];
        if (!c) ended = true;
        else if (ended || c < 32 || c > 126) return false;
    }
    DvcProfile profile;
    return Dvc_EncodeProtection(p, &profile);
}

static unsigned decode_voltage_delay(unsigned code)
{
    return code < 8 ? 200 + code * 100 : (code - 7) * 1000;
}

static uint16_t effective_current(const OtherParameters *o, uint32_t uv)
{
    return (uv * o->u16Sys_CS_Res_Num) / (100u * o->u16Sys_CS_Res);
}

void Dvc_ProtectionWords(const BmsParameters *p, const DvcProfile *actual, uint16_t out[DVC_HW_WORDS])
{
    const DvcParameters *d = &p->DVC;
    const OtherParameters *o = &p->OtherElement;
    const uint16_t requested[DVC_HW_WORDS] = {
        1,0x1124,d->ov_mv,d->ov_ms,d->ov_release_mv,d->ov_release_ms,
        d->uv_mv,d->uv_ms,d->uv_release_mv,d->uv_release_ms,
        o->u16CS_Cur_DSGmax,d->d1_ms,d->d2_a10,d->d2_ms,0,DVC_LOAD_RELEASE_MS,
        o->u16CS_Cur_CHGmax,d->c1_ms,d->c2_a10,d->c2_ms,0,0,o->u16CBC_Cur_DSG,
        (o->u16CBC_DelayT+5u)/10u,DVC_LOAD_RELEASE_MS,
        0,0,0,0,0,0,0,0,0,DVC_HW_ENABLES
    };
    memcpy(out, requested, sizeof(requested));
    if (!actual) return;
    const uint8_t *i = actual->current, *v = actual->voltage;
    out[2] = ((uint16_t)v[0]<<4) + (v[1]>>4) + 500;
    out[3] = decode_voltage_delay(v[1]&15u);
    out[6] = ((uint16_t)v[2]<<4) + (v[3]>>4);
    out[7] = decode_voltage_delay(v[3]&15u);
    out[10] = effective_current(o,i[0]*250u); out[11] = (i[2]+1u)*8u;
    out[12] = effective_current(o,((i[5]&63u)+1u)*4000u); out[13] = (i[7]+1u)*4u;
    out[16] = effective_current(o,i[1]*250u); out[17] = (i[3]+1u)*8u;
    out[18] = effective_current(o,((i[6]&63u)+1u)*4000u); out[19] = (i[8]+1u)*4u;
    out[22] = effective_current(o,(i[9]&63u)*10000u); out[23] = (i[10]*781u+50u)/100u;
    out[34] = (out[2]>500) | ((out[6]!=0)<<1) | ((i[0]!=0)<<2) |
        ((i[5]&0x40)>>3) | ((i[1]!=0)<<4) | ((i[6]&0x40)>>1) | (i[9]&0x40);
}

bool Dvc_SetProtectionWords(BmsParameters *p, const uint16_t in[DVC_HW_WORDS])
{
    uint16_t current[DVC_HW_WORDS];
    Dvc_ProtectionWords(p, 0, current);
    for (unsigned i = 0; i < DVC_HW_WORDS; ++i) {
        if ((i >= 2 && i <= 13) || (i >= 16 && i <= 19) || i == 22 || i == 23) continue;
        if (current[i] != in[i]) return false;
    }
    if (in[23] > 256) return false;
    p->DVC = (DvcParameters){in[2],in[3],in[4],in[5],in[6],in[7],in[8],in[9],
                             in[11],in[12],in[13],in[17],in[18],in[19]};
    p->OtherElement.u16CS_Cur_DSGmax = in[10];
    p->OtherElement.u16CS_Cur_CHGmax = in[16];
    p->OtherElement.u16CBC_Cur_DSG = in[22];
    if (in[23] != current[23]) p->OtherElement.u16CBC_DelayT = in[23]*10u;
    DvcProfile profile;
    return Dvc_EncodeProtection(p, &profile);
}
