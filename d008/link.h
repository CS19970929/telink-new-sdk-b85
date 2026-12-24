#pragma once
#include <stdint.h>
#include <stdbool.h>
bool update_active(void);
bool update_preparing(void);
void product_radio_init(void); /* SDK/Flash/OTA 基础配置，不开启广播。 */
void product_radio_start(void); /* device_init 返回后无条件开启广播。 */
void product_radio_poll(uint32_t ms);
bool product_radio_reply_pending(void);
bool product_radio_request_pending(void);
bool product_radio_connected(void);
void product_radio_set_advertising(bool enable);
void wired_init(void);
void wired_irq(void);
void wired_poll(uint32_t ms);
bool wired_busy(void);
bool wired_transmitting(void);
bool wired_reply_pending(void);
void wired_pause_frame(void);
uint32_t wired_wakeup(uint32_t sample_tick);
bool wired_prepare_suspend(void);
void wired_cancel_suspend(void);
void wired_stop(void);
