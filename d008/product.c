#include "product.h"
#include "dvc_regs.h"
#include "update_policy.h"
#include <stddef.h>
#include <string.h>

#ifndef D008_CAPACITY_DAH
#define D008_CAPACITY_DAH 200
#endif

typedef char DefaultBleNameFits[(sizeof(D008_BLE_NAME)<=D008_BLE_NAME_MAX_BYTES+1)?1:-1];

bool config_ble_suffix_valid(const uint8_t suffix[D008_BLE_SUFFIX_MAX_BYTES])
{
    bool padding=false;
    for (unsigned i=0;i<D008_BLE_SUFFIX_MAX_BYTES;++i) {
        uint8_t ch=suffix[i];
        if (!ch) padding=true;
        else if (padding || !((ch>='0' && ch<='9') || (ch>='A' && ch<='Z') ||
                              (ch>='a' && ch<='z') || ch=='_' || ch=='-'))
            return false;
    }
    return true;
}

unsigned config_ble_name(const Config *c, uint8_t name[D008_BLE_NAME_MAX_BYTES+1])
{
    static const uint8_t prefix[]="BT_";
    memset(name,0,D008_BLE_NAME_MAX_BYTES+1);
    if (!c->ble_name_suffix[0]) {
        memcpy(name,D008_BLE_NAME,sizeof(D008_BLE_NAME)-1);
        return sizeof(D008_BLE_NAME)-1;
    }
    unsigned length=0;
    while (length<D008_BLE_SUFFIX_MAX_BYTES && c->ble_name_suffix[length]) ++length;
    memcpy(name,prefix,sizeof(prefix)-1);
    memcpy(name+sizeof(prefix)-1,c->ble_name_suffix,length);
    return sizeof(prefix)-1+length;
}

void config_defaults(Config *c, unsigned cells, bool nmc)
{
    /* 工程候选按当前装配合同取值。快保护还需分流标定、Vgs 和 SOA 验收。 */
    memset(c, 0, sizeof(*c));
    c->cells = cells; c->nmc = nmc; c->capacity_dah = D008_CAPACITY_DAH;
    c->full_mv = nmc ? 4180 : 3550; c->empty_mv = nmc ? 3000 : 2850;
    c->sw[OV] = (Limit){nmc ? 4200 : 3500, nmc ? 4200 : 3600, nmc ? 4250 : 3650, nmc ? 4150 : 3550, 1000};
    c->sw[UV] = (Limit){nmc ? 3000 : 3000, nmc ? 2900 : 2900, nmc ? 2800 : 2500, nmc ? 3000 : 2900, 1000};
    c->sw[PACK_OV] = (Limit){cells*c->sw[OV].alarm1/10, cells*c->sw[OV].alarm2/10, cells*c->sw[OV].trip/10, cells*(nmc ? 4100 : 3500)/10, 1000};
    c->sw[PACK_UV] = (Limit){cells*c->sw[UV].alarm1/10, cells*c->sw[UV].alarm2/10, cells*c->sw[UV].trip/10, cells*(nmc ? 3100 : 3000)/10, 1000};
    c->sw[CHARGE_OC] = (Limit){300, 350, 400, 10, 100};
#if 0
    c->sw[DISCHARGE_OC] = (Limit){1000, 1100, 1200, 10, 500};
#else
    c->sw[DISCHARGE_OC] = (Limit){700, 750, 800, 10, 500};
#endif
    c->sw[CHARGE_HOT] = (Limit){800, 900, 950, 800, 1000};
    c->sw[CHARGE_COLD] = (Limit){450, 430, 400, 430, 1000};
    c->sw[DISCHARGE_HOT] = (Limit){900, 1000, 1050, 900, 1000};
    c->sw[DISCHARGE_COLD] = (Limit){300, 250, 200, 300, 1000};
    c->sw[MOS_HOT] = (Limit){1150, 1250, 1350, 1200, 1000};
    c->sw[CELL_DELTA] = (Limit){600, 800, 1000, 800, 1000};
    c->sw[SOC_LOW] = (Limit){20,10,5,11,1000};
    c->hw_ov_mv = nmc ? 4260 : 3760; c->hw_uv_mv = nmc ? 2600 : 2500;
    c->hw_ov_ms = c->hw_uv_ms = 1000;
    c->hw_ov_release_mv = nmc ? 4150 : 3550;
    c->hw_uv_release_mv = nmc ? 2700 : 2600;
    c->hw_ov_release_ms = c->hw_uv_release_ms = 1000;
    c->hw_d1_a10 = 1500; c->hw_c1_a10 = 600;
    c->hw_d2_a10 = 3000; c->hw_c2_a10 = 800;
    /* 默认物理电流 600 A/200 A；250 uOhm 实装时对应 150 mV/50 mV。 */
    c->hw_sc_a10 = nmc ? 2000 : 6000;
    c->hw_d1_ms = c->hw_c1_ms = c->hw_d2_ms = c->hw_c2_ms = 100;
    c->hw_sc_us = 256;
    c->balance_on = 1; c->balance_mv = nmc ? 4100 : 3400;
    c->balance_start_mv = 50; c->balance_stop_mv = 30;
    c->sleep_low_mv=2800; c->sleep_low_minutes=60;
    c->sleep_normal_mv=3000; c->sleep_normal_minutes=1440;
    c->gain_ppm = 1000000;
}

