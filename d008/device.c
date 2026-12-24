#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "device.h"
#include "link.h"
#include "afe.h"
#include "history.h"
#include "sleep.h"
#include "dvc_bus.h"
#include "update_policy.h"
#include <string.h>

Device device;
static enum { SAMPLING, RECONFIGURING, QUIET, SHUTDOWN_SAVE, SHUTDOWN } mode;
static bool init_storage_pending, defaults_pending, config_committed;
static bool failing, config_holding, ota_holding;
static uint32_t config_hold_ms;
static uint32_t fail_ms, quiet_ms;
static Sleep sleep_state;
static uint32_t service_ms, command_shutdown_ms;
#if D008_IDLE_ADV_OFF_MS > 0
enum { IDLE_DRIVE_BOTH_ON = 0x0f };
static uint32_t idle_since_ms;
static bool idle_tracking, idle_advertising_off;
#endif
/* 仅实际写入后检查备用空间，避免启动空闲时预擦除。 */
static uint8_t space_pending;
enum { CONFIG_HOLD_MS=1200 };
enum { CONFIG_RETRY_MS=5000, STORAGE_ATTEMPTS=3 };
static unsigned config_attempts, soc_attempts, shutdown_errors;
static uint32_t config_retry_ms;
static bool command_shutdown_pending, shutdown_bus, shutdown_soc_saved;
static void powerdown(uint32_t ms);
static void silence(uint32_t ms);
static void save_initial_config(uint32_t ms);
static uint32_t shutdown_ms, shutdown_attempt_ms;
enum { SHUTDOWN_SAVE_MS=1800, SHUTDOWN_RETRY_MS=20, SHUTDOWN_FLASH_MARGIN_MS=700 };
enum { COMMAND_REPLY_MS = 500, SOC_REESTIMATE_REST_MS=5000,
       SOC_SAVE_RETRY_MS=5000, QUIET_RECOVERY_RETRY_MS=5000, SHUTDOWN_FAIL_RETRY_MS=1000,
       SOC_SAVE_STEP_PERCENT=1, SOC_STATE_CONFIRM_MS=5000, LOG_FLUSH_MS=500 };
static bool soc_save_pending;
static uint32_t soc_retry_ms, soc_rest_ms, log_flush_ms;
static bool soc_resting;
static bool soc_track_valid;
static uint8_t soc_saved_percent, soc_saved_endpoint;
static uint16_t soc_saved_alarm0, soc_saved_alarm1, soc_saved_third;
static uint8_t soc_activity_state, soc_activity_pending;
static uint32_t soc_activity_ms;
enum { SOC_ACTIVITY_UNKNOWN, SOC_ACTIVITY_REST, SOC_ACTIVITY_CHARGE, SOC_ACTIVITY_DISCHARGE };
static const uint32_t soc_update_id=D008_SOC_UPDATE_ID, cycle_update_id=D008_CYCLE_UPDATE_ID;
typedef char SocPolicy[(D008_SOC_UPDATE_PERCENT<=101u && D008_CYCLE_UPDATE_COUNT<UINT16_MAX) ? 1 : -1];

static bool ota_in_progress(void)
{
    return ota_holding || update_preparing() || update_active();
}

static void invalidate_sampling(void)
{
    device.valid = device.hw_applied = false;
    config_holding = false;
    soc_resting = false;
    control_sample_interrupted(&device.control);
}

static void begin_recovery(void)
{
    invalidate_sampling();
    mode = RECONFIGURING;
    afe_recovery_begin(&device.config);
}

static void afe_ready(void)
{
    mode = SAMPLING;
    device.hw_applied = true;
    device.hw_error = 0;
    failing = false;
}

/* 装配和硬件保护变化才要求重新配置 AFE。 */
static bool hardware_changed(const Config *a, const Config *b)
{
    return a->cells != b->cells || a->nmc != b->nmc ||
        memcmp(&a->hw_ov_mv, &b->hw_ov_mv,
               (const uint8_t *)&a->balance_on - (const uint8_t *)&a->hw_ov_mv) != 0;
}

static void restore_soc(void)
{
    SocSnapshot saved;
    if (store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID)
        (void)soc_restore(&device.soc,&device.config,&saved);
}

static void restore_runtime_storage(void)
{
    Device *d=&device;
    soc_track_valid=false;
    if (d->configured && !d->soc.initialized) restore_soc();
    StoreResult log=store_open_log();
    d->storage_fault|=(d->configured && !store_available(SOC_DATA)) || log==STORE_IO_ERROR;
    if (d->configured) history_note(HISTORY_POWER_ON,0);
}

