#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "app.h"
#include "link.h"

MYFIFO_INIT(blt_rxfifo,64,8);
MYFIFO_INIT(blt_txfifo,40,16);
static volatile bool wake_due;
static uint32_t scheduled;
static volatile uint32_t suspend_wakes, missed_samples, max_sample_ticks;

_attribute_ram_code_ void irq_handler(void)
{
    irq_blt_sdk_handler();
    wired_irq();
}

static void app_wake(int source)
{
    (void)source;
    wake_due=true;
}

static bool sleep_allowed(void)
{
    return !wired_busy() && !App_Busy() && !product_radio_request_pending();
}

static int before_suspend(void)
{
    if (!sleep_allowed() || !wired_prepare_suspend()) return 0;
    uint32_t now=clock_time();
    unsigned guard_us=g_pm_early_wakeup_time_us.min;
    if (guard_us<3000u) guard_us=3000u;
    int32_t guard_ticks=guard_us*(TICKS_PER_MS/1000u);
    if (!sleep_allowed() || (int32_t)(scheduled-now)<=guard_ticks ||
        (int32_t)(bls_pm_getSystemWakeupTick()-now)<=guard_ticks) {
        wired_cancel_suspend();
        return 0;
    }
    return 1;
}

static void sleep_exit(u8 evt,u8 *data,int n)
{
    (void)evt; (void)data; (void)n;
    ++suspend_wakes;
    wired_cancel_suspend();
    rf_set_power_level_index(RF_POWER_P0dBm);
}

static void InitDevice(void)
{
    /* SDK 在 cpu_wakeup_init 内使用 APP 槽配置和 32 kHz RC 时间恢复。 */
    blc_ota_setFirmwareSizeAndBootAddress(124,MULTI_BOOT_ADDR_0x20000);
    blc_pm_select_internal_32k_crystal();
    cpu_wakeup_init();
    gpio_write(GPIO_PC4,1);
    gpio_init(1);
    clock_init(SYS_CLK_16M_Crystal);
    rf_drv_ble_init();
}

static void InitBLE(void)
{
    product_radio_init();
    blc_ll_initPowerManagement_module();
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    bls_pm_registerAppWakeupLowPowerCb(app_wake);
    bls_pm_registerFuncBeforeSuspend(before_suspend);
    bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT,sleep_exit);
}

_attribute_ram_code_ int main(void)
{
    InitDevice();
    InitBLE();
    InitFlashData();
    InitAFE();
    wired_init();
    uint32_t phase=clock_time(), second_phase=phase, last_sample=phase;
    BmsTime time={.last_tick=phase};
    wd_set_interval_ms(2000,TICKS_PER_MS);
    wd_clear();
    wd_start();
    irq_enable();
    wake_due=true;

    for (;;) {
        wd_clear();
        blt_sdk_main_loop();
        uint32_t ms=bms_time(&time,clock_time());
        product_radio_poll(ms);
        wired_poll(ms);
        App_AFE_Init(ms);

        uint32_t now=clock_time();
        ms=bms_time(&time,now);
        uint32_t due=sample_periods(now,&phase);
        if (due) {
            missed_samples+=due-1;
            if (now-last_sample>max_sample_ticks) max_sample_ticks=now-last_sample;
            last_sample=now;
            App_AFEGet(now,ms,due>1);
            if (!SystemStatus.shutting_down) gpio_toggle(D008_RUN_LED_PIN);
        }
        if (phase_periods(now,&second_phase,SECOND_TICKS)) {
            App_CellBalance(ms);
            App_LogRecord(ms);
            App_SleepDeal(ms);
        }
        App_Powerdown(ms);

        bls_pm_setSuspendMask(sleep_allowed() ? (SUSPEND_ADV|SUSPEND_CONN) : SUSPEND_DISABLE);
        uint32_t next=wired_wakeup(phase+SAMPLE_TICKS);
        if (next!=scheduled || wake_due) {
            scheduled=next;
            wake_due=false;
            bls_pm_setAppWakeupLowPower(next,1);
        }
    }
}
