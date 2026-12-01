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
static enum { SETUP, INIT_STORAGE, SAMPLING, QUIET, SHUTDOWN_SAVE, SHUTDOWN } mode;
static bool init_storage_pending, boot_storage_pending, boot_logged, assembly_rebuild_pending;
static bool failing, config_holding, ota_holding, quiet_off, ota_from_shutdown;
static uint32_t config_hold_ms;
static uint32_t fail_ms, quiet_ms, sleep_since[3];
static uint8_t sleep_tracking;
enum { SLEEP_UV=4, UV_SHUTDOWN_MS=180000, MAX_SAMPLE_GAP_MS=1000 };
static uint32_t service_ms, command_shutdown_ms, soc_space_ms;
enum { CONFIG_HOLD_MS=1200 };
enum { CONFIG_RETRY_MS=5000, STORAGE_ATTEMPTS=3 };
static unsigned config_attempts, soc_attempts, factory_attempts, log_attempts, shutdown_errors;
static uint32_t config_retry_ms=0u-CONFIG_RETRY_MS;
static bool command_shutdown_pending, shutdown_bus, shutdown_soc_saved, shutdown_ble_closed;
static void powerdown(uint32_t ms);
static uint32_t shutdown_ms, shutdown_attempt_ms;
enum { SHUTDOWN_SAVE_MS=1800, SHUTDOWN_RETRY_MS=20, SHUTDOWN_FLASH_MARGIN_MS=700,
       SHUTDOWN_OTA_WINDOW_MS=250 };
enum { OUTPUT_SAMPLE_MAX_AGE_MS = 250, CURRENT_MAX_AGE_MS = 400, COMMAND_REPLY_MS = 500 };
static uint32_t last_good_ms, last_current_ms;
static bool previous_good, current_seen;
static bool soc_init_pending;
static uint32_t soc_retry_ms, soc_rest_ms, factory_retry_ms, log_retry_ms;
static bool soc_resting;
static const uint32_t log_clear_id=D008_LOG_CLEAR_ID;
static const uint32_t soc_update_id=D008_SOC_UPDATE_ID, cycle_update_id=D008_CYCLE_UPDATE_ID;
typedef char SocPolicy[(D008_SOC_UPDATE_PERCENT<=101u && D008_CYCLE_UPDATE_COUNT<UINT16_MAX) ? 1 : -1];

static bool factory_pending(void)
{
    return device.config.factory_generation&1u;
}

static void begin_setup(bool recalibrate)
{
    mode=SETUP; device.valid=device.hw_applied=false; config_holding=false;
    previous_good=current_seen=soc_resting=false;
    sleep_tracking=0;
    control_gap(&device.control);
    afe_begin(&device.config,recalibrate);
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
    if (d->configured && !boot_logged) {history_note(1,0);boot_logged=true;}
}

static void load_config(void)
{
    unsigned previous_capacity=device.config.capacity_dah;
    unsigned previous_full=device.config.full_mv, previous_empty=device.config.empty_mv;
    Config assembly;
    config_defaults(&assembly,D008_CELLS,D008_NMC);
    StoreResult state=store_open_config(&device.config,&assembly);
    if (state==STORE_IO_ERROR) device.storage_fault=true;
    assembly_rebuild_pending=state==STORE_CONFLICT;
    if (assembly_rebuild_pending) {
        /* 当前固件决定装配；保留同格式的板级身份、校准及已执行的更新编号。 */
        memcpy(assembly.sn,device.config.sn,sizeof(assembly.sn));
        assembly.offset_ma=device.config.offset_ma;
        assembly.gain_ppm=device.config.gain_ppm;
        memcpy(assembly.update_id,device.config.update_id,sizeof(assembly.update_id));
        device.soc=(Soc){0};
        soc_init_pending=true;
    }
    if (state!=STORE_VALID) device.config=assembly;
    Config updated=device.config;
    bool changed=config_apply_updates(&updated);
    if (changed && config_valid(&updated)) device.config=updated;
    else if (changed) {
        changed=false;
        device.storage_fault=true;
    }
    if (device.soc.initialized) {
        if (previous_capacity!=device.config.capacity_dah) {
            soc_resize(&device.soc,previous_capacity,device.config.capacity_dah);
            soc_init_pending=true;
        }
        if (previous_full!=device.config.full_mv || previous_empty!=device.config.empty_mv)
            soc_reset_endpoint(&device.soc);
    }
    device.configured=state==STORE_VALID && !changed;
    init_storage_pending=(state==STORE_VALID && changed) ||
        state==STORE_BLANK || state==STORE_BAD || state==STORE_IO_ERROR || assembly_rebuild_pending;
}