/* 读取失败不覆盖正在使用的可信 RAM 配置，也不把 I/O 错误当作空白区。 */
static bool load_config(void)
{
    unsigned previous_capacity = device.config.capacity_dah;
    unsigned previous_full = device.config.full_mv;
    unsigned previous_empty = device.config.empty_mv;
    Config defaults, selected;
    config_defaults(&defaults, D008_CELLS, D008_NMC);
    StoreResult state = store_open_config(&selected);

    if (state == STORE_IO_ERROR) {
        device.storage_fault = true;
        if (device.configured)
            return false;
    }
    if (state != STORE_VALID)
        selected = defaults;

    /* 旧出厂代号忽略；已提交的 Build ID 回执必须跨普通升级保留。 */
    if (selected.reserved != CONFIG_BUILD_RECEIPT_TAG)
        selected.reserved = 0;
    Config updated = selected;
    defaults_pending = D008_REFRESH_DEFAULTS && !D008_BUILD_DIRTY &&
        config_apply_defaults(&updated, &defaults, D008_BUILD_ID);
    bool changed = defaults_pending;
    changed |= config_apply_updates(&updated);
    if (changed && config_valid(&updated)) {
        selected = updated;
    } else if (changed) {
        changed = defaults_pending = false;
        device.storage_fault = true;
    }
    if (!config_valid(&selected)) {
        selected = defaults;
        changed = true;
        device.storage_fault = true;
    }

    device.config = selected;
    if (device.soc.initialized) {
        if (previous_capacity != device.config.capacity_dah) {
            soc_resize(&device.soc, previous_capacity, device.config.capacity_dah);
            soc_save_pending = true;
        }
        if (previous_full != device.config.full_mv || previous_empty != device.config.empty_mv)
            soc_reset_endpoint(&device.soc);
    }

    /* 可信 RAM 配置与 Flash 持久化独立。 */
    device.configured = config_valid(&device.config);
    config_committed = state == STORE_VALID && !changed && device.configured;
    init_storage_pending = !config_committed && device.configured;
    return state != STORE_IO_ERROR;
}

void device_init(void)
{
    load_config();
    device.allowed = device.configured ? CHARGE | DISCHARGE : 0;

    gpio_write(GPIO_PD7, 1);
    dvc_bus_init();

    /* BLE 未广播：正常上电一次完成 AFE 配置和实际保护回读。 */
    if (device.configured && afe_init(&device.config, &device.hw_profile)) {
        afe_ready();
        if (init_storage_pending && store_available(CONFIG_DATA))
            save_initial_config(0);
    } else {
        device.hw_error = 4;
        silence(0);
    }

    restore_runtime_storage();
    /* 无论 AFE 或业务 Flash 是否成功，main 都继续启动通信及 OTA。 */
    if (init_storage_pending)
        config_retry_ms = 0;
}

static bool storage_erase_allowed(void)
{
    return !device.sample.ma && blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN;
}

static void remember_soc_state(const Soc *p)
{
    soc_track_valid=true;
    soc_saved_percent=(uint8_t)soc_percent(p,&device.config);
    soc_saved_endpoint=p->endpoint;
    soc_saved_alarm0=device.control.alarm[0];
    soc_saved_alarm1=device.control.alarm[1];
    soc_saved_third=control_third(&device.control);
}

static uint8_t soc_activity(const Sample *s)
{
    if (s->ma<0) return SOC_ACTIVITY_CHARGE;
    if (s->ma>0) return SOC_ACTIVITY_DISCHARGE;
    return SOC_ACTIVITY_REST;
}

/* 关键事件和每 1% 变化触发待保存；实际写入由安全窗口中的 service_soc 执行。 */
static void track_soc_save(uint32_t ms,bool sampled)
{
    if (!sampled || !device.configured || !device.soc.initialized) return;
    uint8_t activity=soc_activity(&device.sample);
    if (!soc_track_valid) {
        remember_soc_state(&device.soc);
        soc_activity_state=soc_activity_pending=activity;
        soc_activity_ms=ms;
        return;
    }
    if (soc_activity_state==SOC_ACTIVITY_UNKNOWN) {
        soc_activity_state=soc_activity_pending=activity;
        soc_activity_ms=ms;
    }
    unsigned percent=soc_percent(&device.soc,&device.config);
    int delta=(int)percent-(int)soc_saved_percent;
    if (delta<0) delta=-delta;
    if ((unsigned)delta>=SOC_SAVE_STEP_PERCENT ||
        device.soc.endpoint!=soc_saved_endpoint ||
        device.control.alarm[0]!=soc_saved_alarm0 ||
        device.control.alarm[1]!=soc_saved_alarm1 ||
        control_third(&device.control)!=soc_saved_third)
        soc_save_pending=true;
    if (activity!=soc_activity_pending) {
        soc_activity_pending=activity;
        soc_activity_ms=ms;
    }
    if (soc_activity_pending!=soc_activity_state &&
        ms-soc_activity_ms>=SOC_STATE_CONFIRM_MS) {
        soc_activity_state=soc_activity_pending;
        soc_save_pending=true;
    }
}

