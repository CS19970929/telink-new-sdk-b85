#include "dvc_afe.h"
#include "dvc_bus.h"
#include <string.h>

enum {
    CC2_DONE = 0x10, VADC_DONE = 0x40, CC1_DONE = 0x20, ADC_DONE = CC2_DONE|VADC_DONE, STATUS_PD = 0x80,
    WDT_REG = 0x77, WDT_CONFIG = 0xc4, WDT_MASK = 0xe7,
    PUMP_REG = 0x6d, PUMP_CONFIG = 0x28, PUMP_MASK = 0x3f, MEASURE_MASKED_CELLS = 0x02,
    CELL_MIN_MV = 500, CELL_MAX_MV = 4800, FET_FEEDBACK_MASK = 0x0f,
    SCD_REG = 0x62, SCD_DELAY_REG = 0x63, SCD_ENABLE = 0x40,
    SCD_THRESHOLD_MASK = 0x3f, SCD_WRITABLE = SCD_ENABLE|SCD_THRESHOLD_MASK,
    ZERO_SAMPLE_MS = 340, CAMZ_TIMEOUT_MS = 1500, ZERO_POLL_MS = 20,
    ZERO_MAX_MA = 240, BODY_DIODE_UV = 80, DEAD_BAND_NORMAL_MA = 200, DEAD_BAND_FALLBACK_MA = 500
};

static const BmsParameters *setup;
static DvcStartup startup;
static DvcProfile expected;
static uint8_t setup_index, seen, progress, drive_cache, reverse_direction;
static bool outputs_known, activity_started, zero_checked;
static uint32_t activity_ms, balance_cache, balance_ms;
static uint16_t rpu, deadband_ma;
static int32_t zero_cc2;
static enum { ZERO_IDLE, ZERO_BEFORE, ZERO_CAMZ, ZERO_AFTER } zero_stage;
static uint32_t zero_started_ms, zero_poll_ms;

static const uint32_t ntc_ohms[] = {
    248277, 182221, 135452, 101898, 77523, 59606, 46290, 36290, 28704, 22897, 18410, 14916,
    12171, 10000, 8269, 6881, 5759, 4847, 4101, 3488, 2981, 2559, 2207, 1912,
    1662, 1451, 1272, 1118, 987, 874, 776, 692, 618, 554
}; /* 10 kΩ，B3435，−40 到 125 °C，每 5 °C。 */

static uint16_t be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static bool temperature(uint16_t gp, uint16_t ref, uint16_t *value)
{
    if (!gp || gp >= ref || ref < 15000 || ref > 21000) return false;
    uint32_t ohms = (uint32_t)gp * rpu / (ref - gp);
    unsigned count = sizeof(ntc_ohms)/sizeof(ntc_ohms[0]);
    if (ohms > ntc_ohms[0] || ohms < ntc_ohms[count-1]) return false;
    for (unsigned i = 1; i < count; ++i) {
        if (ohms >= ntc_ohms[i]) {
            *value = (i-1)*50 + (ntc_ohms[i-1]-ohms)*50/(ntc_ohms[i-1]-ntc_ohms[i]);
            return true;
        }
    }
    return false;
}


bool Dvc_ReadProfile(const BmsParameters *p, DvcProfile *out)
{
    DvcProfile actual, wanted;
    if (!Dvc_EncodeProtection(p,&wanted) ||
        !dvc_read(0x59,actual.current,sizeof(actual.current)) ||
        !dvc_read(0x70,actual.voltage,sizeof(actual.voltage))) return false;
    const uint8_t masks[]={255,255,255,255,0,0x7f,0x7f,255,255,0x7f,255};
    for (unsigned i=0;i<sizeof(masks);++i)
        if ((actual.current[i]^wanted.current[i])&masks[i]) return false;
    if (memcmp(actual.voltage,wanted.voltage,sizeof(actual.voltage))) return false;
    *out=actual;
    return true;
}

static int32_t cc1_uv(const uint8_t *header)
{
    uint16_t code=be16(header+2);
    int32_t signed_code=code<0x8000u ? code : (int32_t)code-65536;
    return signed_code*5;
}

static int32_t cc2_code(const uint8_t *header)
{
    int32_t cc2=((int32_t)header[4]<<12) | (header[5]<<4) | (header[6]>>4);
    if (cc2&0x80000) cc2-=0x100000;
    return cc2;
}

