#include "afe.h"
#include "dvc_bus.h"
#include <string.h>

enum { CC2_DONE=0x10, VADC_DONE=0x40, ADC_DONE=CC2_DONE|VADC_DONE, STATUS_PD=0x80,
       WDT_REG=0x77, WDT_CONFIG=0xc4, WDT_MASK=0xe7,
       PUMP_REG=0x6d, PUMP_CONFIG=0x28, PUMP_MASK=0x3f, MEASURE_MASKED_CELLS=0x02,
       CELL_MIN_MV=500, CELL_MAX_MV=4800, PACK_MIN_MV=8000, PACK_MAX_MV=120000,
       FET_FEEDBACK_MASK=0x0f, ALARM_SCD=0x01,
       SCD_REG=0x62, SCD_DELAY_REG=0x63, SCD_ENABLE=0x40,
       SCD_THRESHOLD_MASK=0x3f, SCD_WRITABLE=SCD_ENABLE|SCD_THRESHOLD_MASK };

static const Config *setup;
static DvcStartup startup;
static uint8_t setup_index, seen, progress, drive_cache;
static bool drive_known, balance_known, activity_started;
static uint32_t activity_ms, balance_cache, balance_ms;
static uint16_t rpu;
static bool zero_checked, zero_degraded;
static bool cc2_seen, cc2_new, load_seen;
static uint32_t cc2_ms, load_ms;
enum { REVERSE_MA=320, SAFETY_CC2_MS=400, LOAD_RELEASE_MS=1000 };
static enum { ZERO_IDLE, ZERO_BEFORE, ZERO_CAMZ, ZERO_FIRST, ZERO_SECOND } zero_stage;
static uint32_t zero_started_ms, zero_poll_ms;
static int32_t zero_first_ma;
enum { ZERO_TRY_MS=600, ZERO_CAMZ_TIMEOUT_MS=1500, ZERO_POLL_MS=20, ZERO_MAX_MA=1500, ZERO_SPREAD_MA=200 };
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

static uint8_t voltage_delay(uint16_t ms)
{
    return ms < 1000 ? (ms-200)/100 : 7+ms/1000;
}

static AfeProfile protection_encode(const Config *c)
{
    uint16_t ov=c->hw_ov_mv-500, uv=c->hw_uv_mv;
    return (AfeProfile) {
        {c->hw_d1_a10/10,c->hw_c1_a10/10,c->hw_d1_ms/8-1,c->hw_c1_ms/8-1,0,
         0x40 | (c->hw_d2_a10/160-1),0x40 | (c->hw_c2_a10/160-1),
         c->hw_d2_ms/4-1,c->hw_c2_ms/4-1,SCD_ENABLE | (c->hw_sc_a10/400),c->hw_sc_us*100u/781u},
        {ov>>4,(ov<<4)|voltage_delay(c->hw_ov_ms),uv>>4,(uv<<4)|voltage_delay(c->hw_uv_ms)}
    };
}

static AfeResult read_profile(const Config *c,AfeProfile *out)
{
    AfeProfile actual, expected=protection_encode(c);
    if (!dvc_read(0x59,actual.current,sizeof(actual.current)) ||
        !dvc_read(0x70,actual.voltage,sizeof(actual.voltage))) return AFE_ERROR;
    const uint8_t masks[]={255,255,255,255,0,0x7f,0x7f,255,255,0x7f,255};
    for (unsigned i=0;i<sizeof(masks);++i)
        if ((actual.current[i]^expected.current[i])&masks[i]) return AFE_UNSAFE;
    if (memcmp(actual.voltage,expected.voltage,sizeof(actual.voltage))) return AFE_UNSAFE;
    *out=actual;
    return AFE_OK;
}

AfeResult afe_verify_profile(const Config *c,AfeProfile *out)
{
    AfeResult result=read_profile(c,out);
    /* 只有两次有效回读都证明配置不匹配才确认硬件失效。 */
    return result==AFE_UNSAFE?read_profile(c,out):result;
}