static bool in_range(uint32_t value, uint32_t lo, uint32_t hi)
{
    return value >= lo && value <= hi;
}

bool limit_low(unsigned i)
{
    return i==UV || i==PACK_UV || i==CHARGE_COLD || i==DISCHARGE_COLD || i==SOC_LOW;
}

bool config_valid(const Config *c)
{
    if (!in_range(c->cells, 4, 24) || c->nmc > 1 ||
        (c->nmc && c->cells > 23) || !in_range(c->capacity_dah, 1, 10000) ||
        !in_range(c->empty_mv, 1500, c->full_mv) || c->empty_mv + 100 >= c->full_mv ||
        c->full_mv > (c->nmc ? 4300 : 3700) ||
        c->offset_ma < -5000 || c->offset_ma > 5000 ||
        !in_range(c->gain_ppm, 800000, 1200000) ||
        c->sleep_low_mv<1000 || c->sleep_normal_mv>4500 ||
        c->sleep_low_mv>=c->sleep_normal_mv || !c->sleep_low_minutes ||
        c->sleep_low_minutes>c->sleep_normal_minutes) return false;
    for (unsigned i = 0; i < LIMIT_COUNT; ++i) {
        const Limit *p = &c->sw[i];
        bool low=limit_low(i);
        if (!p->delay_ms || (low ? p->release<=p->trip || p->alarm1<p->alarm2 || p->alarm2<p->trip :
                                   p->release>=p->trip || p->alarm1>p->alarm2 || p->alarm2>p->trip))
            return false;
        if (i>=CHARGE_HOT && i<=MOS_HOT &&
            (p->alarm1>1650 || p->alarm2>1650 || p->trip>1650 || p->release>1650)) return false;
    }
    if (c->sw[UV].release >= c->sw[OV].release || c->sw[UV].trip < 1500 ||
        c->sw[OV].trip > (c->nmc ? 4300 : 3700) ||
        c->sw[PACK_UV].release >= c->sw[PACK_OV].release ||
        c->sw[PACK_OV].trip > c->cells * (c->nmc ? 430u : 370u) ||
        c->sw[PACK_UV].trip < c->cells * 150u) return false;
    if (c->sw[SOC_LOW].alarm1>100 || c->sw[SOC_LOW].release>100) return false;
    return in_range(c->hw_ov_mv, 1501, 4595) &&
        in_range(c->hw_uv_mv, 1500, 4095) &&
        c->hw_uv_release_mv < c->hw_ov_release_mv &&
        c->hw_ov_release_mv < c->hw_ov_mv && c->hw_uv_release_mv > c->hw_uv_mv &&
        c->hw_ov_release_ms && c->hw_uv_release_ms &&
        in_range(c->hw_ov_ms, 200, 8000) && in_range(c->hw_uv_ms, 200, 8000) &&
        dvc_threshold_valid(c->hw_d1_a10, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, SHUNT_UOHM) &&
        dvc_threshold_valid(c->hw_c1_a10, DVC_OC1_STEP_UV, DVC_OC1_MAX_STEPS, SHUNT_UOHM) &&
        dvc_threshold_valid(c->hw_d2_a10, DVC_OC2_STEP_UV, DVC_OC2_MAX_STEPS, SHUNT_UOHM) &&
        dvc_threshold_valid(c->hw_c2_a10, DVC_OC2_STEP_UV, DVC_OC2_MAX_STEPS, SHUNT_UOHM) &&
        dvc_threshold_valid(c->hw_sc_a10, DVC_SCD_STEP_UV, DVC_SCD_MAX_STEPS, SHUNT_UOHM) &&
        in_range(c->hw_sc_us, 8, 1992) &&
        in_range(c->hw_d1_ms, 8, 2048) && in_range(c->hw_c1_ms, 8, 2048) &&
        in_range(c->hw_d2_ms, 4, 1024) && in_range(c->hw_c2_ms, 4, 1024) &&
        c->balance_on <= 1 && in_range(c->balance_mv, 1000, 4500) &&
        c->balance_start_mv > c->balance_stop_mv && c->balance_start_mv <= 1000;
}

