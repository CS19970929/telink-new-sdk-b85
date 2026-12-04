#pragma once
#include "product.h"

typedef struct {
    uint32_t elapsed[2], uv_since, last_ms, last_sample_ms;
    uint8_t tracking;
    bool sampled, raw_uv, charging;
} Sleep;

/* s 为真实读回的采样；NULL 表示无新测量，不制造低压或清除已有低压证据。 */
bool sleep_update(Sleep *p,const Config *c,const Sample *s,bool undervoltage,uint32_t ms);
void sleep_reset_rest(Sleep *p);
