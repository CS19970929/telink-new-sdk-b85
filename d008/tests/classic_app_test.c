#include "app.h"
#include "dvc_bus.h"
#include "sci_upper.h"
#include "drivers.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t nor[3][8192];
static const uint32_t bases[]={0x40000,0x44000,0x4c000};
static bool unavailable, nor_failure, nor_window_busy, read_failure, ota, ota_preparing;
static bool hold_power=true, afe_shutdown, off_failure;
static unsigned program_calls, hardware_outputs, setup_calls, off_attempts, actual_cells=16;
static uint8_t hardware_alarm, sensed_direction;
static uint16_t cell_mv=3300, high_mv=3301;
static int32_t ma;
static uint32_t now;
static DvcProfile configured_profile;

static uint8_t *mapped(uint32_t addr,unsigned n)
{
    for (unsigned i=0;i<3;++i)
        if (addr>=bases[i] && addr+n<=bases[i]+sizeof(nor[i])) return nor[i]+addr-bases[i];
    assert(0);
    return 0;
}

bool nor_read(uint32_t addr,void *out,unsigned n)
{
    memcpy(out,mapped(addr,n),n);
    return true;
}

bool nor_write(uint32_t addr,const void *data,unsigned n)
{
    if (nor_window_busy) {store_deferred=true;return false;}
    if (nor_failure) return false;
    const uint8_t *p=data;
    uint8_t *q=mapped(addr,n);
    for (unsigned i=0;i<n;++i) q[i]&=p[i];
    ++program_calls;
    return true;
}

bool nor_erase(uint32_t addr)
{
    if (nor_window_busy) {store_deferred=true;return false;}
    if (nor_failure) return false;
    memset(mapped(addr,4096),0xff,4096);
    return true;
}

unsigned nor_write_chunk(void) {return 256;}
bool update_active(void) {return ota;}
bool update_preparing(void) {return ota_preparing;}
bool wired_reply_pending(void) {return false;}
bool product_radio_reply_pending(void) {return false;}
void wired_stop(void) {}
void wired_pause_frame(void) {}
void dvc_bus_init(void) {}
void gpio_write(unsigned pin,unsigned value) {if (pin==GPIO_PC4) hold_power=value!=0;}
unsigned gpio_read(unsigned pin) {(void)pin;return 1;}

void Dvc_Begin(const BmsParameters *p,bool recalibrate)
{
    (void)recalibrate;
    assert(Dvc_EncodeProtection(p,&configured_profile));
    ++setup_calls;
}

AfeResult Dvc_SetupStep(uint32_t ms)
{
    (void)ms;
    if (unavailable) return AFE_ERROR;
    hardware_outputs=0;
    return AFE_OK;
}

bool Dvc_ReadProfile(const BmsParameters *p,DvcProfile *out)
{
    DvcProfile expected;
    if (unavailable || !Dvc_EncodeProtection(p,&expected)) return false;
    *out=configured_profile;
    return !memcmp(out,&expected,sizeof(*out));
}

bool Dvc_ReadFets(uint8_t *f)
{
    if (unavailable) return false;
    bool charge=(hardware_outputs&3u)==3u || ((hardware_outputs&3u)==2u && sensed_direction==DISCHARGE);
    bool discharge=(hardware_outputs&12u)==12u || ((hardware_outputs&12u)==8u && sensed_direction==CHARGE);
    *f=(charge?CHARGE:0)|(discharge?DISCHARGE:0);
    if (hardware_alarm&(COV|OCC)) *f&=~CHARGE;
    if (hardware_alarm&(CUV|OCD|SCD)) *f&=~DISCHARGE;
    return true;
}

bool Dvc_SetOutputs(uint8_t drive,uint32_t balance,uint32_t ms)
{
    (void)balance; (void)ms;
    if (unavailable || (off_failure && !drive)) return false;
    hardware_outputs=drive;
    return true;
}

bool Dvc_ConfirmOff(uint32_t ms)
{
    ++off_attempts;
    return Dvc_SetOutputs(0,0,ms);
}