static int32_t raw_current(const OtherParameters *o,int32_t cc2)
{
    /* 0.3125 µV/LSB，保留并联数量的精度。 */
    return cc2*5*(int32_t)o->u16Sys_CS_Res_Num/(16*(int32_t)o->u16Sys_CS_Res);
}

static AfeResult calibrate_zero(const OtherParameters *o, uint32_t ms)
{
    uint8_t header[7], ctrl, status;
    if (zero_stage==ZERO_IDLE) {
        if (!dvc_read(0x06,header,1) || (header[0]&FET_FEEDBACK_MASK) ||
            !dvc_read(0x55,&ctrl,1) || (ctrl&0x88)!=0x88 ||
            !dvc_read(0x01,&status,1)) return AFE_ERROR;
        zero_started_ms=zero_poll_ms=ms;
        /* 即使先前命令来自复位前，也要让硬件完成后再交付采样。 */
        if (ctrl&1u) zero_stage=ZERO_CAMZ;
        else if (status&STATUS_PD) return AFE_OK;
        else zero_stage=ZERO_BEFORE;
        return AFE_WAIT;
    }
    if (ms-zero_poll_ms<ZERO_POLL_MS) return AFE_WAIT;
    zero_poll_ms=ms;
    if (zero_stage==ZERO_CAMZ) {
        if (!dvc_read(0x55,&ctrl,1)) return AFE_ERROR;
        if (ctrl&1u) return ms-zero_started_ms>=CAMZ_TIMEOUT_MS ? AFE_UNSAFE : AFE_WAIT;
        if (!dvc_read(0x01,&status,1)) return AFE_ERROR;
        zero_started_ms=ms;
        zero_stage=ZERO_AFTER;
        return AFE_WAIT;
    }
    if (!dvc_read(0,header,sizeof(header)) || (header[6]&FET_FEEDBACK_MASK)) return AFE_ERROR;
    if (header[1]&STATUS_PD) return AFE_OK;
    if (!(header[1]&CC2_DONE)) return ms-zero_started_ms>=ZERO_SAMPLE_MS ? AFE_OK : AFE_WAIT;
    int32_t uv=cc1_uv(header);
    if ((header[1]&CC1_DONE) && (uv>=BODY_DIODE_UV || uv<=-BODY_DIODE_UV)) return AFE_OK;
    int32_t ma=raw_current(o,cc2_code(header));
    if (ma < -ZERO_MAX_MA || ma > ZERO_MAX_MA) return AFE_OK;
    if (zero_stage==ZERO_AFTER) {
        zero_cc2=cc2_code(header);
        deadband_ma=DEAD_BAND_NORMAL_MA;
        return AFE_OK;
    }
    if (!dvc_read(0x55,&ctrl,1) || (ctrl&0x88)!=0x88) return AFE_ERROR;
    ctrl|=1u;
    if (!dvc_write(0x55,&ctrl,1)) return AFE_ERROR;
    zero_started_ms=ms;
    zero_stage=ZERO_CAMZ;
    return AFE_WAIT;
}

void Dvc_Begin(const BmsParameters *p,bool recalibrate)
{
    unsigned cells=p->OtherElement.u16Sys_SeriesNum;
    setup=(cells>=4 && cells<=D008_MAX_CELLS && Dvc_EncodeProtection(p,&expected)) ? p : 0;
    setup_index=seen=progress=reverse_direction=0;
    startup=(DvcStartup){0};
    activity_started=outputs_known=false;
    zero_stage=ZERO_IDLE;
    if (recalibrate || !zero_checked) {
        zero_cc2=0;
        zero_checked=false;
        deadband_ma=DEAD_BAND_FALLBACK_MA;
    }
}

unsigned Dvc_DeadbandMa(void)
{
    return deadband_ma;
}

uint8_t Dvc_ReverseDirection(void)
{
    return reverse_direction;
}

static bool prepare_startup_scd(void)
{
    uint8_t scd, alarm;
    if (!dvc_read(SCD_REG,&scd,1)) return false;
    /* SCDT=0 只见于复位默认或未完成的启动配置；有效运行档保留原锁存。 */
    if (scd&SCD_THRESHOLD_MASK) return true;
    if ((scd&SCD_ENABLE) && !dvc_set(SCD_REG,scd&~SCD_ENABLE,SCD_WRITABLE)) return false;
    /* 已确认四路输出关闭。DVC 关闭 SCDE 时解除 SCD，其它 ALARM 位保持。 */
    return dvc_read(0,&alarm,1) && !(alarm&SCD);
}

