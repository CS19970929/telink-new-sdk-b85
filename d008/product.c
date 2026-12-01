#include "product.h"
#include "update_policy.h"
#include <stddef.h>
#include <string.h>

#ifndef D008_CAPACITY_DAH
#define D008_CAPACITY_DAH 200
#endif

void config_defaults(Config *c, unsigned cells, bool nmc)
{
    /* 工程候选按当前装配合同取值。快保护还需分流标定、Vgs 和 SOA 验收。 */
    memset(c, 0, sizeof(*c));
    c->cells = cells; c->nmc = nmc; c->capacity_dah = D008_CAPACITY_DAH;
    c->full_mv = nmc ? 4180 : 3550; c->empty_mv = nmc ? 3100 : 2600;
    c->sw[OV] = (Limit){nmc ? 4200 : 3500, nmc ? 4200 : 3600, nmc ? 4200 : 3650, nmc ? 4100 : 3550, 1000};
    c->sw[UV] = (Limit){nmc ? 3200 : 3000, nmc ? 3100 : 2900, nmc ? 3000 : 2500, nmc ? 3100 : 2900, 1000};
    c->sw[PACK_OV] = (Limit){cells*c->sw[OV].alarm1/10, cells*c->sw[OV].alarm2/10, cells*c->sw[OV].trip/10, cells*(nmc ? 4100 : 3500)/10, 1000};
    c->sw[PACK_UV] = (Limit){cells*c->sw[UV].alarm1/10, cells*c->sw[UV].alarm2/10, cells*c->sw[UV].trip/10, cells*(nmc ? 3100 : 3000)/10, 1000};
    c->sw[CHARGE_OC] = (Limit){300, 350, 400, 10, 100};
    c->sw[DISCHARGE_OC] = (Limit){1000, 1100, 1200, 10, 500};
    c->sw[CHARGE_HOT] = (Limit){800, 900, 950, 800, 1000};
    c->sw[CHARGE_COLD] = (Limit){450, 430, 400, 430, 1000};
    c->sw[DISCHARGE_HOT] = (Limit){900, 1000, 1050, 900, 1000};
    c->sw[DISCHARGE_COLD] = (Limit){300, 250, 200, 300, 1000};
    c->sw[MOS_HOT] = (Limit){1150, 1250, 1350, 1200, 1000};
    c->sw[CELL_DELTA] = (Limit){600, 800, 1000, 800, 1000};
    c->sw[SOC_LOW] = (Limit){20,10,5,11,1000};
    c->hw_ov_mv = nmc ? 4200 : 3750; c->hw_uv_mv = nmc ? 3000 : 2500;
    c->hw_ov_ms = c->hw_uv_ms = 1000;
    c->hw_ov_release_mv = nmc ? 4100 : 3550;
    c->hw_uv_release_mv = nmc ? 3100 : 2900;
    c->hw_ov_release_ms = c->hw_uv_release_ms = 1000;
    c->hw_d1_a10 = 1500; c->hw_c1_a10 = 600;
    c->hw_d2_a10 = 3000; c->hw_c2_a10 = 800;
    /* 铁锂沿用旧 D008 的 150 mV。分流电阻标称 250 µΩ。 */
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
        in_range(c->hw_d1_a10, 10, 2550) && in_range(c->hw_c1_a10, 10, 2550) &&
        in_range(c->hw_d2_a10, 160, 10240) && in_range(c->hw_c2_a10, 160, 10240) &&
        in_range(c->hw_sc_a10, 400, 25200) && in_range(c->hw_sc_us, 8, 1992) &&
        in_range(c->hw_d1_ms, 8, 2048) && in_range(c->hw_c1_ms, 8, 2048) &&
        in_range(c->hw_d2_ms, 4, 1024) && in_range(c->hw_c2_ms, 4, 1024) &&
        c->balance_on <= 1 && in_range(c->balance_mv, 1000, 4500) &&
        c->balance_start_mv > c->balance_stop_mv && c->balance_start_mv <= 1000;
}

bool config_change_series(Config *c, unsigned cells)
{
    if (!config_valid(c) || !in_range(cells,4,c->nmc?23:24)) return false;
    unsigned previous=c->cells;
    for (unsigned i=PACK_OV;i<=PACK_UV;++i) {
        Limit limit=c->sw[i];
        /* 保持每串对应的总压门限，四舍五入到总压协议的 10 mV。 */
        unsigned round=previous/2;
        uint32_t alarm1=((uint32_t)limit.alarm1*cells+round)/previous;
        uint32_t alarm2=((uint32_t)limit.alarm2*cells+round)/previous;
        uint32_t trip=((uint32_t)limit.trip*cells+round)/previous;
        uint32_t release=((uint32_t)limit.release*cells+round)/previous;
        if (release==trip) release=i==PACK_OV?trip-1:trip+1;
        if (alarm1>UINT16_MAX || alarm2>UINT16_MAX || trip>UINT16_MAX || release>UINT16_MAX)
            return false;
        c->sw[i]=(Limit){alarm1,alarm2,trip,release,limit.delay_ms};
    }
    c->cells=cells;
    return config_valid(c);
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
        if (target>=CONFIG_UPDATE_COUNT || start<offsetof(Config,capacity_dah) ||
            start>=offsetof(Config,update_id) || size>offsetof(Config,update_id)-start) continue;
        if (id<=previous[target] || id<c->update_id[target]) continue;
        memcpy((uint8_t *)c+start,updates[i].value,size);
        c->update_id[target]=id;
        changed=true;
    }
    return changed;
}

/* 结构体直接编码，主机和 TC32 使用同一显式布局。 */
typedef char ConfigLayout[(sizeof(Config)==280 && offsetof(Config,hw_ov_release_mv)==168 && offsetof(Config,update_id)==232) ? 1 : -1];
