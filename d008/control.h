#pragma once
#include "product.h"

enum { CHARGE = 1, DISCHARGE = 2 };
enum { COV = 0x40, CUV = 0x20, OCD = 0x14, OCC = 0x0a, SCD = 1, IWT = 0x80 };
typedef struct {
    uint16_t latched, alarm[2], pending[3];
    uint32_t since[LIMIT_COUNT][3], voltage_since[2];
    uint8_t hw_faults, voltage_recovering;
    bool balance_hot;
    uint32_t balance;
} Control;
typedef struct {
    uint8_t normal_allowed, user_allowed, ack;
    bool force_off;
    /* 以下驱动字段由 AFE 适配器生成/确认，不由保护算法编码。 */
    uint8_t drive, reverse_modes;
    uint32_t balance;
    bool empty_trip, full_trip;
} Outputs;
Outputs control_sample(Control *state, const Config *c, const Sample *s,
                       uint32_t ms, uint8_t allowed, uint8_t oc_release);
uint16_t control_third(const Control *state);
void control_acknowledged(Control *state, uint8_t ack, uint8_t alarms);
void control_soc(Control *state,const Config *c,unsigned percent,uint32_t ms);
void control_gap(Control *state);
