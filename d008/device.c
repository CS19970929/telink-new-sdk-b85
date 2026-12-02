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
static bool config_pending, config_offline, boot_storage_pending, boot_logged;
static bool config_holding, ota_holding, command_shutdown_pending;
static uint32_t config_hold_ms, service_ms, command_shutdown_ms, quiet_ms;
static uint32_t last_sample_ms, last_failure_ms;
static bool failed_recently;
enum { UV_SHUTDOWN_MS=180000, MAX_SAMPLE_GAP_MS=1000, CONFIG_HOLD_MS=1200,
       CONFIG_RETRY_MS=5000, STORAGE_ATTEMPTS=3, COMMAND_REPLY_MS=500,
       OUTPUT_SAMPLE_MAX_AGE_MS=250 };
static unsigned config_attempts, soc_attempts, shutdown_errors;
static uint32_t config_retry_ms=0u-CONFIG_RETRY_MS, soc_retry_ms;
static bool shutdown_bus, shutdown_soc_saved;
static uint32_t shutdown_ms, shutdown_attempt_ms;
enum { SHUTDOWN_SAVE_MS=1800, SHUTDOWN_RETRY_MS=20, SHUTDOWN_FLASH_MARGIN_MS=700 };
typedef struct {bool active;uint32_t since;} DelayTimer;
static DelayTimer sleep_normal, sleep_low, sleep_uv, update_rest;
static bool soc_update_pending;
static const uint32_t soc_update_id=D008_SOC_UPDATE_ID, cycle_update_id=D008_CYCLE_UPDATE_ID;
typedef char SocPolicy[(D008_SOC_UPDATE_PERCENT<=101u && D008_CYCLE_UPDATE_COUNT<UINT16_MAX) ? 1 : -1];
static void powerdown(uint32_t ms);

static void reset_sleep(void)
{
    sleep_normal.active=sleep_low.active=sleep_uv.active=false;
}

static bool delay_reached(DelayTimer *timer,bool condition,uint32_t ms,uint32_t delay)
{
    if (!condition) {timer->active=false;return false;}
    if (!timer->active) {timer->active=true;timer->since=ms;}
    return ms-timer->since>=delay;
}

static bool ota_in_progress(void)
{
    return ota_holding || update_preparing() || update_active();
}

static void begin_setup(bool recalibrate)
{
    mode=SETUP; device.valid=device.sample_readable=device.hw_applied=false; config_holding=false;
    reset_sleep();
    update_rest.active=false;
    control_gap(&device.control);
    afe_begin(&device.config,recalibrate);
}

static void restore_soc(void)
{
    SocSnapshot saved;
    StoreResult status=store_open(SOC_DATA,&saved,sizeof(saved));
    if (status==STORE_VALID) (void)soc_restore(&device.soc,&device.config,&saved);
    soc_update_pending=device.soc.soc_id<soc_update_id || device.soc.cycle_id<cycle_update_id;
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
    Config defaults;
    config_defaults(&defaults,D008_CELLS,D008_NMC);
    StoreResult state=store_open_config(&device.config);
    if (state==STORE_IO_ERROR) device.storage_fault=true;
    if (state!=STORE_VALID) device.config=defaults;
    Config updated=device.config;
    bool changed=config_apply_defaults(&updated,&defaults,D008_DEFAULTS_ID);
    changed|=config_apply_updates(&updated);
    if (changed && config_valid(&updated)) device.config=updated;
    else if (changed) {
        changed=false;
        device.storage_fault=true;
    }
    /* 旧出厂事务号仅用于兼容原存储格式，不再阻塞运行或清其它域。 */
    if (device.config.factory_generation&1u) {
        device.config.factory_generation&=~1u;
        changed=true;
    }
    if (device.soc.initialized) {
        if (previous_capacity!=device.config.capacity_dah)
            soc_resize(&device.soc,previous_capacity,device.config.capacity_dah);
        if (previous_full!=device.config.full_mv || previous_empty!=device.config.empty_mv)
            soc_reset_endpoint(&device.soc);
    }
    device.configured=state==STORE_VALID && !changed;
    config_pending=!device.configured;
    config_offline=state==STORE_VALID && changed;
}