bool Dvc_Ack(uint8_t flags,uint8_t *remaining)
{
    hardware_alarm&=~flags;
    *remaining=hardware_alarm;
    return true;
}

bool Dvc_Shutdown(void) {afe_shutdown=true;return true;}
unsigned Dvc_DeadbandMa(void) {return 200;}
uint8_t Dvc_ReverseDirection(void) {return sensed_direction;}

AfeResult Dvc_Sample(const BmsParameters *p,uint32_t ms,DvcReading *r)
{
    if (unavailable || read_failure) return AFE_ERROR;
    if (p->OtherElement.u16Sys_SeriesNum!=actual_cells) return AFE_SERIES_MISMATCH;
    r->current_tick=ms*TICKS_PER_MS;
    r->raw_ma=r->zeroed_ma=ma;
    r->min_mv=cell_mv; r->max_mv=high_mv;
    for (unsigned i=0;i<actual_cells;++i) r->cells[i]=i ? high_mv : cell_mv;
    for (unsigned i=0;i<NTC_COUNT;++i) r->temp_x10[i]=650;
    r->alarms=hardware_alarm;
    assert(Dvc_ReadFets(&r->fet));
    return AFE_OK;
}

static void at(uint32_t ms,bool sample)
{
    now=ms;
    App_AFE_Init(ms);
    if (sample) App_AFEGet(ms*TICKS_PER_MS,ms,false);
    if (ms%1000u==0) {
        App_CellBalance(ms);
        App_LogRecord(ms);
        App_SleepDeal(ms);
    }
    App_Powerdown(ms);
}

static void run_until(uint32_t end)
{
    for (uint32_t ms=now+200;ms<=end;ms+=200) at(ms,true);
}

static void startup(void)
{
    InitFlashData();
    InitAFE();
    at(0,false);
    run_until(1000);
}

static void exchange(RtuSession *session,uint8_t p[17],uint32_t ms,unsigned *size)
{
    uint16_t crc=rtu_crc(p,15);
    p[15]=crc; p[16]=crc>>8;
    uint8_t out[256];
    *size=rtu_channel(session,p,17,out,ms);
    if (*size!=RTU_PENDING) assert(!rtu_crc(out,*size));
}

static void series(void)
{
    RtuSession session={0};
    uint8_t req[]={1,16,0x23,0x1c,0,4,8,0,20,0,2,0,8,0,10,0,0};
    unsigned result;
    exchange(&session,req,1000,&result);
    assert(result==RTU_PENDING && !hardware_outputs);
    run_until(2800);
    exchange(&session,req,2800,&result);
    assert(result==5 && Parameters.OtherElement.u16Sys_SeriesNum==16);
    run_until(3200);
    assert(hardware_outputs==15);
    actual_cells=20;
    exchange(&session,req,3200,&result);
    assert(result==RTU_PENDING && !hardware_outputs);
    run_until(3400);
    exchange(&session,req,3400,&result);
    assert(result==8 && !hardware_outputs && Parameters.OtherElement.u16Sys_SeriesNum==20);
    assert(Parameters.PRT_E2ROMParas[PACK_OV].Third==7300);
    run_until(3600);
    assert(hardware_outputs==15 && g_stCellInfoReport.u16VCell[20]==NO_CELL);
    BmsParameters saved;
    assert(Flash_LoadConfig(&saved)==FLASH_LOADED && saved.OtherElement.u16Sys_SeriesNum==20);
}

static void rollback(void)
{
    BmsParameters p=Parameters;
    p.OtherElement.u16Sys_CS_Res_Num=10;
    assert(App_ApplyParameters(&p,false,0,now)==FLASH_WAIT && !hardware_outputs);
    run_until(1200);
    nor_failure=true;
    assert(App_ApplyParameters(&p,false,0,now)==FLASH_FAILED && System_ErrFlag.storage && !hardware_outputs);
    nor_failure=false;
    run_until(1400);
    assert(Parameters.OtherElement.u16Sys_CS_Res_Num==8 && hardware_outputs==15);
    BmsParameters saved;
    assert(Flash_LoadConfig(&saved)==FLASH_LOADED && saved.OtherElement.u16Sys_CS_Res_Num==8);
}