void device_init(void)
{
    load_config();
    device.allowed=device.configured ? CHARGE|DISCHARGE : 0;
    restore_runtime_storage();
    boot_storage_pending=init_storage_pending;
    /* BLE 维护入口不依赖业务参数建档。 */
    gpio_write(GPIO_PD7,1); dvc_bus_init();
    begin_setup(true);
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
    if (!device.configured || factory_pending() || update_active()) return SAVE_ERROR;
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
    if (percent>100 || factory_pending() || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_holding || update_active())
        return WRITE_FAILED;
    Soc candidate=device.soc;
    soc_manual(&candidate,&device.config,percent,ms);
    WriteResult result=save_soc(&candidate);
    if (result==WRITE_DONE) device.soc=candidate;
    return result;
}

WriteResult device_set_cycle(unsigned cycles)
{
    if (cycles>=UINT16_MAX || factory_pending() || !device.configured || mode>=SHUTDOWN_SAVE ||
        command_shutdown_pending || ota_holding || update_active()) return WRITE_FAILED;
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

static bool factory_step(uint32_t ms)
{
    uint32_t id=device.config.factory_generation;
    if (!store_available(SOC_DATA)) restore_soc();
    if (device.soc.factory_id!=id) {
        Soc candidate=device.soc;
        /* 恢复出厂采用产品的初始中值，随后按正常算法积分和端点校准。 */
        soc_manual(&candidate,&device.config,50,ms);
        soc_set_cycles(&candidate,&device.config,0);
        candidate.factory_id=id;
        if (save_soc(&candidate)!=WRITE_DONE) return false;
        device.soc=candidate;
        return true;
    }
    if (!store_available(EVENT_DATA) || store_log_factory_id()!=id)
        return history_clear(0,id);
    Config done=device.config;
    ++done.factory_generation;
    if (!store_available(CONFIG_DATA)) {
        Config selected;
        if (store_open_config(&selected,&device.config)!=STORE_VALID ||
            (selected.factory_generation!=id && selected.factory_generation!=done.factory_generation))
            return false;
    }
    if (!store_append(CONFIG_DATA,&done,sizeof(done))) return false;
    device.config=done;
    return true;
}

static void enter_quiet(uint32_t ms,bool off)
{
    /* 随后完全停止 I²C 访问，连诊断和读请求也不得喂到硬件 WDT。 */
    quiet_off=off;
    device.valid=device.hw_applied=false; device.afe_fault=true;
    config_holding=false;
    device.outputs=(Outputs){0};
    previous_good=current_seen=false; control_gap(&device.control);
    mode=QUIET; quiet_ms=ms; failing=false;
}

static void silence(uint32_t ms)
{
    enter_quiet(ms,afe_confirm_off(ms));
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
    if (mode!=SAMPLING || !device.configured || !device.hw_applied ||
        ota_holding || update_active() || update_preparing()) return false;
    if (afe_read_profile(&device.config,&device.hw_profile)) return true;
    device.hw_error=4;
    silence(service_ms);
    return false;
}

bool device_powering_down(void)
{
    return mode>=SHUTDOWN_SAVE;
}

bool device_busy(void)
{
    return command_shutdown_pending || config_holding || ota_holding ||
        mode==SETUP || mode==INIT_STORAGE || mode>=SHUTDOWN_SAVE;
}

bool device_request_shutdown(uint32_t ms)
{
    if (mode>=SHUTDOWN_SAVE || ota_holding || update_active() || update_preparing()) return false;
    if (!command_shutdown_pending) command_shutdown_ms=ms;
    command_shutdown_pending=true;
    return true;
}

uint16_t device_mos_status(void)
{
    /* Classic 诊断位依次为总授权、通信门禁、总线静默、故障锁存、采样合格。 */
    return (device.configured?0x0001u:0u) | (!device.valid?0x0002u:0u) |
        ((mode>=QUIET)?0x0004u:0u) | (device.afe_fault?0x0008u:0u) |
        (device.valid?0x0010u:0u);
}

bool device_prepare_ota(void)
{
    /* 只有已经执行物理关机才不可能接受升级；所有业务状态都允许维护。 */
    if (mode==SHUTDOWN) return false;
    if (ota_holding) return true;
    ota_holding=true;
    ota_from_shutdown=mode==SHUTDOWN_SAVE;
    command_shutdown_pending=config_holding=false;
    /* 只尽力确认关闭。静默期不访问 I2C；未知反馈仍保持无效，不伪造双关。 */
    if (mode!=QUIET) {
        bool off=ota_from_shutdown?shutdown_bus:afe_confirm_off(service_ms);
        bool fault=device.afe_fault;
        enter_quiet(service_ms,off);
        device.afe_fault=fault || !off;
    }
    if (quiet_off) device.sample.fet=0;
    /* 原生保护不改动，已配置的 AFE WDT 与传输并行接管失联关断。
       未能证实物理关断时保留故障；绝不发出开启/均衡或清保护命令。 */
    return true;
}

void device_release_ota(void)
{
    if (!ota_holding) return;
    ota_holding=false;
    if (ota_from_shutdown) {
        ota_from_shutdown=false;
        wired_init();
        if (shutdown_ble_closed) bls_ll_setAdvEnable(BLC_ADV_ENABLE);
    }
    /* 关断已确认可立即重配；否则继续原静默时间，之后由主循环恢复。 */
    if (mode==QUIET && quiet_off) begin_setup(false);
}

static void shutdown_close_radio(void)
{
    if (shutdown_ble_closed) return;
    shutdown_ble_closed=true;
    bls_ll_setAdvEnable(BLC_ADV_DISABLE);
    if (blc_ll_getCurrentState()==BLS_LINK_STATE_CONN)
        bls_ll_terminateConnection(HCI_ERR_REMOTE_USER_TERM_CONN);
}

static void finish_powerdown(void)
{
    mode=SHUTDOWN;
    shutdown_close_radio();
    if (shutdown_bus && !afe_shutdown()) device.afe_fault=true;
    gpio_write(GPIO_PC4,0);
}

bool device_service(uint32_t ms)
{
    service_ms=ms;
    if (mode==SHUTDOWN) return false;
    if (ota_holding || update_active() || update_preparing()) return true;
    if (config_holding && ms-config_hold_ms>=CONFIG_HOLD_MS) config_holding=false;
    if (mode==SHUTDOWN_SAVE) {
        uint32_t elapsed=ms-shutdown_ms;
        /* 已连接时留一个有限维护窗口；未收到 START 仍按原期限物理关机。 */
        if (!shutdown_ble_closed && blc_ll_getCurrentState()==BLS_LINK_STATE_CONN &&
            elapsed<SHUTDOWN_OTA_WINDOW_MS) return true;
        shutdown_close_radio();
        if (elapsed>=SHUTDOWN_SAVE_MS-SHUTDOWN_FLASH_MARGIN_MS) {
            device.storage_fault=true;
            finish_powerdown();
        }
        else if (ms-shutdown_attempt_ms>=SHUTDOWN_RETRY_MS &&
                 blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
            if (!device.configured || factory_pending() || update_active()) finish_powerdown();
            else {
                SaveStep result=device_checkpoint(&shutdown_soc_saved);
                if (result==SAVE_DONE || (result==SAVE_ERROR && ++shutdown_errors>=STORAGE_ATTEMPTS))
                    finish_powerdown();
                else shutdown_attempt_ms=result==SAVE_MORE?ms-SHUTDOWN_RETRY_MS:ms;
            }
        }
        return mode!=SHUTDOWN;
    }
    if (command_shutdown_pending) {
        /* 先让 Modbus 应答离开传输队列，按旧合同最多等 500 ms。 */
        if (ms-command_shutdown_ms<COMMAND_REPLY_MS &&
            (wired_reply_pending() || product_radio_reply_pending())) return true;
        powerdown(ms);
        return false;
    }
    if (mode==SETUP) {
        AfeResult result=afe_setup_step(ms);
        if (result==AFE_ERROR || (result==AFE_OK &&
            !afe_read_profile(&device.config,&device.hw_profile))) {
            if (init_storage_pending) bls_ll_setAdvEnable(BLC_ADV_ENABLE);
            device.hw_error=4;
            silence(ms);
        } else if (init_storage_pending && afe_setup_safe() && ms-config_retry_ms>=CONFIG_RETRY_MS) {
            mode=INIT_STORAGE;
        } else if (result==AFE_OK) {
            mode=SAMPLING;
            device.hw_applied=true;
            device.hw_error=0;
            failing=false;
        }
    } else if (mode==INIT_STORAGE) {
        /* 提交可能已经生效，读回未确认时先重新扫描。 */
        store_deferred=false;
        if (!store_available(CONFIG_DATA)) load_config();
        /* 先提交不可恢复的 SOC 快照，再提交新装配。掉电时重复执行安全，旧 SOC 不会串用。 */
        bool reset_ok=true;
        if (assembly_rebuild_pending) {
            SocSnapshot invalid={0};
            reset_ok=store_open(SOC_DATA,NULL,sizeof(invalid))!=STORE_IO_ERROR &&
                     store_append(SOC_DATA,&invalid,sizeof(invalid));
        }
        bool saved=device.configured || (init_storage_pending && reset_ok &&
            store_append(CONFIG_DATA,&device.config,sizeof(device.config)));
        config_retry_ms=ms;
        bls_ll_setAdvEnable(BLC_ADV_ENABLE);
        if (saved) {
            init_storage_pending=assembly_rebuild_pending=false;
            device.configured=true;
            if (boot_storage_pending) device.allowed=CHARGE|DISCHARGE;
            boot_storage_pending=false;
            restore_runtime_storage();
            begin_setup(false);
        } else {
            if (!store_deferred) {
                device.storage_fault=true;
                if (++config_attempts>=STORAGE_ATTEMPTS) init_storage_pending=false;
            }
            mode=SETUP;
        }
    } else if (mode==QUIET && ms-quiet_ms>=5000) {
        begin_setup(true);
    } else if (mode==SAMPLING && init_storage_pending && device.valid &&
               ms-config_retry_ms>=CONFIG_RETRY_MS && !wired_busy() && !update_active() &&
               blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        mode=INIT_STORAGE;
    }
    if (mode==SAMPLING && device.configured && factory_pending() && !update_active() &&
        factory_attempts<STORAGE_ATTEMPTS && (!factory_retry_ms || ms-factory_retry_ms>=5000)) {
        store_deferred=false;
        if (factory_step(ms)) {factory_retry_ms=0;factory_attempts=0;}
        else {
            factory_retry_ms=ms;
            if (!store_deferred) {++factory_attempts;device.storage_fault=true;}
        }
        return true;
    }
    if (mode==SAMPLING && device.valid && device.configured && !update_active() && !wired_busy() &&
        blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) {
        if (!store_prepare_space(CONFIG_DATA) && !store_deferred) device.storage_fault=true;
        if (!soc_space_ms || ms-soc_space_ms>=5000) {
            soc_space_ms=ms;
            if (!store_prepare_space(SOC_DATA) && !store_deferred) device.storage_fault=true;
        }
    }
    if (mode==SAMPLING && device.valid && device.configured && !factory_pending() && !device_busy() && !update_active() &&
        soc_attempts<STORAGE_ATTEMPTS && ms-soc_retry_ms>=5000 &&
        (soc_init_pending || !store_available(SOC_DATA) ||
        device.soc.soc_id<soc_update_id || device.soc.cycle_id<cycle_update_id)) {
        soc_retry_ms=ms;
        service_soc(ms);
    }
    if (device.configured && !factory_pending() && !update_active() && !device_busy() &&
        log_clear_id && log_attempts<STORAGE_ATTEMPTS &&
        (!store_available(EVENT_DATA) || store_log_update_id()<log_clear_id) &&
        (!log_retry_ms || ms-log_retry_ms>=5000)) {
        log_retry_ms=ms;
        store_deferred=false;
        if (!history_clear(log_clear_id,0) && !store_deferred) {
            ++log_attempts;
            device.storage_fault=true;
        }
    }
    return true;
}

WriteResult device_set_config(const Config *c)
{
    if (!device.configured || factory_pending() || command_shutdown_pending || mode>=SHUTDOWN_SAVE ||
        (ota_holding || update_active()) || c->cells!=device.config.cells || c->nmc!=device.config.nmc || !config_valid(c))
        return WRITE_FAILED;
    bool hardware=(c->factory_generation&1u) || memcmp(&c->hw_ov_mv,&device.config.hw_ov_mv,
               (const uint8_t *)&c->balance_on-(const uint8_t *)&c->hw_ov_mv)!=0;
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
    if (!memcmp(c,&device.config,sizeof(*c))) return WRITE_DONE;
    if (!store_append(CONFIG_DATA,c,sizeof(*c))) {
        if (!store_available(CONFIG_DATA)) {
            /* 读回失去权威时不再运行旧 RAM 参数，下次先读已提交记录。 */
            device.configured=false;
            init_storage_pending=true;
            device.storage_fault=true;
            if (hardware) device.hw_error=3;
            if (mode!=QUIET) silence(service_ms);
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
    control_gap(&device.control);
    if (!hardware) return WRITE_DONE;

    /* 主循环逐个寄存器同步。RTU 在实际读回前保留原请求。 */
    device.hw_error=0;
    begin_setup(false);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    return WRITE_DONE;
}

WriteResult device_restore(unsigned group,uint32_t ms)
{
    if (factory_pending() || command_shutdown_pending || ota_holding || update_active() ||
        !device.configured || mode>=SHUTDOWN_SAVE) return WRITE_FAILED;
    if (mode!=SAMPLING || !device.valid)
        return device.hw_error==4 ? WRITE_FAILED : WRITE_DEFERRED;
    if (group==RESET_SOC) {
        if (!soc_resting || ms-soc_rest_ms<5000) return WRITE_FAILED;
        return device_set_soc(soc_estimate(&device.config,&device.sample),ms);
    }
    if (group==RESET_CYCLE) return device_set_cycle(0);
    if (group==RESET_LOG) {
        store_deferred=false;
        if (history_clear(0,0)) return WRITE_DONE;
        return store_deferred ? WRITE_DEFERRED : WRITE_FAILED;
    }
    Config c=device.config, defaults;
    config_defaults(&defaults,c.cells,c.nmc);
    if (group==RESET_FACTORY) {
        if (!store_available(SOC_DATA) || !store_available(EVENT_DATA)) return WRITE_FAILED;
        uint32_t last=c.factory_generation;
        if (device.soc.factory_id>last) last=device.soc.factory_id;
        if (store_log_factory_id()>last) last=store_log_factory_id();
        if (last>=UINT32_MAX-2u) return WRITE_FAILED;
        defaults.offset_ma=c.offset_ma; defaults.gain_ppm=c.gain_ppm;
        memcpy(defaults.sn,c.sn,sizeof(c.sn));
        memcpy(defaults.update_id,c.update_id,sizeof(c.update_id));
        defaults.factory_generation=(last+1u)|1u;
        return device_set_config(&defaults);
    }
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
    if (mode>=SHUTDOWN_SAVE) return;
    shutdown_bus=mode!=QUIET && afe_confirm_off(ms);
    if (!shutdown_bus) device.afe_fault=true;
    shutdown_soc_saved=false;
    shutdown_errors=0;
    shutdown_ble_closed=false;
    ota_holding=false;
    shutdown_ms=ms;
    shutdown_attempt_ms=ms-SHUTDOWN_RETRY_MS;
    mode=SHUTDOWN_SAVE;
    command_shutdown_pending=false;
    gpio_write(D008_RUN_LED_PIN,0);
    device.valid=device.hw_applied=false;
    device.outputs=(Outputs){0};
    wired_stop();
    if (device.configured && !factory_pending()) history_note(2,ms);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    bls_pm_setAppWakeupLowPower(0,0);
    /* 未连接不额外延时，已连接的 OTA 可在关机保存阶段抢占。 */
    if (blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN) shutdown_close_radio();
}

void device_measure(uint32_t tick,uint32_t ms)
{
    Device *d=&device;
    if (mode>=SHUTDOWN_SAVE || ota_holding || update_active() || update_preparing()) return;
    /* PA0 是此装配的预留 ACC，不作为关机请求。 */
    bool sampled=false;
    bool continuous=previous_good && ms-last_good_ms<=MAX_SAMPLE_GAP_MS;
    if (!continuous) control_gap(&d->control);
    if (mode==SAMPLING) {
        Sample next = {0};
        AfeResult result=afe_sample(&d->config,ms,&next);
        sampled=result==AFE_OK;
        if (sampled) {
            d->sample=next;
            if (next.current_fresh) {last_current_ms=ms; current_seen=true;}
            uint8_t remaining;
            if (next.alarms & IWT) {
                if (d->afe_fault && afe_ack(IWT,&remaining) && !(remaining&IWT)) sampled=false;
                else result=AFE_ERROR;
            }
            if (result==AFE_OK && sampled && (!d->configured || factory_pending()) && next.fet) {
                /* 发现驱动异常时重新发送硬关断并让 AFE watchdog 接管。 */
                silence(ms);
                result=AFE_ERROR;
            }
            if (result==AFE_OK && sampled && d->configured && !factory_pending()) {
                Outputs out=control_sample(&d->control,&d->config,&next,ms,(update_active() || config_holding || ota_holding)?0:d->allowed,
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
            if (result==AFE_OK && sampled) {d->afe_fault=false; failing=false;}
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
    if (sampled) d->sample_tick_32k=pm_get_32k_tick();
    if (!sampled) {
        current_seen=false;
        control_gap(&d->control);
        if (mode==SAMPLING && (d->outputs.reverse_modes || d->outputs.balance))
            (void)revoke_outputs(d->allowed,ms);
    }
    if (!d->configured || factory_pending()) return;
    bool voltage_valid=sampled && d->sample.min_mv>=500 && d->sample.max_mv<=4800;
    soc_sample(&d->soc,&d->config,&d->sample,&d->outputs,sampled,voltage_valid,tick,ms);
    bool rest=sampled && d->sample.ma==0 &&
        d->sample.min_mv>=1500 && d->sample.max_mv<=4500 &&
        d->sample.max_mv-d->sample.min_mv<=100 && !d->sample.alarms &&
        !(d->control.latched & ~(1u<<SOC_LOW));
    if (rest && (!soc_resting || !continuous)) soc_rest_ms=ms;
    soc_resting=rest;
    if (sampled && d->soc.initialized) control_soc(&d->control,&d->config,soc_percent(&d->soc,&d->config),ms);
    previous_good=sampled;
    if (sampled) last_good_ms=ms;
    uint16_t active=control_third(&d->control);
    uint8_t sleep_conditions=0;
    if (voltage_valid) {
        if (!d->sample.ma) {
            if (d->sample.min_mv<=d->config.sleep_normal_mv) sleep_conditions|=1u;
            if (d->sample.min_mv<=d->config.sleep_low_mv) sleep_conditions|=2u;
        }
        if (active&((1u<<UV)|(1u<<PACK_UV))) sleep_conditions|=SLEEP_UV;
    }
    if (!continuous) sleep_tracking=0;
    const uint32_t delays[]={d->config.sleep_normal_minutes*60000u,
        d->config.sleep_low_minutes*60000u,UV_SHUTDOWN_MS};
    for (unsigned i=0;i<3;++i) {
        unsigned bit=1u<<i;
        if (!(sleep_conditions&bit)) continue;
        if (!(sleep_tracking&bit)) sleep_since[i]=ms;
        /* 允许已经发生的恢复充电完成。持续保护期间的计时不会被清零。 */
        if (bit==SLEEP_UV && d->sample.ma<0 && (d->sample.fet&CHARGE)) continue;
        if (ms-sleep_since[i]>=delays[i]) {powerdown(ms);break;}
    }
    sleep_tracking=sleep_conditions;
    if (d->afe_fault) active|=1u<<13;
    if (d->storage_fault) active|=1u<<14;
    history_observe(active,ms);
}

bool device_set_allowed(uint8_t allowed,uint32_t ms)
{
    if (ota_holding || update_active() || update_preparing() || mode>=SHUTDOWN_SAVE || allowed>(CHARGE|DISCHARGE) || (allowed && (!device.configured || factory_pending()))) return false;
    uint8_t previous=device.allowed;
    if (allowed==previous) return true;
    bool fresh=mode==SAMPLING && device.valid && ms-last_good_ms<=OUTPUT_SAMPLE_MAX_AGE_MS &&
        current_qualified(ms);
    if ((allowed & ~previous) && (!fresh || config_holding || ota_holding)) return false;
    /* 关闭请求即使没有新样本也生效。静默期保存请求，保持总线关闭。 */
    device.allowed=allowed;
    if (!fresh || config_holding || ota_holding) return mode!=SAMPLING || revoke_outputs(allowed,ms);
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