static WriteResult save_soc(const Soc *candidate,bool allow_erase)
{
    store_deferred=false;
    if (!candidate->initialized || !device.configured) return WRITE_FAILED;
    /* 写入结果不明时重扫索引，绝不能用旧快照覆盖运行中的 RAM 电量。 */
    if (!store_available(SOC_DATA) &&
        store_open(SOC_DATA,NULL,sizeof(SocSnapshot))==STORE_IO_ERROR) {
        device.storage_fault=true;
        return WRITE_FAILED;
    }
    if (!store_available(SOC_DATA)) return WRITE_FAILED;
    SocSnapshot s=soc_snapshot(candidate,&device.config);
    if (!store_append_ex(SOC_DATA,&s,sizeof(s),allow_erase)) {
        if (!store_deferred) device.storage_fault=true;
        return store_deferred?WRITE_DEFERRED:WRITE_FAILED;
    }
    soc_save_pending=false;
    if (store_wrote) space_pending|=1u<<SOC_DATA;
    remember_soc_state(candidate);
    return WRITE_DONE;
}

SaveStep device_checkpoint(bool *soc_saved)
{
    if (update_active()) return SAVE_ERROR;
    /* 装配默认刷新尚未提交时保留旧业务快照，OTA 仍可继续。 */
    if (defaults_pending && !config_committed && ota_holding)
        return SAVE_DONE; /* 保留尚未确认的新装配对应旧快照的升级合同。 */
    if (!device.configured || !device.soc.initialized || (defaults_pending && !config_committed))
        *soc_saved=true;
    bool soc_wait=false;
    if (!*soc_saved) {
        WriteResult result=save_soc(&device.soc,true);
        if (result==WRITE_DEFERRED) soc_wait=true;
        else {
            *soc_saved=true; /* 本轮 SOC 完成或明确失败，不阻塞独立日志。 */
            if (result==WRITE_FAILED) device.storage_fault=true;
            return SAVE_MORE;
        }
    }
    SaveStep result=history_flush();
    if (result==SAVE_ERROR) device.storage_fault=true;
    return soc_wait && result==SAVE_DONE?SAVE_WAIT:result;
}

WriteResult device_set_soc(unsigned percent,uint32_t ms)
{
    if (percent>100 || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_in_progress())
        return WRITE_FAILED;
    Soc candidate=device.soc;
    soc_manual(&candidate,&device.config,percent,ms);
    WriteResult result=save_soc(&candidate,true);
    if (result==WRITE_DONE) device.soc=candidate;
    return result;
}

WriteResult device_set_cycle(unsigned cycles)
{
    if (cycles>=UINT16_MAX || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_in_progress()) return WRITE_FAILED;
    Soc candidate=device.soc;
    soc_set_cycles(&candidate,&device.config,cycles);
    WriteResult result=save_soc(&candidate,true);
    if (result==WRITE_DONE) device.soc=candidate;
    return result;
}

static void service_soc(uint32_t ms)
{
    Soc candidate=device.soc;
    if (!candidate.initialized) return;
    bool updated=soc_save_pending;
    if (candidate.soc_id<soc_update_id &&
        (D008_SOC_UPDATE_PERCENT<=100u || (soc_resting &&
         ms-soc_rest_ms>=SOC_REESTIMATE_REST_MS && soc_ocv_valid(&device.sample)))) {
        unsigned estimate=D008_SOC_UPDATE_PERCENT<=100u?D008_SOC_UPDATE_PERCENT:
            soc_estimate(&device.config,&device.sample);
        soc_manual(&candidate,&device.config,estimate,ms);
        candidate.soc_id=D008_SOC_UPDATE_ID;
        updated=true;
    }
    if (candidate.cycle_id<cycle_update_id) {
        soc_set_cycles(&candidate,&device.config,D008_CYCLE_UPDATE_COUNT);
        candidate.cycle_id=D008_CYCLE_UPDATE_ID;
        updated=true;
    }
    if (updated) {
        WriteResult result=save_soc(&candidate,storage_erase_allowed());
        if (result==WRITE_DONE) {device.soc=candidate;soc_attempts=0;}
        else if (result==WRITE_FAILED) ++soc_attempts;
    }
}

