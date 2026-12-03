#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "device.h"
#include "link.h"
#include "afe.h"
#include "history.h"
#include "dvc_bus.h"
#include "update_policy.h"
#include <string.h>

Device device;
static enum { SAMPLING, RECONFIGURING, QUIET, SHUTDOWN_SAVE, SHUTDOWN } mode;
static bool init_storage_pending, defaults_pending, config_committed;
static bool failing, config_holding, ota_holding;
static uint32_t config_hold_ms;
static uint32_t fail_ms, quiet_ms, sleep_since[3], sleep_sample_ms;
static uint8_t sleep_tracking;
enum { SLEEP_NORMAL=1, SLEEP_LOW=2, SLEEP_UV=4,
       UV_SHUTDOWN_MS=180000, MAX_SAMPLE_GAP_MS=1000 };
static uint32_t service_ms, command_shutdown_ms, soc_space_ms;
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
enum { OUTPUT_SAMPLE_MAX_AGE_MS = 250, CURRENT_MAX_AGE_MS = 400, COMMAND_REPLY_MS = 500 };
static uint32_t last_sample_ms, last_current_ms;
static bool current_seen;
static bool soc_init_pending;
static uint32_t soc_retry_ms, soc_rest_ms;
static bool soc_resting;
static const uint32_t soc_update_id=D008_SOC_UPDATE_ID, cycle_update_id=D008_CYCLE_UPDATE_ID;
typedef char SocPolicy[(D008_SOC_UPDATE_PERCENT<=101u && D008_CYCLE_UPDATE_COUNT<UINT16_MAX) ? 1 : -1];

static bool ota_in_progress(void)
{
    return ota_holding || update_preparing() || update_active();
}

static void invalidate_sampling(void)
{
    device.valid = device.sample_readable = device.hw_applied = false;
    config_holding = false;
    current_seen = soc_resting = false;
    /* 重配期间仍保留已确认过放的计时，其他条件待重新采样。 */
    sleep_tracking &= SLEEP_UV;
    control_gap(&device.control);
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
    StoreResult status=store_open(SOC_DATA,&saved,sizeof(saved));
    soc_init_pending=status!=STORE_VALID || !soc_restore(&device.soc,&device.config,&saved);
}

