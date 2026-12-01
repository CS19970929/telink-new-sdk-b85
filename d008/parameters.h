#pragma once
#include "classic.h"

#ifndef D008_CELLS
#define D008_CELLS 16
#endif
#ifndef D008_NMC
#define D008_NMC 0
#endif
#ifndef D008_CAPACITY_DAH
#define D008_CAPACITY_DAH 200
#endif

#define D008_BLE_NAME "BT_FD190126F03200046_007"
#define NO_CELL 61001u

enum { OV, UV, PACK_OV, PACK_UV, CHARGE_OC, DISCHARGE_OC, CHARGE_HOT,
       CHARGE_COLD, DISCHARGE_HOT, DISCHARGE_COLD, MOS_HOT, CELL_DELTA, SOC_LOW, LIMIT_COUNT };
enum { NTC_BAT1, NTC_BAT2, NTC_MOS, NTC_COUNT };
enum { CHARGE = 1, DISCHARGE = 2 };
enum { COV = 0x40, CUV = 0x20, OCD = 0x14, OCC = 0x0a, SCD = 1, IWT = 0x80 };
enum { DVC_HW_WORDS = 35, DVC_HW_ENABLES = 0x7f, DVC_LOAD_RELEASE_MS = 1000 };

typedef struct {
    uint16_t ov_mv, ov_ms, ov_release_mv, ov_release_ms;
    uint16_t uv_mv, uv_ms, uv_release_mv, uv_release_ms;
    uint16_t d1_ms, d2_a10, d2_ms, c1_ms, c2_a10, c2_ms;
} DvcParameters;

typedef struct {
    uint8_t current[11], voltage[4];
} DvcProfile;

typedef struct __attribute__((aligned(4))) {
    uint32_t update_id;
    OtherParameters OtherElement;
    ProtectLimit PRT_E2ROMParas[LIMIT_COUNT];
    uint16_t g_u16CalibCoefK[KB_NUM];
    int16_t g_i16CalibCoefB[KB_NUM];
    uint16_t compat[CLASSIC_COMPAT_WORDS], heat[CLASSIC_HEAT_WORDS];
    ProductionInfo ProductionInfor;
    DvcParameters DVC;
    uint16_t firmware_cells;
} BmsParameters;

void Parameters_Defaults(BmsParameters *p);
void Parameters_PackLimits(BmsParameters *p);
bool Parameters_Valid(const BmsParameters *p);
bool limit_low(unsigned group);
uint16_t Dvc_ShuntMicroohms(const OtherParameters *p);
bool Dvc_EncodeProtection(const BmsParameters *p, DvcProfile *profile);
void Dvc_ProtectionWords(const BmsParameters *p, const DvcProfile *actual, uint16_t out[DVC_HW_WORDS]);
bool Dvc_SetProtectionWords(BmsParameters *p, const uint16_t words[DVC_HW_WORDS]);
