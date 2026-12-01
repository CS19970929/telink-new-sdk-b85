#pragma once
#include "classic.h"
#include "meter.h"

enum { SOC_MAX_CYCLES = UINT16_MAX-1 };

typedef struct __attribute__((aligned(4))) {
    uint64_t remaining_uas, discharge_remainder_uas;
    uint32_t update_id;
    uint16_t capacity_dah, cycles;
} SocRecord;

typedef struct __attribute__((aligned(4))) {
    SocRecord value;
    Meter meter;
    uint64_t omitted_ticks;
    uint32_t terminal_ticks;
    int8_t terminal_seconds;
} SocEstimate;

void Soc_Init(SocEstimate *soc, unsigned capacity_dah);
bool Soc_Restore(SocEstimate *soc, const SocRecord *saved, unsigned capacity_dah);
bool Soc_Valid(const SocRecord *saved);
void Soc_SetPercent(SocEstimate *soc, unsigned percent);
void Soc_SetCycles(SocEstimate *soc, unsigned cycles);
void Soc_Resize(SocEstimate *soc, unsigned capacity_dah);
void Soc_ResetInterval(SocEstimate *soc);
unsigned Soc_Percent(const SocEstimate *soc);
unsigned Soc_Soh(const SocEstimate *soc);
uint16_t Soc_RemainingCentiAh(const SocEstimate *soc);
void Soc_Sample(SocEstimate *soc, const OtherParameters *p, const CellInfoReport *report,
                uint32_t tick, bool valid, bool uv_edge, bool ov_edge);
