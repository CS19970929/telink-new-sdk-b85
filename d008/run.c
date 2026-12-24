#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "device.h"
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
static void app_wake(int source) {(void)source; wake_due=true;}
static bool sleep_allowed(void)
{
    return !wired_busy() && !device_busy() && !product_radio_request_pending();
}

static bool guard_allows(uint32_t deadline,uint32_t now)
{
    unsigned guard_us=g_pm_early_wakeup_time_us.min;
    if (guard_us<3000u) guard_us=3000u;
    int32_t guard_ticks=guard_us*(TICKS_PER_MS/1000u);
    return (int32_t)(deadline-now)>guard_ticks;
}
static int before_suspend(void)
{
    if (!sleep_allowed() || !wired_prepare_suspend()) return 0;
    uint32_t now=clock_time();
    if (!sleep_allowed() || !guard_allows(scheduled,now) ||
        !guard_allows(bls_pm_getSystemWakeupTick(),now)) {
        wired_cancel_suspend();
        return 0;
    }
    return 1;
}
static void idle_suspend(uint32_t next)
{
    if (!device_idle() || blc_ll_getCurrentState()!=BLS_LINK_STATE_IDLE) return;
    if (!sleep_allowed() || !wired_prepare_suspend()) return;
    if (!guard_allows(next,clock_time())) {
        wired_cancel_suspend();
        return;
    }
    /* 关闭广播后状态为 IDLE，SDK 不再接管休眠，需手工 Suspend。 */
    cpu_sleep_wakeup(SUSPEND_MODE, PM_WAKEUP_PAD|PM_WAKEUP_TIMER, next);
    rf_drv_ble_init();
    rf_set_power_level_index(RF_POWER_P0dBm);
    ++suspend_wakes;
    wired_cancel_suspend();
}
static void sleep_exit(u8 evt,u8 *data,int n)
{
    (void)evt; (void)data; (void)n;
    ++suspend_wakes;
    wired_cancel_suspend();
    rf_set_power_level_index(RF_POWER_P0dBm);
}

_attribute_ram_code_ int main(void)
{
    /* SDK 要求在 cpu_wakeup_init 前设定 OTA 槽。 */
    blc_ota_setFirmwareSizeAndBootAddress(D008_OTA_MAX_KIB,MULTI_BOOT_ADDR_0x20000);
    blc_pm_select_internal_32k_crystal(); cpu_wakeup_init();
    gpio_write(GPIO_PC4,1); gpio_init(1); clock_init(SYS_CLK_16M_Crystal);
    rf_drv_ble_init(); product_radio_init();
    blc_ll_initPowerManagement_module(); bls_pm_setSuspendMask(SUSPEND_DISABLE);
    bls_pm_registerAppWakeupLowPowerCb(app_wake);
    bls_pm_registerFuncBeforeSuspend(before_suspend);
    bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT,sleep_exit);
    /* SDK/Flash 基础环境已就绪，但广播尚未开启。AFE 在 device_init 内同步完成。 */
    device_init();
    wired_init();
    product_radio_start();
    uint32_t phase=clock_time(), last=phase, last_sample=phase, ms=0, fraction=0;
    wd_set_interval_ms(2000,TICKS_PER_MS); wd_clear(); wd_start();
    irq_enable(); wake_due=true;
    for (;;) {
        wd_clear(); blt_sdk_main_loop();
        uint32_t now=clock_time(), elapsed=now-last;
        last=now; ms+=elapsed/TICKS_PER_MS; fraction+=elapsed%TICKS_PER_MS;
        if (fraction>=TICKS_PER_MS) {fraction-=TICKS_PER_MS; ++ms;}
        uint32_t due=sample_periods(now,&phase);
        if (due) {
            missed_samples+=due-1;
            if (now-last_sample>max_sample_ticks) max_sample_ticks=now-last_sample;
            last_sample=now;
            device_measure(ms);
        }
        if (!device_service(ms)) continue;
        if (device_idle()) gpio_write(D008_RUN_LED_PIN,0);
        else if (due) gpio_toggle(D008_RUN_LED_PIN);
        wired_poll(ms); product_radio_poll(ms);
        bls_pm_setSuspendMask(sleep_allowed()?(SUSPEND_ADV|SUSPEND_CONN):SUSPEND_DISABLE);
        uint32_t next=wired_wakeup(phase+SAMPLE_TICKS);
        if (next!=scheduled || wake_due) {
            scheduled=next; wake_due=false; bls_pm_setAppWakeupLowPower(next,1);
        }
        idle_suspend(next);
    }
}