static void silence(uint32_t ms)
{
    /* 随后完全停止 I²C 访问，连诊断和读请求也不得喂到硬件 WDT。 */
    (void)afe_disable_outputs(ms);
    device.valid=device.hw_applied=false; device.afe_fault=true;
    config_holding=false;
    device.outputs=(Outputs){0};
    control_sample_interrupted(&device.control);
    mode=QUIET; quiet_ms=ms; failing=false;
}

static bool revoke_outputs(uint8_t allowed,uint32_t ms)
{
    uint8_t keep=((allowed&CHARGE)?0x03u:0u) | ((allowed&DISCHARGE)?0x0cu:0u);
    uint8_t drive=device.outputs.drive & keep & ~device.outputs.reverse_modes;
    if (!afe_outputs(drive,0,ms) || !afe_read_fets(&device.sample.fet) ||
        (!(drive&2u) && (device.sample.fet&CHARGE)) ||
        (!(drive&8u) && (device.sample.fet&DISCHARGE))) {
        silence(ms);
        return false;
    }
    device.outputs.drive=drive;
    device.outputs.reverse_modes=0;
    device.outputs.balance=0;
    return true;
}

bool device_refresh_hw(void)
{
    if (mode!=SAMPLING || !device.configured || !device.hw_applied || update_active()) return false;
    if (afe_read_profile(&device.config,&device.hw_profile)) return true;
    /* 普通读失败只返回读取错误；实际寄存器已确认偏离才进入安全恢复。 */
    if (afe_error_reason==AFE_SETUP_ERR_PROFILE_MISMATCH) {
        device.hw_error=4;
        silence(service_ms);
    }
    return false;
}

bool device_busy(void)
{
    return command_shutdown_pending || config_holding || ota_in_progress() ||
        mode==RECONFIGURING || mode>=SHUTDOWN_SAVE;
}

#if D008_IDLE_ADV_OFF_MS > 0
static bool idle_eligible(void)
{
    return mode==SAMPLING && device.configured && device.valid &&
        !device.afe_fault && !device.control.temp_fault &&
        device.sample.ma==0 && !device.sample.charger && !device.sample.alarms &&
        control_third(&device.control)==0 &&
        device.outputs.drive==IDLE_DRIVE_BOTH_ON && !device.outputs.reverse_modes &&
        (device.sample.fet&(CHARGE|DISCHARGE))==(CHARGE|DISCHARGE) &&
        gpio_read(GPIO_PB1)!=0 && !product_radio_connected() &&
        !wired_busy() && !device_busy();
}

/* 空闲省电只关闭广播，采样、AFE 保护、MOS 和 SOC 周期保持不变。 */
static void service_idle(uint32_t ms)
{
    if (mode>=SHUTDOWN_SAVE) return;
    if (!idle_eligible()) {
        idle_tracking=false;
        if (idle_advertising_off) {
            idle_advertising_off=false;
            product_radio_set_advertising(true);
        }
        return;
    }
    if (!idle_tracking) {
        idle_tracking=true;
        idle_since_ms=ms;
    } else if (!idle_advertising_off &&
               ms-idle_since_ms>=D008_IDLE_ADV_OFF_MS) {
        idle_advertising_off=true;
        product_radio_set_advertising(false);
    }
}
#endif

bool device_idle(void)
{
#if D008_IDLE_ADV_OFF_MS > 0
    return idle_advertising_off;
#else
    return false;
#endif
}

bool device_request_shutdown(uint32_t ms)
{
    if (mode>=SHUTDOWN_SAVE || ota_in_progress()) return false;
    if (!command_shutdown_pending) command_shutdown_ms=ms;
    command_shutdown_pending=true;
    return true;
}

uint16_t device_mos_status(void)
{
    /* 总授权、通信门禁、总线静默、故障锁存、采样合格、电芯采样不完整。 */
    return (device.configured?0x0001u:0u) | (!device.valid?0x0002u:0u) |
        ((mode>=QUIET)?0x0004u:0u) | ((device.afe_fault || device.control.temp_fault)?0x0008u:0u) |
        (device.valid?0x0010u:0u); /* 旧部分采样状态位保留为零。 */
}

void device_prepare_ota(void)
{
    ota_holding=true;
    config_holding=false;
    /* AFE 失联时保持总线静默，由已启用的硬件看门狗关断。 */
    if (mode!=QUIET && !afe_confirm_off(service_ms)) silence(service_ms);
    device.outputs=(Outputs){0};
    device.sample.fet=0;
}

void device_release_ota(void)
{
    ota_holding=false;
}

