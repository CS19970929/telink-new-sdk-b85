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

static unsigned word(const uint8_t *p) {return ((unsigned)p[0]<<8)|p[1];}
enum { HW_REQUIRED=0x7f, HW_LOAD_RELEASE_MS=1000, LEGACY_AFE_MINUTES=30 };

static unsigned decode_voltage_delay(unsigned code)
{
    return code<8 ? 200+code*100 : (code-7)*1000;
}

static void hw_words(const Config *c,bool effective,uint16_t out[35])
{
    const uint16_t words[35]={1,0x1124,c->hw_ov_mv,c->hw_ov_ms,c->hw_ov_release_mv,c->hw_ov_release_ms,
        c->hw_uv_mv,c->hw_uv_ms,c->hw_uv_release_mv,c->hw_uv_release_ms,
        c->hw_d1_a10,c->hw_d1_ms,c->hw_d2_a10,c->hw_d2_ms,0,HW_LOAD_RELEASE_MS,
        c->hw_c1_a10,c->hw_c1_ms,c->hw_c2_a10,c->hw_c2_ms,0,0,c->hw_sc_a10,c->hw_sc_us,
        HW_LOAD_RELEASE_MS,0,0,0,0,0,0,0,0,0,HW_REQUIRED};
    memcpy(out,words,sizeof(words));
    if (!effective) return;
    const AfeProfile *profile = &device.hw_profile;
    out[2] = ((uint16_t)profile->ov_high << 4) + (profile->ov_low_delay >> 4) + 500u;
    out[3] = decode_voltage_delay(profile->ov_low_delay & 0x0Fu);
    out[6] = ((uint16_t)profile->uv_high << 4) + (profile->uv_low_delay >> 4);
    out[7] = decode_voltage_delay(profile->uv_low_delay & 0x0Fu);

    out[10] = dvc_threshold_a10(profile->ocd1_threshold, DVC_OC1_STEP_UV, SHUNT_UOHM);
    out[11] = (profile->ocd1_delay + 1u) * 8u;
    out[12] = dvc_threshold_a10((profile->ocd2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                               DVC_OC2_STEP_UV, SHUNT_UOHM);
    out[13] = (profile->ocd2_delay + 1u) * 4u;
    out[16] = dvc_threshold_a10(profile->occ1_threshold, DVC_OC1_STEP_UV, SHUNT_UOHM);
    out[17] = (profile->occ1_delay + 1u) * 8u;
    out[18] = dvc_threshold_a10((profile->occ2_threshold & DVC_FAST_THRESHOLD_MASK) + 1u,
                               DVC_OC2_STEP_UV, SHUNT_UOHM);
    out[19] = (profile->occ2_delay + 1u) * 4u;
    out[22] = dvc_threshold_a10(profile->scd_threshold & DVC_FAST_THRESHOLD_MASK,
                               DVC_SCD_STEP_UV, SHUNT_UOHM);
    out[23] = profile->scd_delay * 781u / 100u;
    out[34] = (out[2] > 500) | ((out[6] != 0) << 1) |
        ((profile->ocd1_threshold != 0) << 2) |
        ((profile->ocd2_threshold & DVC_FAST_ENABLE) >> 3) |
        ((profile->occ1_threshold != 0) << 4) |
        ((profile->occ2_threshold & DVC_FAST_ENABLE) >> 1) |
        (profile->scd_threshold & DVC_FAST_ENABLE);
}

static unsigned write_status(WriteResult result)
{
    return result==WRITE_DONE ? 0 : result==WRITE_DEFERRED ? RTU_PENDING : 4;
}

static unsigned hw_write(const uint8_t *p)
{
    Config c=device.config;
    uint16_t previous[35];
    hw_words(&c,false,previous);
    for (unsigned i=0;i<35;++i) {
        unsigned v=word(p+2*i);
        switch (i) {
        case 2: c.hw_ov_mv=v; break;
        case 3: c.hw_ov_ms=v; break;
        case 4: c.hw_ov_release_mv=v; break;
        case 5: c.hw_ov_release_ms=v; break;
        case 6: c.hw_uv_mv=v; break;
        case 7: c.hw_uv_ms=v; break;
        case 8: c.hw_uv_release_mv=v; break;
        case 9: c.hw_uv_release_ms=v; break;
        case 10: c.hw_d1_a10=v; break;
        case 11: c.hw_d1_ms=v; break;
        case 12: c.hw_d2_a10=v; break;
        case 13: c.hw_d2_ms=v; break;
        case 16: c.hw_c1_a10=v; break;
        case 17: c.hw_c1_ms=v; break;
        case 18: c.hw_c2_a10=v; break;
        case 19: c.hw_c2_ms=v; break;
        case 22: c.hw_sc_a10=v; break;
        case 23: c.hw_sc_us=v; break;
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

static unsigned capacity_word(int64_t value) {return value>65535 ? 65535 : (unsigned)value;}
static unsigned report(unsigned index)
{
    const Sample *s=&device.sample;
    const Config *c=&device.config;
    bool ok=device.valid;
    bool extremes=ok;
    const unsigned bat_bad=s->temp_faults&3u;
    unsigned hot=s->temp_x10[NTC_BAT1], cold=s->temp_x10[NTC_BAT2];
    if (bat_bad==1) hot=cold;
    if (bat_bad==2) cold=hot;
    if (cold>hot) {unsigned t=hot; hot=cold; cold=t;}
    if (index<32) {
        if (index>=24 || index>=c->cells) return NO_CELL;
        return ok?s->mv[index]:0;
    }
    switch (index) {
    case 32: return extremes?s->max_mv:0;
    case 33: return extremes?s->min_mv:0;
    case 34: return extremes?s->max_index+1:0;
    case 35: return extremes?s->min_index+1:0;
    case 36: return extremes?s->max_mv-s->min_mv:0;
    case 37: return ok?s->sum_mv/10:0;
    case 39: case 40: return ok && !(s->temp_faults&(1u<<(index-39)))?s->temp_x10[index-39]:0;
    case 46: case 48: return ok && bat_bad!=3?hot:0;
    case 47: return ok && !(s->temp_faults&(1u<<NTC_MOS))?s->temp_x10[NTC_MOS]:0;
    case 49: return ok && bat_bad!=3?cold:0;
    case 50: return ok && s->ma<0 ? -s->ma/100:0;
    case 51: return ok && s->ma>0 ? s->ma/100:0;
    case 52: return device.soc.state.percent;
    case 53: return soc_soh(&device.soc,c);
    case 57: return soc_cycles(&device.soc,c);
    case 54: return capacity_word(device.soc.state.remaining_uas/36000000);
    case 55: case 56: return capacity_word(c->capacity_dah*10ul);
    case 58: case 59: case 60: {
        uint16_t active=index==60?control_third(&device.control):device.control.alarm[index-58];
        static const uint8_t bits[]={0,1,2,3,4,5,6,8,7,9,13,10,12};
        unsigned result=0;
        for (unsigned i=0;i<LIMIT_COUNT;++i)
            if (active&(1u<<i)) result|=1u<<bits[i];
        return result;
    }
    case 61: return device.valid?(uint16_t)device.outputs.balance:0;
    case 62: return device.valid?device.outputs.balance>>16:0;
    default: return 0;
    }
}

bool register_read(const RtuSession *session,uint16_t r,uint16_t *value)
{
    const Config *c=&device.config;
    unsigned v=0;
    if (r<3) v=((unsigned)device_address[5-r*2]<<8)|device_address[4-r*2];
    else if (r>=0x0100 && r<0x010c) {
        static const uint8_t name[]=D008_BLE_NAME;
        v=word(name+2*(r-0x0100));
    }
    else if (r>=0xd000 && r<=0xd03e) v=report(r-0xd000);
    else if (r>=0xd120 && r<=0xd12a) {
        const unsigned positions[]={0,0,37,0,52,48,49,47,32,33,36};
        v=r==0xd120?0x4253:r==0xd121?1:r==0xd123?report(50)-report(51):report(positions[r-0xd120]);
    } else if (r>=0xc002 && r<0xc032) {
        static const uint8_t hw[32]="HS-D008-24S100A-V1", fw[32]=
            "D008-CLEAN-" D008_BUILD_TAG D008_WIRE_TAG;
        unsigned i=r-0xc002;
        v=word((i<16?c->sn:i<32?hw:fw)+2*(i%16));
    } else if (r>=0x2100 && r<=0x2140) {
        unsigned i=(r-0x2100)/5, field=(r-0x2100)%5;
        if (i<LIMIT_COUNT) {
            const Limit *p=&c->sw[i];
            const uint16_t fields[]={p->alarm1,p->alarm2,p->trip,p->release,p->delay_ms/10};
            v=fields[field];
        }
    } else if (r>=0x2500 && r<0x2563) {
        unsigned i=r-0x2500;
        if (i<35 || i>=64) {
            uint16_t words[35];
            hw_words(c,i>=64,words);
            v=i>=64 && !device.hw_applied ? 0xffff:words[i%64];
        } else {
            switch (i) {
            case 35: v=HW_REQUIRED; break;
            case 36: v=device.configured; break;
            case 37: v=SHUNT_UOHM; break;
            case 38: v=c->cells; break;
            case 39: v=4; break;
            case 40: v=session->token!=0; break;
            case 41: v=device.hw_applied?1:device.hw_error==4?3:0; break;
            case 42: v=device.hw_error; break;
            case 43: v=2; break;
            case 44: v=2000; break;
            case 45: v=8; break;
            }
        }
    } else if (r>=BUILD_IDENTITY_BASE && r<BUILD_IDENTITY_BASE+BUILD_IDENTITY_WORDS) {
        v=build_identity[r-BUILD_IDENTITY_BASE];
    } else if (r>=0x2e24 && r<=0x2e2b) {
        const int32_t values[]={c->offset_ma,c->gain_ppm,device.sample.raw_ma,device.sample.calibrated_ma};
        v=(uint32_t)values[(r-0x2e24)/2]>>((r&1u)*16);
    } else if (r>=0x2e30 && r<=0x2e3f) v=word(c->sn+(r-0x2e30)*2);
    else if ((r>=0x2e90 && r<=0x2e94) || (r>=0x2e98 && r<=0x2e9c)) {
        Config defaults;
        const Config *sleep=c;
        if (r>=0x2e98) {
            config_defaults(&defaults,D008_CELLS,D008_NMC);
            sleep=&defaults;
        }
        const uint16_t words[]={sleep->sleep_low_mv,sleep->sleep_low_minutes,
            sleep->sleep_normal_mv,sleep->sleep_normal_minutes,LEGACY_AFE_MINUTES};
        v=words[(r-0x2e90)&7u];
    } else if (r>=0x2e08 && r<=0x2e0f) {
        Config base;
        config_defaults(&base,D008_CELLS,D008_NMC);
        const unsigned defaults[]={base.capacity_dah,0,0,0,
            base.balance_on,base.balance_mv,base.balance_start_mv,base.balance_stop_mv};
        v=defaults[r-0x2e08];
    } else switch (r) {
    case 0x1005: v=soc_percent(&device.soc,c); break;
    case 0x2318: v=c->capacity_dah; break;
    case 0x2319: v=report(57); break;
    case 0x2e00: v=0xd008; break;
    case 0x2e01: case 0x2e05: v=2; break;
    case 0x2e02: v=0x14db; break;
    case 0x2e03: v=session->result; break;
    case 0x2e04: v=session->sequence; break;
    case 0x2e06: v=session->sn_generation; break;
    case 0x2e07: v=1; break;
    case 0x2e11: v=0xd800 | (device.storage_fault?2u:0u); break;
    case 0x2e18: v=c->full_mv; break;
    case 0x2e19: v=c->empty_mv; break;
    /* 旧客户端批量读的保留字。 */
    case 0x2e20: case 0x2e21: case 0x2e22: break;
    case 0x2e2c: v=device.valid; break;
    case 0x2e2d: v=device.sample_tick_32k; break;
    case 0x2e2e: v=device.sample_tick_32k>>16; break;
    case 0x2e70: v=c->balance_on; break;
    case 0x2e71: v=c->balance_mv; break;
    case 0x2e72: v=c->balance_start_mv; break;
    case 0x2e73: v=c->balance_stop_mv; break;
    case 0x2ea2: v=c->nmc+1; break;
    case 0x2f10: v=0x4d43; break;
    case 0x2f11: v=1; break;
    case 0x2f12: case 0x2f13: v=(device.allowed>>(r-0x2f12))&1; break;
    case 0x2f14: v=device.valid && device.hw_applied?device.sample.fet:0; break;
    case 0x2f15: v=device.valid; break;
    case 0x2f16: v=device_mos_status(); break;
    case 0x2f17: v=((device.outputs.drive&3)==3) | (((device.outputs.drive>>2)==3)<<1); break;
    case 0xd115: v=(device.valid?0x400u | (device.configured?1u:0u) | (device.hw_applied?((unsigned)device.sample.fet<<2):0u):0u) |
        (device.outputs.balance?0x1000:0); break;
    case 0xd116: v=(device.control.hw_faults&SCD)?0x0002u:0u; break;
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
    if (r==0x1005) {
        if (n!=1 || v>100) return 3;
        return write_status(device_set_soc(v,ms));
    }
    if (r==0x1102) return n!=1 || v!=0x000a ? 2 : device_request_shutdown(ms) ? 0 : 4;
    if ((r==0x2f12 || r==0x2f13) && n==1) {
        unsigned bit=1u<<(r-0x2f12);
        return v>1?3:device_set_allowed((device.allowed & ~bit)|(v?bit:0),ms)?0:4;
    }
    if (r==0x2500 && n==35) return s->token?hw_write(p):2;
    if (r==0x2e10) {
        if (n!=1 || !s->token) return 2;
        if (v<RESET_SW || v>RESET_CYCLE) return 3;
        return write_status(device_restore(v,ms));
    }
    if (r==0x2319) {
        if (n!=1 || v==UINT16_MAX) return 3;
        return write_status(device_set_cycle(v));
    }
    if (r==0x2318 && n==1) c.capacity_dah=v;
    else if (r==0x2e18 && n==2) {c.full_mv=v; c.empty_mv=word(p+2);}
    else if (r==0x2e90 && n==5) {
        if (word(p+8)!=LEGACY_AFE_MINUTES) return 3;
        c.sleep_low_mv=v; c.sleep_low_minutes=word(p+2);
        c.sleep_normal_mv=word(p+4); c.sleep_normal_minutes=word(p+6);
    } else if (r==0x2e70 && n==4) {
        c.balance_on=v; c.balance_mv=word(p+2); c.balance_start_mv=word(p+4); c.balance_stop_mv=word(p+6);
    } else if (r==0x2e24 && n==4) {
        if (!s->token) return 2;
        c.offset_ma=(uint32_t)v|((uint32_t)word(p+2)<<16);
        c.gain_ppm=word(p+4)|((uint32_t)word(p+6)<<16);
    } else if (r==0x2e40 && n==1) {
        if (!s->token) return 2;
        if (!v) {
            if (!++s->sn_generation) ++s->sn_generation;
            s->sn_mask=0; s->sn_ms=ms; s->staging_sn=true; return 0;
        }
        if (!s->staging_sn || v!=s->sn_generation || s->sn_mask!=65535 || ms-s->sn_ms>60000) return 3;
        memcpy(c.sn,s->sn,sizeof(c.sn)); commit_sn=true;
    } else if (r>=0x2e50 && r<=0x2e5f) {
        if (!s->token) return 2;
        if (!s->staging_sn || ms-s->sn_ms>60000 || n>4 || r+n>0x2e60) return 3;
        for (unsigned i=0;i<n;++i) s->sn_mask|=1u<<(r+i-0x2e50);
        memcpy(s->sn+(r-0x2e50)*2,p,n*2); return 0;
    } else if (r>=0x2100 && r+n<=0x2141) {
        for (unsigned j=0;j<n;++j) {
            unsigned offset=r-0x2100+j, i=offset/5, field=offset%5;
            v=word(p+2*j);
            if (field==0) c.sw[i].alarm1=v;
            else if (field==1) c.sw[i].alarm2=v;
            else if (field==2) c.sw[i].trip=v;
            else if (field==3) c.sw[i].release=v;
            else {if (v>6553) return 3; c.sw[i].delay_ms=v*10;}
        }
    } else return 2;
    unsigned result=!config_valid(&c)?3:write_status(device_set_config(&c));
    if (commit_sn && result!=RTU_PENDING) s->staging_sn=false;
    return result;
}
