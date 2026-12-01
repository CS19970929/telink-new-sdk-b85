#pragma once
#include "store.h"
#include "afe.h"
#include "history.h"
typedef struct {
    Config config;
    Soc soc;
    Control control;
    Outputs outputs;
    Sample sample;
    AfeProfile hw_profile;
    bool valid, configured, afe_fault, storage_fault, hw_applied;
    uint8_t allowed, hw_error;
    uint32_t sample_tick_32k;
} Device;
extern Device device;
void device_init(void);
bool device_service(uint32_t ms);
void device_measure(uint32_t tick,uint32_t ms);
typedef enum { OTA_PREPARE_BLOCKED, OTA_PREPARE_READY, OTA_PREPARE_WAIT } OtaPrepare;
OtaPrepare device_prepare_ota(void);
void device_release_ota(void);
SaveStep device_checkpoint(bool *soc_saved);
typedef enum { WRITE_FAILED, WRITE_DEFERRED, WRITE_DONE } WriteResult;
WriteResult device_set_cycle(unsigned cycles);
WriteResult device_set_soc(unsigned percent,uint32_t ms);
enum {
    RESET_SW=1, RESET_HW, RESET_BUSINESS, RESET_BALANCE, RESET_ENDPOINTS,
    RESET_CALIBRATION, RESET_SOC, RESET_CYCLE, RESET_LOG, RESET_FACTORY=0xfac7
};
WriteResult device_restore(unsigned group,uint32_t ms);
WriteResult device_set_config(const Config *candidate);
bool device_refresh_hw(void);
bool device_request_shutdown(uint32_t ms);
bool device_busy(void);
bool device_powering_down(void);
uint16_t device_mos_status(void);