void device_init(void)
{
    load_config();
    device.allowed=device.configured ? CHARGE|DISCHARGE : 0;
    restore_runtime_storage();
    boot_storage_pending=config_pending;
    gpio_write(GPIO_PD7,1); dvc_bus_init();
    begin_setup(true);
}

static WriteResult save_soc(const Soc *candidate)
{
    store_deferred=false;
    if (!candidate->initialized || !device.configured) return WRITE_FAILED;
    if (!store_available(SOC_DATA) && store_open(SOC_DATA,NULL,sizeof(SocSnapshot))==STORE_IO_ERROR)
        return WRITE_FAILED;
    SocSnapshot s=soc_snapshot(candidate,&device.config);
    if (!store_append(SOC_DATA,&s,sizeof(s))) {
        if (!store_deferred) device.storage_fault=true;
        return store_deferred?WRITE_DEFERRED:WRITE_FAILED;
    }
    return WRITE_DONE;
}

SaveStep device_checkpoint(bool *soc_saved)
{
    if (update_active()) return SAVE_ERROR;
    if (!device.configured) return ota_holding?SAVE_DONE:SAVE_ERROR;
    if (!device.soc.initialized) *soc_saved=true;
    if (!*soc_saved) {
        WriteResult result=save_soc(&device.soc);
        if (result==WRITE_DEFERRED) return SAVE_WAIT;
        if (result==WRITE_FAILED) {
            device.storage_fault=true;
            return SAVE_ERROR;
        }
        *soc_saved=true;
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

/* 仅执行镜像明确携带的 SOC/循环次数更新。日常 SOC 不建档、不轮询保存。 */
static void service_soc(uint32_t ms)
{
    if (!soc_update_pending || !device.soc.initialized || soc_attempts>=STORAGE_ATTEMPTS)
        return;
    Soc candidate=device.soc;
    bool changed=false;
    if (candidate.soc_id<soc_update_id &&
        (D008_SOC_UPDATE_PERCENT<=100u ||
         (update_rest.active && ms-update_rest.since>=5000))) {
        unsigned value=D008_SOC_UPDATE_PERCENT<=100u?D008_SOC_UPDATE_PERCENT:
            soc_estimate(&device.config,&device.sample);
        soc_manual(&candidate,&device.config,value,ms);
        candidate.soc_id=soc_update_id;
        changed=true;
    }
    if (candidate.cycle_id<cycle_update_id) {
        soc_set_cycles(&candidate,&device.config,D008_CYCLE_UPDATE_COUNT);
        candidate.cycle_id=cycle_update_id;
        changed=true;
    }
    if (!changed || ms-soc_retry_ms<CONFIG_RETRY_MS) return;
    soc_retry_ms=ms;
    WriteResult result=save_soc(&candidate);
    if (result==WRITE_DONE) {
        device.soc=candidate;
        soc_attempts=0;
        soc_update_pending=candidate.soc_id<soc_update_id || candidate.cycle_id<cycle_update_id;
    } else if (result==WRITE_FAILED) {
        ++soc_attempts;
        device.storage_fault=true;
    }
}

static void silence(uint32_t ms)
{
    /* 随后完全停止 I²C 访问，连诊断和读请求也不得喂到硬件 WDT。 */
    (void)afe_disable_outputs(ms);
    device.valid=device.sample_readable=device.hw_applied=false; device.afe_fault=true;
    config_holding=false;
    device.outputs=(Outputs){0};
    afe_sample_gap();control_gap(&device.control);
    reset_sleep();update_rest.active=false;
    mode=QUIET; quiet_ms=ms;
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
    if (ota_holding) return;
    ota_holding=true;
    config_holding=false;
    /* AFE 失联时保持总线静默，由已启用的硬件看门狗关断。 */
    if (mode!=QUIET && !afe_confirm_off(service_ms)) silence(service_ms);
    device.outputs=(Outputs){0};
    device.sample.fet=0;
    device.valid=device.sample_readable=false;
    afe_sample_gap();control_gap(&device.control);reset_sleep();update_rest.active=false;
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

/* 正式 SCD 已配置且 MOS 关闭后才允许新建档。已存在有效记录的
 * 升级更新也允许在 AFE 静默时提交；不因普通 Flash 提交重启配置。 */
static void save_initial_config(uint32_t ms)
{
    Config before=device.config;
    store_deferred=false;
    if (!store_available(CONFIG_DATA)) load_config();
    bool changed=memcmp(&before,&device.config,sizeof(before))!=0;
    config_retry_ms=ms;
    if (device.configured || store_append(CONFIG_DATA,&device.config,sizeof(device.config))) {
        config_pending=config_offline=false;
        device.configured=true;
        config_attempts=0;
        if (boot_storage_pending) device.allowed=CHARGE|DISCHARGE;
        boot_storage_pending=false;
        restore_runtime_storage();
    } else if (!store_deferred) {
        device.storage_fault=true;
        ++config_attempts;
    }
    if (changed && mode!=QUIET) begin_setup(false);
}

static void service_shutdown(uint32_t ms)
{
    if (ms-shutdown_ms>=SHUTDOWN_SAVE_MS-SHUTDOWN_FLASH_MARGIN_MS) {
        device.storage_fault=true;
        finish_powerdown();
        return;
    }
    if (ms-shutdown_attempt_ms<SHUTDOWN_RETRY_MS ||
        blc_ll_getCurrentState()==BLS_LINK_STATE_CONN) return;
    if (!device.configured) {finish_powerdown();return;}
    SaveStep result=device_checkpoint(&shutdown_soc_saved);
    if (result==SAVE_DONE) {finish_powerdown();return;}
    if (result==SAVE_ERROR && ++shutdown_errors>=STORAGE_ATTEMPTS) {
        if (shutdown_soc_saved) {finish_powerdown();return;}
        /* SOC 已用尽重试次数，仍尝试保存独立日志域。 */
        shutdown_soc_saved=true;
        shutdown_errors=0;
    }
    if (result==SAVE_MORE) shutdown_errors=0;
    shutdown_attempt_ms=result==SAVE_MORE?ms-SHUTDOWN_RETRY_MS:ms;
}

bool device_service(uint32_t ms)
{
    service_ms=ms;
    if (config_holding && ms-config_hold_ms>=CONFIG_HOLD_MS) config_holding=false;
    if (mode==SHUTDOWN) return false;
    if (ota_in_progress()) return true;
    if (mode==SHUTDOWN_SAVE) {service_shutdown(ms);return false;}
    if (command_shutdown_pending) {
        if (ms-command_shutdown_ms<COMMAND_REPLY_MS &&
            (wired_reply_pending() || product_radio_reply_pending())) return true;
        powerdown(ms);
        return false;
    }

    switch (mode) {
    case SETUP: {
        AfeResult result=afe_setup_step(ms);
        if (result==AFE_ERROR || (result==AFE_OK &&
            !afe_read_profile(&device.config,&device.hw_profile))) {
            device.hw_error=4;
            silence(ms);
        } else if (result==AFE_OK) {
            mode=SAMPLING;
            device.hw_applied=true;
            device.hw_error=0;
            failed_recently=false;
        }
        break;
    }
    case QUIET:
        if (ms-quiet_ms>=5000) begin_setup(true);
        break;
    default: break;
    }

    if (config_pending && config_attempts<STORAGE_ATTEMPTS &&
        ms-config_retry_ms>=CONFIG_RETRY_MS && !wired_busy() &&
        ((mode==SETUP && afe_setup_safe()) || mode==SAMPLING ||
         (mode==QUIET && config_offline)))
        save_initial_config(ms);

    if (mode==SAMPLING && device.configured && device.valid && !device_busy()) {
        if (soc_update_pending) service_soc(ms);
        if (!wired_busy() && blc_ll_getCurrentState()!=BLS_LINK_STATE_CONN &&
            !store_prepare_idle(ms) && !store_deferred) device.storage_fault=true;
    }
    return true;
}

WriteResult device_set_config(const Config *c)
{
    if (!device.configured || command_shutdown_pending || mode>=SHUTDOWN_SAVE ||
        ota_in_progress() || c->cells!=device.config.cells || c->nmc!=device.config.nmc || !config_valid(c))
        return WRITE_FAILED;
    bool hardware=memcmp(&c->hw_ov_mv,&device.config.hw_ov_mv,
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
            config_pending=config_offline=true;
            config_attempts=0;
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
    }
    if (device.config.full_mv!=c->full_mv || device.config.empty_mv!=c->empty_mv)
        soc_reset_endpoint(&device.soc);
    if (memcmp(&device.config.sleep_low_mv,&c->sleep_low_mv,4*sizeof(uint16_t)))
        reset_sleep();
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
    if (command_shutdown_pending || ota_in_progress() ||
        !device.configured || mode>=SHUTDOWN_SAVE) return WRITE_FAILED;
    if (mode!=SAMPLING || !device.valid)
        return device.hw_error==4 ? WRITE_FAILED : WRITE_DEFERRED;
    (void)ms;
    if (group==RESET_CYCLE) return device_set_cycle(0);
    /* 保留旧命令编号，不再支持 OCV 重估、清日志或跨域恢复出厂。 */
    if (group==RESET_SOC || group==RESET_LOG || group==RESET_FACTORY) return WRITE_FAILED;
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

static void observe_faults(uint32_t ms)
{
    if (!device.configured) return;
    uint16_t active=control_third(&device.control);
    if (device.afe_fault) active|=1u<<13;
    if (device.storage_fault) active|=1u<<14;
    history_observe(active,ms);
}

/* 无效区间不进行积分、恢复判断或休眠计时；已锁存保护不会被清除。 */
static void sample_gap(uint32_t tick,uint32_t ms)
{
    device.valid=device.sample_readable=false;
    afe_sample_gap();
    control_gap(&device.control);
    reset_sleep();
    update_rest.active=false;
    if (device.configured && device.soc.initialized)
        soc_sample(&device.soc,&device.config,&device.sample,&device.outputs,false,false,tick,ms);
}

static void sample_error(AfeResult result,uint32_t tick,uint32_t ms)
{
    sample_gap(tick,ms);
    if (result==AFE_WAIT) return; /* 首次转换尚未完成，输出仍关闭。 */
    device.afe_fault=true;
    /* 一次失败立即撤销输出；短期再次失败或关断无法确认时进入静默。 */
    if (result==AFE_UNSAFE || (failed_recently && ms-last_failure_ms<=1000u) ||
        !afe_confirm_off(ms)) {
        silence(ms);
    } else {
        failed_recently=true;
        last_failure_ms=ms;
        device.outputs=(Outputs){0};
        device.sample.fet=0;
    }
    observe_faults(ms);
}

static bool sleep_due(uint32_t ms)
{
    const Config *c=&device.config;
    const Sample *s=&device.sample;
    bool idle=s->ma==0;
    bool uv=(control_third(&device.control)&((1u<<UV)|(1u<<PACK_UV)))!=0;
    bool normal=delay_reached(&sleep_normal,idle && s->min_mv<=c->sleep_normal_mv,
                              ms,c->sleep_normal_minutes*60000u);
    bool low=delay_reached(&sleep_low,idle && s->min_mv<=c->sleep_low_mv,
                           ms,c->sleep_low_minutes*60000u);
    bool trip=delay_reached(&sleep_uv,uv,ms,UV_SHUTDOWN_MS);
    return normal || low || (trip && !(s->ma<0 && (s->fet&CHARGE)));
}

void device_measure(uint32_t tick,uint32_t ms)
{
    Device *d=&device;
    if (mode>=SHUTDOWN_SAVE) return;
    if (mode!=SAMPLING || ota_in_progress()) {
        /* 正常 OTA 已在 START 准备阶段核验关断；不访问静默 AFE。 */
        if (mode==SAMPLING && (d->outputs.drive || d->outputs.balance || d->sample.fet)) {
            if (!afe_confirm_off(ms)) silence(ms);
            d->outputs=(Outputs){0};
            d->sample.fet=0;
        }
        sample_gap(tick,ms);
        observe_faults(ms);
        return;
    }
    if (d->valid && ms-last_sample_ms>MAX_SAMPLE_GAP_MS) {
        sample_error(AFE_UNSAFE,tick,ms);
        return;
    }

    Sample next={0};
    AfeResult result=afe_sample(&d->config,ms,&next);
    if (result==AFE_PARTIAL) {
        bool already_off=d->sample_readable && !d->valid && !d->outputs.drive &&
                         !d->outputs.balance && !next.fet;
        sample_gap(tick,ms);
        if (!already_off && !afe_confirm_off(ms)) {silence(ms);observe_faults(ms);return;}
        d->sample=next;d->sample.fet=0;
        d->outputs=(Outputs){0};
        d->sample_readable=true;d->afe_fault=true;
        /* 仅保留硬件锁存和诊断数据，不另跑一套软件保护。 */
        d->control.hw_faults|=next.alarms&(COV|CUV|OCD|OCC|SCD);
        d->sample_tick_32k=pm_get_32k_tick();
        observe_faults(ms);
        return;
    }
    if (result!=AFE_OK) {sample_error(result,tick,ms);return;}

    d->sample=next;
    d->valid=d->sample_readable=true;
    last_sample_ms=ms;
    d->sample_tick_32k=pm_get_32k_tick();
    d->afe_fault=false;
    if (!d->configured) {
        if (next.fet && !afe_confirm_off(ms)) silence(ms);
        return;
    }

    Outputs out=control_sample(&d->control,&d->config,&d->sample,ms,
                               config_holding?0:d->allowed,
                               next.current_qualified,gpio_read(GPIO_PB1)!=0);
    if (!afe_apply_outputs(out.drive,out.balance,out.ack,&d->sample,ms)) {
        sample_error(AFE_UNSAFE,tick,ms);
        return;
    }
    d->outputs=out;
    if (out.ack) control_acknowledged(&d->control,out.ack,d->sample.alarms);

    soc_sample(&d->soc,&d->config,&d->sample,&out,true,true,tick,ms);
    if (d->soc.initialized) control_soc(&d->control,&d->config,soc_percent(&d->soc,&d->config),ms);

    if (soc_update_pending && D008_SOC_UPDATE_PERCENT==101u && d->soc.soc_id<soc_update_id) {
        bool rest=!next.ma && next.min_mv>=1500 && next.max_mv<=4500 &&
            next.max_mv-next.min_mv<=100 && !next.alarms &&
            !(d->control.latched&~(1u<<SOC_LOW));
        (void)delay_reached(&update_rest,rest,ms,5000);
    }
    observe_faults(ms);
    if (sleep_due(ms)) powerdown(ms);
}

bool device_set_allowed(uint8_t allowed,uint32_t ms)
{
    if (ota_in_progress() || mode>=SHUTDOWN_SAVE || allowed>(CHARGE|DISCHARGE) || (allowed && !device.configured)) return false;
    uint8_t previous=device.allowed;
    if (allowed==previous) return true;
    bool fresh=mode==SAMPLING && device.valid && ms-last_sample_ms<=OUTPUT_SAMPLE_MAX_AGE_MS &&
        device.sample.current_qualified;
    if ((allowed & ~previous) && (!fresh || config_holding)) return false;
    /* 关闭请求即使没有新样本也生效。静默期保存请求，保持总线关闭。 */
    device.allowed=allowed;
    if (!fresh || config_holding) return mode!=SAMPLING || revoke_outputs(allowed,ms);
    Sample command_sample=device.sample;
    command_sample.current_fresh=false;
    Outputs next=control_sample(&device.control,&device.config,&command_sample,ms,allowed,
                                true,gpio_read(GPIO_PB1)!=0);
    if (!afe_apply_outputs(next.drive,next.balance,0,&device.sample,ms)) {
        device.allowed &= previous;
        silence(ms);
        return false;
    }
    device.outputs=next;
    return true;
}
