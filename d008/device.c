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
static enum { SETUP, SAMPLING, QUIET, SHUTDOWN_SAVE, SHUTDOWN } mode;
static bool params_dirty, space_pending, was_connected;
static bool config_holding, ota_holding;
static uint8_t afe_fail_count;
enum { AFE_FAIL_LIMIT=5 };
static uint32_t config_hold_ms;
static uint32_t quiet_ms, sleep_since[3];
static uint8_t sleep_tracking;
enum { SLEEP_UV=4, UV_SHUTDOWN_MS=180000 };
static uint32_t service_ms, command_shutdown_ms;
enum { CONFIG_HOLD_MS=1200 };
enum { CONFIG_RETRY_MS=5000, STORAGE_ATTEMPTS=3 };
static unsigned config_attempts, soc_attempts, shutdown_errors;
static uint32_t config_retry_ms=0u-CONFIG_RETRY_MS;
static bool command_shutdown_pending, shutdown_bus, shutdown_soc_saved;
static void powerdown(uint32_t ms);
static uint32_t shutdown_ms, shutdown_attempt_ms;
enum { SHUTDOWN_SAVE_MS=1800, SHUTDOWN_RETRY_MS=20, SHUTDOWN_FLASH_MARGIN_MS=700 };
enum { COMMAND_REPLY_MS = 500 };
static bool soc_init_pending;
static uint32_t soc_retry_ms, soc_rest_ms;
static bool soc_resting;
static const uint32_t soc_update_id=D008_SOC_UPDATE_ID, cycle_update_id=D008_CYCLE_UPDATE_ID;
typedef char SocPolicy[(D008_SOC_UPDATE_PERCENT<=101u && D008_CYCLE_UPDATE_COUNT<UINT16_MAX) ? 1 : -1];

static bool ota_in_progress(void)
{
    return ota_holding || update_preparing() || update_active();
}

static void begin_setup(bool recalibrate)
{
    mode=SETUP; device.valid=device.sample_readable=device.hw_applied=false; config_holding=false;
    soc_resting=false;
    afe_reset_safety();
    afe_fail_count=0;
    sleep_tracking=0;
    control_gap(&device.control);
    afe_begin(&device.config,recalibrate);
}

static void load_config(void)
{
    Config defaults;
    config_defaults(&defaults,D008_CELLS,D008_NMC);
    StoreResult state=store_open_config(&device.config);
    if (state!=STORE_VALID) {
        device.config=defaults;
        if (state==STORE_IO_ERROR) device.storage_fault=true;
    }
    Config updated=device.config;
    bool changed=state!=STORE_VALID;
    /* 产品装配以固件为准，无需人为提高默认更新编号。保留 SN/生产校准。 */
    if (updated.cells!=defaults.cells || updated.nmc!=defaults.nmc) {
        memcpy(&updated,&defaults,__builtin_offsetof(Config,offset_ma));
        changed=true;
    }
    changed|=config_apply_defaults(&updated,&defaults,D008_DEFAULTS_ID);
    changed|=config_apply_updates(&updated);
    if (updated.factory_generation) {updated.factory_generation=0;changed=true;}
    if (!config_valid(&updated)) {
        updated=defaults;
        changed=true;
        device.storage_fault=true;
    }
    device.config=updated;
    device.configured=config_valid(&device.config);
    params_dirty=changed;
}

void device_init(void)
{
    load_config();
    device.allowed=device.configured?CHARGE|DISCHARGE:0;
    SocSnapshot saved;
    StoreResult state=store_open(SOC_DATA,&saved,sizeof(saved));
    soc_init_pending=state!=STORE_VALID || !soc_restore(&device.soc,&device.config,&saved);
    if (!soc_init_pending && saved.capacity_dah!=device.config.capacity_dah) soc_init_pending=true;
    StoreResult log=store_open_log();
    if (state==STORE_IO_ERROR || log==STORE_IO_ERROR) device.storage_fault=true;
    history_note(1,0);
    space_pending=true;
    gpio_write(GPIO_PD7,1); dvc_bus_init();
    begin_setup(true);
}

