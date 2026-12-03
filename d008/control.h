#pragma once
#include "product.h"

enum { CHARGE = 1, DISCHARGE = 2 };
enum { COV = 0x40, CUV = 0x20, OCD = 0x14, OCC = 0x0a, SCD = 1, IWT = 0x80 };
typedef struct {
    uint16_t latched, alarm[2], pending[3];
    uint32_t since[LIMIT_COUNT][3], load_since, voltage_since[2];
    uint8_t hw_faults, voltage_recovering;
    bool load_seen, balance_hot, balance_even;
    bool temp_seen, temp_bad, temp_fault;
    uint32_t temp_bad_since;
    uint32_t balance_phase_ms, balance_held; /* 两组上次实际选中的通道，用于压差回差。 */
} Control;
typedef struct {
    uint8_t drive, ack, reverse_modes;
    uint32_t balance;
    bool empty_trip, full_trip;
} Outputs;
Outputs control_sample(Control *state, const Config *c, const Sample *s,
                       uint32_t ms, uint8_t allowed,
                       bool load_removed);
uint16_t control_third(const Control *state);
void control_acknowledged(Control *state, uint8_t ack, uint8_t alarms);
void control_soc(Control *state,const Config *c,unsigned percent,uint32_t ms);
void control_sample_interrupted(Control *state);
void control_config_changed(Control *state,const Config *old,const Config *next);
