#include "tl_common.h"
#include "drivers.h"
#include "app.h"
#include "classic_upgrade.h"
#include "dvc_bus.h"
#include "link.h"
#include <string.h>

BmsParameters Parameters;
CellInfoReport g_stCellInfoReport;
SocEstimate SOC_Enhance_Element;
Protection FaultState;
BmsStatus SystemStatus;
BmsErrors System_ErrFlag;

static bool MosEnable=true, BalanceEnable=true, AfeEnable=true, SleepEnable=true;
static bool setup_running, retry_pending, zero_required=true, read_failing;
static uint32_t setup_since, setup_retry_at, read_fail_since;
static bool ota_hold, shutdown_safe, cut_power;
static uint32_t shutdown_since, shutdown_fail_safe_at;
static uint8_t balance_first, sleep_tracking, storage_errors, seed_domains;
static uint32_t sleep_since[3], storage_since, seed_since, seed_attempt;
static bool seed_started;

static enum { APPLY_IDLE, APPLY_DVC, APPLY_VERIFIED, APPLY_FAILED } applying;
static BmsParameters pending_parameters;
static bool cancel_apply;
static uint32_t apply_since;

static struct {
    SocRecord soc;
    LogImage log;
    bool soc_done, log_done, failed;
} checkpoint;
static uint32_t checkpoint_at, checkpoint_since;

enum {
    AFE_SETUP_MS=2800, AFE_RETRY_MS=5000, AFE_READ_FAILURE_MS=1000,
    DVC_APPLY_MS=1600, STORE_START_MS=4000, STORAGE_SHUTDOWN_MS=300000,
    UV_SHUTDOWN_MS=180000, SHUTDOWN_MIN_MS=150, SHUTDOWN_SAVE_MS=1800,
    SHUTDOWN_CHECK_MS=10
};

static bool ota_running(void)
{
    return ota_hold || update_preparing() || update_active();
}

static void storage_result(FlashDomain domain,FlashResult result,uint32_t ms)
{
    uint8_t bit=1u<<domain;
    if (result==FLASH_FAILED) {
        if (!storage_errors) {
            storage_since=ms;
            Log_Event(LOG_FLASH,ms);
        }
        storage_errors|=bit;
    } else if (result==FLASH_SAVED) storage_errors&=~bit;
    System_ErrFlag.storage=storage_errors!=0;
}

void InitFlashData(void)
{
    FlashResult config_status=Flash_LoadConfig(&Parameters);
    if (config_status!=FLASH_LOADED) {
        Parameters_Defaults(&Parameters);
        seed_domains|=1u<<CONFIG_DATA;
    }
    BmsParameters updated=Parameters;
    if (Classic_UpgradeConfig(&updated) && Parameters_Valid(&updated)) {
        Parameters=updated;
        seed_domains|=1u<<CONFIG_DATA;
    }
    unsigned dah=Parameters.OtherElement.u16Soc_Ah;
    SocRecord stored;
    FlashResult soc_status=Flash_LoadSoc(&stored);
    if (soc_status!=FLASH_LOADED || !Soc_Restore(&SOC_Enhance_Element,&stored,dah)) {
        Soc_Init(&SOC_Enhance_Element,dah);
        seed_domains|=1u<<SOC_DATA;
    } else if (stored.capacity_dah!=dah) seed_domains|=1u<<SOC_DATA;
    if (Classic_UpgradeSoc(&SOC_Enhance_Element)) seed_domains|=1u<<SOC_DATA;

    LogImage log={0};
    FlashResult log_status=Flash_LoadLog(&log);
    if (log_status!=FLASH_LOADED) log=(LogImage){0};
    if (Classic_UpgradeLog(&log)) seed_domains|=1u<<EVENT_DATA;
    Log_Restore(&log);
    Log_Event(LOG_START,0);
    storage_result(CONFIG_DATA,config_status,0);
    storage_result(SOC_DATA,soc_status,0);
    storage_result(EVENT_DATA,log_status,0);

    for (unsigned i=Parameters.OtherElement.u16Sys_SeriesNum;i<CLASSIC_CELL_WORDS;++i)
        g_stCellInfoReport.u16VCell[i]=NO_CELL;
}

