#pragma once
#include "data_deal.h"
#include "fault.h"
#include "log_record.h"

typedef struct {
    uint32_t balance;
    uint8_t drive;
    bool afe_ready, sample_ok, shutting_down;
} BmsStatus;

typedef struct {
    bool afe, storage, series;
} BmsErrors;

extern BmsParameters Parameters;
extern CellInfoReport g_stCellInfoReport;
extern SocEstimate SOC_Enhance_Element;
extern Protection FaultState;
extern BmsStatus SystemStatus;
extern BmsErrors System_ErrFlag;

void InitFlashData(void);
void InitAFE(void);
void App_AFE_Init(uint32_t ms);
void App_AFEGet(uint32_t tick,uint32_t ms,bool missed_cycle);
void App_CellBalance(uint32_t ms);
void App_SleepDeal(uint32_t ms);
void App_LogRecord(uint32_t ms);
void App_Powerdown(uint32_t ms);
bool App_Busy(void);
void App_ReclaimFlash(void);

FlashResult App_ApplyParameters(const BmsParameters *candidate,bool set_cycles,uint16_t cycles,uint32_t ms);
FlashResult App_SetSoc(unsigned percent,uint32_t ms);
FlashResult App_ClearLog(uint32_t ms);
void App_CancelWrite(void);
bool App_Feature(unsigned feature,bool enabled,uint32_t ms);
uint16_t App_FunctionStatus(void);
bool App_ReadDvc(DvcProfile *profile,uint32_t ms);
uint16_t App_DvcStatus(unsigned word);

void App_PrepareOta(uint32_t ms);
void App_FinishOta(void);
SaveStep App_Checkpoint(uint32_t ms);