static void protection(void)
{
    high_mv=3670; ma=-2000; sensed_direction=CHARGE;
    run_until(2200);
    assert(Protection_Third(&FaultState)&FAULT_BIT(OV) && hardware_outputs==12);
    ma=2000; sensed_direction=DISCHARGE;
    run_until(2400);
    assert(hardware_outputs==14 && (Protection_Third(&FaultState)&FAULT_BIT(OV)));
    read_failure=true;
    run_until(2600);
    assert(hardware_outputs==12 && !SystemStatus.sample_ok && g_stCellInfoReport.u16VCellMax==3670);
    run_until(3600);
    assert(!hardware_outputs && !SystemStatus.afe_ready && System_ErrFlag.afe);
    assert(!App_Feature(3,false,now));
    read_failure=false; ma=0; sensed_direction=0; high_mv=3301;
    run_until(10000);
    assert(SystemStatus.sample_ok && !System_ErrFlag.afe && !hardware_outputs);
    assert(App_Feature(3,true,now));
    run_until(10200);
    assert(hardware_outputs==15);

    high_mv=3440; ma=-2000; sensed_direction=CHARGE;
    run_until(11000);
    assert(SystemStatus.balance!=0);
    ma=0; sensed_direction=0;
    run_until(11200);
    assert(SystemStatus.balance==0);
    hardware_alarm=CUV; cell_mv=2500;
    run_until(11400);
    assert(!SOC_Enhance_Element.value.remaining_uas && (Protection_Third(&FaultState)&UNDERVOLTAGE));
    ma=-2000; sensed_direction=CHARGE;
    run_until(12000);
    assert(SOC_Enhance_Element.value.remaining_uas>0);
}

static void ota_rescue(void)
{
    unsigned before=program_calls;
    off_failure=true; unavailable=true; nor_failure=true;
    assert(App_Feature(10,true,now));
    assert(SystemStatus.shutting_down && off_attempts);
    ota_preparing=true;
    App_PrepareOta(now+20);
    assert(App_Checkpoint(now+20)==SAVE_MORE);
    assert(App_Checkpoint(now+40)==SAVE_ERROR);
    assert(program_calls==before && System_ErrFlag.storage);
    ota_preparing=false; ota=true;
    run_until(8000);
    assert(hold_power && !afe_shutdown);
    ota=false;
    App_FinishOta();
    unavailable=false; off_failure=false; nor_failure=false;
    run_until(9000);
    assert(SystemStatus.sample_ok && !SystemStatus.shutting_down && hardware_outputs==15);
}

static void permanent_storage(void)
{
    nor_failure=true;
    assert(App_SetSoc(25,1000)==FLASH_FAILED && System_ErrFlag.storage && hardware_outputs==15);
    run_until(300000);
    assert(hold_power && !SystemStatus.shutting_down);
    run_until(301000);
    assert(hold_power && SystemStatus.shutting_down && !hardware_outputs);
    run_until(303000);
    assert(!hold_power && afe_shutdown);
}

static void sleep_test(unsigned mode)
{
    if (mode==3) {
        cell_mv=2500; hardware_alarm=CUV; ma=-2000; sensed_direction=CHARGE;
        run_until(183000);
        assert(hold_power && !SystemStatus.shutting_down);
        ma=0; sensed_direction=0;
        run_until(184000);
    } else {
        cell_mv=mode==1 ? 3000 : 2800;
        run_until(1200);
        ma=1000; run_until(1400);
        ma=0;
        uint32_t duration=(mode==1 ? 1440u : 60u)*60000u;
        run_until(duration+1000);
        assert(hold_power && !SystemStatus.shutting_down);
        run_until(duration+2000);
    }
    assert(hold_power && SystemStatus.shutting_down && !hardware_outputs);
    run_until(now+2000);
    assert(!hold_power && afe_shutdown);
}