void InitAFE(void)
{
    gpio_write(GPIO_PD7,1);
    dvc_bus_init();
}

static bool turn_off(uint32_t ms)
{
    SystemStatus.drive=0;
    SystemStatus.balance=0;
    if (!Dvc_ConfirmOff(ms)) return false;
    g_stCellInfoReport.fet=0;
    return true;
}

static void afe_error(uint32_t ms,bool reset)
{
    if (!System_ErrFlag.afe) Log_Event(LOG_AFE1,ms);
    System_ErrFlag.afe=true;
    zero_required|=reset;
    SystemStatus.afe_ready=SystemStatus.sample_ok=false;
    setup_running=read_failing=false;
    if (applying==APPLY_DVC || applying==APPLY_VERIFIED) applying=APPLY_FAILED;
    (void)turn_off(ms);
    /* 此前已配置 4 秒 I²C watchdog 的 AFE 需要停止总线访问。 */
    setup_retry_at=ms+AFE_RETRY_MS;
    retry_pending=true;
    if (SystemStatus.shutting_down && shutdown_safe) {
        shutdown_safe=false;
        shutdown_fail_safe_at=setup_retry_at;
    }
    Protection_Gap(&FaultState);
    sleep_tracking=0;
}

static const BmsParameters *hardware_parameters(void)
{
    return applying==APPLY_DVC || applying==APPLY_VERIFIED ? &pending_parameters : &Parameters;
}

static void abandon_apply(void)
{
    if (applying!=APPLY_DVC && applying!=APPLY_VERIFIED) return;
    applying=APPLY_FAILED;
    setup_running=false;
    SystemStatus.afe_ready=SystemStatus.sample_ok=false;
    retry_pending=false;
}

static void seed_flash(uint32_t ms)
{
    if (!seed_domains || ota_running() || SystemStatus.shutting_down || applying!=APPLY_IDLE) return;
    if (!seed_started) {seed_started=true; seed_since=ms; seed_attempt=ms-10u;}
    if (ms-seed_since>STORE_START_MS) {seed_domains=0;return;}
    if (ms-seed_attempt<10u) return;
    seed_attempt=ms;
    FlashResult result;
    if (seed_domains&(1u<<CONFIG_DATA)) {
        result=Flash_SaveConfig(&Parameters);
        if (result!=FLASH_WAIT) seed_domains&=~(1u<<CONFIG_DATA);
        storage_result(CONFIG_DATA,result,ms);
    } else if (seed_domains&(1u<<SOC_DATA)) {
        result=Flash_SaveSoc(&SOC_Enhance_Element.value);
        if (result!=FLASH_WAIT) seed_domains&=~(1u<<SOC_DATA);
        storage_result(SOC_DATA,result,ms);
    } else {
        LogImage log;
        Log_Image(&log);
        result=Flash_SaveLog(&log);
        if (result!=FLASH_WAIT) seed_domains&=~(1u<<EVENT_DATA);
        storage_result(EVENT_DATA,result,ms);
    }
}

void App_AFE_Init(uint32_t ms)
{
    if (cancel_apply) {
        abandon_apply();
        applying=APPLY_IDLE;
        cancel_apply=false;
    }
    if ((applying==APPLY_DVC || applying==APPLY_VERIFIED) &&
        (ms-apply_since>=DVC_APPLY_MS || ota_running() || SystemStatus.shutting_down || !AfeEnable))
        abandon_apply();

    if (!AfeEnable || SystemStatus.shutting_down || SystemStatus.afe_ready || ota_running() ||
        (retry_pending && (int32_t)(ms-setup_retry_at)<0)) {
        seed_flash(ms);
        return;
    }
    retry_pending=false;
    if (!setup_running) {
        setup_since=ms;
        if (!Parameters_Valid(hardware_parameters())) {
            afe_error(ms,false);
            return;
        }
        Dvc_Begin(hardware_parameters(),zero_required);
        setup_running=true;
    }
    AfeResult result=Dvc_SetupStep(ms);
    if (result==AFE_WAIT && ms-setup_since<AFE_SETUP_MS) {
        seed_flash(ms);
        return;
    }
    DvcProfile profile;
    if (result!=AFE_OK || !Dvc_ReadProfile(hardware_parameters(),&profile)) {
        afe_error(ms,result==AFE_RESET);
        return;
    }
    zero_required=false;
    setup_running=false;
    SystemStatus.afe_ready=true;
    seed_flash(ms);
}