static void restore_runtime_storage(void)
{
    Device *d=&device;
    if (d->configured && !d->soc.initialized) restore_soc();
    StoreResult log=store_open_log();
    d->storage_fault|=(d->configured && !store_available(SOC_DATA)) || log==STORE_IO_ERROR;
    if (d->configured) history_note(1,0);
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
            soc_init_pending = true;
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

static WriteResult save_soc(const Soc *candidate)
{
    store_deferred=false;
    if (!candidate->initialized || !device.configured || !store_available(SOC_DATA))
        return WRITE_FAILED;
    SocSnapshot s=soc_snapshot(candidate,&device.config);
    if (!store_append(SOC_DATA,&s,sizeof(s))) {
        if (!store_deferred) device.storage_fault=true;
        return store_deferred?WRITE_DEFERRED:WRITE_FAILED;
    }
    soc_init_pending=false;
    return WRITE_DONE;
}

SaveStep device_checkpoint(bool *soc_saved)
{
    if (update_active()) return SAVE_ERROR;
    /* 装配默认刷新尚未提交时保留旧业务快照，OTA 仍可继续。 */
    if (!device.configured || (defaults_pending && !config_committed))
        return ota_holding?SAVE_DONE:SAVE_ERROR;
    if (ota_holding && !device.soc.initialized) *soc_saved=true;
    if (!*soc_saved) {
        WriteResult result=save_soc(&device.soc);
        if (result==WRITE_DEFERRED) return SAVE_WAIT;
        *soc_saved=true;
        if (result==WRITE_FAILED) {
            device.storage_fault=true;
            return SAVE_ERROR;
        }
        return SAVE_MORE;
    }
    SaveStep result=history_flush();
    if (result==SAVE_ERROR) device.storage_fault=true;
    return result;
}

WriteResult device_set_soc(unsigned percent,uint32_t ms)
{
    if (percent>100 || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_in_progress())
        return WRITE_FAILED;
    Soc candidate=device.soc;
    soc_manual(&candidate,&device.config,percent,ms);
    WriteResult result=save_soc(&candidate);
    if (result==WRITE_DONE) device.soc=candidate;
    return result;
}

WriteResult device_set_cycle(unsigned cycles)
{
    if (cycles>=UINT16_MAX || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_in_progress()) return WRITE_FAILED;
    Soc candidate=device.soc;
    soc_set_cycles(&candidate,&device.config,cycles);
    WriteResult result=save_soc(&candidate);
    if (result==WRITE_DONE) device.soc=candidate;
    return result;
}

static void service_soc(uint32_t ms)
{
    if (!store_available(SOC_DATA)) restore_soc();
    Soc candidate=device.soc;
    if (!candidate.initialized) {
        if (!store_available(SOC_DATA)) ++soc_attempts;
        return;
    }
    bool updated=soc_init_pending;
    if (candidate.soc_id<soc_update_id &&
        (D008_SOC_UPDATE_PERCENT<=100u || (soc_resting && ms-soc_rest_ms>=5000))) {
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
        WriteResult result=save_soc(&candidate);
        if (result==WRITE_DONE) {device.soc=candidate;soc_attempts=0;}
        else if (result==WRITE_FAILED) ++soc_attempts;
    }
}

static void silence(uint32_t ms)
{
    /* 随后完全停止 I²C 访问，连诊断和读请求也不得喂到硬件 WDT。 */
    (void)afe_disable_outputs(ms);
    device.valid=device.sample_readable=device.hw_applied=false; device.afe_fault=true;
    config_holding=false;
    device.outputs=(Outputs){0};
    current_seen=false; control_gap(&device.control);
    mode=QUIET; quiet_ms=ms; failing=false;
}

static bool current_qualified(uint32_t ms)
{
    /* 正常 CC2 转换慢于 MCU 采样周期。允许短暂复用，失败或超龄即撤销。 */
    return current_seen && ms-last_current_ms <= CURRENT_MAX_AGE_MS;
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
    device.hw_error=4;
    silence(service_ms);
    return false;
}

bool device_busy(void)
{
    return command_shutdown_pending || config_holding || ota_in_progress() ||
        mode==RECONFIGURING || mode>=SHUTDOWN_SAVE;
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
        ((mode>=QUIET)?0x0004u:0u) | (device.afe_fault?0x0008u:0u) |
        (device.valid?0x0010u:0u) | (device.sample_readable && !device.valid?0x0020u:0u);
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
            control_gap(&device.control);
            sleep_tracking = 0;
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

    if (config_committed ||
        (device.configured && store_append(CONFIG_DATA, &device.config, sizeof(device.config)))) {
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

bool device_service(uint32_t ms)
{
    service_ms=ms;
    if (config_holding && ms-config_hold_ms>=CONFIG_HOLD_MS) config_holding=false;
    if (mode==SHUTDOWN) return false;
    if (ota_in_progress()) return true;
    if (mode==SHUTDOWN_SAVE) {
        uint32_t elapsed=ms-shutdown_ms;
        if (elapsed>=SHUTDOWN_SAVE_MS-SHUTDOWN_FLASH_MARGIN_MS) {
            device.storage_fault=true;
            finish_powerdown();
        }
        else if (ms-shutdown_attempt_ms>=SHUTDOWN_RETRY_MS &&
                 blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
            if (!device.configured) finish_powerdown();
            else {
                SaveStep result=device_checkpoint(&shutdown_soc_saved);
                if (result==SAVE_DONE || (result==SAVE_ERROR && ++shutdown_errors>=STORAGE_ATTEMPTS))
                    finish_powerdown();
                else shutdown_attempt_ms=result==SAVE_MORE?ms-SHUTDOWN_RETRY_MS:ms;
            }
        }
        return false;
    }
    if (command_shutdown_pending) {
        /* 先让 Modbus 应答离开传输队列，按旧合同最多等 500 ms。 */
        if (ms-command_shutdown_ms<COMMAND_REPLY_MS &&
            (wired_reply_pending() || product_radio_reply_pending())) return true;
        powerdown(ms);
        return false;
    }
    /* 正常上电不经过主循环初始化；只有运行期重配/故障才走恢复入口。 */
    if (mode == RECONFIGURING) {
        finish_afe_operation(afe_runtime_step(), ms);
        return true;
    }

    bool save_due = init_storage_pending && ms-config_retry_ms >= CONFIG_RETRY_MS &&
                    !wired_busy() && !config_holding &&
                    blc_ll_getCurrentState() != BLS_LINK_STATE_CONN;
    if (mode == QUIET) {
        if (save_due && (defaults_pending || !store_available(CONFIG_DATA)))
            save_initial_config(ms);
        if (ms-quiet_ms >= 5000 && device.configured)
            begin_recovery();
        return true;
    }

    if (mode == SAMPLING && save_due)
        save_initial_config(ms);
    if (mode==SAMPLING && device.valid && device.configured && !wired_busy() &&
        blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        if (!store_prepare_space(CONFIG_DATA) && !store_deferred) device.storage_fault=true;
        if (!soc_space_ms || ms-soc_space_ms>=5000) {
            soc_space_ms=ms;
            if (!store_prepare_space(SOC_DATA) && !store_deferred) device.storage_fault=true;
        }
    }
    if (mode==SAMPLING && device.valid && device.configured && !device_busy() &&
        !(defaults_pending && !config_committed) && soc_attempts<STORAGE_ATTEMPTS && ms-soc_retry_ms>=5000 &&
        (soc_init_pending || !store_available(SOC_DATA) ||
        device.soc.soc_id<soc_update_id || device.soc.cycle_id<cycle_update_id)) {
        soc_retry_ms=ms;
        service_soc(ms);
    }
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
    if (mode == RECONFIGURING)
        return WRITE_DEFERRED;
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
    bool hardware = hardware_changed(c, &device.config);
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
        soc_init_pending=true;
        soc_attempts=0;
    }
    if (device.config.full_mv!=c->full_mv || device.config.empty_mv!=c->empty_mv)
        soc_reset_endpoint(&device.soc);
    if (memcmp(&device.config.sleep_low_mv,&c->sleep_low_mv,4*sizeof(uint16_t)))
        sleep_tracking=0;
    device.config=*c;
    config_committed = true;
    init_storage_pending = defaults_pending = false;
    config_attempts = 0;
    control_gap(&device.control);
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
    if (mode!=SAMPLING || !device.valid)
        return device.hw_error==4 ? WRITE_FAILED : WRITE_DEFERRED;
    if (group==RESET_SOC) {
        if (!soc_resting || ms-soc_rest_ms<5000) return WRITE_FAILED;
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
    command_shutdown_pending=false;
    gpio_write(D008_RUN_LED_PIN,0);
    device.valid=device.sample_readable=device.hw_applied=false;
    device.outputs=(Outputs){0};
    wired_stop();
    if (device.configured) history_note(2,ms);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    bls_pm_setAppWakeupLowPower(0,0);
    bls_ll_setAdvEnable(BLC_ADV_DISABLE);
    if (blc_ll_getCurrentState()==BLS_LINK_STATE_CONN)
        bls_ll_terminateConnection(HCI_ERR_REMOTE_USER_TERM_CONN);
}

/* 休眠只认实际装配串的原始电压和已确认过放，不受 SOC/输出采样资格限制。 */
static void sleep_check(uint32_t ms,AfeResult acquisition,uint16_t active)
{
    if (acquisition==AFE_WAIT) return; /* 等待转换不打断计时，也不使用旧值触发关机。 */
    const Config *c=&device.config;
    const Sample *s=&device.sample;
    bool measured=acquisition==AFE_OK || acquisition==AFE_PARTIAL;
    bool uv_protected=(active&((1u<<UV)|(1u<<PACK_UV)))!=0;
    uint8_t conditions=uv_protected?SLEEP_UV:0;

    /* 读取失败/长间隔仅保留尚未恢复的已确认过放计时。 */
    if (!measured || ms-sleep_sample_ms>MAX_SAMPLE_GAP_MS)
        sleep_tracking &= uv_protected?SLEEP_UV:0;
    if (measured) {
        sleep_sample_ms=ms;
        uint16_t min_mv=s->mv[0];
        for (unsigned i=1;i<c->cells;++i)
            if (s->mv[i]<min_mv) min_mv=s->mv[i];
        if (!s->ma) {
            if (min_mv<=c->sleep_normal_mv) conditions|=SLEEP_NORMAL;
            if (min_mv<=c->sleep_low_mv) conditions|=SLEEP_LOW;
        }
        if (min_mv<=c->sw[UV].trip || min_mv<=c->hw_uv_mv) conditions|=SLEEP_UV;
    }

    const uint32_t delays[]={c->sleep_normal_minutes*60000u,
        c->sleep_low_minutes*60000u,UV_SHUTDOWN_MS};
    bool recover_charging=(measured || ms-sleep_sample_ms<=MAX_SAMPLE_GAP_MS) &&
        s->ma<0 && (s->fet&CHARGE);
    for (unsigned i=0;i<3;++i) {
        unsigned bit=1u<<i;
        if (!(conditions&bit)) continue;
        if (!(sleep_tracking&bit)) sleep_since[i]=ms;
        if (bit==SLEEP_UV && recover_charging) continue;
        if (ms-sleep_since[i]>=delays[i]) {powerdown(ms);break;}
    }
    sleep_tracking=conditions;
}

void device_measure(uint32_t tick,uint32_t ms)
{
    Device *d=&device;
    if (mode>=SHUTDOWN_SAVE) return;
    /* PA0 是此装配的预留 ACC，不作为关机请求。 */
    bool sampled=false, readable=false;
    AfeResult acquisition=AFE_ERROR;
    bool recent=d->sample_readable && ms-last_sample_ms<=MAX_SAMPLE_GAP_MS;
    bool continuous=recent && d->valid;
    if (!recent) control_gap(&d->control);
    if (mode==SAMPLING) {
        Sample next = {0};
        AfeResult result=acquisition=afe_sample(&d->config,ms,&next);
        if (result==AFE_OK || result==AFE_PARTIAL) {
            sampled=result==AFE_OK;
            if (recent && d->valid!=sampled) control_gap(&d->control);
            d->sample=next;
            if (sampled && next.current_fresh) {last_current_ms=ms; current_seen=true;}
            uint8_t remaining;
            if (next.alarms & IWT) {
                if (d->afe_fault && afe_ack(IWT,&remaining) && !(remaining&IWT)) result=AFE_WAIT;
                else result=AFE_ERROR;
            }
            if (result==AFE_PARTIAL) {
                /* 串位异常仍发布可用采样。只有完整装配和回读可以授权输出。 */
                readable=revoke_outputs(0,ms);
                if (readable) {
                    d->outputs=(Outputs){0};
                    d->afe_fault=true; failing=false;
                    if (d->configured)
                        control_partial_voltage(&d->control,&d->config,&next,ms);
                }
            }
            if (result==AFE_OK && sampled && !d->configured && next.fet) {
                /* 发现驱动异常时重新发送硬关断并让 AFE watchdog 接管。 */
                silence(ms);
                result=AFE_ERROR;
            }
            if (result==AFE_OK && sampled && d->configured) {
                Outputs out=control_sample(&d->control,&d->config,&next,ms,(ota_in_progress() || config_holding)?0:d->allowed,
                                           current_qualified(ms),gpio_read(GPIO_PB1)!=0);
                bool changing=d->outputs.drive!=out.drive;
                bool closing=(d->outputs.drive & ~out.drive)!=0;
                bool output_ok=afe_outputs(out.drive,out.balance,ms);
                if (output_ok) d->outputs=out;
                if (!output_ok || (out.ack && !afe_ack(out.ack,&remaining))) result=AFE_ERROR;
                else if (out.ack) {
                    control_acknowledged(&d->control,out.ack,remaining);
                    d->sample.alarms=remaining;
                }
                if (result==AFE_OK && (changing || out.ack) && !afe_read_fets(&d->sample.fet)) result=AFE_UNSAFE;
                unsigned forced_off=(!(out.drive&2u)?CHARGE:0) | (!(out.drive&8u)?DISCHARGE:0);
                if (!output_ok || (result==AFE_ERROR && closing) ||
                    (result==AFE_OK && (d->sample.fet&forced_off))) result=AFE_UNSAFE;
            }
            sampled=result==AFE_OK;
            if (sampled) {d->afe_fault=false; failing=false;}
        }
        if (result==AFE_UNSAFE) {
            sampled=false;
            silence(ms);
        } else if (result==AFE_ERROR) {
            sampled=false;
            if (mode==SAMPLING) {
                if (!failing) {failing=true; fail_ms=ms;}
                if (ms-fail_ms>=1000 || (next.alarms & IWT)) silence(ms);
            }
        }
    }
    d->valid=sampled;
    d->sample_readable=sampled || readable;
    if (d->sample_readable) {
        last_sample_ms=ms;
        d->sample_tick_32k=pm_get_32k_tick();
    }
    if (!sampled) {
        current_seen=false;
        if (!readable) control_gap(&d->control);
        if (mode==SAMPLING && (d->outputs.reverse_modes || d->outputs.balance))
            (void)revoke_outputs(d->allowed,ms);
    }
    if (!d->configured) return;
    bool voltage_valid=sampled && d->sample.min_mv>=500 && d->sample.max_mv<=4800;
    soc_sample(&d->soc,&d->config,&d->sample,&d->outputs,sampled,voltage_valid,tick,ms);
    bool rest=sampled && d->sample.ma==0 &&
        d->sample.min_mv>=1500 && d->sample.max_mv<=4500 &&
        d->sample.max_mv-d->sample.min_mv<=100 && !d->sample.alarms &&
        !(d->control.latched & ~(1u<<SOC_LOW));
    if (rest && (!soc_resting || !continuous)) soc_rest_ms=ms;
    soc_resting=rest;
    if (sampled && d->soc.initialized) control_soc(&d->control,&d->config,soc_percent(&d->soc,&d->config),ms);
    uint16_t active=control_third(&d->control);
    sleep_check(ms,acquisition,active);
    if (d->afe_fault) active|=1u<<13;
    if (d->storage_fault) active|=1u<<14;
    history_observe(active,ms);
}

bool device_set_allowed(uint8_t allowed,uint32_t ms)
{
    if (ota_in_progress() || mode>=SHUTDOWN_SAVE || allowed>(CHARGE|DISCHARGE) || (allowed && !device.configured)) return false;
    uint8_t previous=device.allowed;
    if (allowed==previous) return true;
    bool fresh=mode==SAMPLING && device.valid && ms-last_sample_ms<=OUTPUT_SAMPLE_MAX_AGE_MS &&
        current_qualified(ms);
    if ((allowed & ~previous) && (!fresh || config_holding)) return false;
    /* 关闭请求即使没有新样本也生效。静默期保存请求，保持总线关闭。 */
    device.allowed=allowed;
    if (!fresh || config_holding) return mode!=SAMPLING || revoke_outputs(allowed,ms);
    Outputs next=control_sample(&device.control,&device.config,&device.sample,ms,allowed,
                                true,gpio_read(GPIO_PB1)!=0);
    if (!afe_outputs(next.drive,next.balance,ms) || !afe_read_fets(&device.sample.fet) ||
        (!(next.drive&2u) && (device.sample.fet&CHARGE)) ||
        (!(next.drive&8u) && (device.sample.fet&DISCHARGE))) {
        device.allowed &= previous;
        silence(ms);
        return false;
    }
    device.outputs=next;
    return true;
}
