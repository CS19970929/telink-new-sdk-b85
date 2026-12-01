#pragma once
#include "parameters.h"

typedef enum { AFE_WAIT, AFE_OK, AFE_ERROR, AFE_UNSAFE, AFE_RESET, AFE_SERIES_MISMATCH } AfeResult;
typedef struct __attribute__((aligned(4))) {
    uint32_t current_tick;
    int32_t raw_ma, zeroed_ma;
    uint16_t cells[D008_MAX_CELLS], temp_x10[NTC_COUNT], min_mv, max_mv;
    uint8_t alarms, fet;
} DvcReading;

void Dvc_Begin(const BmsParameters *parameters, bool recalibrate);
AfeResult Dvc_SetupStep(uint32_t ms);
AfeResult Dvc_Sample(const BmsParameters *parameters, uint32_t ms, DvcReading *reading);
bool Dvc_ReadProfile(const BmsParameters *parameters, DvcProfile *out);
bool Dvc_ReadFets(uint8_t *fet);
bool Dvc_SetOutputs(uint8_t drive, uint32_t balance, uint32_t ms);
bool Dvc_ConfirmOff(uint32_t ms);
bool Dvc_Ack(uint8_t flags, uint8_t *remaining);
bool Dvc_Shutdown(void);
uint8_t Dvc_ReverseDirection(void);
unsigned Dvc_DeadbandMa(void);