static bool output(uint8_t drive,uint32_t balance,uint32_t ms)
{
    uint8_t fed;
    uint8_t forbidden=(drive&2u ? 0 : CHARGE)|(drive&8u ? 0 : DISCHARGE)|0x0cu;
    if (!Dvc_SetOutputs(drive,balance,ms) || !Dvc_ReadFets(&fed) || (fed&forbidden)) {
        afe_error(ms,false);
        return false;
    }
    SystemStatus.drive=drive;
    SystemStatus.balance=balance;
    g_stCellInfoReport.fet=fed;
    return true;
}

static void stop_transient_outputs(uint32_t ms)
{
    uint8_t drive=SystemStatus.drive;
    if ((drive&3u)==2u) drive&=~3u;
    if ((drive&12u)==8u) drive&=~12u;
    if (drive!=SystemStatus.drive || SystemStatus.balance) (void)output(drive,0,ms);
}

static void App_MOS_Relay_Ctrl(uint32_t ms,uint8_t reverse)
{
    bool allow=MosEnable && SystemStatus.afe_ready && SystemStatus.sample_ok &&
        !SystemStatus.shutting_down && !ota_running() && applying!=APPLY_DVC && applying!=APPLY_VERIFIED;
    uint8_t drive=Protection_Drive(&FaultState,allow,reverse);
    const CellInfoReport *r=&g_stCellInfoReport;
    uint32_t balance=BalanceEnable && Balance_Allowed(&FaultState,r,drive) ? SystemStatus.balance : 0;
    if (output(drive,balance,ms) && balance && !(r->fet&CHARGE))
        (void)output(drive,0,ms);
}

static void record_events(uint16_t third_before,uint8_t hardware_before,uint32_t ms)
{
    uint16_t current=Protection_Third(&FaultState), rising=current&~third_before;
    const uint8_t ids[LIMIT_COUNT]={LOG_CELL_OV,LOG_CELL_UV,LOG_PACK_OV,LOG_PACK_UV,
        LOG_CHARGE_OC,LOG_DISCHARGE_OC,LOG_CHARGE_HOT,LOG_CHARGE_COLD,
        LOG_DISCHARGE_HOT,LOG_DISCHARGE_COLD,0,LOG_CELL_DELTA,0};
    bool short_edge=(FaultState.hardware&SCD) && !(hardware_before&SCD);
    for (unsigned i=0;i<LIMIT_COUNT;++i)
        if (ids[i] && (rising&FAULT_BIT(i)) && (i!=DISCHARGE_OC || !short_edge))
            Log_Event(ids[i],ms);
    if (short_edge) Log_Event(LOG_CBC,ms);
}

static void update_sleep_timers(uint32_t ms)
{
    const OtherParameters *p=&Parameters.OtherElement;
    const CellInfoReport *r=&g_stCellInfoReport;
    unsigned mask=0;
    if (SystemStatus.sample_ok) {
        if (SleepEnable && !r->ma) {
            if (r->u16VCellMin<=p->u16Sleep_VNormal) mask|=1u;
            if (r->u16VCellMin<=p->u16Sleep_Vlow) mask|=2u;
        }
        if (Protection_Third(&FaultState)&UNDERVOLTAGE) mask|=4u;
    }
    for (unsigned i=0;i<3;++i)
        if ((mask&~sleep_tracking)&(1u<<i)) sleep_since[i]=ms;
    sleep_tracking=mask;
}

