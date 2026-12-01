#include "data_deal.h"

static uint16_t bounded_word(int32_t value)
{
    if (value < 0) return 0;
    if (value > UINT16_MAX) return UINT16_MAX;
    return value;
}

static int32_t gain(int32_t value, uint16_t k)
{
    int32_t scaled = value * k;
    /* 与 A002 的有符号右移一致，负数向下取整。 */
    return scaled >= 0 ? scaled / 1024 : (scaled - 1023) / 1024;
}

static void DataLoad_CellVolt(CellInfoReport *r, const BmsParameters *p, const DvcReading *d)
{
    unsigned count = p->OtherElement.u16Sys_SeriesNum;
    for (unsigned i=0; i<count; ++i) {
        int32_t cell = gain(d->cells[i], p->g_u16CalibCoefK[VOLT_AFE1]) + p->g_i16CalibCoefB[VOLT_AFE1];
        r->u16VCell[i] = bounded_word(gain(cell, p->g_u16CalibCoefK[i]) + p->g_i16CalibCoefB[i]);
    }
    for (unsigned i=count; i<CLASSIC_CELL_WORDS; ++i) r->u16VCell[i] = NO_CELL;
}

static void DataLoad_CellVoltMaxMinFind(CellInfoReport *r, const BmsParameters *p)
{
    unsigned count = p->OtherElement.u16Sys_SeriesNum;
    r->u16VCellMax = r->u16VCellMin = r->u16VCell[0];
    r->u16VCellMaxPosition = r->u16VCellMinPosition = 1;
    uint32_t sum_mv = r->u16VCell[0];
    for (unsigned i=1; i<count; ++i) {
        uint16_t mv = r->u16VCell[i];
        if (mv > r->u16VCellMax) {r->u16VCellMax = mv; r->u16VCellMaxPosition = i+1;}
        if (mv < r->u16VCellMin) {r->u16VCellMin = mv; r->u16VCellMinPosition = i+1;}
        sum_mv += mv;
    }
    int32_t adjusted = (int64_t)sum_mv * p->g_u16CalibCoefK[VOLT_VBUS] / 1024 + p->g_i16CalibCoefB[VOLT_VBUS]*1000l;
    r->sum_mv = adjusted > 0 ? (uint32_t)adjusted : 0;
    r->u16VCellTotle = bounded_word(r->sum_mv / 10u);
    r->u16VCellDelta = r->u16VCellMax - r->u16VCellMin;
}

static void DataLoad_Temperature(CellInfoReport *r, const BmsParameters *p, const DvcReading *d)
{
    const unsigned slots[NTC_COUNT] = {0, 1, 9};
    const unsigned kb[NTC_COUNT] = {MDL_TEMP1, MDL_TEMP2, MDL_TEMP_MOS1};
    for (unsigned i=0; i<NTC_COUNT; ++i) {
        unsigned index = kb[i];
        /* 原 B 为 Q10 ℃，报告单位为 0.1 ℃ 加 400。 */
        int32_t temp = ((int32_t)d->temp_x10[i]-400)*p->g_u16CalibCoefK[index] +
                       10l*p->g_i16CalibCoefB[index];
        r->u16Temperature[slots[i]] = bounded_word(400 + (temp>=0 ? temp/1024 : (temp-1023)/1024));
    }
}

static void DataLoad_TemperatureMaxMinFind(CellInfoReport *r)
{
    uint16_t t1 = r->u16Temperature[0], t2 = r->u16Temperature[1];
    r->u16TempMax = t1 > t2 ? t1 : t2;
    r->u16TempMin = t1 < t2 ? t1 : t2;
}

static void DataLoad_Current(CellInfoReport *r, const BmsParameters *p,
                             const DvcReading *d, unsigned deadband_ma)
{
    bool charge = d->zeroed_ma < 0;
    unsigned kb = charge ? MDL_ICHG : MDL_IDSG;
    int32_t ma = charge ? -d->zeroed_ma : d->zeroed_ma;
    /* A002 的 B 为 Q10 A，保留 2 A 以下不叠加 B 的条件。 */
    int64_t calibrated = (int64_t)ma * p->g_u16CalibCoefK[kb];
    if (ma > 2000) calibrated += p->g_i16CalibCoefB[kb]*1000l;
    calibrated = calibrated > 0 ? calibrated/1024 : 0;
    r->raw_ma = d->raw_ma;
    r->calibrated_ma = charge ? -calibrated : calibrated;
    r->ma = (unsigned)calibrated < deadband_ma ? 0 : r->calibrated_ma;
    r->u16Ichg = r->ma < 0 ? bounded_word(-r->ma / 100) : 0;
    r->u16IDischg = r->ma > 0 ? bounded_word(r->ma / 100) : 0;
}

void DataLoad(CellInfoReport *report, const BmsParameters *p, const DvcReading *d, unsigned deadband_ma)
{
    DataLoad_CellVolt(report, p, d);
    DataLoad_CellVoltMaxMinFind(report, p);
    DataLoad_Temperature(report, p, d);
    DataLoad_TemperatureMaxMinFind(report);
    DataLoad_Current(report, p, d, deadband_ma);
    report->alarms = d->alarms;
    report->fet = d->fet;
}

bool DataLoad_Sane(const CellInfoReport *r)
{
    return r->u16VCellMin >= 500 && r->u16VCellMax <= 5000 &&
           r->sum_mv >= 2000u && r->sum_mv <= 100000u &&
           r->u16TempMax <= 1650 && r->u16Temperature[9] <= 1650;
}
