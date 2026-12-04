#include "registers.h"
#include "dvc_regs.h"
#include <string.h>
#ifndef D008_BUILD_TAG
#define D008_BUILD_TAG "dev"
#endif
#ifndef D008_BUILD_ID
#define D008_BUILD_ID 0u
#endif
#ifndef D008_BUILD_DIRTY
#define D008_BUILD_DIRTY 1
#endif

enum { BUILD_IDENTITY_BASE=0x2a00, BUILD_IDENTITY_WORDS=24 };
/* 旧版身份头。能力字为 0，客户端只读取构建身份。 */
static const uint16_t build_identity[BUILD_IDENTITY_WORDS]={
    [0]=0x4447, [1]=1, [13]=0x04u | (D008_BUILD_DIRTY ? 0x08u : 0u),
    [22]=(uint16_t)D008_BUILD_ID, [23]=(uint16_t)(D008_BUILD_ID>>16)
};

#if D008_LISHEN_EXTENDED
#define D008_WIRE_TAG "-LX"
#elif D008_LISHEN
#define D008_WIRE_TAG "-LS"
#else
#define D008_WIRE_TAG "-A1"
#endif

/* 0xD000 实时数据块的字偏移；空洞保持原协议返回 0。 */
enum {
    REPORT_MAX_MV = 32,
    REPORT_MIN_MV = 33,
    REPORT_MAX_INDEX = 34,
    REPORT_MIN_INDEX = 35,
    REPORT_DELTA_MV = 36,
    REPORT_PACK_VOLTAGE = 37,
    REPORT_BAT1_TEMP = 39,
    REPORT_BAT2_TEMP = 40,
    REPORT_BAT_HOT_LEGACY = 46,
    REPORT_MOS_TEMP = 47,
    REPORT_BAT_HOT = 48,
    REPORT_BAT_COLD = 49,
    REPORT_CHARGE_CURRENT = 50,
    REPORT_DISCHARGE_CURRENT = 51,
    REPORT_SOC = 52,
    REPORT_SOH = 53,
    REPORT_REMAINING_CAPACITY = 54,
    REPORT_RATED_CAPACITY = 55,
    REPORT_FULL_CAPACITY = 56,
    REPORT_CYCLES = 57,
    REPORT_ALARM1 = 58,
    REPORT_ALARM2 = 59,
    REPORT_PROTECTION = 60,
    REPORT_BALANCE_LO = 61,
    REPORT_BALANCE_HI = 62,
};

/* 0x2500/0x2540 硬件参数块字段及中间状态字。 */
enum {
    HW_FORMAT = 0,
    HW_MODEL = 1,
    HW_OV_MV = 2,
    HW_OV_MS = 3,
    HW_OV_RELEASE_MV = 4,
    HW_OV_RELEASE_MS = 5,
    HW_UV_MV = 6,
    HW_UV_MS = 7,
    HW_UV_RELEASE_MV = 8,
    HW_UV_RELEASE_MS = 9,
    HW_D1_A10 = 10,
    HW_D1_MS = 11,
    HW_D2_A10 = 12,
    HW_D2_MS = 13,
    HW_D_LOAD_RELEASE_MS = 15,
    HW_C1_A10 = 16,
    HW_C1_MS = 17,
    HW_C2_A10 = 18,
    HW_C2_MS = 19,
    HW_SC_A10 = 22,
    HW_SC_US = 23,
    HW_SC_LOAD_RELEASE_MS = 24,
    HW_ENABLE_FLAGS = 34,
    HW_REQUIRED_FLAGS = 35,
    HW_CONFIGURED = 36,
    HW_SHUNT_UOHM = 37,
    HW_CELLS = 38,
    HW_LEGACY_WORD39 = 39,
    HW_SESSION_OPEN = 40,
    HW_APPLY_STATE = 41,
    HW_ERROR = 42,
    HW_LEGACY_WORD43 = 43,
    HW_LEGACY_WORD44 = 44,
    HW_LEGACY_WORD45 = 45,
};

static unsigned word(const uint8_t *p) {return ((unsigned)p[0]<<8)|p[1];}
/* 协议签名/固定兼容值，不是 AFE 寄存器地址。 */
enum { MB_DEVICE_ID=0xd008, MB_LEGACY_CAPABILITIES=0x14db,
       MB_SUMMARY_SIGNATURE=0x4253, MB_MOS_SIGNATURE=0x4d43,
       MB_STORAGE_SIGNATURE=0xd800, MB_STORAGE_FAULT=2,
       MB_STATUS_VALID=0x400, MB_STATUS_CONFIGURED=1,
       MB_STATUS_BALANCING=0x1000, MB_STATUS_SCD=0x0002 };