void App_AFEGet(uint32_t tick,uint32_t ms,bool missed_cycle)
{
    SystemStatus.sample_ok=false;
    if (cut_power) return;
    if (missed_cycle) {
        Protection_Gap(&FaultState);
        sleep_tracking=0;
    }
    DvcReading reading={0};
    const BmsParameters *p=hardware_parameters();
    AfeResult result=SystemStatus.afe_ready ? Dvc_Sample(p,ms,&reading) : AFE_WAIT;
    if (result==AFE_OK) {
        CellInfoReport next={0};
        DataLoad(&next,p,&reading,Dvc_DeadbandMa());
        if (!DataLoad_Sane(&next)) result=AFE_UNSAFE;
        else if (applying==APPLY_DVC || applying==APPLY_VERIFIED) {
            if (reading.fet) afe_error(ms,false);
            else applying=APPLY_VERIFIED;
            return;
        } else g_stCellInfoReport=next;
    }
    if (result!=AFE_OK) {
        Protection_Gap(&FaultState);
        if (result==AFE_SERIES_MISMATCH) {
            if (!System_ErrFlag.series) Log_Event(LOG_AFE1,ms);
            System_ErrFlag.series=true;
            if (!turn_off(ms)) afe_error(ms,false);
        } else if (result==AFE_UNSAFE || result==AFE_RESET) afe_error(ms,result==AFE_RESET);
        else if (result==AFE_ERROR) {
            if (!read_failing) {read_fail_since=ms; read_failing=true;}
            if (ms-read_fail_since>=AFE_READ_FAILURE_MS) afe_error(ms,false);
            else stop_transient_outputs(ms);
        }
        Soc_Sample(&SOC_Enhance_Element,&Parameters.OtherElement,&g_stCellInfoReport,tick,false,false,false);
        update_sleep_timers(ms);
        return;
    }

    SystemStatus.sample_ok=true;
    System_ErrFlag.afe=System_ErrFlag.series=read_failing=false;
    uint16_t previous[3]={FaultState.active[0],FaultState.active[1],Protection_Third(&FaultState)};
    uint8_t old_hardware=FaultState.hardware;
    Protection_Update(&FaultState,&Parameters,&g_stCellInfoReport,ms);
    uint16_t protected=Protection_Third(&FaultState);
    record_events(previous[2],old_hardware,ms);
    uint8_t reverse=Dvc_ReverseDirection();
    App_MOS_Relay_Ctrl(ms,reverse);
    if (SystemStatus.afe_ready) {
        uint8_t ack=Protection_Ack(&FaultState,&Parameters,&g_stCellInfoReport,
            reading.min_mv,reading.max_mv,ms,reverse,gpio_read(GPIO_PB1)!=0);
        uint8_t remaining;
        if (ack && !Dvc_Ack(ack,&remaining)) afe_error(ms,false);
        else if (ack) {
            Protection_Acknowledged(&FaultState,ack,remaining);
            g_stCellInfoReport.alarms=remaining;
        }
    }
    bool uv=(protected&UNDERVOLTAGE) && !(previous[2]&UNDERVOLTAGE);
    bool ov=(protected&OVERVOLTAGE) && !(previous[2]&OVERVOLTAGE);
    Soc_Sample(&SOC_Enhance_Element,&Parameters.OtherElement,&g_stCellInfoReport,reading.current_tick,true,uv,ov);
    Protection_SOC(&FaultState,&Parameters,Soc_Percent(&SOC_Enhance_Element),ms);
    FaultRecord_Edge(0,FaultState.active[0]&~previous[0]);
    FaultRecord_Edge(1,FaultState.active[1]&~previous[1]);
    FaultRecord_Edge(2,(protected|Protection_Third(&FaultState))&~previous[2]);
    update_sleep_timers(ms);
}