static void finish_powerdown(void)
{
    mode=SHUTDOWN;
    if (shutdown_bus && !afe_shutdown()) device.afe_fault=true;
    gpio_write(GPIO_PC4,0);
}

static void save_initial_config(uint32_t ms)
{
    config_retry_ms = ms;
    store_deferred = false;

    if (!store_available(CONFIG_DATA)) {
        /* 提交结果不明时先重扫。只在初始化/恢复之外重载配置。 */
        Config previous = device.config;
        bool had_config = device.configured;
        if (!load_config())
            goto failed;
        if (!had_config && device.configured)
            device.allowed = CHARGE | DISCHARGE;

        if (memcmp(&previous, &device.config, sizeof(previous))) {
            control_config_changed(&device.control,&previous,&device.config);
            if (memcmp(&previous.sleep_low_mv,&device.config.sleep_low_mv,4*sizeof(uint16_t)))
                sleep_reset_rest(&sleep_state);
            if (mode == SAMPLING && hardware_changed(&previous, &device.config)) {
                if (!afe_confirm_off(ms)) {
                    device.hw_error = 4;
                    silence(ms);
                } else {
                    device.outputs = (Outputs){0};
                    device.sample.fet = 0;
                    begin_recovery();
                    bls_pm_setSuspendMask(SUSPEND_DISABLE);
                }
                return;
            }
        }
    }

    bool committed=config_committed;
    if (!committed && device.configured) {
        committed=store_append(CONFIG_DATA, &device.config, sizeof(device.config));
        if (committed && store_wrote) space_pending|=1u<<CONFIG_DATA;
    }
    if (committed) {
        init_storage_pending = defaults_pending = false;
        config_committed = true;
        config_attempts = 0;
        return;
    }

failed:
    if (!store_deferred) {
        device.storage_fault = true;
        if (++config_attempts >= STORAGE_ATTEMPTS)
            init_storage_pending = false;
    }
    /* 持久化失败不改变合法 RAM 配置、MOS 许可或 AFE 运行状态。 */
}

static void finish_afe_operation(AfeResult result, uint32_t ms)
{
    if (result == AFE_ERROR ||
        (result == AFE_OK && !afe_read_profile(&device.config, &device.hw_profile))) {
        device.hw_error = 4;
        silence(ms);
    } else if (result == AFE_OK) {
        afe_ready();
    }
}

static void powerdown_poll(uint32_t ms)
{
    uint32_t elapsed=ms-shutdown_ms;
    if (elapsed>=SHUTDOWN_SAVE_MS-SHUTDOWN_FLASH_MARGIN_MS) {
        device.storage_fault=true;
        finish_powerdown();
    }
    else if (ms-shutdown_attempt_ms>=SHUTDOWN_RETRY_MS &&
             blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        SaveStep result=device_checkpoint(&shutdown_soc_saved);
        if (result==SAVE_DONE || (result==SAVE_ERROR && ++shutdown_errors>=STORAGE_ATTEMPTS))
            finish_powerdown();
        else shutdown_attempt_ms=result==SAVE_MORE?ms-SHUTDOWN_RETRY_MS:ms;
    }
}

static void storage_event_poll(uint32_t ms)
{
    bool save_due = init_storage_pending && ms-config_retry_ms >= CONFIG_RETRY_MS &&
                    !wired_busy() && !config_holding &&
                    blc_ll_getCurrentState() != BLS_LINK_STATE_CONN;
    if (mode == QUIET) {
        if (save_due && (defaults_pending || !store_available(CONFIG_DATA)))
            save_initial_config(ms);
        return;
    }

    if (mode == SAMPLING && save_due)
        save_initial_config(ms);
    bool background = mode==SAMPLING && device.valid && device.configured &&
                      !device_busy() && !wired_busy() &&
                      !(defaults_pending && !config_committed);
    bool erase_allowed=storage_erase_allowed();
    if (background && erase_allowed && space_pending) {
        for (unsigned i=CONFIG_DATA;i<=SOC_DATA;++i) {
            unsigned bit=1u<<i;
            if (!(space_pending&bit)) continue;
            if (store_prepare_space((Domain)i)) space_pending&=~bit;
            else if (!store_deferred) {
                device.storage_fault=true;
                space_pending&=~bit;
            }
            return;
        }
    }
    if (background && soc_attempts<STORAGE_ATTEMPTS &&
        ms-soc_retry_ms>=SOC_SAVE_RETRY_MS &&
        (soc_save_pending || device.soc.soc_id<soc_update_id ||
        device.soc.cycle_id<cycle_update_id)) {
        soc_retry_ms=ms;
        service_soc(ms);
        return;
    }
    if (background && history_pending() && ms-log_flush_ms>=LOG_FLUSH_MS) {
        log_flush_ms=ms;
        SaveStep result=history_flush_ex(erase_allowed);
        if (result==SAVE_ERROR) device.storage_fault=true;
    }
}