/* 启动先确认输出和默认保护。后续每次配置一个地址，让主循环服务 BLE。 */
AfeResult Dvc_SetupStep(uint32_t ms)
{
    if (!setup) return AFE_ERROR;
    const OtherParameters *o = &setup->OtherElement;
    uint32_t absent = 0xffffffu & ~((1u << o->u16Sys_SeriesNum)-1u);
    const DvcProfile *hw=&expected;
    const uint8_t *i=hw->current, *v=hw->voltage;
    struct Setting { uint8_t reg, value, writable; };
    const struct Setting settings[] = {
        {0x51,0,0xff},
        /* 先核验正式延时，再启用正式短路档。 */
        {SCD_DELAY_REG,i[10],0xff}, {SCD_REG,i[9],SCD_WRITABLE},
        {0x67,0,0xff}, {0x68,0,0xff}, {0x69,0,0xff},
        {0x52,0x10,0x9f}, {WDT_REG,WDT_CONFIG,WDT_MASK}, /* 4 s 看门狗，保留 V3P3 供电。 */
        {0x53,0x50,0xff}, {0x54,0x78,0xff}, {0x66,2,0xff},
        {0x74,0x09,0xff}, /* GP1 高阻，GP2/3 为 NTC。 */
        {0x75,0x7f,0xff}, {0x55,0x88,0x8c},
        {0x6a,absent >> 16,0xff}, {0x6b,absent >> 8,0xff}, {0x6c,absent,0xff},
        /* CMM 只开启已屏蔽串位的测量，CM 仍控制这些串位的硬件保护。 */
        {PUMP_REG,PUMP_CONFIG|(o->u16Sys_SeriesNum<24?MEASURE_MASKED_CELLS:0),PUMP_MASK}, {0x6e,0xc1,0xf3},
        {0x70,v[0],0xff}, {0x71,v[1],0xff}, {0x72,v[2],0xff}, {0x73,v[3],0xff},
        {0x59,i[0],0xff}, {0x5a,i[1],0xff}, {0x5b,i[2],0xff}, {0x5c,i[3],0xff},
        {0x5e,i[5],0x7f}, {0x5f,i[6],0x7f}, {0x60,i[7],0xff}, {0x61,i[8],0xff}
    };
    if (setup_index < sizeof(settings)/sizeof(settings[0])) {
        const struct Setting *s = &settings[setup_index];
        uint8_t value = s->value, old;
        if (s->writable != 0xff) {
            if (!dvc_read(s->reg, &old, 1)) return AFE_ERROR;
            if (s->reg==0x55 && (old&1u)) return AFE_WAIT;
            value |= old & (uint8_t)~s->writable;
        }
        if (s->reg==0x51) {
            uint8_t fet;
            DvcStartupResult result=dvc_startup_off(&startup);
            if (result==DVC_STARTUP_WAIT) return AFE_WAIT;
            if (result!=DVC_STARTUP_OK || !dvc_read(0x06,&fet,1) || (fet&FET_FEEDBACK_MASK) ||
                !prepare_startup_scd()) return AFE_ERROR;
        } else if (!dvc_set(s->reg,value,s->writable)) return AFE_ERROR;
        ++setup_index;
        return AFE_WAIT;
    }
    if (!zero_checked) {
        AfeResult result=calibrate_zero(o,ms);
        if (result!=AFE_OK) return result;
        zero_checked=true;
    }
    uint8_t fet, trim, status, alarms;
    if (!dvc_read(0x06,&fet,1) || (fet&FET_FEEDBACK_MASK) || !dvc_read(0x7e,&trim,1) ||
        !dvc_read(0x01,&status,1)) return AFE_ERROR;
    if (!dvc_read(0,&alarms,1) ||
        ((alarms&IWT) && (!Dvc_Ack(IWT,&alarms) || (alarms&IWT)))) return AFE_ERROR;
    rpu = 6800u + trim*25u;
    /* 新读的完成标志已清。等新 CADC/VADC 活动后再交付。 */
    drive_cache = 0; balance_cache = 0; outputs_known = true;
    return AFE_OK;
}