void App_CellBalance(uint32_t ms)
{
    if (!SystemStatus.sample_ok || !BalanceEnable || ota_running() || SystemStatus.shutting_down ||
        !Balance_Allowed(&FaultState,&g_stCellInfoReport,SystemStatus.drive)) return;
    uint32_t previous=SystemStatus.balance;
    uint32_t selected=Balance_Select(&Parameters.OtherElement,&g_stCellInfoReport,previous,&balance_first);
    if (output(SystemStatus.drive,selected,ms) && selected && !previous) Log_Event(LOG_BALANCE,ms);
}

void App_LogRecord(uint32_t ms)
{
    Log_Advance(ms);
}

static void capture_checkpoint(uint32_t ms)
{
    checkpoint.soc=SOC_Enhance_Element.value;
    Log_Image(&checkpoint.log);
    checkpoint.soc_done=checkpoint.log_done=checkpoint.failed=false;
    checkpoint_at=ms-SHUTDOWN_CHECK_MS;
    checkpoint_since=ms;
}

SaveStep App_Checkpoint(uint32_t ms)
{
    if (update_active()) return SAVE_ERROR;
    if (ms-checkpoint_at<SHUTDOWN_CHECK_MS) return SAVE_WAIT;
    checkpoint_at=ms;
    if (!checkpoint.soc_done) {
        FlashResult result=Flash_SaveSoc(&checkpoint.soc);
        storage_result(SOC_DATA,result,ms);
        if (result==FLASH_WAIT && ms-checkpoint_since<(ota_hold?150u:700u)) return SAVE_WAIT;
        checkpoint.soc_done=true;
        checkpoint.failed|=result!=FLASH_SAVED;
        return SAVE_MORE;
    }
    if (!checkpoint.log_done) {
        FlashResult result=Flash_SaveLog(&checkpoint.log);
        storage_result(EVENT_DATA,result,ms);
        if (result==FLASH_WAIT) return SAVE_WAIT;
        checkpoint.log_done=true;
        checkpoint.failed|=result==FLASH_FAILED;
    }
    return checkpoint.failed ? SAVE_ERROR : SAVE_DONE;
}

static void request_shutdown(uint32_t ms)
{
    if (SystemStatus.shutting_down || ota_running()) return;
    SystemStatus.shutting_down=true;
    shutdown_since=ms;
    shutdown_safe=turn_off(ms);
    if (!shutdown_safe) afe_error(ms,false);
    shutdown_fail_safe_at=ms+(shutdown_safe ? 0u : AFE_RETRY_MS);
    wired_pause_frame();
    Log_Event(LOG_SLEEP,ms);
    capture_checkpoint(ms);
}

void App_SleepDeal(uint32_t ms)
{
    if (SystemStatus.shutting_down || ota_running()) return;
    if (storage_errors && ms-storage_since>=STORAGE_SHUTDOWN_MS) {
        request_shutdown(ms);
        return;
    }
    const OtherParameters *p=&Parameters.OtherElement;
    const uint32_t delay[3]={p->u16Sleep_TimeNormal*60000ul,p->u16Sleep_TimeVlow*60000ul,UV_SHUTDOWN_MS};
    for (unsigned i=0;i<3;++i) {
        if (!(sleep_tracking&(1u<<i)) || ms-sleep_since[i]<delay[i]) continue;
        if (i==2 && g_stCellInfoReport.ma<0) continue;
        request_shutdown(ms);
        break;
    }
}

void App_Powerdown(uint32_t ms)
{
    if (!SystemStatus.shutting_down || ota_running() || cut_power) return;
    if (ms-shutdown_since<SHUTDOWN_SAVE_MS) {
        SaveStep result=App_Checkpoint(ms);
        if (result==SAVE_MORE || result==SAVE_WAIT) return;
        if (ms-shutdown_since<SHUTDOWN_MIN_MS || wired_reply_pending() || product_radio_reply_pending()) return;
    }
    if ((int32_t)(ms-shutdown_fail_safe_at)<0) return;
    cut_power=true;
    wired_stop();
    if (shutdown_safe && !Dvc_Shutdown()) System_ErrFlag.afe=true;
    gpio_write(D008_RUN_LED_PIN,0);
    gpio_write(GPIO_PC4,0);
}