static WriteResult persist_config(const Config *c)
{
    store_deferred=false;
    if (!store_available(CONFIG_DATA) && store_open_config(NULL)==STORE_IO_ERROR) return WRITE_FAILED;
    if (store_append(CONFIG_DATA,c,sizeof(*c))) {
        space_pending=true;
        return WRITE_DONE;
    }
    if (store_deferred) return WRITE_DEFERRED;
    if (!store_available(CONFIG_DATA)) {
        Config actual;
        if (store_open_config(&actual)==STORE_VALID && !memcmp(c,&actual,sizeof(actual))) {
            space_pending=true;
            return WRITE_DONE;
        }
    }
    return WRITE_FAILED;
}

static WriteResult save_soc(const Soc *candidate)
{
    store_deferred=false;
    if (!candidate->initialized || !device.configured) return WRITE_FAILED;
    /* 运行中重扫只恢复索引，绝不将当前 SOC 回滚到旧快照。 */
    if (!store_available(SOC_DATA) && store_open(SOC_DATA,NULL,sizeof(SocSnapshot))==STORE_IO_ERROR)
        return WRITE_FAILED;
    SocSnapshot s=soc_snapshot(candidate,&device.config);
    if (!store_append(SOC_DATA,&s,sizeof(s))) {
        if (!store_deferred) device.storage_fault=true;
        return store_deferred?WRITE_DEFERRED:WRITE_FAILED;
    }
    soc_init_pending=false;
    space_pending=true;
    return WRITE_DONE;
}

SaveStep device_checkpoint(bool *soc_saved)
{
    if (update_active()) return SAVE_ERROR;
    if (!device.configured || !device.soc.initialized) *soc_saved=true;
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
    Soc candidate=device.soc;
    if (!candidate.initialized) return;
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
        else {++soc_attempts;if (result==WRITE_FAILED) device.storage_fault=true;}
    }
}

static void silence(uint32_t ms)
{
    /* 随后完全停止 I²C 访问，连诊断和读请求也不得喂到硬件 WDT。 */
    if (afe_confirm_off(ms)) device.sample.fet=0;
    device.valid=device.sample_readable=device.hw_applied=false; device.afe_fault=true;
    config_holding=false;
    device.outputs=(Outputs){0};
    afe_reset_safety(); control_gap(&device.control);
    device.control.balance=0;
    mode=QUIET; quiet_ms=ms; afe_fail_count=0;
    history_observe(control_third(&device.control)|(1u<<13)|(device.storage_fault?(1u<<14):0),ms);
}

static bool revoke_outputs(uint8_t allowed,uint32_t ms)
{
    uint8_t keep=((allowed&CHARGE)?0x03u:0u) | ((allowed&DISCHARGE)?0x0cu:0u);
    uint8_t drive=device.outputs.drive & keep & ~device.outputs.reverse_modes;
    if (drive==device.outputs.drive && !(device.sample.fet&~allowed)) return true;
    if (!afe_set_mos(drive) || !afe_read_fets(&device.sample.fet) ||
        (!(drive&2u) && (device.sample.fet&CHARGE)) ||
        (!(drive&8u) && (device.sample.fet&DISCHARGE))) {
        silence(ms);
        return false;
    }
    device.outputs.drive=drive;
    device.outputs.reverse_modes=0;
    if (afe_set_balance(0,ms)) device.outputs.balance=0;
    return true;
}

bool device_refresh_hw(void)
{
    if (mode!=SAMPLING || !device.configured || !device.hw_applied || update_active()) return false;
    AfeResult result=afe_verify_profile(&device.config,&device.hw_profile);
    if (result==AFE_UNSAFE) {device.hw_error=4;silence(service_ms);}
    return result==AFE_OK;
}

bool device_busy(void)
{
    return command_shutdown_pending || config_holding || ota_in_progress() ||
        mode==SETUP || mode>=SHUTDOWN_SAVE;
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
    if (mode!=QUIET) {
        if (!afe_confirm_off(service_ms)) silence(service_ms);
        else device.sample.fet=0;
    }
    device.outputs=(Outputs){0};
}

void device_release_ota(void)
{
    ota_holding=false;
    control_gap(&device.control);
    afe_reset_safety();
    sleep_tracking=0;
    soc_resting=false;
    device.soc.pending_endpoint=device.soc.direction=0;
}

static void finish_powerdown(void)
{
    mode=SHUTDOWN;
    if (shutdown_bus && !afe_shutdown()) device.afe_fault=true;
    gpio_write(GPIO_PC4,0);
}

