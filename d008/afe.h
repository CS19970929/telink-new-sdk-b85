#pragma once
#include "control.h"

typedef enum { AFE_WAIT, AFE_OK, AFE_ERROR, AFE_UNSAFE, AFE_PARTIAL } AfeResult;
typedef struct {
    uint8_t current[11], voltage[4];
} AfeProfile;
bool afe_read_profile(const Config *c,AfeProfile *out);
AfeResult afe_verify_profile(const Config *c,AfeProfile *out);
void afe_begin(const Config *config,bool recalibrate);
AfeResult afe_setup_step(uint32_t ms);
bool afe_read_fets(uint8_t *fet);
bool afe_confirm_off(uint32_t ms);
AfeResult afe_sample(const Config *config, uint32_t ms, Sample *out);
/* 仅 DVC 反向续流和过流恢复依赖转换/负载证据。 */
typedef struct {
    uint8_t reverse, oc_release;
    bool automatic;
} AfeSafety;
AfeSafety afe_safety(const Sample *sample,uint32_t ms,bool load_removed);
void afe_reset_safety(void);
AfeResult afe_ota_heartbeat(void);
bool afe_current_conversion(void); /* 驱动诊断/测试，应用层不使用。 */
static inline void afe_plan_outputs(Outputs *o,AfeSafety safety)
{
    if (o->force_off) return;
    unsigned cm=(o->normal_allowed&CHARGE) || (safety.reverse&CHARGE)?3u:
        (safety.automatic && (o->user_allowed&CHARGE))?2u:0u;
    unsigned dm=(o->normal_allowed&DISCHARGE) || (safety.reverse&DISCHARGE)?3u:
        (safety.automatic && (o->user_allowed&DISCHARGE))?2u:0u;
    o->drive=(dm<<2)|cm;
    o->reverse_modes=((cm && !(o->normal_allowed&CHARGE))?3u:0u)|
        ((dm && !(o->normal_allowed&DISCHARGE))?12u:0u);
}
bool afe_set_mos(uint8_t drive);
bool afe_set_balance(uint32_t balance,uint32_t ms);
bool afe_outputs(uint8_t drive, uint32_t balance, uint32_t ms);
bool afe_disable_outputs(uint32_t ms);
bool afe_ack(uint8_t flags, uint8_t *remaining);
bool afe_shutdown(void);