AfeResult Dvc_Sample(const BmsParameters *p,uint32_t ms,DvcReading *out)
{
    uint8_t header[7], therm[10], cells[16], watchdog;
    reverse_direction=0;
    if (!dvc_read(WDT_REG,&watchdog,1)) return AFE_ERROR;
    if ((watchdog&WDT_MASK)!=WDT_CONFIG) return AFE_RESET;
    if (!dvc_read(0,header,7)) return AFE_ERROR;
    out->current_tick=dvc_ticks();
    out->alarms=header[0];
    if (out->alarms&IWT) return AFE_UNSAFE;
    uint8_t flags=header[1]&ADC_DONE;
    seen|=flags; progress|=flags;
    if (!activity_started || progress==ADC_DONE) {
        activity_ms=ms;
        activity_started=true;
        progress=0;
    }
    if (ms-activity_ms>=1200u) return AFE_ERROR;
    if (seen!=ADC_DONE) return AFE_WAIT;

    const OtherParameters *o=&p->OtherElement;
    out->raw_ma=raw_current(o,cc2_code(header));
    out->zeroed_ma=raw_current(o,cc2_code(header)-zero_cc2);
    out->fet=header[6]&FET_FEEDBACK_MASK;
    if (!dvc_read(0x0f,therm,sizeof(therm))) return AFE_ERROR;
    uint16_t ref=be16(therm);
    for (unsigned i=0;i<NTC_COUNT;++i)
        if (!temperature(be16(therm+4+2*i),ref,&out->temp_x10[i])) return AFE_UNSAFE;

    out->min_mv=UINT16_MAX; out->max_mv=0;
    for (unsigned start=0;start<D008_MAX_CELLS;start+=8) {
        if (!dvc_read(0x1d+start*2,cells,sizeof(cells))) return AFE_ERROR;
        for (unsigned j=0;j<8;++j) {
            unsigned i=start+j;
            uint16_t mv=(be16(cells+2*j)+5u)/10u;
            if (i<o->u16Sys_SeriesNum) {
                if (mv<CELL_MIN_MV || mv>CELL_MAX_MV) return AFE_SERIES_MISMATCH;
                out->cells[i]=mv;
                if (mv<out->min_mv) out->min_mv=mv;
                if (mv>out->max_mv) out->max_mv=mv;
            } else if (mv>=CELL_MIN_MV) return AFE_SERIES_MISMATCH;
        }
    }
    /* 同口续流及硬件复归只接受本次 CC1 完成标志。业务积分使用独立的 CC2。 */
    if (header[1]&CC1_DONE) {
        int32_t uv=cc1_uv(header);
        if (uv>=BODY_DIODE_UV) reverse_direction=DISCHARGE;
        else if (uv<=-BODY_DIODE_UV) reverse_direction=CHARGE;
    }
    return AFE_OK;
}

bool Dvc_SetOutputs(uint8_t drive, uint32_t balance, uint32_t ms)
{
    if ((!outputs_known || drive_cache != drive) && !dvc_set(0x51,drive,0xff)) {
        outputs_known = false; return false;
    }
    drive_cache = drive;
    if (!outputs_known || balance != balance_cache || (balance && ms-balance_ms >= 45000)) {
        uint8_t data[] = {balance >> 16,balance >> 8,balance}, check[3];
        if (!dvc_write(0x67,data,3) || !dvc_read(0x67,check,3) || memcmp(data,check,3)) {
            outputs_known = false; return false;
        }
        balance_cache = balance; balance_ms = ms;
    }
    outputs_known = true;
    return true;
}

static bool disable_outputs(uint32_t ms)
{
    /* 请求硬关闭时忽略缓存，实际重写并读回驱动和均衡寄存器。 */
    outputs_known=false;
    return Dvc_SetOutputs(0,0,ms);
}

bool Dvc_ReadFets(uint8_t *fet)
{
    uint8_t value;
    if (!dvc_read(0x06,&value,1)) return false;
    *fet=value&FET_FEEDBACK_MASK;
    return true;
}

bool Dvc_ConfirmOff(uint32_t ms)
{
    uint8_t fet;
    return disable_outputs(ms) && Dvc_ReadFets(&fet) && !fet;
}

bool Dvc_Ack(uint8_t flags, uint8_t *remaining)
{
    /* W0C。未确认恢复的位写 1，避免误清其他故障。 */
    uint8_t keep = (uint8_t)~flags;
    return dvc_write(0x00,&keep,1) && dvc_read(0x00,remaining,1);
}

bool Dvc_Shutdown(void)
{
    uint8_t cmd = 0x0f;
    return dvc_write(0x01,&cmd,1);
}