void App_PrepareOta(uint32_t ms)
{
    ota_hold=true;
    abandon_apply();
    if (!SystemStatus.shutting_down) {
        if (!turn_off(ms)) afe_error(ms,false);
        wired_pause_frame();
    }
    capture_checkpoint(ms);
}

void App_FinishOta(void)
{
    ota_hold=false;
    SystemStatus.sample_ok=false;
    if (SystemStatus.shutting_down) {
        /* 重新用有效采样判断原关机条件。 */
        SystemStatus.shutting_down=false;
        sleep_tracking=0;
    }
    if (SystemStatus.afe_ready) {
        setup_running=false;
        SystemStatus.afe_ready=false;
    }
}

bool App_Busy(void)
{
    return SystemStatus.shutting_down || setup_running || ota_running() ||
           applying==APPLY_DVC || applying==APPLY_VERIFIED || seed_domains!=0;
}

void App_ReclaimFlash(void)
{
    if (App_Busy()) return;
    for (unsigned i=0;i<STORAGE_DOMAINS;++i) (void)Flash_Reclaim(i);
}

static bool hardware_changed(const BmsParameters *p)
{
    const OtherParameters *a=&Parameters.OtherElement, *b=&p->OtherElement;
    return a->u16Sys_SeriesNum!=b->u16Sys_SeriesNum || a->u16Sys_CS_Res!=b->u16Sys_CS_Res ||
           a->u16Sys_CS_Res_Num!=b->u16Sys_CS_Res_Num || a->u16CS_Cur_CHGmax!=b->u16CS_Cur_CHGmax ||
           a->u16CS_Cur_DSGmax!=b->u16CS_Cur_DSGmax || a->u16CBC_DelayT!=b->u16CBC_DelayT ||
           a->u16CBC_Cur_DSG!=b->u16CBC_Cur_DSG || memcmp(&p->DVC,&Parameters.DVC,sizeof(p->DVC));
}

static bool writes_allowed(void)
{
    return !SystemStatus.shutting_down && !ota_running();
}

static FlashResult save_soc(const SocEstimate *next,uint32_t ms)
{
    FlashResult result=Flash_SaveSoc(&next->value);
    storage_result(SOC_DATA,result,ms);
    if (result==FLASH_SAVED) {
        SOC_Enhance_Element=*next;
        seed_domains&=~(1u<<SOC_DATA);
    }
    return result;
}

FlashResult App_ApplyParameters(const BmsParameters *p,bool set_cycles,uint16_t cycles,uint32_t ms)
{
    if (!writes_allowed() || !Parameters_Valid(p) || (set_cycles && cycles>SOC_MAX_CYCLES))
        return FLASH_FAILED;
    if (applying==APPLY_FAILED) {applying=APPLY_IDLE;return FLASH_FAILED;}
    if (hardware_changed(p) && applying==APPLY_IDLE) {
        if (!AfeEnable) return FLASH_FAILED;
        if (!SystemStatus.afe_ready) return FLASH_WAIT;
        if (!turn_off(ms)) {afe_error(ms,false);return FLASH_FAILED;}
        pending_parameters=*p;
        applying=APPLY_DVC;
        apply_since=ms;
        retry_pending=false;
        setup_running=false;
        SystemStatus.afe_ready=SystemStatus.sample_ok=false;
        return FLASH_WAIT;
    }
    if (applying==APPLY_DVC) return FLASH_WAIT;
    if (applying==APPLY_VERIFIED && memcmp(p,&pending_parameters,sizeof(*p))) {
        abandon_apply(); applying=APPLY_IDLE;
        return FLASH_FAILED;
    }

    if (memcmp(p,&Parameters,sizeof(*p))) {
        FlashResult result=Flash_SaveConfig(p);
        storage_result(CONFIG_DATA,result,ms);
        if (result!=FLASH_SAVED) {
            if (result==FLASH_FAILED) {abandon_apply(); applying=APPLY_IDLE;}
            return result;
        }
        Parameters=*p;
        applying=APPLY_IDLE;
        seed_domains&=~(1u<<CONFIG_DATA);
        Soc_Resize(&SOC_Enhance_Element,Parameters.OtherElement.u16Soc_Ah);
        Soc_ResetInterval(&SOC_Enhance_Element);
        Protection_Gap(&FaultState);
        sleep_tracking=0;
    }
    if (!set_cycles) return FLASH_SAVED;
    SocEstimate next=SOC_Enhance_Element;
    Soc_SetCycles(&next,cycles);
    return save_soc(&next,ms);
}

