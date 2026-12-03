#pragma once
#include "product.h"

typedef struct {
    uint32_t elapsed[3];
    uint8_t tracking;
} Sleep;

/* 每200 ms调用；读取失败暂停静置计时，已确认欠压不因采样中断而清除。 */
bool sleep_update(Sleep *p,const Config *c,const Sample *s,bool sampled,bool undervoltage);
void sleep_reset_rest(Sleep *p);