/* 主循环仅处理真实待办事件；正常 BMS 功能在 200 ms 周期执行。 */
bool device_service(uint32_t ms)
{
    service_ms=ms;
    if (config_holding && ms-config_hold_ms>=CONFIG_HOLD_MS) config_holding=false;
    if (mode==SHUTDOWN) return false;
#if D008_IDLE_ADV_OFF_MS > 0
    service_idle(ms);
#endif
    if (ota_in_progress()) return true;
    if (mode==SHUTDOWN_SAVE) {
        powerdown_poll(ms);
        return false;
    }
    if (command_shutdown_pending) {
        /* 先让 Modbus 应答离开传输队列，按旧合同最多等 500 ms。 */
        if (ms-command_shutdown_ms<COMMAND_REPLY_MS &&
            (wired_reply_pending() || product_radio_reply_pending())) return true;
        powerdown(ms);
        return false;
    }
    if (mode==RECONFIGURING) {
        finish_afe_operation(afe_runtime_step(),ms);
        return true;
    }

    storage_event_poll(ms);
    if (mode==QUIET && ms-quiet_ms>=QUIET_RECOVERY_RETRY_MS && device.configured)
        begin_recovery();
    return true;
}

WriteResult device_set_config(const Config *c)
{
    if (!device.configured || command_shutdown_pending || mode>=SHUTDOWN_SAVE ||
        ota_in_progress() || c->cells!=device.config.cells || c->nmc!=device.config.nmc || !config_valid(c))
        return WRITE_FAILED;
    bool same = !memcmp(c, &device.config, sizeof(*c));
    if (same && config_committed)
        return WRITE_DONE;
    bool hardware=hardware_changed(c,&device.config);
    if (mode==RECONFIGURING && hardware) return WRITE_DEFERRED;
    /* 已知 journal 不可用时不要先关 MOS；等待安全时机重扫。 */
    if (!store_available(CONFIG_DATA)) {
        if (!init_storage_pending) {
            init_storage_pending = true;
            config_attempts = 0;
            config_retry_ms = service_ms;
        }
        device.storage_fault = true;
        return WRITE_FAILED;
    }
    if (hardware) {
        if (mode!=SAMPLING || !device.valid) return WRITE_DEFERRED;
        if (!config_holding) {
            if (!afe_confirm_off(service_ms)) {
                device.hw_error=4;
                silence(service_ms);
                return WRITE_FAILED;
            }
            config_holding=true;
            config_hold_ms=service_ms;
            device.outputs=(Outputs){0};
            device.sample.fet=0;
        }
    }
    if (!store_append(CONFIG_DATA,c,sizeof(*c))) {
        if (!store_available(CONFIG_DATA)) {
            /* 结果不明：保留已经核验的 RAM/AFE 参数，待重扫确认后再应用。 */
            config_committed = false;
            if (!init_storage_pending) {
                init_storage_pending = true;
                config_attempts = 0;
                config_retry_ms = service_ms;
            }
            config_holding = false;
            device.storage_fault = true;
            if (hardware) device.hw_error = 3;
            return WRITE_FAILED;
        }
        if (store_deferred) return WRITE_DEFERRED;
        config_holding=false;
        device.storage_fault=true;
        if (hardware) device.hw_error=3;
        return WRITE_FAILED;
    }
    if (device.config.capacity_dah!=c->capacity_dah) {
        soc_resize(&device.soc,device.config.capacity_dah,c->capacity_dah);
        soc_save_pending=true;
        soc_attempts=0;
    }
    if (device.config.full_mv!=c->full_mv || device.config.empty_mv!=c->empty_mv)
        soc_reset_endpoint(&device.soc);
    if (memcmp(&device.config.sleep_low_mv,&c->sleep_low_mv,4*sizeof(uint16_t)))
        sleep_reset_rest(&sleep_state);
    control_config_changed(&device.control,&device.config,c);
    device.config=*c;
    config_committed = true;
    init_storage_pending = defaults_pending = false;
    config_attempts = 0;
    if (store_wrote) space_pending|=1u<<CONFIG_DATA;
    if (!hardware) return WRITE_DONE;

    /* 在线硬件改参只写变化的保护字节；RTU 等待实际读回。 */
    device.hw_error = 0;
    invalidate_sampling();
    if (!afe_protection_begin(&device.config, &device.hw_profile)) {
        device.hw_error = 4;
        silence(service_ms);
        return WRITE_FAILED;
    }
    mode = RECONFIGURING;
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    return WRITE_DONE;
}