enum { HW_REQUIRED=0x7f, HW_LOAD_RELEASE_MS=1000, LEGACY_AFE_MINUTES=30,
       MB_SW_GROUP_WORDS=5, MB_SW_DELAY_UNIT_MS=10, MB_SN_MAX_FRAGMENT_WORDS=4 };
/* 保护组字段顺序固定，与 Limit 成员一一对应。 */
enum { SW_ALARM1, SW_ALARM2, SW_TRIP, SW_RELEASE, SW_DELAY };

static unsigned decode_voltage_delay(unsigned code)
{
    return code<8 ? 200+code*100 : (code-7)*1000;
}

static void hw_words(const Config *c,bool effective,uint16_t out[MB_HW_WORDS])
{
    const uint16_t words[MB_HW_WORDS]={
        [HW_FORMAT]=1,
        [HW_MODEL]=MB_HW_MODEL,
        [HW_OV_MV]=c->hw_ov_mv,
        [HW_OV_MS]=c->hw_ov_ms,
        [HW_OV_RELEASE_MV]=c->hw_ov_release_mv,
        [HW_OV_RELEASE_MS]=c->hw_ov_release_ms,
        [HW_UV_MV]=c->hw_uv_mv,
        [HW_UV_MS]=c->hw_uv_ms,
        [HW_UV_RELEASE_MV]=c->hw_uv_release_mv,
        [HW_UV_RELEASE_MS]=c->hw_uv_release_ms,
        [HW_D1_A10]=c->hw_d1_a10,
        [HW_D1_MS]=c->hw_d1_ms,
        [HW_D2_A10]=c->hw_d2_a10,
        [HW_D2_MS]=c->hw_d2_ms,
        [HW_D_LOAD_RELEASE_MS]=HW_LOAD_RELEASE_MS,
        [HW_C1_A10]=c->hw_c1_a10,
        [HW_C1_MS]=c->hw_c1_ms,
        [HW_C2_A10]=c->hw_c2_a10,
        [HW_C2_MS]=c->hw_c2_ms,
        [HW_SC_A10]=c->hw_sc_a10,
        [HW_SC_US]=c->hw_sc_us,
        [HW_SC_LOAD_RELEASE_MS]=HW_LOAD_RELEASE_MS,
        [HW_ENABLE_FLAGS]=HW_REQUIRED,
    };
    memcpy(out,words,sizeof(words));
    if (!effective) return;
    const AfeProfile *profile = &device.hw_profile;
    out[HW_OV_MV] = ((uint16_t)profile->ov_high << 4) + (profile->ov_low_delay >> 4) + (unsigned)DVC_OV_OFFSET_MV;
    out[HW_OV_MS] = decode_voltage_delay(profile->ov_low_delay & DVC_VOLTAGE_LOW_MASK);
    out[HW_UV_MV] = ((uint16_t)profile->uv_high << 4) + (profile->uv_low_delay >> 4);
    out[HW_UV_MS] = decode_voltage_delay(profile->uv_low_delay & DVC_VOLTAGE_LOW_MASK);

    out[HW_D1_A10] = dvc_threshold_a10(profile->ocd1_threshold, DVC_OC1_STEP_UV, SHUNT_UOHM);
    out[HW_D1_MS] = (profile->ocd1_delay + 1u) * DVC_OC1_DELAY_STEP_MS;
    out[HW_D2_A10] = dvc_threshold_a10((profile->ocd2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                               DVC_OC2_STEP_UV, SHUNT_UOHM);
    out[HW_D2_MS] = (profile->ocd2_delay + 1u) * DVC_OC2_DELAY_STEP_MS;
    out[HW_C1_A10] = dvc_threshold_a10(profile->occ1_threshold, DVC_OC1_STEP_UV, SHUNT_UOHM);
    out[HW_C1_MS] = (profile->occ1_delay + 1u) * DVC_OC1_DELAY_STEP_MS;
    out[HW_C2_A10] = dvc_threshold_a10((profile->occ2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                               DVC_OC2_STEP_UV, SHUNT_UOHM);
    out[HW_C2_MS] = (profile->occ2_delay + 1u) * DVC_OC2_DELAY_STEP_MS;
    out[HW_SC_A10] = dvc_threshold_a10(profile->scd_threshold & DVC_FAST_THRESHOLD_MASK,
                               DVC_SCD_STEP_UV, SHUNT_UOHM);
    out[HW_SC_US] = profile->scd_delay * (unsigned)DVC_SCD_DELAY_STEP_CENTI_US / (unsigned)DVC_SCD_DELAY_SCALE;
    out[HW_ENABLE_FLAGS] = (out[HW_OV_MV] > DVC_OV_OFFSET_MV) | ((out[HW_UV_MV] != 0) << 1) |
        ((profile->ocd1_threshold != 0) << 2) |
        ((profile->ocd2_threshold & DVC_FAST_ENABLE) >> 3) |
        ((profile->occ1_threshold != 0) << 4) |
        ((profile->occ2_threshold & DVC_FAST_ENABLE) >> 1) |
        (profile->scd_threshold & DVC_FAST_ENABLE);
}

static unsigned write_status(WriteResult result)
{
    return result==WRITE_DONE ? RTU_OK : result==WRITE_DEFERRED ? RTU_PENDING : RTU_ERR_DEVICE;
}

static unsigned hw_write(const uint8_t *p)
{
    Config c=device.config;
    uint16_t previous[MB_HW_WORDS];
    hw_words(&c,false,previous);
    for (unsigned i=0;i<MB_HW_WORDS;++i) {
        unsigned v=word(p+2*i);
        switch (i) {
        case HW_OV_MV: c.hw_ov_mv=v; break;
        case HW_OV_MS: c.hw_ov_ms=v; break;
        case HW_OV_RELEASE_MV: c.hw_ov_release_mv=v; break;
        case HW_OV_RELEASE_MS: c.hw_ov_release_ms=v; break;
        case HW_UV_MV: c.hw_uv_mv=v; break;
        case HW_UV_MS: c.hw_uv_ms=v; break;
        case HW_UV_RELEASE_MV: c.hw_uv_release_mv=v; break;
        case HW_UV_RELEASE_MS: c.hw_uv_release_ms=v; break;
        case HW_D1_A10: c.hw_d1_a10=v; break;
        case HW_D1_MS: c.hw_d1_ms=v; break;
        case HW_D2_A10: c.hw_d2_a10=v; break;
        case HW_D2_MS: c.hw_d2_ms=v; break;
        case HW_C1_A10: c.hw_c1_a10=v; break;
        case HW_C1_MS: c.hw_c1_ms=v; break;
        case HW_C2_A10: c.hw_c2_a10=v; break;
        case HW_C2_MS: c.hw_c2_ms=v; break;
        case HW_SC_A10: c.hw_sc_a10=v; break;
        case HW_SC_US: c.hw_sc_us=v; break;
        default: if (v!=previous[i]) {device.hw_error=2;return 3;}
        }
    }
    if (!config_valid(&c)) {device.hw_error=2;return 3;}
    unsigned result=write_status(device_set_config(&c));
    if (result) return result;
    if (!device.hw_applied) return device.hw_error==4 ? 4 : RTU_PENDING;
    if (!device_refresh_hw()) return 4;
    device.hw_error=0;
    return 0;
}

static unsigned capacity_word(int64_t value) {return value>UINT16_MAX ? UINT16_MAX : (unsigned)value;}
static unsigned report(unsigned index)
{
    const Sample *s=&device.sample;
    const Config *c=&device.config;
    bool ok=device.valid;
    bool extremes=ok;
    const unsigned bat_mask=(1u<<NTC_BAT1)|(1u<<NTC_BAT2);
    const unsigned bat_bad=s->temp_faults&bat_mask;
    unsigned hot=s->temp_x10[NTC_BAT1], cold=s->temp_x10[NTC_BAT2];
    if (bat_bad==(1u<<NTC_BAT1)) hot=cold;
    if (bat_bad==(1u<<NTC_BAT2)) cold=hot;
    if (cold>hot) {unsigned t=hot; hot=cold; cold=t;}
    if (index<REPORT_MAX_MV) {
        if (index>=24 || index>=c->cells) return NO_CELL;
        return ok?s->mv[index]:0;
    }
    switch (index) {
    case REPORT_MAX_MV: return extremes?s->max_mv:0;
    case REPORT_MIN_MV: return extremes?s->min_mv:0;
    case REPORT_MAX_INDEX: return extremes?s->max_index+1:0;
    case REPORT_MIN_INDEX: return extremes?s->min_index+1:0;
    case REPORT_DELTA_MV: return extremes?s->max_mv-s->min_mv:0;
    case REPORT_PACK_VOLTAGE: return ok?s->sum_mv/10:0;
    case REPORT_BAT1_TEMP: case REPORT_BAT2_TEMP: return ok && !(s->temp_faults&(1u<<(index-REPORT_BAT1_TEMP)))?s->temp_x10[index-REPORT_BAT1_TEMP]:0;
    case REPORT_BAT_HOT_LEGACY: case REPORT_BAT_HOT: return ok && bat_bad!=bat_mask?hot:0;
    case REPORT_MOS_TEMP: return ok && !(s->temp_faults&(1u<<NTC_MOS))?s->temp_x10[NTC_MOS]:0;
    case REPORT_BAT_COLD: return ok && bat_bad!=bat_mask?cold:0;
    case REPORT_CHARGE_CURRENT: return ok && s->ma<0 ? -s->ma/100:0;
    case REPORT_DISCHARGE_CURRENT: return ok && s->ma>0 ? s->ma/100:0;
    case REPORT_SOC: return device.soc.state.percent;
    case REPORT_SOH: return soc_soh(&device.soc,c);
    case REPORT_CYCLES: return soc_cycles(&device.soc,c);
    case REPORT_REMAINING_CAPACITY: return capacity_word(device.soc.state.remaining_uas/36000000);
    case REPORT_RATED_CAPACITY: case REPORT_FULL_CAPACITY: return capacity_word(c->capacity_dah*10ul);
    case REPORT_ALARM1: case REPORT_ALARM2: case REPORT_PROTECTION: {
        uint16_t active=index==REPORT_PROTECTION?control_third(&device.control):device.control.alarm[index-REPORT_ALARM1];
        static const uint8_t bits[]={0,1,2,3,4,5,6,8,7,9,13,10,12};
        unsigned result=0;
        for (unsigned i=0;i<LIMIT_COUNT;++i)
            if (active&(1u<<i)) result|=1u<<bits[i];
        return result;
    }
    case REPORT_BALANCE_LO: return device.valid?(uint16_t)device.outputs.balance:0;
    case REPORT_BALANCE_HI: return device.valid?device.outputs.balance>>16:0;
    default: return 0;
    }
}

bool register_read(const RtuSession *session,uint16_t r,uint16_t *value)
{
    const Config *c=&device.config;
    unsigned v=0;
    if (r<3) v=((unsigned)device_address[5-r*2]<<8)|device_address[4-r*2];
    else if (r>=MB_REG_BLE_NAME && r<MB_REG_BLE_NAME_END) {
        uint8_t name[D008_BLE_NAME_MAX_BYTES+1];
        config_ble_name(c,name);
        v=word(name+2*(r-MB_REG_BLE_NAME));
    }
    else if (r>=MB_REG_REPORT && r<=MB_REG_REPORT_LAST) v=report(r-MB_REG_REPORT);
    else if (r>=MB_REG_SUMMARY && r<=MB_REG_SUMMARY_LAST) {
        const unsigned positions[]={0,0,REPORT_PACK_VOLTAGE,0,REPORT_SOC,REPORT_BAT_HOT,
            REPORT_BAT_COLD,REPORT_MOS_TEMP,REPORT_MAX_MV,REPORT_MIN_MV,REPORT_DELTA_MV};
        v=r==MB_REG_SUMMARY?MB_SUMMARY_SIGNATURE:r==MB_REG_SUMMARY_VERSION?1:r==MB_REG_SUMMARY_CURRENT?report(REPORT_CHARGE_CURRENT)-report(REPORT_DISCHARGE_CURRENT):report(positions[r-MB_REG_SUMMARY]);
    } else if (r>=MB_REG_IDENTITY && r<MB_REG_IDENTITY_END) {
        static const uint8_t hw[32]=D008_HW_VERSION, fw[32]=
            "D008-CLEAN-" D008_BUILD_TAG D008_WIRE_TAG;
        unsigned i=r-MB_REG_IDENTITY;
        v=word((i<16?c->sn:i<32?hw:fw)+2*(i%16));
    } else if (r>=MB_REG_SW_LIMITS && r<=MB_REG_SW_LIMITS_LAST) {
        unsigned i=(r-MB_REG_SW_LIMITS)/MB_SW_GROUP_WORDS, field=(r-MB_REG_SW_LIMITS)%MB_SW_GROUP_WORDS;
        if (i<LIMIT_COUNT) {
            const Limit *p=&c->sw[i];
            const uint16_t fields[]={p->alarm1,p->alarm2,p->trip,p->release,p->delay_ms/MB_SW_DELAY_UNIT_MS};
            v=fields[field];
        }
    } else if (r>=MB_REG_HW_REQUESTED && r<MB_REG_HW_EFFECTIVE_END) {
        unsigned i=r-MB_REG_HW_REQUESTED;
        if (i<MB_HW_WORDS || i>=MB_HW_BLOCK_OFFSET) {
            uint16_t words[MB_HW_WORDS];
            hw_words(c,i>=MB_HW_BLOCK_OFFSET,words);
            v=i>=MB_HW_BLOCK_OFFSET && !device.hw_applied ? UINT16_MAX:words[i%MB_HW_BLOCK_OFFSET];
        } else {
            switch (i) {
            case HW_REQUIRED_FLAGS: v=HW_REQUIRED; break;
            case HW_CONFIGURED: v=device.configured; break;
            case HW_SHUNT_UOHM: v=SHUNT_UOHM; break;
            case HW_CELLS: v=c->cells; break;
            case HW_LEGACY_WORD39: v=4; break;
            case HW_SESSION_OPEN: v=session->token!=0; break;
            case HW_APPLY_STATE: v=device.hw_applied?1:device.hw_error==4?3:0; break;
            case HW_ERROR: v=device.hw_error; break;
            case HW_LEGACY_WORD43: v=2; break;
            case HW_LEGACY_WORD44: v=2000; break;
            case HW_LEGACY_WORD45: v=8; break;
            }
        }
    } else if (r>=BUILD_IDENTITY_BASE && r<BUILD_IDENTITY_BASE+BUILD_IDENTITY_WORDS) {
        v=build_identity[r-BUILD_IDENTITY_BASE];
    } else if (r>=MB_REG_CURRENT_OFFSET && r<=MB_REG_CURRENT_CAL_LAST) {
        const int32_t values[]={c->offset_ma,c->gain_ppm,device.sample.raw_ma,device.sample.calibrated_ma};
        v=(uint32_t)values[(r-MB_REG_CURRENT_OFFSET)/2]>>((r&1u)*16);
    } else if (r>=MB_REG_SN_READ && r<=MB_REG_SN_READ_LAST) v=word(c->sn+(r-MB_REG_SN_READ)*2);
    else if ((r>=MB_REG_SLEEP && r<=MB_REG_SLEEP_LAST) || (r>=MB_REG_SLEEP_DEFAULTS && r<=MB_REG_SLEEP_DEFAULTS_LAST)) {
        Config defaults;
        const Config *sleep=c;
        if (r>=MB_REG_SLEEP_DEFAULTS) {
            config_defaults(&defaults,D008_CELLS,D008_NMC);
            sleep=&defaults;
        }
        const uint16_t words[]={sleep->sleep_low_mv,sleep->sleep_low_minutes,
            sleep->sleep_normal_mv,sleep->sleep_normal_minutes,LEGACY_AFE_MINUTES};
        v=words[(r-MB_REG_SLEEP)&7u];
    } else if (r>=MB_REG_BUSINESS_DEFAULTS && r<=MB_REG_BUSINESS_DEFAULTS_LAST) {
        Config base;
        config_defaults(&base,D008_CELLS,D008_NMC);
        const unsigned defaults[]={base.capacity_dah,0,0,0,
            base.balance_on,base.balance_mv,base.balance_start_mv,base.balance_stop_mv};
        v=defaults[r-MB_REG_BUSINESS_DEFAULTS];
    } else switch (r) {
    case MB_REG_SOC: v=soc_percent(&device.soc,c); break;
    case MB_REG_CAPACITY: v=c->capacity_dah; break;
    case MB_REG_CYCLES: v=report(REPORT_CYCLES); break;
    case MB_REG_DEVICE_ID: v=MB_DEVICE_ID; break;
    case MB_REG_LEGACY_VERSION: case MB_REG_LEGACY_SN_VERSION: v=2; break;
    case MB_REG_LEGACY_CAPABILITIES: v=MB_LEGACY_CAPABILITIES; break;
    case MB_REG_WRITE_RESULT: v=session->result; break;
    case MB_REG_WRITE_SEQUENCE: v=session->sequence; break;
    case MB_REG_SN_GENERATION: v=session->sn_generation; break;
    case MB_REG_LEGACY_FEATURE: v=1; break;
    case MB_REG_STORAGE_STATUS: v=MB_STORAGE_SIGNATURE | (device.storage_fault?MB_STORAGE_FAULT:0u); break;
    case MB_REG_SOC100: v=c->full_mv; break;
    case MB_REG_SOC0: v=c->empty_mv; break;
    /* 旧客户端批量读的保留字。 */
    case MB_REG_RESERVED_2E20: case MB_REG_RESERVED_2E21: case MB_REG_RESERVED_2E22: break;
    case MB_REG_SAMPLE_VALID: v=device.valid; break;
    case MB_REG_SAMPLE_TICK_LO: v=device.sample_tick_32k; break;
    case MB_REG_SAMPLE_TICK_HI: v=device.sample_tick_32k>>16; break;
    case MB_REG_BALANCE_ENABLE: v=c->balance_on; break;
    case MB_REG_BALANCE_VOLTAGE: v=c->balance_mv; break;
    case MB_REG_BALANCE_START_DELTA: v=c->balance_start_mv; break;
    case MB_REG_BALANCE_STOP_DELTA: v=c->balance_stop_mv; break;
    case MB_REG_CHEMISTRY: v=c->nmc+1; break;
    case MB_REG_MOS_ID: v=MB_MOS_SIGNATURE; break;
    case MB_REG_MOS_VERSION: v=1; break;
    case MB_REG_CHARGE_ALLOWED: case MB_REG_DISCHARGE_ALLOWED: v=(device.allowed>>(r-MB_REG_CHARGE_ALLOWED))&1; break;
    case MB_REG_MOS_FEEDBACK: v=device.valid && device.hw_applied?device.sample.fet:0; break;
    case MB_REG_MOS_SAMPLE_VALID: v=device.valid; break;
    case MB_REG_MOS_STATUS: v=device_mos_status(); break;
    case MB_REG_MOS_DRIVE: v=((device.outputs.drive&3)==3) | (((device.outputs.drive>>2)==3)<<1); break;
    case MB_REG_LEGACY_STATUS: v=(device.valid?MB_STATUS_VALID | (device.configured?MB_STATUS_CONFIGURED:0u) | (device.hw_applied?((unsigned)device.sample.fet<<2):0u):0u) |
        (device.outputs.balance?MB_STATUS_BALANCING:0); break;
    case MB_REG_LEGACY_SCD: v=(device.control.hw_faults&SCD)?MB_STATUS_SCD:0u; break;
    default: return false;
    }
    *value=v;
    return true;
}

unsigned register_write(RtuSession *s,uint16_t r,unsigned n,const uint8_t *p,uint32_t ms)
{
    Config c=device.config;
    unsigned v=word(p);
    bool commit_sn=false;
    if (r==MB_REG_SOC) {
        if (n!=1 || v>100) return RTU_ERR_VALUE;
        return write_status(device_set_soc(v,ms));
    }
    if (r==MB_REG_SHUTDOWN) return n!=1 || v!=MB_SHUTDOWN_COMMAND ? RTU_ERR_ADDRESS : device_request_shutdown(ms) ? RTU_OK : RTU_ERR_DEVICE;
    if ((r==MB_REG_CHARGE_ALLOWED || r==MB_REG_DISCHARGE_ALLOWED) && n==1) {
        unsigned bit=1u<<(r-MB_REG_CHARGE_ALLOWED);
        return v>1?RTU_ERR_VALUE:device_set_allowed((device.allowed & ~bit)|(v?bit:0),ms)?RTU_OK:RTU_ERR_DEVICE;
    }
    if (r==MB_REG_HW_REQUESTED && n==MB_HW_WORDS) return s->token?hw_write(p):RTU_ERR_ADDRESS;
    if (r==MB_REG_RESTORE_GROUP) {
        if (n!=1 || !s->token) return RTU_ERR_ADDRESS;
        if (v<RESET_SW || v>RESET_CYCLE) return RTU_ERR_VALUE;
        return write_status(device_restore(v,ms));
    }
    if (r==MB_REG_CYCLES) {
        if (n!=1 || v==UINT16_MAX) return RTU_ERR_VALUE;
        return write_status(device_set_cycle(v));
    }
    if (r==MB_REG_BLE_NAME) {
        if (!n || n>D008_BLE_SUFFIX_MAX_BYTES/2) return RTU_ERR_VALUE;
        memset(c.ble_name_suffix,0,sizeof(c.ble_name_suffix));
        memcpy(c.ble_name_suffix,p,2*n);
        if (!c.ble_name_suffix[0] || !config_ble_suffix_valid(c.ble_name_suffix)) return RTU_ERR_VALUE;
    } else if (r==MB_REG_CAPACITY && n==1) c.capacity_dah=v;
    else if (r==MB_REG_SOC100 && n==2) {c.full_mv=v; c.empty_mv=word(p+2);}
    else if (r==MB_REG_SLEEP && n==5) {
        if (word(p+8)!=LEGACY_AFE_MINUTES) return RTU_ERR_VALUE;
        c.sleep_low_mv=v; c.sleep_low_minutes=word(p+2);
        c.sleep_normal_mv=word(p+4); c.sleep_normal_minutes=word(p+6);
    } else if (r==MB_REG_BALANCE_ENABLE && n==4) {
        c.balance_on=v; c.balance_mv=word(p+2); c.balance_start_mv=word(p+4); c.balance_stop_mv=word(p+6);
    } else if (r==MB_REG_CURRENT_OFFSET && n==4) {
        if (!s->token) return RTU_ERR_ADDRESS;
        c.offset_ma=(uint32_t)v|((uint32_t)word(p+2)<<16);
        c.gain_ppm=word(p+4)|((uint32_t)word(p+6)<<16);
    } else if (r==MB_REG_SN_TRANSACTION && n==1) {
        if (!s->token) return RTU_ERR_ADDRESS;
        if (!v) {
            if (!++s->sn_generation) ++s->sn_generation;
            s->sn_mask=0; s->sn_ms=ms; s->staging_sn=true; return RTU_OK;
        }
        if (!s->staging_sn || v!=s->sn_generation || s->sn_mask!=UINT16_MAX || ms-s->sn_ms>RTU_MAINT_LEASE_MS) return RTU_ERR_VALUE;
        memcpy(c.sn,s->sn,sizeof(c.sn)); commit_sn=true;
    } else if (r>=MB_REG_SN_STAGE && r<=MB_REG_SN_STAGE_LAST) {
        if (!s->token) return RTU_ERR_ADDRESS;
        if (!s->staging_sn || ms-s->sn_ms>RTU_MAINT_LEASE_MS || n>MB_SN_MAX_FRAGMENT_WORDS || r+n>MB_REG_SN_STAGE_END) return RTU_ERR_VALUE;
        for (unsigned i=0;i<n;++i) s->sn_mask|=1u<<(r+i-MB_REG_SN_STAGE);
        memcpy(s->sn+(r-MB_REG_SN_STAGE)*2,p,n*2); return RTU_OK;
    } else if (r>=MB_REG_SW_LIMITS && r+n<=MB_REG_SW_LIMITS_END) {
        for (unsigned j=0;j<n;++j) {
            unsigned offset=r-MB_REG_SW_LIMITS+j, i=offset/MB_SW_GROUP_WORDS, field=offset%MB_SW_GROUP_WORDS;
            v=word(p+2*j);
            if (field==SW_ALARM1) c.sw[i].alarm1=v;
            else if (field==SW_ALARM2) c.sw[i].alarm2=v;
            else if (field==SW_TRIP) c.sw[i].trip=v;
            else if (field==SW_RELEASE) c.sw[i].release=v;
            else {if (v>UINT16_MAX/MB_SW_DELAY_UNIT_MS) return RTU_ERR_VALUE; c.sw[i].delay_ms=v*MB_SW_DELAY_UNIT_MS;}
        }
    } else return RTU_ERR_ADDRESS;
    unsigned result=!config_valid(&c)?RTU_ERR_VALUE:write_status(device_set_config(&c));
    if (commit_sn && result!=RTU_PENDING) s->staging_sn=false;
    return result;
}
