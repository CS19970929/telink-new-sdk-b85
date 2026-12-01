#pragma once
#include <stdint.h>
enum { GPIO_PD7, GPIO_PC4, GPIO_PB1, D008_RUN_LED_PIN };
void gpio_write(unsigned pin,unsigned value);
unsigned gpio_read(unsigned pin);
