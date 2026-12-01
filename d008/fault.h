#pragma once
#include "parameters.h"

#define FAULT_BIT(group) (1u << (group))
#define UNDERVOLTAGE (FAULT_BIT(UV)|FAULT_BIT(PACK_UV))
#define OVERVOLTAGE (FAULT_BIT(OV)|FAULT_BIT(PACK_OV))

typedef struct __attribute__((aligned(4))) {
    uint32_t since[LIMIT_COUNT][3], load_since, occ_since, voltage_since[2];
    uint16_t active[3], pending[3];
    uint8_t hardware, voltage_recovering;
    bool load_tracking, occ_tracking;
} Protection;

void Protection_Gap(Protection *state);
void Protection_Update(Protection *state, const BmsParameters *p, const CellInfoReport *report, uint32_t ms);
void Protection_SOC(Protection *state, const BmsParameters *p, unsigned percent, uint32_t ms);
uint8_t Protection_Ack(Protection *state, const BmsParameters *p, const CellInfoReport *report,
                       uint16_t raw_min_mv, uint16_t raw_max_mv, uint32_t ms,
                       uint8_t reverse_direction, bool load_removed);
void Protection_Acknowledged(Protection *state, uint8_t requested, uint8_t alarm_readback);
uint16_t Protection_Third(const Protection *state);
uint16_t Protection_WireBits(uint16_t active);
uint8_t Protection_Drive(const Protection *state, bool enabled, uint8_t reverse_direction, uint8_t previous_drive);
bool Balance_Allowed(const Protection *state, const CellInfoReport *report, uint8_t drive);
uint32_t Balance_Select(const OtherParameters *p, const CellInfoReport *report, uint32_t previous,
                        uint8_t *first);
