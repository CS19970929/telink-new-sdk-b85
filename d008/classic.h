#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    D008_MAX_CELLS = 24, CLASSIC_CELL_WORDS = 32, CLASSIC_TEMP_WORDS = 10,
    CLASSIC_OTHER_WORDS = 32, CLASSIC_COMPAT_WORDS = 86, CLASSIC_HEAT_WORDS = 24,
    CLASSIC_ID_BYTES = 32, CLASSIC_LOG_COUNT = 100, CLASSIC_FAULT_COUNT = 10
};

enum {
    VOLT_AFE1 = 32, VOLT_AFE2, VOLT_VBUS, MDL_ICHG, MDL_IDSG, MDL_TEMP1,
    MDL_TEMP2, MDL_TEMP3, MDL_TEMP4, MDL_TEMP5, MDL_TEMP6, MDL_TEMP_ENV1,
    MDL_TEMP_ENV2, MDL_TEMP_ENV3, MDL_TEMP_MOS1, KB_NUM
};

typedef struct {
    uint16_t u16Balance_OpenVoltage, u16Balance_OpenWindow, u16Balance_CloseWindow;
    uint16_t balance_reserved[5];
    uint16_t u16CS_Cur_CHGmax, u16CS_Cur_DSGmax, u16CBC_DelayT, u16CBC_Cur_DSG;
    uint16_t u16Soc_TableSelect, u16Password_Always, u16CurLimit_Vdelta, u16CurLimit_Cur;
    uint16_t u16Sleep_VNormal, u16Sleep_TimeNormal, u16Sleep_Vlow, u16Sleep_TimeVlow;
    uint16_t u16Sleep_VirCur_Chg, u16Sleep_VirCur_Dsg, u16Sleep_RTC_WakeUpTime, u16Sleep_TimeRTC;
    uint16_t u16Soc_Ah, u16Soc_V_100, u16Soc_V_0; /* 0x2319 的循环次数由 SOC 持有。 */
    uint16_t u16Sys_SeriesNum, u16Sys_CS_Res, u16Sys_CS_Res_Num, u16Sys_PreChg_Time;
} OtherParameters;

typedef struct {
    uint16_t First, Second, Third, Recover, Filter; /* Filter 以 10 ms 为单位。 */
} ProtectLimit;

typedef struct {
    uint8_t BMS_SerialNumber[CLASSIC_ID_BYTES];
} ProductionInfo;

typedef struct __attribute__((aligned(4))) {
    uint16_t u16VCell[CLASSIC_CELL_WORDS];
    uint16_t u16VCellMax, u16VCellMin, u16VCellMaxPosition, u16VCellMinPosition;
    uint16_t u16VCellDelta, u16VCellTotle;
    uint16_t u16Temperature[CLASSIC_TEMP_WORDS], u16TempMax, u16TempMin;
    uint16_t u16Ichg, u16IDischg;
    int32_t raw_ma, calibrated_ma, ma; /* 正放负充。calibrated_ma 保留死区前的值。 */
    uint32_t sum_mv;
    uint8_t alarms, fet;
} CellInfoReport;

uint16_t classic_other_word(const OtherParameters *p, unsigned index);
void classic_other_set(OtherParameters *p, unsigned index, uint16_t value);
uint16_t classic_protect_word(const ProtectLimit *p, unsigned index);
void classic_protect_set(ProtectLimit *p, unsigned index, uint16_t value);