bool afe_read_profile(const Config *c,AfeProfile *out)
{
    return afe_verify_profile(c,out)==AFE_OK;
}

static int32_t raw_current(const uint8_t *header)
{
    int32_t cc2=((int32_t)header[4]<<12) | (header[5]<<4) | (header[6]>>4);
    if (cc2&0x80000) cc2-=0x100000;
    return cc2*625/(2*(int32_t)SHUNT_UOHM);
}

static int32_t calibrated_current(const Config *c,int32_t raw_ma)
{
    return (int32_t)(((int64_t)(raw_ma-c->offset_ma)*c->gain_ppm)/1000000);
}

static AfeResult zero_fallback(void)
{
    zero_degraded=true;
    return AFE_OK;
}

static AfeResult calibrate_zero(const Config *c,uint32_t ms)
{
    uint8_t data[7], ctrl, status;
    if (zero_stage==ZERO_IDLE) {
        if (!dvc_read(0x06,data,1) || (data[0]&FET_FEEDBACK_MASK) || !dvc_read(0x01,&status,1)) return AFE_ERROR;
        /* 0x01.PD 检测到充电器时跳过手动校零，常规采样仍须取得新转换。 */
        if (status&STATUS_PD) return AFE_OK;
        zero_started_ms=zero_poll_ms=ms;
        zero_stage=ZERO_BEFORE;
        return AFE_WAIT;
    }
    /* 校准质量/等待不足不是 AFE 故障。CAMZ 已启动则必须等硬件结束。 */
    if (zero_stage!=ZERO_CAMZ && ms-zero_started_ms>=ZERO_TRY_MS) return zero_fallback();
    if (ms-zero_poll_ms<ZERO_POLL_MS) return AFE_WAIT;
    zero_poll_ms=ms;
    if (zero_stage==ZERO_CAMZ) {
        if (!dvc_read(0x55,&ctrl,1)) return AFE_ERROR;
        if (ctrl&1u) return ms-zero_started_ms>=ZERO_CAMZ_TIMEOUT_MS?AFE_ERROR:AFE_WAIT;
        if (!dvc_read(0x01,&status,1)) return AFE_ERROR;
        /* CAMZ 已完成并清除旧标志，两帧新 CC2 从这里单独计时。 */
        zero_started_ms=ms;
        zero_stage=ZERO_FIRST;
        return AFE_WAIT;
    }
    if (!dvc_read(0,data,sizeof(data)) || (data[6]&FET_FEEDBACK_MASK)) return AFE_ERROR;
    if (zero_stage==ZERO_BEFORE && (data[1]&STATUS_PD)) return AFE_OK;
    if (!(data[1]&CC2_DONE)) return AFE_WAIT;
    int32_t ma=calibrated_current(c,raw_current(data));
    if (ma < -ZERO_MAX_MA || ma > ZERO_MAX_MA) return zero_fallback();
    if (zero_stage==ZERO_BEFORE) {
        /* 双 MOS 关闭且新 CC2 无明显电流，才允许芯片执行一次 CAMZ。 */
        if (!dvc_read(0x55,&ctrl,1) || (ctrl&0x88)!=0x88) return AFE_ERROR;
        if (ctrl&1u) {zero_stage=ZERO_CAMZ;zero_started_ms=ms;return AFE_WAIT;}
        ctrl|=1u;
        if (!dvc_write(0x55,&ctrl,1)) return AFE_ERROR;
        zero_started_ms=ms;
        zero_stage=ZERO_CAMZ;
    } else if (zero_stage==ZERO_FIRST) {
        zero_first_ma=ma;
        zero_stage=ZERO_SECOND;
    } else {
        if (ma-zero_first_ma < -ZERO_SPREAD_MA || ma-zero_first_ma > ZERO_SPREAD_MA) return zero_fallback();
        return AFE_OK;
    }
    return AFE_WAIT;
}

