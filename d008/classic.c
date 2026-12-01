#include "classic.h"
#include <stddef.h>
#include <string.h>

/* 地址次序独立于编译器填充和 CPU 字节序。 */
static const uint16_t other_offsets[CLASSIC_OTHER_WORDS] = {
    offsetof(OtherParameters, u16Balance_OpenVoltage),
    offsetof(OtherParameters, u16Balance_OpenWindow),
    offsetof(OtherParameters, u16Balance_CloseWindow),
    offsetof(OtherParameters, balance_reserved[0]),
    offsetof(OtherParameters, balance_reserved[1]),
    offsetof(OtherParameters, balance_reserved[2]),
    offsetof(OtherParameters, balance_reserved[3]),
    offsetof(OtherParameters, balance_reserved[4]),
    offsetof(OtherParameters, u16CS_Cur_CHGmax),
    offsetof(OtherParameters, u16CS_Cur_DSGmax),
    offsetof(OtherParameters, u16CBC_DelayT),
    offsetof(OtherParameters, u16CBC_Cur_DSG),
    offsetof(OtherParameters, u16Soc_TableSelect),
    offsetof(OtherParameters, u16Password_Always),
    offsetof(OtherParameters, u16CurLimit_Vdelta),
    offsetof(OtherParameters, u16CurLimit_Cur),
    offsetof(OtherParameters, u16Sleep_VNormal),
    offsetof(OtherParameters, u16Sleep_TimeNormal),
    offsetof(OtherParameters, u16Sleep_Vlow),
    offsetof(OtherParameters, u16Sleep_TimeVlow),
    offsetof(OtherParameters, u16Sleep_VirCur_Chg),
    offsetof(OtherParameters, u16Sleep_VirCur_Dsg),
    offsetof(OtherParameters, u16Sleep_RTC_WakeUpTime),
    offsetof(OtherParameters, u16Sleep_TimeRTC),
    offsetof(OtherParameters, u16Soc_Ah),
    UINT16_MAX,
    offsetof(OtherParameters, u16Soc_V_100),
    offsetof(OtherParameters, u16Soc_V_0),
    offsetof(OtherParameters, u16Sys_SeriesNum),
    offsetof(OtherParameters, u16Sys_CS_Res),
    offsetof(OtherParameters, u16Sys_CS_Res_Num),
    offsetof(OtherParameters, u16Sys_PreChg_Time)
};

uint16_t classic_other_word(const OtherParameters *p, unsigned index)
{
    uint16_t value = 0;
    if (index < CLASSIC_OTHER_WORDS && other_offsets[index] != UINT16_MAX)
        memcpy(&value, (const uint8_t *)p + other_offsets[index], sizeof(value));
    return value;
}

void classic_other_set(OtherParameters *p, unsigned index, uint16_t value)
{
    if (index < CLASSIC_OTHER_WORDS && other_offsets[index] != UINT16_MAX)
        memcpy((uint8_t *)p + other_offsets[index], &value, sizeof(value));
}

uint16_t classic_protect_word(const ProtectLimit *p, unsigned index)
{
    const uint16_t words[] = {p->First, p->Second, p->Third, p->Recover, p->Filter};
    return index < 5 ? words[index] : 0;
}

void classic_protect_set(ProtectLimit *p, unsigned index, uint16_t value)
{
    switch (index) {
    case 0: p->First = value; break;
    case 1: p->Second = value; break;
    case 2: p->Third = value; break;
    case 3: p->Recover = value; break;
    case 4: p->Filter = value; break;
    }
}