FlashResult App_SetSoc(unsigned percent,uint32_t ms)
{
    if (!writes_allowed() || percent>100) return FLASH_FAILED;
    SocEstimate next=SOC_Enhance_Element;
    Soc_SetPercent(&next,percent);
    return save_soc(&next,ms);
}

FlashResult App_ClearLog(uint32_t ms)
{
    if (!writes_allowed()) return FLASH_FAILED;
    LogImage cleared;
    Log_Image(&cleared);
    cleared.count=0;
    FlashResult result=Flash_SaveLog(&cleared);
    storage_result(EVENT_DATA,result,ms);
    if (result==FLASH_SAVED) {
        Log_Clear(cleared.update_id);
        seed_domains&=~(1u<<EVENT_DATA);
    }
    return result;
}

void App_CancelWrite(void)
{
    cancel_apply=true;
}

bool App_Feature(unsigned feature,bool enabled,uint32_t ms)
{
    if (enabled && !writes_allowed()) return false;
    if (feature==1) {
        BalanceEnable=enabled;
        return enabled || !SystemStatus.balance || output(SystemStatus.drive,0,ms);
    }
    if (feature==3) {
        MosEnable=enabled;
        if (enabled || !SystemStatus.afe_ready || turn_off(ms)) return true;
        afe_error(ms,false);
        return false;
    }
    if (feature==8) {
        if (AfeEnable==enabled) return true;
        AfeEnable=enabled;
        if (!enabled) {
            if (!SystemStatus.afe_ready || turn_off(ms)) {
                SystemStatus.afe_ready=SystemStatus.sample_ok=false;
                setup_running=false;
                return true;
            }
            afe_error(ms,false);
            return false;
        }
        setup_running=false;
        return true;
    }
    if (feature==10) {
        SleepEnable=enabled;
        if (!enabled) sleep_tracking&=4u;
        if (enabled) request_shutdown(ms);
        return true;
    }
    return false;
}

uint16_t App_FunctionStatus(void)
{
    return (BalanceEnable?1u:0u)|(MosEnable?4u:0u)|(AfeEnable?128u:0u)|(SleepEnable?512u:0u);
}

bool App_ReadDvc(DvcProfile *profile,uint32_t ms)
{
    if (!SystemStatus.afe_ready || applying==APPLY_DVC || applying==APPLY_VERIFIED || ota_running() || SystemStatus.shutting_down)
        return false;
    if (Dvc_ReadProfile(&Parameters,profile)) return true;
    afe_error(ms,false);
    return false;
}

uint16_t App_DvcStatus(unsigned word)
{
    switch (word) {
    case 35: return DVC_HW_ENABLES;
    case 36: return SystemStatus.afe_ready && applying==APPLY_IDLE;
    case 37: return Dvc_ShuntMicroohms(&Parameters.OtherElement);
    case 38: return Parameters.OtherElement.u16Sys_SeriesNum;
    case 39: return 4;
    case 41: return applying==APPLY_FAILED ? 3 : SystemStatus.afe_ready && applying==APPLY_IDLE;
    case 42: return System_ErrFlag.afe || System_ErrFlag.series ? 4 : 0;
    case 43: return 2;
    case 44: return Parameters.OtherElement.u16Sys_CS_Res*1000u;
    case 45: return Parameters.OtherElement.u16Sys_CS_Res_Num;
    default: return 0;
    }
}
