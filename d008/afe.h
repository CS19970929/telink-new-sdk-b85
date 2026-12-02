#pragma once
#include "product.h"

typedef enum { AFE_WAIT, AFE_OK, AFE_ERROR, AFE_UNSAFE, AFE_PARTIAL } AfeResult;
typedef struct {
    uint8_t current[11], voltage[4];
} AfeProfile;
bool afe_read_profile(const Config *c,AfeProfile *out);
void afe_begin(const Config *config,bool recalibrate);
AfeResult afe_setup_step(uint32_t ms);
bool afe_setup_safe(void);
bool afe_read_fets(uint8_t *fet);
bool afe_confirm_off(uint32_t ms);
AfeResult afe_sample(const Config *config, uint32_t ms, Sample *out);
bool afe_outputs(uint8_t drive, uint32_t balance, uint32_t ms);
bool afe_disable_outputs(uint32_t ms);
bool afe_ack(uint8_t flags, uint8_t *remaining);
bool afe_shutdown(void);
void afe_sample_gap(void);
bool afe_apply_outputs(uint8_t drive,uint32_t balance,uint8_t ack,Sample *sample,uint32_t ms,bool verify);
