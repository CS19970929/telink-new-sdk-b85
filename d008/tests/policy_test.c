#include "../product.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    Config c;
    config_defaults(&c,16,false);
    c.capacity_dah=140;
    c.balance_stop_mv=12;
    c.sw[OV].trip=4290;
    assert(!config_valid(&c));
    assert(config_apply_updates(&c) && config_valid(&c));
    assert(c.capacity_dah==300 && c.hw_sc_a10==5200 && c.sw[OV].trip==3650);
    assert(c.balance_stop_mv==12 && c.sleep_low_minutes==90 && c.full_mv==3520 && c.empty_mv==2630);
    c.capacity_dah=200;
    c.hw_sc_a10=4800;
    c.sleep_low_minutes=75;
    assert(!config_apply_updates(&c));
    assert(c.capacity_dah==200 && c.hw_sc_a10==4800 && c.sleep_low_minutes==75);
    c.update_id[UPDATE_CAPACITY]=5;
    assert(!config_apply_updates(&c) && c.capacity_dah==200);
    /* 原数字回执与新 Build ID 相等，仍须执行首次刷新。 */
    Config defaults;
    config_defaults(&defaults,16,false);
    c.update_id[UPDATE_DEFAULTS]=42;
    c.offset_ma=123;
    c.gain_ppm=998000;
    c.sn[0]='X';
    assert(config_apply_defaults(&c,&defaults,42));
    assert(c.reserved==CONFIG_BUILD_RECEIPT_TAG && c.update_id[UPDATE_DEFAULTS]==42);
    assert(c.capacity_dah==defaults.capacity_dah && c.offset_ma==123 &&
           c.gain_ppm==998000 && c.sn[0]=='X' && c.update_id[UPDATE_CAPACITY]==5);
    c.capacity_dah=333;
    assert(!config_apply_defaults(&c,&defaults,42) && c.capacity_dah==333);
    assert(config_apply_defaults(&c,&defaults,41) && c.capacity_dah==defaults.capacity_dah);
    assert(!config_apply_defaults(&c,&defaults,41));
    puts("PASS CONFIG: legacy receipts, Build ID refresh, user edits and fixed updates");
}