bool config_apply_defaults(Config *c, const Config *defaults, uint32_t build_id)
{
    /* 旧递增编号不是固件身份，首次启用刷新必须忽略旧编号。 */
    if (c->reserved==CONFIG_BUILD_RECEIPT_TAG &&
        c->update_id[UPDATE_DEFAULTS]==build_id) return false;
    /* 从串数到低压休眠采用镜像默认值。生产校准、SN 和其他任务回执保留。 */
    memcpy(c,defaults,offsetof(Config,offset_ma));
    c->reserved=CONFIG_BUILD_RECEIPT_TAG;
    c->update_id[UPDATE_DEFAULTS]=build_id;
    return true;
}

static const struct {
    unsigned target;
    uint32_t id;
    unsigned offset, size;
    const void *value;
} updates[] = {
#define D008_UPDATE(target,id,member,type,...) \
    {target,id,offsetof(Config,member),sizeof((const type[]){__VA_ARGS__}), \
     (const type[]){__VA_ARGS__}}
    D008_CONFIG_UPDATES
#undef D008_UPDATE
    {0,0,0,0,0}
};

bool config_apply_updates(Config *c)
{
    /* 固定产品字段替换，完成编号由同一 Config 记录提交。 */
    uint32_t previous[CONFIG_UPDATE_COUNT];
    memcpy(previous,c->update_id,sizeof(previous));
    bool changed=false;
    for (unsigned i=0;i+1<sizeof(updates)/sizeof(*updates);++i) {
        unsigned target=updates[i].target, start=updates[i].offset, size=updates[i].size;
        uint32_t id=updates[i].id;
        if (target>=UPDATE_DEFAULTS || start<offsetof(Config,capacity_dah) ||
            start>=offsetof(Config,update_id) || size>offsetof(Config,update_id)-start) continue;
        if (id<=previous[target] || id<c->update_id[target]) continue;
        memcpy((uint8_t *)c+start,updates[i].value,size);
        c->update_id[target]=id;
        changed=true;
    }
    return changed;
}

/* 结构体直接编码，主机和 TC32 使用同一显式布局。 */
typedef char ConfigLayout[(offsetof(Config,ble_name_suffix)==280 && offsetof(Config,hw_ov_release_mv)==168 && offsetof(Config,update_id)==232 && offsetof(Config,reserved)==276) ? 1 : -1];
