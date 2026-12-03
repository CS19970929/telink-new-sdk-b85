#pragma once
#include "device.h"
/* A1.3.3 报文类型；锂神使用独立的固定六字节帧。 */
enum { SIF_A133_STARTUP=0x01, SIF_A133_STATUS=0x3a,
       SIF_A133_CELLS=0x3b, SIF_A133_SERIAL=0x3c, SIF_A133_VERSION=0x13,
       SIF_FRAME_MAX=64 };
/* 调用者提供 64 字节，type 是 A1.3.3 的报文标识。 */
unsigned sif_frame(const Device *d,bool lishen,uint8_t type,uint8_t *p);
