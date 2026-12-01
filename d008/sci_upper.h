#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { RTU_PENDING=257, RTU_CAPACITY=256 };
typedef struct __attribute__((aligned(4))) {
    uint32_t opened_ms, fragment_ms;
    uint16_t token, generation;
    uint8_t received, frame[79];
} RtuSession;

/* 完整或预期的字节数。0 表示帧头还未收齐。 */
unsigned rtu_frame_size(const uint8_t *data,unsigned n);
void rtu_reset(RtuSession *s);
uint16_t rtu_crc(const uint8_t *data,unsigned n);
bool rtu_priority(const uint8_t *data,unsigned n);
unsigned rtu_channel(RtuSession *s,const uint8_t *data,unsigned n,uint8_t *reply,uint32_t ms);