void afe_begin(const Config *config,bool recalibrate)
{
    setup = config; setup_index = 0; seen = progress = 0;
    afe_reset_safety();
    startup = (DvcStartup){0};
    activity_started = drive_known = balance_known = false;
    zero_stage=ZERO_IDLE;
    if (recalibrate) {zero_checked=false;zero_degraded=false;}
}

static bool prepare_startup_scd(void)
{
    uint8_t scd, alarm;
    if (!dvc_read(SCD_REG,&scd,1)) return false;
    /* SCDT=0 只见于复位默认或未完成的启动配置；有效运行档保留原锁存。 */
    if (scd&SCD_THRESHOLD_MASK) return true;
    if ((scd&SCD_ENABLE) && !dvc_set(SCD_REG,scd&~SCD_ENABLE,SCD_WRITABLE)) return false;
    /* 已确认四路输出关闭。DVC 关闭 SCDE 时解除 SCD，其它 ALARM 位保持。 */
    return dvc_read(0,&alarm,1) && !(alarm&ALARM_SCD);
}

/* 启动先确认输出和默认保护。后续每次配置一个地址，让主循环服务 BLE。 */
AfeResult afe_setup_step(uint32_t ms)
{
    if (!setup || !config_valid(setup)) return AFE_ERROR;
    const Config *c = setup;
    uint32_t absent = 0xffffffu & ~((1u << c->cells)-1u);
    AfeProfile hw=protection_encode(c);
    const uint8_t *i=hw.current, *v=hw.voltage;
    struct Setting { uint8_t reg, value, writable; };
    const struct Setting settings[] = {
        {0x51,0,0xff},
        /* 先核验正式延时，再启用正式短路档。 */
        {SCD_DELAY_REG,i[10],0xff}, {SCD_REG,i[9],SCD_WRITABLE},
        {0x67,0,0xff}, {0x68,0,0xff}, {0x69,0,0xff},
        {WDT_REG,WDT_CONFIG,WDT_MASK}, /* 4 s 看门狗，保留 V3P3 供电。 */
        {0x53,0x50,0xff}, {0x54,0x78,0xff}, {0x66,2,0xff},
        {0x74,0x09,0xff}, /* GP1 高阻，GP2/3 为 NTC。 */
        {0x75,0x7f,0xff}, {0x55,0x88,0x8d},
        {0x6a,absent >> 16,0xff}, {0x6b,absent >> 8,0xff}, {0x6c,absent,0xff},
        /* CMM 只开启已屏蔽串位的测量，CM 仍控制这些串位的硬件保护。 */
        {PUMP_REG,PUMP_CONFIG|(c->cells<24?MEASURE_MASKED_CELLS:0),PUMP_MASK}, {0x6e,0xc1,0xf3},
        {0x70,v[0],0xff}, {0x71,v[1],0xff}, {0x72,v[2],0xff}, {0x73,v[3],0xff},
        {0x59,i[0],0xff}, {0x5a,i[1],0xff}, {0x5b,i[2],0xff}, {0x5c,i[3],0xff},
        {0x5e,i[5],0x7f}, {0x5f,i[6],0x7f}, {0x60,i[7],0xff}, {0x61,i[8],0xff}
    };
    if (setup_index < sizeof(settings)/sizeof(settings[0])) {
        const struct Setting *s = &settings[setup_index];
        uint8_t value = s->value, old;
        if (s->writable != 0xff) {
            if (!dvc_read(s->reg, &old, 1)) return AFE_ERROR;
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
        AfeResult result=calibrate_zero(c,ms);
        if (result!=AFE_OK) return result;
    }
    uint8_t fet, trim, status;
    if (!dvc_read(0x06,&fet,1) || (fet&FET_FEEDBACK_MASK) || !dvc_read(0x7e,&trim,1) ||
        !dvc_read(0x01,&status,1)) return AFE_ERROR;
    rpu = 6800u + trim*25u;
    zero_checked=true;
    /* 新读的完成标志已清。等新 CADC/VADC 活动后再交付。 */
    drive_cache = 0; balance_cache = 0; drive_known = balance_known = true;
    return AFE_OK;
}

void afe_reset_safety(void)
{
    cc2_seen=cc2_new=load_seen=false;
}

AfeSafety afe_safety(const Sample *s,uint32_t ms,bool load_removed)
{
    AfeSafety result={0};
    if (!cc2_seen || ms-cc2_ms>SAFETY_CC2_MS) {load_seen=false;return result;}
    result.automatic=true;
    int32_t reverse_ma=zero_degraded?ZERO_MAX_MA:REVERSE_MA;
    if (s->calibrated_ma>reverse_ma) result.reverse=CHARGE;
    else if (s->calibrated_ma<-reverse_ma) result.reverse=DISCHARGE;
    if (load_removed && !(s->fet&DISCHARGE) && !result.reverse) {
        if (!load_seen) {load_seen=true;load_ms=ms;}
    } else load_seen=false;
    if (cc2_new) {
        result.oc_release=result.reverse;
        if (load_seen && ms-load_ms>=LOAD_RELEASE_MS) result.oc_release|=DISCHARGE;
    }
    return result;
}

bool afe_current_conversion(void) {return cc2_new;}

AfeResult afe_ota_heartbeat(void)
{
    uint8_t watchdog,fet;
    if (!dvc_read(WDT_REG,&watchdog,1) || !afe_read_fets(&fet)) return AFE_ERROR;
    if ((watchdog&WDT_MASK)!=WDT_CONFIG) {
        if (!dvc_read(WDT_REG,&watchdog,1)) return AFE_ERROR;
        if ((watchdog&WDT_MASK)!=WDT_CONFIG) return AFE_UNSAFE;
    }
    if (fet) {
        if (!afe_read_fets(&fet)) return AFE_ERROR;
        if (fet) return AFE_UNSAFE;
    }
    return AFE_OK;
}

static AfeResult read_sample(const Config *c, uint32_t ms, Sample *out)
{
    uint8_t header[9], therm[10], cells[16]; /* ALARM 至 VTP，包含 CC2 与 MOS 回读。 */
    Sample next = {0};
    uint8_t watchdog;
    /* IWT 复位后回到关闭档。此时不得沿用驱动或保护已配置的缓存。 */
    if (!dvc_read(WDT_REG,&watchdog,1)) return AFE_ERROR;
    if ((watchdog&WDT_MASK)!=WDT_CONFIG) {
        /* 普通读取错误不等同复位。再次经 CRC 读取确认实际配置失效。 */
        if (!dvc_read(WDT_REG,&watchdog,1)) return AFE_ERROR;
        if ((watchdog&WDT_MASK)!=WDT_CONFIG) return AFE_UNSAFE;
    }
    if (!dvc_read(0,header,sizeof(header))) return AFE_ERROR;
    out->alarms=header[0]; out->fet=header[6]&3u;
    uint8_t flags = header[1] & ADC_DONE; /* 0x01 的 VADF 与 CC2F 读清 */
    seen |= flags; progress |= flags;
    if (!activity_started || progress == ADC_DONE) {
        activity_ms = ms; activity_started = true; progress = 0;
    }
    if (ms-activity_ms >= 1200u) return AFE_ERROR;
    if (seen != ADC_DONE) return AFE_WAIT;
    if (!dvc_read(0x0f,therm,sizeof(therm))) return AFE_ERROR;
    uint16_t ref=be16(therm);
    /* GP1 的两个字节仅随连续读包到达。 */
    for (unsigned i=0;i<NTC_COUNT;++i)
        if (!temperature(be16(therm+4+2*i),ref,&next.temp_x10[i])) return AFE_ERROR;
    next.alarms = header[0];
    next.fet = header[6] & 3;
    cc2_new=(flags&CC2_DONE)!=0;
    next.raw_ma=raw_current(header);
    next.calibrated_ma=calibrated_current(c,next.raw_ma);
    next.ma=next.calibrated_ma;
    int32_t deadband=zero_degraded?500:CURRENT_DEADBAND_MA;
    if (next.ma > -deadband && next.ma < deadband) next.ma=0;
    next.min_mv = UINT16_MAX;
    bool complete=true;
    for (unsigned start=0;start<24;start+=8) {
        if (!dvc_read(0x1d+start*2,cells,sizeof(cells))) return AFE_ERROR;
        for (unsigned j=0;j<8;++j) {
            unsigned i = start+j;
            uint16_t mv = (be16(&cells[2*j])+5u)/10u;
            bool plausible=mv>=CELL_MIN_MV && mv<=CELL_MAX_MV;
            complete&=i<c->cells?plausible:mv<CELL_MIN_MV;
            next.mv[i]=mv;
            if (!plausible) continue;
            next.cells_valid|=1ul<<i;
            next.sum_mv+=mv;
            if (mv < next.min_mv) {next.min_mv = mv; next.min_index = i;}
            if (mv > next.max_mv) {next.max_mv = mv; next.max_index = i;}
        }
    }
    if (!complete) {
        /* 电芯集合不完整时，总压采用独立采集的 VTP，LSB 为 12.8 mV。 */
        uint32_t pack_mv=((uint32_t)be16(header+7)*128u+5u)/10u;
        next.sum_mv=pack_mv>=PACK_MIN_MV && pack_mv<=PACK_MAX_MV?pack_mv:0;
    }
    *out = next;
    return complete?AFE_OK:AFE_PARTIAL;
}

AfeResult afe_sample(const Config *c,uint32_t ms,Sample *out)
{
    cc2_new=false;
    AfeResult result=read_sample(c,ms,out);
    if (result!=AFE_OK) afe_reset_safety();
    else if (cc2_new) {cc2_seen=true;cc2_ms=ms;}
    return result;
}

bool afe_set_mos(uint8_t drive)
{
    if ((!drive_known || drive_cache!=drive) && !dvc_set(0x51,drive,0xff)) {
        drive_known=false;
        return false;
    }
    drive_cache=drive;
    drive_known=true;
    return true;
}

bool afe_set_balance(uint32_t balance,uint32_t ms)
{
    if (!balance_known || balance!=balance_cache || (balance && ms-balance_ms>=45000)) {
        uint8_t data[]={balance>>16,balance>>8,balance}, check[3];
        if (!dvc_write(0x67,data,3) || !dvc_read(0x67,check,3) || memcmp(data,check,3)) {
            balance_known=false;
            return false;
        }
        balance_cache=balance; balance_ms=ms;
    }
    balance_known=true;
    return true;
}

bool afe_outputs(uint8_t drive,uint32_t balance,uint32_t ms)
{
    return afe_set_mos(drive) && afe_set_balance(balance,ms);
}

bool afe_disable_outputs(uint32_t ms)
{
    /* 请求硬关闭时忽略缓存，实际重写并读回驱动和均衡寄存器。 */
    drive_known=balance_known=false;
    bool mos=afe_set_mos(0);
    bool balance=afe_set_balance(0,ms);
    return mos && balance;
}

bool afe_read_fets(uint8_t *fet)
{
    uint8_t value;
    if (!dvc_read(0x06,&value,1)) return false;
    *fet=value&3u;
    return true;
}

bool afe_confirm_off(uint32_t ms)
{
    uint8_t fet;
    return afe_disable_outputs(ms) && afe_read_fets(&fet) && !fet;
}

bool afe_ack(uint8_t flags, uint8_t *remaining)
{
    /* W0C。未确认恢复的位写 1，避免误清其他故障。 */
    uint8_t keep = (uint8_t)~flags;
    return dvc_write(0x00,&keep,1) && dvc_read(0x00,remaining,1);
}

bool afe_shutdown(void)
{
    uint8_t cmd = 0x0f;
    return dvc_write(0x01,&cmd,1);
}