WriteResult device_restore(unsigned group,uint32_t ms)
{
    if (group<RESET_SW || group>RESET_CYCLE) return WRITE_FAILED;
    if (command_shutdown_pending || ota_in_progress() ||
        !device.configured || mode>=SHUTDOWN_SAVE) return WRITE_FAILED;
    if (group==RESET_SOC) {
        if (mode!=SAMPLING || !device.valid) return WRITE_DEFERRED;
        if (!soc_resting || ms-soc_rest_ms<SOC_REESTIMATE_REST_MS ||
            !soc_ocv_valid(&device.sample)) return WRITE_FAILED;
        return device_set_soc(soc_estimate(&device.config,&device.sample),ms);
    }
    if (group==RESET_CYCLE) return device_set_cycle(0);
    Config c=device.config, defaults;
    config_defaults(&defaults,c.cells,c.nmc);
    switch (group) {
    case RESET_SW:
        memcpy(c.sw,defaults.sw,sizeof(c.sw));
        break;
    case RESET_HW:
        memcpy(&c.hw_ov_mv,&defaults.hw_ov_mv,
               (const uint8_t *)&c.balance_on-(const uint8_t *)&c.hw_ov_mv);
        break;
    case RESET_BUSINESS:
        c.capacity_dah=defaults.capacity_dah;
        /* 业务组按兼容协议同时恢复均衡。 */
        /* fall through */
    case RESET_BALANCE:
        c.balance_on=defaults.balance_on; c.balance_mv=defaults.balance_mv;
        c.balance_start_mv=defaults.balance_start_mv; c.balance_stop_mv=defaults.balance_stop_mv;
        break;
    case RESET_ENDPOINTS:
        c.full_mv=defaults.full_mv; c.empty_mv=defaults.empty_mv;
        break;
    case RESET_CALIBRATION:
        c.offset_ma=defaults.offset_ma; c.gain_ppm=defaults.gain_ppm;
        break;
    default: return WRITE_FAILED;
    }
    WriteResult result=device_set_config(&c);
    if (result==WRITE_DONE && group==RESET_HW && !device.hw_applied) return WRITE_DEFERRED;
    return result;
}

static void powerdown(uint32_t ms)
{
    if (mode>=SHUTDOWN_SAVE || ota_in_progress()) return;
    shutdown_bus=mode!=QUIET && afe_confirm_off(ms);
    if (!shutdown_bus) device.afe_fault=true;
    shutdown_soc_saved=false;
    shutdown_errors=0;
    ota_holding=false;
    shutdown_ms=ms;
    shutdown_attempt_ms=ms-SHUTDOWN_RETRY_MS;
    mode=SHUTDOWN_SAVE;
#if D008_IDLE_ADV_OFF_MS > 0
    idle_tracking=false;
    idle_advertising_off=false;
#endif
    command_shutdown_pending=false;
    gpio_write(D008_RUN_LED_PIN,0);
    device.valid=device.hw_applied=false;
    device.outputs=(Outputs){0};
    wired_stop();
    if (device.configured) history_note(HISTORY_POWER_OFF,ms);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    bls_pm_setAppWakeupLowPower(0,0);
    bls_ll_setAdvEnable(BLC_ADV_DISABLE);
    if (blc_ll_getCurrentState()==BLS_LINK_STATE_CONN)
        bls_ll_terminateConnection(HCI_ERR_REMOTE_USER_TERM_CONN);
}

/* 采样只决定本轮数据是否可用，不承担 MOS/均衡写入结果。 */
static AfeResult read_sample(uint32_t ms,Sample *next,bool *acquired)
{
    if (mode!=SAMPLING) return AFE_WAIT;
    AfeResult result=afe_sample(&device.config,ms,next);
    if (result!=AFE_OK) return result;
    *acquired=true; /* 休眠使用实际电压，不受后续输出/告警处理资格限制。 */
    if (next->alarms&IWT) {
        uint8_t remaining;
        if (device.afe_fault && afe_ack(IWT,&remaining) && !(remaining&IWT))
            return AFE_WAIT;
        return AFE_UNSAFE;
    }
    for (unsigned i=0;i<NTC_COUNT;++i)
        if (next->temp_faults&(1u<<i)) next->temp_x10[i]=device.sample.temp_x10[i];
    return AFE_OK;
}