static void upgrade_setup(void)
{
    BmsParameters p;
    assert(Flash_LoadConfig(&p)==FLASH_EMPTY);
    Parameters_Defaults(&p);
    p.firmware_cells=16;
    p.OtherElement.u16Sys_SeriesNum=20;
    p.PRT_E2ROMParas[OV]=(ProtectLimit){3400,3520,3620,3500,116};
    p.PRT_E2ROMParas[PACK_OV].Filter=149;
    p.OtherElement.u16Balance_OpenWindow=58;
    p.g_i16CalibCoefB[15]=-9;
    memcpy(p.ProductionInfor.BMS_SerialNumber,"D008",5);
    Parameters_PackLimits(&p);
    assert(Flash_SaveConfig(&p)==FLASH_SAVED);

    SocRecord stored;
    assert(Flash_LoadSoc(&stored)==FLASH_EMPTY);
    SocEstimate soc;
    Soc_Init(&soc,p.OtherElement.u16Soc_Ah);
    Soc_SetPercent(&soc,37); Soc_SetCycles(&soc,123);
    assert(Flash_SaveSoc(&soc.value)==FLASH_SAVED);

    LogImage log={0};
    assert(Flash_LoadLog(&log)==FLASH_EMPTY);
    log.count=1; log.events[0][0]=LOG_CELL_OV; log.events[0][1]=171;
    assert(Flash_SaveLog(&log)==FLASH_SAVED);
    actual_cells=D008_CELLS==16 ? 20 : D008_CELLS;
}

static void upgrade_check(void)
{
    assert(SystemStatus.sample_ok && hardware_outputs==15);
    assert(Parameters.OtherElement.u16Sys_SeriesNum==actual_cells);
    assert(Parameters.firmware_cells==D008_CELLS);
    assert(Parameters.PRT_E2ROMParas[PACK_OV].Third==362u*actual_cells);
    assert(Parameters.PRT_E2ROMParas[PACK_OV].Filter==149);
    assert(Parameters.PRT_E2ROMParas[OV].Third==3620);
    assert(Parameters.OtherElement.u16Balance_OpenWindow==58);
    assert(Parameters.g_i16CalibCoefB[15]==-9);
    assert(!memcmp(Parameters.ProductionInfor.BMS_SerialNumber,"D008",5));
    assert(Soc_Percent(&SOC_Enhance_Element)==37 && SOC_Enhance_Element.value.cycles==123);
    assert(Log_Word(0)==(LOG_START<<8) && Log_Word(1)==(LOG_CELL_OV<<8|171));
    BmsParameters saved;
    assert(Flash_LoadConfig(&saved)==FLASH_LOADED && saved.firmware_cells==D008_CELLS);
}

int main(int argc,char **argv)
{
    const char *scenario=argc==2 ? argv[1] : "normal";
    if (!strcmp(scenario,"no-afe")) unavailable=nor_window_busy=true;
    memset(nor,0xff,sizeof(nor));
    if (!strcmp(scenario,"upgrade")) upgrade_setup();
    startup();
    if (!strcmp(scenario,"upgrade")) upgrade_check();
    else if (!strcmp(scenario,"no-afe")) {
        assert(!SystemStatus.afe_ready && System_ErrFlag.afe && !System_ErrFlag.storage);
        ota_preparing=true;
        App_PrepareOta(2000);
        assert(App_Checkpoint(2000)==SAVE_WAIT);
        assert(App_Checkpoint(2150)==SAVE_MORE);
        assert(App_Checkpoint(2170)==SAVE_WAIT && !System_ErrFlag.storage);
    } else {
        assert(SystemStatus.sample_ok && hardware_outputs==15 && Soc_Percent(&SOC_Enhance_Element)==50);
        if (!strcmp(scenario,"series")) series();
        else if (!strcmp(scenario,"rollback")) rollback();
        else if (!strcmp(scenario,"protection")) protection();
        else if (!strcmp(scenario,"ota")) ota_rescue();
        else if (!strcmp(scenario,"storage")) permanent_storage();
        else if (!strncmp(scenario,"sleep",5)) sleep_test(scenario[5]-'0');
        else {
            unsigned writes=program_calls;
            run_until(20000);
            assert(program_calls==writes && hold_power);
        }
    }
    printf("PASS Classic runtime: %s (AFE and NOR models)\n",scenario);
    return 0;
}
