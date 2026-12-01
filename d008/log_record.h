#pragma once
#include "flash_store.h"

enum {
    LOG_START=1, LOG_SLEEP, LOG_BALANCE, LOG_HEAT, LOG_COOL,
    LOG_CELL_OV, LOG_PACK_OV, LOG_CHARGE_OC, LOG_CELL_UV, LOG_PACK_UV, LOG_DISCHARGE_OC,
    LOG_CHARGE_COLD, LOG_DISCHARGE_COLD, LOG_CHARGE_HOT, LOG_DISCHARGE_HOT, LOG_CELL_DELTA,
    LOG_CBC, LOG_AFE1, LOG_AFE2, LOG_FLASH
};

void Log_Restore(const LogImage *log);
void Log_Advance(uint32_t ms);
void Log_Event(unsigned id,uint32_t ms);
void Log_Image(LogImage *out);
void Log_Clear(uint32_t update_id);
uint16_t Log_Word(unsigned newest);
void FaultRecord_Clear(void);
void FaultRecord_Edge(unsigned level,uint16_t rising);
uint8_t FaultRecord_Recent(unsigned level,unsigned newest);