static void save_initial_config(uint32_t ms)
{
    config_retry_ms=ms;
    WriteResult result=persist_config(&device.config);
    if (result==WRITE_DONE) {
        params_dirty=false;
        config_attempts=0;
    } else {
        ++config_attempts;
        if (result==WRITE_FAILED) device.storage_fault=true;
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
    bool connected=blc_ll_getCurrentState()==BLS_LINK_STATE_CONN;
    if (was_connected && !connected) {
        space_pending=true;
        config_attempts=soc_attempts=0;
    }
    was_connected=connected;
    if (mode==SETUP) {
        AfeResult result=afe_setup_step(ms);
        if (result==AFE_ERROR || (result==AFE_OK &&
            !afe_read_profile(&device.config,&device.hw_profile))) {
            device.hw_error=4;
            silence(ms);
        } else if (result==AFE_OK) {
            mode=SAMPLING;
            device.hw_applied=true;
            device.hw_error=0;
            afe_fail_count=0;
        }
    } else if (mode==QUIET && ms-quiet_ms>=5000) begin_setup(true);

    /* 存储建档不再阻塞 AFE 或正常输出，仅在实际有任务时有限重试。 */
    if (mode!=SETUP && params_dirty && device.configured && !wired_busy() &&
        config_attempts<STORAGE_ATTEMPTS && ms-config_retry_ms>=CONFIG_RETRY_MS)
        save_initial_config(ms);

    if (mode!=SETUP && space_pending && !connected && !wired_busy()) {
        space_pending=false;
        if (!store_prepare_space(CONFIG_DATA) && !store_deferred) device.storage_fault=true;
        if (!store_prepare_space(SOC_DATA) && !store_deferred) device.storage_fault=true;
    }
    if (mode==SAMPLING && device.valid && device.configured && !device_busy() &&
        soc_attempts<STORAGE_ATTEMPTS && ms-soc_retry_ms>=CONFIG_RETRY_MS &&
        (soc_init_pending || device.soc.cycle_id<cycle_update_id ||
         (device.soc.soc_id<soc_update_id &&
          (D008_SOC_UPDATE_PERCENT<=100u || (soc_resting && ms-soc_rest_ms>=5000))))) {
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
    if (!memcmp(c,&device.config,sizeof(*c)) && !params_dirty) return WRITE_DONE;
    bool hardware=memcmp(&c->hw_ov_mv,&device.config.hw_ov_mv,
               (const uint8_t *)&c->hw_ov_release_mv-(const uint8_t *)&c->hw_ov_mv)!=0;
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
    WriteResult result=persist_config(c);
    if (result!=WRITE_DONE) {
        if (result==WRITE_FAILED) {
            /* RAM 与已验证 AFE 配置继续生效；不因业务 Flash 失败关 MOS。 */
            config_holding=false;
            device.storage_fault=true;
            params_dirty=true;
            config_attempts=0;
            if (hardware) device.hw_error=3;
        }
        return result;
    }
    params_dirty=false;
    config_attempts=0;
    if (device.config.capacity_dah!=c->capacity_dah) {
        soc_resize(&device.soc,device.config.capacity_dah,c->capacity_dah);
        soc_init_pending=true;
        soc_attempts=0;
    }
    if (device.config.full_mv!=c->full_mv || device.config.empty_mv!=c->empty_mv)
        soc_reset_endpoint(&device.soc);
    if (memcmp(&device.config.sleep_low_mv,&c->sleep_low_mv,4*sizeof(uint16_t)))
        sleep_tracking=0;
    if (memcmp(c->sw,device.config.sw,sizeof(c->sw)) ||
        memcmp(&c->hw_ov_release_mv,&device.config.hw_ov_release_mv,4*sizeof(uint16_t)))
        control_gap(&device.control);
    device.config=*c;
    if (!hardware) return WRITE_DONE;

    /* 主循环逐个寄存器同步。RTU 在实际读回前保留原请求。 */
    device.hw_error=0;
    begin_setup(false);
    bls_pm_setSuspendMask(SUSPEND_DISABLE);
    return WRITE_DONE;
}

WriteResult device_restore(unsigned group,uint32_t ms)
{
    if (command_shutdown_pending || ota_in_progress() ||
        !device.configured || mode>=SHUTDOWN_SAVE) return WRITE_FAILED;
    if (mode!=SAMPLING || !device.valid)
        return device.hw_error==4 ? WRITE_FAILED : WRITE_DEFERRED;
    if (group==RESET_SOC) {
        if (!soc_resting || ms-soc_rest_ms<5000) return WRITE_FAILED;
        return device_set_soc(soc_estimate(&device.config,&device.sample),ms);
    }
    if (group==RESET_CYCLE) return device_set_cycle(0);
    if (group==RESET_LOG || group==RESET_FACTORY) return WRITE_FAILED;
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

/* 单次普通异常不撤销正常驱动；安全续流资格不能跨失败沿用。 */
static void sample_failed(uint32_t ms,bool confirmed)
{
    control_gap(&device.control);
    soc_resting=false;
    afe_reset_safety();
    sleep_tracking=0;
    device.valid=false;
    if (confirmed || ++afe_fail_count>=AFE_FAIL_LIMIT) {
        silence(ms);
        return;
    }
    uint8_t forced_reverse=device.outputs.reverse_modes &
        (((device.outputs.drive&3u)==3u?3u:0u)|((device.outputs.drive&12u)==12u?12u:0u));
    if (forced_reverse) {
        uint8_t drive=device.outputs.drive & ~forced_reverse;
        /* 这是撤销保护侧临时放行，不是撤销正常充放电许可。 */
        if (!afe_set_mos(drive) || !afe_read_fets(&device.sample.fet) ||
            (!(drive&2u) && (device.sample.fet&CHARGE)) ||
            (!(drive&8u) && (device.sample.fet&DISCHARGE))) {silence(ms);return;}
        device.outputs.drive=drive;
        device.outputs.reverse_modes&=~forced_reverse;
    }
}

void device_cycle_gap(void)
{
    control_gap(&device.control);
    afe_reset_safety();
    sleep_tracking=0;
    soc_resting=false;
    device.soc.pending_endpoint=device.soc.direction=0;
}

void device_measure(uint32_t ms)
{
    Device *d=&device;
    if (mode!=SAMPLING) return;
    if (ota_in_progress()) {
        /* 升级中不积分、不改业务参数；健康 AFE 保持 WDT 通信，失联不阻断 OTA。 */
        if (d->outputs.drive || d->sample.fet) {
            if (!afe_confirm_off(ms)) {silence(ms);return;}
            d->outputs=(Outputs){0};d->sample.fet=0;
        }
        AfeResult heartbeat=afe_ota_heartbeat();
        if (heartbeat==AFE_UNSAFE || (heartbeat!=AFE_OK && ++afe_fail_count>=AFE_FAIL_LIMIT)) silence(ms);
        else if (heartbeat==AFE_OK) afe_fail_count=0;
        return;
    }
    Sample next={0};
    AfeResult result=afe_sample(&d->config,ms,&next);
    d->control.hw_faults|=next.alarms&(COV|CUV|OCD|OCC|SCD);
    if (next.alarms&IWT) {
        uint8_t remaining;
        if (d->afe_fault && afe_ack(IWT,&remaining) && !(remaining&IWT)) result=AFE_WAIT;
        else result=AFE_UNSAFE;
    }
    if (result!=AFE_OK) {
        if (result==AFE_PARTIAL) {
            d->sample=next;
            d->sample_readable=true;
            d->sample_tick_32k=pm_get_32k_tick();
        } else d->sample_readable=false;
        /* 已经验证的硬件短路不是普通采样错误。 */
        if ((next.alarms&SCD) && d->outputs.drive) {
            if (!afe_confirm_off(ms)) result=AFE_UNSAFE;
            else {d->outputs=(Outputs){0};d->sample.fet=0;}
        }
        if (result==AFE_WAIT && !d->valid && !d->outputs.drive) {
            control_gap(&d->control);
            return;
        }
        sample_failed(ms,result==AFE_UNSAFE);
        if (d->configured && d->soc.initialized)
            soc_sample(&d->soc,&d->config,&d->sample,&d->outputs,false,ms);
        goto observe;
    }
    d->sample=next;
    d->sample_readable=true;
    d->sample_tick_32k=pm_get_32k_tick();
    d->valid=true;
    if (!d->configured) {
        if (next.fet && !afe_confirm_off(ms)) silence(ms);
        return;
    }

    AfeSafety safety=afe_safety(&next,ms,gpio_read(GPIO_PB1)!=0);
    Outputs out=control_sample(&d->control,&d->config,&next,ms,
        (ota_in_progress() || config_holding)?0:d->allowed,safety.oc_release);
    afe_plan_outputs(&out,safety);
    bool changing=d->outputs.drive!=out.drive;
    bool closing=(d->outputs.drive & ~out.drive)!=0;
    unsigned forced_off=(!(out.drive&2u)?CHARGE:0) | (!(out.drive&8u)?DISCHARGE:0);
    bool mos_ok=afe_set_mos(out.drive);
    if (mos_ok && changing) mos_ok=afe_read_fets(&d->sample.fet);
    if (mos_ok && (d->sample.fet&forced_off)) {
        /* 有效读回证明应关未关，立即处理。 */
        sample_failed(ms,true);
        goto observe;
    }
    if (!mos_ok) {
        sample_failed(ms,closing || (d->sample.fet&forced_off));
        if (mode!=SAMPLING) goto observe;
    } else {
        uint8_t remaining;
        d->outputs.drive=out.drive;
        d->outputs.reverse_modes=out.reverse_modes;
        d->outputs.full_trip=out.full_trip;
        d->outputs.empty_trip=out.empty_trip;
        if (out.ack && afe_ack(out.ack,&remaining)) {
            control_acknowledged(&d->control,out.ack,remaining);
            d->sample.alarms=remaining;
        }
        if (afe_set_balance(out.balance,ms)) {
            d->outputs.balance=out.balance;
            afe_fail_count=0;
            d->afe_fault=false;
        } else {
            /* 均衡失败不直接关正常 MOS，持续不能控制才确认 AFE 故障。 */
            d->control.balance=d->outputs.balance;
            if (++afe_fail_count>=AFE_FAIL_LIMIT) {silence(ms);goto observe;}
        }
    }

    soc_sample(&d->soc,&d->config,&d->sample,&d->outputs,true,ms);
    bool rest=d->sample.ma==0 && d->sample.min_mv>=1500 && d->sample.max_mv<=4500 &&
        d->sample.max_mv-d->sample.min_mv<=100 && !d->sample.alarms &&
        !(d->control.latched & ~(1u<<SOC_LOW));
    if (rest && !soc_resting) soc_rest_ms=ms;
    soc_resting=rest;
    if (d->soc.initialized) control_soc(&d->control,&d->config,soc_percent(&d->soc,&d->config),ms);

    uint8_t sleep_conditions=0;
    uint16_t active=control_third(&d->control);
    if (!d->sample.ma) {
        if (d->sample.min_mv<=d->config.sleep_normal_mv) sleep_conditions|=1u;
        if (d->sample.min_mv<=d->config.sleep_low_mv) sleep_conditions|=2u;
    }
    if (active&((1u<<UV)|(1u<<PACK_UV))) sleep_conditions|=SLEEP_UV;
    const uint32_t delays[]={d->config.sleep_normal_minutes*60000u,
        d->config.sleep_low_minutes*60000u,UV_SHUTDOWN_MS};
    for (unsigned i=0;i<3;++i) {
        unsigned bit=1u<<i;
        if (!(sleep_conditions&bit)) continue;
        if (!(sleep_tracking&bit)) sleep_since[i]=ms;
        if (bit==SLEEP_UV && d->sample.ma<0 && (d->sample.fet&CHARGE)) continue;
        if (ms-sleep_since[i]>=delays[i]) {powerdown(ms);break;}
    }
    sleep_tracking=sleep_conditions;
observe:
    if (d->configured) {
        uint16_t faults=control_third(&d->control);
        if (d->afe_fault) faults|=1u<<13;
        if (d->storage_fault) faults|=1u<<14;
        history_observe(faults,ms);
    }
}

bool device_set_allowed(uint8_t allowed,uint32_t ms)
{
    if (ota_in_progress() || mode>=SHUTDOWN_SAVE || allowed>(CHARGE|DISCHARGE) ||
        (allowed && !device.configured)) return false;
    uint8_t previous=device.allowed;
    if (allowed==previous) return true;
    device.allowed=allowed;
    /* 开启只更新许可，必须等下一次完整采样和保护判断；关闭立即执行。 */
    if ((previous&~allowed) && mode==SAMPLING)
        return revoke_outputs(allowed,ms);
    return true;
}