/* 已确认的保护先执行 MOS，再清除已恢复告警，最后处理独立均衡写入。 */
static AfeResult apply_outputs(const Outputs *out,uint32_t ms)
{
    Device *d=&device;
    bool changing=d->outputs.drive!=out->drive;
    bool closing=(d->outputs.drive&~out->drive)!=0;
    if (!afe_set_drive(out->drive)) return AFE_UNSAFE;
    d->outputs.drive=out->drive;
    d->outputs.reverse_modes=out->reverse_modes;
    d->outputs.full_trip=out->full_trip;
    d->outputs.empty_trip=out->empty_trip;

    bool ack_ok=true;
    if (out->ack) {
        uint8_t remaining;
        ack_ok=afe_ack(out->ack,&remaining);
        if (ack_ok) {
            control_acknowledged(&d->control,out->ack,remaining);
            d->sample.alarms=remaining;
        }
    }
    if ((changing || out->ack) && !afe_read_fets(&d->sample.fet))
        return closing?AFE_UNSAFE:AFE_ERROR;
    unsigned forced_off=(!(out->drive&2u)?CHARGE:0) |
                        (!(out->drive&8u)?DISCHARGE:0);
    if (d->sample.fet&forced_off) return AFE_UNSAFE;
    /* 单次均衡写失败不是 MOS 故障；保持已核验的状态，下周期重试。 */
    if (!afe_set_balance(out->balance,ms)) return AFE_ERROR;
    d->outputs.balance=out->balance;
    return ack_ok?AFE_OK:AFE_ERROR;
}

static void handle_afe_result(AfeResult result,uint32_t ms)
{
    if (result==AFE_OK) {
        device.afe_fault=failing=false;
    } else if (result==AFE_UNSAFE) {
        silence(ms);
    } else if (result==AFE_ERROR && mode==SAMPLING) {
        if (!failing) {failing=true; fail_ms=ms;}
        if (ms-fail_ms>=SHUTDOWN_FAIL_RETRY_MS) silence(ms);
    }
}

void device_measure(uint32_t ms)
{
    Device *d=&device;
    if (mode>=SHUTDOWN_SAVE) return;
    Sample next={0};
    Outputs out={0};
    bool acquired=false;
    AfeResult result=read_sample(ms,&next,&acquired);
    bool sampled=result==AFE_OK;
    bool previous_valid=d->valid;

    if (sampled) {
        d->sample=next;
        d->sample_tick_32k=pm_get_32k_tick();
        if (d->configured) {
            /* 三级软件/硬件保护、MOS 许可和奇偶均衡。 */
            out=control_sample(&d->control,&d->config,&d->sample,ms,
                (ota_in_progress() || config_holding)?0:d->allowed,
                gpio_read(GPIO_PB1)!=0);
            result=apply_outputs(&out,ms);
        } else if (next.fet) result=AFE_UNSAFE;
    } else control_sample_interrupted(&d->control);

    handle_afe_result(result,ms);
    d->valid=sampled; /* 输出失败不能抹去已经可靠读取的测量。 */
    if (!d->configured) return;

    /* SOC 和休眠独立使用本轮测量以及已确认的保护。 */
    soc_sample(&d->soc,&d->config,&d->sample,&out,sampled,ms);
    bool rest=sampled && !d->sample.ma;
    if (rest && (!soc_resting || !previous_valid)) soc_rest_ms=ms;
    soc_resting=rest;
    if (sampled && d->soc.initialized)
        control_soc(&d->control,&d->config,soc_percent(&d->soc,&d->config),ms);
    track_soc_save(ms,sampled);

    uint16_t active=control_third(&d->control);
    /* 仅本地休眠副本：真实电压独立于 SOC/输出资格。
     * 总线静默或输出不可信时不能继续声称充电 MOS 已开启。 */
    if (sampled) next.alarms=d->sample.alarms;
    next.fet=sampled && mode==SAMPLING?d->sample.fet:0;
    bool shutdown_due=sleep_update(&sleep_state,&d->config,acquired?&next:NULL,
                            (active&((1u<<UV)|(1u<<PACK_UV)))!=0,ms);
    if (d->afe_fault || d->control.temp_fault) active|=1u<<13;
    if (d->storage_fault) active|=1u<<14;
    history_observe(active,ms);
    if (shutdown_due) powerdown(ms);
}

bool device_set_allowed(uint8_t allowed,uint32_t ms)
{
    if (ota_in_progress() || mode>=SHUTDOWN_SAVE || allowed>(CHARGE|DISCHARGE) || (allowed && !device.configured)) return false;
    uint8_t previous=device.allowed;
    if (allowed==previous) return true;
    /* 关闭立即生效；开启只提交许可，由下一次成功采样后的保护周期决定。 */
    device.allowed=allowed;
    if ((previous & ~allowed) && mode==SAMPLING)
        return revoke_outputs(allowed,ms);
    return true;
}
