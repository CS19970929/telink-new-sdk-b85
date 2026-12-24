#include "../device.h"
#include "../registers.h"
#include "../link.h"
#include "../afe.h"
#include "../dvc_bus.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t flash[0x10000];
static uint8_t drive, chip[0x80];
static uint16_t cell_mv=3200;
static unsigned wired_cells=D008_CELLS;
static int32_t cc2;
static bool sample_error, fail_balance_once, fail_profile_once, deny_soc_writes;
static uint16_t high_cell_mv, openwire_low_mv, openwire_high_mv;
static unsigned defer_programs, defer_erases;
static bool hold_erase;
static unsigned setup_steps, shutdown_count, flash_writes, dvc_reads;
static unsigned fixed_config_writes;
static uint32_t ms, fail_read_once;
static bool powered, fail_setup, fail_verify, queued_ota, busy_ota, blackout_log, deny_writes;
static bool connected, terminate, power_cut, fail_off, fail_drive_once;
static bool wrote_config, write_before_setup, fail_verify_log;
static bool advertising=true, load_removed, charger_present, wired_active;
uint8_t device_address[6];

bool nor_read(uint32_t at,void *data,unsigned n)
{
    assert(at>=0x40000 && at+n<=0x50000);
    if (fail_read_once>=at && fail_read_once-at<n) {
        fail_read_once=0;
        return false;
    }
    if (blackout_log && at>=0x4c000) return false;
    memcpy(data,flash+at-0x40000,n);
    return true;
}

bool nor_write(uint32_t at,const void *data,unsigned n)
{
    assert(at>=0x40000 && at+n<=0x50000 && n<=256-(at&255));
    assert(!busy_ota);
    if (deny_writes || (deny_soc_writes && at>=0x44000 && at<0x46000)) return false;
    if (defer_programs) {--defer_programs;store_deferred=true;return false;}
    ++flash_writes;
    if (at<0x42000) {
        wrote_config=true;
        if (setup_steps<3) write_before_setup=true;
    }
    for (unsigned i=0;i<n;++i) flash[at-0x40000+i]&=((const uint8_t *)data)[i];
    if (fail_verify_log && at>=0x4c000 && n==1) {
        fail_read_once=at;
        fail_verify_log=false;
    }
    if (fail_verify && at<0x42000 && n==1) {
        fail_read_once=at;
        fail_verify=false;
    }
    return true;
}

bool nor_erase(uint32_t at)
{
    assert(at>=0x40000 && at+4096<=0x50000 && !(at&4095));
    if (deny_writes) return false;
    if (hold_erase || defer_erases) {
        if (defer_erases) --defer_erases;
        store_deferred=true;
        return false;
    }
    memset(flash+at-0x40000,255,4096);
    return true;
}

void dvc_bus_init(void) {}
uint32_t dvc_time_tick(void) {return ms;}
uint32_t dvc_elapsed_ms(uint32_t tick) {return ms-tick;}
void dvc_wait_ms(unsigned delay) {ms+=delay;}
DvcStartupResult dvc_startup_off(DvcStartup *startup)
{
    (void)startup;
    if (!powered) return DVC_STARTUP_ERROR;
    setup_steps=1;
    drive=0;
    return DVC_STARTUP_OK;
}
bool dvc_read(uint8_t reg,uint8_t *data,uint8_t n)
{
    ++dvc_reads;
    if (reg==0x70 && n==4 && fail_profile_once) {fail_profile_once=false;return false;}
    if (!powered || (reg==6 && fail_off) || (reg==0x70 && n==4 && fail_setup) ||
        (reg==0x1d && sample_error)) return false;
    unsigned fet=((drive&3u)==3u?CHARGE:0) | ((drive>>2)==3u?DISCHARGE:0);
    if (reg==0 && (n==7 || n==9)) {
        memset(data,0,n);
        data[0]=chip[0]; data[1]=0x50|(charger_present?0x80u:0u);
        uint32_t bits=(uint32_t)cc2&0xfffffu;
        data[4]=bits>>12; data[5]=bits>>4; data[6]=(bits<<4)|fet;
        if (n==9) {
            unsigned vtp=((uint32_t)cell_mv*wired_cells*10u+64u)/128u;
            data[7]=vtp>>8; data[8]=vtp;
        }
    } else if (reg==6 && n==1) data[0]=fet;
    else if (reg==0x0f && n==10) {
        const uint8_t therm[]={0x46,0x50,0x27,0x10,0x27,0x10,0x27,0x10,0x27,0x10};
        memcpy(data,therm,n);
    } else if (reg>=0x1d && reg<0x4d) {
        for (unsigned i=0;i<n;i+=2) {
            unsigned index=(reg-0x1d+i)/2;
            unsigned mv=high_cell_mv && index<2?high_cell_mv:cell_mv;
            if (openwire_low_mv && index<2) mv=index?openwire_high_mv:openwire_low_mv;
            unsigned raw=index<wired_cells?mv*10u:0;
            data[i]=raw>>8;
            data[i+1]=raw;
        }
    } else if (reg==0x7e) data[0]=0x9c;
    else memcpy(data,chip+reg,n);
    return true;
}
bool dvc_write(uint8_t reg,const uint8_t *data,uint8_t n)
{
    if (!powered) return false;
    if (reg==0x67 && n==3 && fail_balance_once) {fail_balance_once=false;return false;}
    if (reg==0) chip[0]&=data[0];
    else if (reg==1) {assert(!drive);++shutdown_count;}
    else if (reg==0x55 && n==1) chip[reg]=data[0]&~1u;
    else memcpy(chip+reg,data,n);
    return true;
}
bool dvc_set(uint8_t reg,uint8_t value,uint8_t mask)
{
    if (!powered) return false;
    if (reg==0x51) {
        if (value) assert(device.configured && !busy_ota);
        drive=value;
        if (value && fail_drive_once) {fail_drive_once=false;return false;}
    }
    if (reg==0x74 || reg==0x75 || reg==0x55 || (reg>=0x6a && reg<=0x6e) || reg==0x77)
        ++fixed_config_writes;
    chip[reg]=(chip[reg]&~mask)|(value&mask);
    ++setup_steps;
    return true;
}

uint32_t pm_get_32k_tick(void) {return ms*32u;}
void gpio_write(unsigned pin,unsigned value) {if (pin==GPIO_PC4 && !value) power_cut=true;}
unsigned gpio_read(unsigned pin) {return pin==GPIO_PB1 && load_removed;}
void start_reboot(void) {assert(0);}
void cpu_set_gpio_wakeup(unsigned pin,unsigned level,unsigned enabled) {(void)pin;(void)level;(void)enabled;}
void cpu_sleep_wakeup(unsigned mode,unsigned source,unsigned tick) {(void)mode;(void)source;(void)tick;}
void bls_ll_setAdvEnable(unsigned enable) {advertising=enable==BLC_ADV_ENABLE;}
void bls_pm_setSuspendMask(unsigned mask) {(void)mask;}
void bls_pm_setAppWakeupLowPower(uint32_t tick,unsigned enabled) {(void)tick;(void)enabled;}
void bls_ll_terminateConnection(unsigned reason) {(void)reason;terminate=true;}
unsigned blc_ll_getCurrentState(void) {return connected?BLS_LINK_STATE_CONN:0;}
void blt_sdk_main_loop(void) {}
void wired_stop(void) {}
bool wired_busy(void) {return wired_active;}
bool wired_reply_pending(void) {return false;}
bool product_radio_reply_pending(void) {return false;}
bool product_radio_connected(void) {return connected;}
void product_radio_set_advertising(bool enable)
{
    advertising=enable;
}
bool update_active(void) {return busy_ota;}
bool update_preparing(void) {return queued_ota;}

static void run_for(unsigned duration)
{
    uint32_t end=ms+duration;
    while (ms<end) {
        ms+=5;
        if (!(ms%200)) device_measure(ms);
        device_service(ms);
    }
}

static void seed_flash(bool restart)
{
    memset(flash,255,sizeof(flash));
    Config c;
    config_defaults(&c,16,false);
    Soc s={0};
    soc_manual(&s,&c,70,0);
    soc_set_cycles(&s,&c,5);
    if (restart) {
        /* 旧固件已提交奇数代 CONFIG，但 SOC 尚未被重置。 */
        c.reserved=1;
        assert(store_open_config(&device.config)==STORE_BLANK);
        assert(store_append(CONFIG_DATA,&c,sizeof(c)));
        powered=true;
    } else {
        memset(flash,0x51,8192);
    }
    SocSnapshot saved=soc_snapshot(&s,&c);
    saved.reserved=9; /* 模拟旧 SOC V3 的出厂回执。 */
    assert(store_open(SOC_DATA,0,sizeof(saved))==STORE_BLANK && store_append(SOC_DATA,&saved,sizeof(saved)));
    assert(store_open_log()==STORE_BLANK);
    assert(store_log_append(0x55ab));
    wrote_config=write_before_setup=false;
}

static bool stored_event(uint16_t wanted)
{
    for (unsigned i=0;i<store_events();++i) {
        uint16_t event;
        if (store_event_at(i,&event) && event==wanted) return true;
    }
    return false;
}

static unsigned exchange(RtuSession *session,uint8_t *request,unsigned length,uint8_t *response)
{
    uint16_t crc=rtu_crc(request,length-2);
    request[length-2]=(uint8_t)crc;
    request[length-1]=crc>>8;
    unsigned size=rtu_channel(session,request,length,response,ms);
    if (size && size!=RTU_PENDING) assert(!rtu_crc(response,size));
    return size;
}

static unsigned wait_reply(RtuSession *session,uint8_t *request,unsigned length,uint8_t *response)
{
    for (unsigned i=0;i<120;++i) {
        unsigned size=exchange(session,request,length,response);
        if (size!=RTU_PENDING) return size;
        run_for(10);
    }
    assert(0);
    return 0;
}

static void protection_test(void)
{
    RtuSession session={0};
    uint8_t response[256], read_all[]={1,3,0x21,0,0,65,0,0};
    assert(exchange(&session,read_all,sizeof(read_all),response)==135);
    uint16_t words[2];
    assert(register_read(&session,0x2e2d,&words[0]) && register_read(&session,0x2e2e,&words[1]));
    assert((words[0]|((uint32_t)words[1]<<16))==ms*32u);
    for (unsigned i=0;i<LIMIT_COUNT;++i)
        for (unsigned j=0;j<2;++j)
            assert(response[3+10*i+2*j] || response[4+10*i+2*j]);

    /* Classic 每次写五个字。软件欠压可独立于硬件欠压调整。 */
    uint8_t write_uv[]={1,0x10,0x21,5,0,5,10,0x0b,0xb8,0x0b,0x54,0x09,0xc3,0x0b,0x54,0,100,0,0};
    assert(exchange(&session,write_uv,sizeof(write_uv),response)==8);
    uint8_t write_delay[]={1,6,0x21,4,0,101,0,0};
    deny_writes=true;
    assert(exchange(&session,write_delay,sizeof(write_delay),response)==5 && response[2]==4);
    deny_writes=false;
    connected=true;
    defer_programs=3;
    assert(exchange(&session,write_delay,sizeof(write_delay),response)==RTU_PENDING);
    assert(device.config.sw[OV].delay_ms==1000);
    assert(wait_reply(&session,write_delay,sizeof(write_delay),response)==8);
    assert(exchange(&session,read_all,sizeof(read_all),response)==135);
    uint8_t before[130];
    memcpy(before,response+3,sizeof(before));
    unsigned writes=flash_writes;
    defer_erases=1;
    for (unsigned i=0;i<LIMIT_COUNT;++i) {
        uint8_t block[]={1,16,0x21,i*5,0,5,10,0,0,0,0,0,0,0,0,0,0,0,0};
        memcpy(block+7,before+10*i,10);
        for (unsigned j=0;j<4;++j) {
            uint8_t *at=block+7+2*j;
            unsigned value=((unsigned)at[0]<<8)|at[1];
            ++value;
            at[0]=value>>8; at[1]=value;
        }
        ++block[16];
        assert(wait_reply(&session,block,sizeof(block),response)==8);
        uint8_t read_group[]={1,3,0x21,i*5,0,5,0,0};
        assert(exchange(&session,read_group,sizeof(read_group),response)==15);
        assert(!memcmp(block+7,response+3,10));
    }
    assert(flash_writes>writes);
    Config saved;
    assert(store_open_config(&saved)==STORE_VALID);
    assert(saved.sw[OV].delay_ms==1020 && saved.sw[SOC_LOW].alarm1==21);

    uint8_t open[]={1,0x42,1,'A','F','E','H',0,0};
    assert(exchange(&session,open,sizeof(open),response)==13);
    uint8_t token_hi=response[4], token_lo=response[5];
    uint8_t read_hw[]={1,3,0x25,0,0,35,0,0};
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75);
    uint8_t write_hw[79]={1,16,0x25,0,0,35,70};
    memcpy(write_hw+7,response+3,70);
    write_hw[7+2*4+1]--; /* COV 恢复与 SW 保持独立。 */
    write_hw[7+2*11+1]=105; /* AFE 档位实际为 104 ms。 */
    unsigned fixed_before=fixed_config_writes;
    assert(exchange(&session,write_hw,sizeof(write_hw),response)==RTU_PENDING);
    assert(!drive && device.hw_applied && device.config.hw_ov_release_mv==3550);
    assert(wait_reply(&session,write_hw,sizeof(write_hw),response)==8);
    assert(device.hw_applied && device.config.hw_ov_release_mv==3549 && !defer_erases);
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && !memcmp(response+3,write_hw+7,70));
    read_hw[3]=0x40;
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[4+2*11]==104);
    assert(device.hw_profile.ocd1_delay==12 && fixed_config_writes==fixed_before);

    write_hw[7+2*34+1]&=(uint8_t)~0x40u;
    assert(exchange(&session,write_hw,sizeof(write_hw),response)==5 && response[2]==3);
    write_hw[7+2*34+1]|=0x40;
    write_hw[7+2*23+1]=0x10;
    write_hw[7+2*23]=1;
    unsigned crc=rtu_crc(write_hw,sizeof(write_hw)-2);
    write_hw[77]=crc; write_hw[78]=crc>>8;
    for (unsigned offset=0;offset<sizeof(write_hw);offset+=11) {
        unsigned len=sizeof(write_hw)-offset;
        if (len>11) len=11;
        uint8_t part[20]={1,0x42,5,token_hi,token_lo,offset,len};
        memcpy(part+7,write_hw+offset,len);
        assert(exchange(&session,part,len+9,response)==9 && response[6]==offset+len);
    }
    uint8_t commit[]={1,0x42,6,token_hi,token_lo,0,0};
    run_for(300);
    fail_setup=true;
    assert(wait_reply(&session,commit,sizeof(commit),response)==6 && response[3]==4);
    assert(!drive && device.config.hw_sc_us==272 && !device.hw_applied);
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[3]==255 && response[4]==255);
    fail_setup=false;
    run_for(6000);
    assert(device.hw_applied && drive==15);
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && chip[0x63]==34);
    assert(!device.hw_error && response[3+2*23]==1 && response[4+2*23]==9);

    uint8_t open_sn[]={1,6,0x2e,0x40,0,0,0,0};
    assert(exchange(&session,open_sn,sizeof(open_sn),response)==8);
    for (unsigned i=0;i<16;i+=4) {
        uint8_t sn[]={1,16,0x2e,0x50+i,0,4,8,'D','0','0','8',0,0,0,0,0,0};
        assert(exchange(&session,sn,sizeof(sn),response)==8);
    }
    open_sn[4]=session.sn_generation>>8;
    open_sn[5]=session.sn_generation;
    defer_programs=2;
    assert(exchange(&session,open_sn,sizeof(open_sn),response)==RTU_PENDING && session.staging_sn);
    assert(wait_reply(&session,open_sn,sizeof(open_sn),response)==8 && !session.staging_sn);
    assert(!memcmp(device.config.sn,"D008",4));

    fail_profile_once=true;
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[3]==255);
    assert(device.hw_applied && drive==15); /* 单次读取失败不关闭 MOS。 */
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[3]!=255);
    chip[0x63]^=1; /* 芯片实际内容偏离时不能继续报告数学量化值。 */
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[3]==255);
    assert(!device.hw_applied && !drive);
    puts("PASS protection: all software groups, deferred NOR, direct and fragmented hardware writes, real register readback");
}

static void samples_for(unsigned duration)
{
    for (unsigned elapsed=0;elapsed<duration;elapsed+=200) {
        ms+=200;
        device_measure(ms);
        device_service(ms);
    }
}

static void set_current(int32_t ma)
{
    cc2=ma*4/5;
    device.config.offset_ma=cc2*625/500-ma;
}

static void sleep_test(const char *name)
{
    const bool high=!strcmp(name,"sleep-24h"), low=!strcmp(name,"sleep-1h");
    if (high || low) {
        cell_mv=high?2950:2750;
        unsigned delay=high?86400000u:3600000u;
        samples_for(delay);
        assert(device.valid && !power_cut);
        samples_for(200);
    } else if (!strcmp(name,"sleep-rest")) {
        RtuSession s={0};
        uint8_t read[]={1,3,0x2e,0x98,0,5,0,0}, response[256];
        assert(exchange(&s,read,sizeof(read),response)==15);
        const uint8_t defaults[]={0x0a,0xf0,0,60,0x0b,0xb8,5,0xa0,0,30};
        assert(!memcmp(response+3,defaults,sizeof(defaults)));
        uint8_t write[]={1,16,0x2e,0x90,0,5,10,0x0a,0xf0,0,1,0x0b,0xb8,0,1,0,30,0,0};
        assert(wait_reply(&s,write,sizeof(write),response)==8);
        read[3]=0x90;
        assert(exchange(&s,read,sizeof(read),response)==15 && !memcmp(response+3,write+7,10));
        cell_mv=2950;
        samples_for(30000);
        set_current(200); samples_for(200);
        set_current(199); samples_for(40000);
        assert(device.valid && !power_cut);
        set_current(-200); samples_for(200);
        set_current(-199); samples_for(40000);
        assert(device.valid && !power_cut);
        cell_mv=3050; samples_for(200);
        cell_mv=2950; samples_for(40000);
        sample_error=true; samples_for(200);
        sample_error=false;
        samples_for(20000);
        assert(device.valid && !power_cut);
        samples_for(400); /* 未测区间暂停，恢复后的首轮重新建立计时依据。 */
    } else if (!strcmp(name,"sleep-read-error")) {
        sample_error=true;
        samples_for(180400);
        assert(!power_cut && advertising);
        puts("PASS sleep-read-error: no fabricated low voltage");
        return;
    } else if (!strcmp(name,"sleep-openwire") || !strcmp(name,"sleep-openwire-lost")) {
        openwire_low_mv=1200; openwire_high_mv=5400;
        samples_for(200);
        assert(device.valid && device.sample.min_mv==1200 && device.sample.max_mv==5400 && !drive);
        assert(!(control_third(&device.control)&((1u<<UV)|(1u<<PACK_UV))));
        if (!strcmp(name,"sleep-openwire-lost")) sample_error=true;
        samples_for(179800);
        assert(!power_cut && advertising);
        samples_for(200);
    } else if (!strcmp(name,"sleep-stale-charge")) {
        cell_mv=2400; chip[0]|=CUV; set_current(-1000);
        samples_for(200);
        assert(device.valid && (device.sample.fet&CHARGE));
        samples_for(179800);
        assert(!power_cut && advertising && (device.sample.fet&CHARGE));
        sample_error=true;
        samples_for(1000);
        assert(!power_cut && advertising);
        samples_for(200);
    } else if (!strcmp(name,"sleep-zero")) {
        /* 已配置的通道读到 0 mV，不得阻止过放保护和三分钟关机。 */
        wired_cells=device.config.cells-1;
        samples_for(2000);
        assert(device.valid && device.sample.min_mv==0 &&
               (control_third(&device.control)&(1u<<UV)) && !drive);
        samples_for(178000);
        assert(!power_cut);
        samples_for(2000);
    } else if (!strcmp(name,"sleep-pack")) {
        assert(device_set_soc(0,ms)==WRITE_DONE);
        samples_for(180400);
        assert(device.valid && !power_cut);
        assert(device_set_soc(60,ms)==WRITE_DONE);
        Config c=device.config;
        c.sw[PACK_UV]=(Limit){5000,4900,4800,5000,1000};
        assert(device_set_config(&c)==WRITE_DONE);
        cell_mv=2950;
        samples_for(180200);
        assert(device.valid && !power_cut);
        samples_for(1000);
    } else {
        cell_mv=2550;
        chip[0]|=CUV;
        samples_for(179200);
        assert(device.valid && !power_cut);
        set_current(-200);
        cell_mv=3200;
        samples_for(1400);
        assert(!(device.control.hw_faults&CUV));
        cell_mv=2550;
        chip[0]|=CUV;
        set_current(-200);
        samples_for(180400);
        assert(device.valid && !power_cut && (device.control.hw_faults&CUV));
        set_current(0);
        queued_ota=true;
        samples_for(200);
        assert(device.valid && !power_cut && !drive);
        queued_ota=false;
        samples_for(200);
    }
    assert(!device.valid);
    run_for(1000);
    assert(power_cut && !drive);
    printf("PASS %s: continuous timing and verified shutdown\n",name);
}

static void deployment_updates_test(void)
{
    memset(flash,255,sizeof(flash));
    Config c, unused;
    config_defaults(&c,16,false);
    assert(store_open_config(&unused)==STORE_BLANK && store_append(CONFIG_DATA,&c,sizeof(c)));
    Soc prior={0};
    soc_manual(&prior,&c,76,0);
    soc_set_cycles(&prior,&c,3);
    SocSnapshot saved=soc_snapshot(&prior,&c);
    assert(store_open(SOC_DATA,NULL,sizeof(saved))==STORE_BLANK && store_append(SOC_DATA,&saved,sizeof(saved)));
    assert(store_open_log()==STORE_BLANK && store_log_append(0x55ab));
    powered=true;
    device_init();
    run_for(6000);
    assert(drive==15 && device.soc.state.percent==37 && soc_cycles(&device.soc,&c)==42);
    assert(stored_event(0x55ab));
    assert(device_set_soc(78,ms)==WRITE_DONE && device_set_cycle(14)==WRITE_DONE);
    run_for(10000);
    assert(device.soc.state.percent==78 && soc_cycles(&device.soc,&c)==14);
    assert(store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID && saved.soc_id==11 && saved.cycle_id==12);
    assert(stored_event(0x55ab));
    puts("PASS lifecycle updates: SOC/cycle receipts persist and log is preserved");
}

static void defaults_test(bool refresh,bool sleep)
{
    memset(flash,255,sizeof(flash));
    Config old, restored;
    config_defaults(&old,16,false);
    old.capacity_dah=275;
    old.sw[PACK_OV].alarm1=5511;
    old.offset_ma=123;
    old.gain_ppm=998000;
    memcpy(old.sn,"D008",4);
    old.update_id[UPDATE_SLEEP]=3;
    old.update_id[UPDATE_DEFAULTS]=17; /* 旧数字恰好等于新 Build ID，也必须首次刷新。 */
    assert(store_open_config(&restored)==STORE_BLANK);
    assert(store_append(CONFIG_DATA,&old,sizeof(old)));
    Soc prior={0};
    soc_manual(&prior,&old,63,0);
    soc_set_cycles(&prior,&old,7);
    SocSnapshot saved=soc_snapshot(&prior,&old);
    assert(store_open(SOC_DATA,NULL,sizeof(saved))==STORE_BLANK);
    assert(store_append(SOC_DATA,&saved,sizeof(saved)));
    assert(store_open_log()==STORE_BLANK && store_log_append(0x55ab));
    unsigned writes=flash_writes;

    wired_cells=16;
    powered=!refresh;
    device_init();
    assert(advertising);
    if (!refresh) {
        assert(device.hw_applied && setup_steps>=30 && !drive);
        run_for(2400);
        assert(device.configured && device.valid && drive==15 && device.config.cells==16);
        assert(!memcmp(&old,&device.config,sizeof(old)));
        puts("PASS ordinary 23S OTA preserves the previously configured 16S defaults and customer settings");
        return;
    }

    assert(device.config.cells==23 && device.configured && !device.hw_applied && !drive);
    device_prepare_ota(); /* 建档等待期间 AFE 失联。 */
    unsigned reads=dvc_reads;
    bool soc_saved=false;
    assert(device_checkpoint(&soc_saved)==SAVE_DONE && !soc_saved);
    run_for(6000);
    device_prepare_ota();
    assert(dvc_reads==reads);
    busy_ota=true;
    device_release_ota();
    run_for(6000);
    assert(dvc_reads==reads && !drive && flash_writes==writes);
    busy_ota=false;
    assert(store_open_config(&restored)==STORE_VALID && !memcmp(&old,&restored,sizeof(old)));

    fail_verify=true; /* 提交后读回丢失，重扫已提交的 23 串记录。 */
    run_for(12500);
    assert(device.configured && !drive && advertising);
    assert(store_open_config(&restored)==STORE_VALID && restored.update_id[UPDATE_DEFAULTS]==17 && restored.reserved==CONFIG_BUILD_RECEIPT_TAG);
    assert(restored.cells==23 && restored.capacity_dah==240 && restored.sw[PACK_OV].alarm1==8050);
    assert(restored.offset_ma==123 && restored.gain_ppm==998000 && !memcmp(restored.sn,"D008",4));
    assert(restored.update_id[UPDATE_SLEEP]==3);
    powered=true;
    run_for(9000);
    assert(device.valid && !drive && !(device_mos_status()&0x20));
    assert(device.sample.min_mv==0 && device.sample.sum_mv==51200);
    assert(control_third(&device.control)&(1u<<PACK_UV));
    assert(control_third(&device.control)&(1u<<UV));
    uint8_t request[]={1,3,0xd0,0,0,38,0,0}, response[256];
    RtuSession session={0};
    assert(exchange(&session,request,sizeof(request),response)==81);
    assert((response[3]*256u+response[4])==3200);
    assert((response[3+37*2]*256u+response[4+37*2])==5120);

    if (sleep) {
        assert(device.soc.state.percent==63); /* 缺失通道是异常电压，不是真实空电。 */
        samples_for(160000);
        assert(device.valid && !power_cut && !drive);
        samples_for(25000);
        run_for(1000);
        assert(power_cut && !drive && shutdown_count==1);
        puts("PASS 16S -> 23S zero voltage: protection, SOC preserved and three-minute shutdown");
        return;
    }

    device_prepare_ota();
    assert(device_checkpoint(&soc_saved)==SAVE_MORE && !drive);
    device_release_ota();
    wired_cells=23;
    run_for(2000);
    assert(device.valid && drive==15 && device.sample.sum_mv==23u*3200u);
    assert(device.soc.state.percent==63 && device.soc.discharged_uas==saved.discharged_uas); /* 装配异常不校准电量。 */
    assert(soc_cycles(&device.soc,&device.config)==8); /* 容量变化后按原合同重新折算等效循环。 */
    assert(stored_event(0x55ab));
    puts("PASS default refresh: one-time 23S CONFIG, real 16S data and pack UV, OTA and full 23S recovery");
}

static void ota_priority_test(void)
{
    Config next=device.config;
    next.hw_sc_us+=8;
    defer_programs=1;
    assert(device_set_config(&next)==WRITE_DEFERRED && !drive);
    assert(device_request_shutdown(ms));
    queued_ota=true;
    connected=true;
    run_for(600);
    assert(advertising && !terminate && !power_cut && !drive);
    device_prepare_ota();
    busy_ota=true;
    queued_ota=false;
    device_release_ota();
    run_for(600);
    assert(advertising && !terminate && !power_cut && !drive);
    busy_ota=false;
    run_for(100);
    assert(terminate && !drive);
    connected=false;
    run_for(600);
    assert(power_cut);
    puts("PASS OTA priority over queued shutdown and deferred hardware configuration");
}

static void save_policy_test(void)
{
    memset(flash,255,sizeof(flash));
    Config c, unused;
    config_defaults(&c,16,false);
    c.capacity_dah=1;
    assert(store_open_config(&unused)==STORE_BLANK && store_append(CONFIG_DATA,&c,sizeof(c)));
    Soc prior={0};
    soc_manual(&prior,&c,70,0);
    soc_set_cycles(&prior,&c,5);
    SocSnapshot before=soc_snapshot(&prior,&c);
    assert(store_open(SOC_DATA,NULL,sizeof(before))==STORE_BLANK && store_append(SOC_DATA,&before,sizeof(before)));
    assert(store_open_log()==STORE_BLANK && store_log_append(0x55ab));
    powered=true;
    device_init();
    run_for(1000);
    assert(device.valid && stored_event(0x0100)); /* 空闲时自动落盘上电日志 */

    set_current(500);
    samples_for(8000);
    set_current(0);
    run_for(1000);
    SocSnapshot saved;
    assert(store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID);
    assert(saved.remaining_uas<before.remaining_uas); /* 1% 以上变化在安全窗口保存 */

    connected=true;
    unsigned stored=store_events();
    history_note(9,ms);
    run_for(1000);
    assert(store_events()>stored); /* BLE 连接时允许日志页写 */
    SocSnapshot connected_saved=saved;
    set_current(500);
    samples_for(8000);
    set_current(0);
    run_for(1000);
    assert(store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID);
    assert(saved.remaining_uas<connected_saved.remaining_uas); /* 连接时允许 SOC 页写 */
    connected=false;
    puts("PASS save policy: automatic log/SOC flash writes allowed while connected");
}

static void idle_adv_test(void)
{
    memset(flash,255,sizeof(flash));
    Config c, unused;
    config_defaults(&c,16,false);
    assert(store_open_config(&unused)==STORE_BLANK && store_append(CONFIG_DATA,&c,sizeof(c)));
    Soc prior={0};
    soc_manual(&prior,&c,70,0);
    SocSnapshot saved=soc_snapshot(&prior,&c);
    assert(store_open(SOC_DATA,NULL,sizeof(saved))==STORE_BLANK && store_append(SOC_DATA,&saved,sizeof(saved)));
    assert(store_open_log()==STORE_BLANK && store_log_append(0x55ab));
    load_removed=true;
    powered=true;
    device_init();
    run_for(1000);
    assert(device.valid && drive==15 && advertising && !device_idle());
    run_for(30000);
    assert(advertising && !device_idle());
    run_for(31000);
    assert(!advertising && device_idle() && drive==15 && device.valid);

    set_current(-500);
    samples_for(200);
    assert(advertising && !device_idle() && drive==15);
    set_current(0);
    run_for(61000);
    assert(!advertising && device_idle());

    set_current(500);
    samples_for(200);
    assert(advertising && !device_idle());
    set_current(0);
    run_for(61000);
    assert(!advertising && device_idle());

    load_removed=false;
    run_for(5);
    assert(advertising && !device_idle());
    load_removed=true;
    run_for(61000);
    assert(!advertising && device_idle());

    charger_present=true;
    samples_for(200);
    assert(advertising && !device_idle());
    charger_present=false;
    samples_for(200);
    run_for(61000);
    assert(!advertising && device_idle());

    wired_active=true;
    run_for(5);
    assert(advertising && !device_idle());
    wired_active=false;
    run_for(61000);
    assert(!advertising && device_idle());

    connected=true;
    run_for(61000);
    assert(advertising && !device_idle());
    connected=false;
    run_for(61000);
    assert(!advertising && device_idle());

    sample_error=true;
    samples_for(200);
    assert(advertising && !device_idle());
    sample_error=false;
    samples_for(200);
    run_for(61000);
    assert(!advertising && device_idle() && drive==15 && device.valid);
    puts("PASS idle-adv: timeout, charge/discharge/load/charger/wire/connect/sample wake and restore");
}

int main(int argc,char **argv)
{
    if (argc>1 && !strcmp(argv[1],"save-policy")) {save_policy_test();return 0;}
    if (argc>1 && !strcmp(argv[1],"idle-adv")) {idle_adv_test();return 0;}
    if (argc>1 && !strcmp(argv[1],"updates")) {deployment_updates_test();return 0;}
    if (argc>1 && !strcmp(argv[1],"defaults-refresh")) {defaults_test(true,false);return 0;}
    if (argc>1 && !strcmp(argv[1],"defaults-refresh-sleep")) {defaults_test(true,true);return 0;}
    if (argc>1 && !strcmp(argv[1],"defaults-preserve")) {defaults_test(false,false);return 0;}
    if (argc>1 && !strcmp(argv[1],"cold-init")) {
        memset(flash,255,sizeof(flash));
        powered=true;
        deny_writes=true;
        device_init();
        assert(device.configured && device.hw_applied && !drive && setup_steps>=30);
        assert(device.storage_fault && !wrote_config);
        unsigned steps=setup_steps;
        run_for(1000);
        assert(device.valid && drive==15 && setup_steps==steps+1);
        deny_writes=false;
        run_for(6000);
        assert(wrote_config && device.hw_applied && drive==15 && setup_steps==steps+1);
        puts("PASS cold init: synchronous AFE, failed CONFIG save is not a MOS gate");
        return 0;
    }
    bool restart=argc>1 && !strcmp(argv[1],"legacy-factory-restart");
    bool save_fails=argc>1 && !strcmp(argv[1],"shutdown-io");
    seed_flash(restart);
    if (restart) blackout_log=true;
    unsigned writes_before_boot=flash_writes;
    device_init();
    if (restart) {
        /* 旧奇数代不再触发出厂续做；LOG 不可读也不影响正常仲裁。 */
        run_for(6000);
        assert(device.config.reserved==0 && drive==15 && device.valid);
        assert(device.soc.state.percent==70 && soc_cycles(&device.soc,&device.config)==5);
        assert(device.storage_fault && flash_writes==writes_before_boot);
        Config stored;
        assert(store_open_config(&stored)==STORE_VALID && stored.reserved==1);
        SocSnapshot saved;
        assert(store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID && saved.reserved==9);
        assert(soc_snapshot(&device.soc,&device.config).reserved==0);
        uint16_t status;
        RtuSession session={0};
        assert(register_read(&session,0x2e11,&status) && status==0xd802);
        blackout_log=false;
        uint16_t event=0;
        assert(store_open_log()==STORE_VALID && store_events()==1);
        assert(store_event_at(0,&event) && event==0x55ab);
        puts("PASS lifecycle: old factory marker ignored; SOC, cycles and log preserved");
        return 0;
    }
    run_for(1000);
    assert(device.configured && !device.hw_applied && !drive && !wrote_config);
    powered=true;
    deny_writes=true;
    run_for(5000);
    assert(device.configured && device.hw_applied && device.valid && drive==15);
    assert(device.storage_fault && !wrote_config);
    deny_writes=false;
    run_for(6000);
    assert(device.configured && device.valid && drive==15 && !write_before_setup && wrote_config);
    assert(device.soc.state.percent==70 && soc_cycles(&device.soc,&device.config)==5);
    uint16_t event=0;
    assert(stored_event(0x55ab));
    assert(history_count()>=2);
    if (argc>1 && !strcmp(argv[1],"ota-priority")) {ota_priority_test();return 0;}

    if (argc>1 && !strcmp(argv[1],"output-storage")) {
        cell_mv=3400; high_cell_mv=3500; set_current(-200);
        fail_balance_once=true;
        samples_for(200);
        assert(device.valid && drive==15 && !device.afe_fault && !fail_balance_once);
        samples_for(200);
        assert(device.valid && drive==15 && device.outputs.balance);
        set_current(0); high_cell_mv=0; cell_mv=3200;
        samples_for(200);
        unsigned before=store_events();
        device.soc.state.remaining_uas-=1000;
        history_note(6,ms);
        device_prepare_ota();
        deny_soc_writes=true;
        bool saved=false;
        assert(device_checkpoint(&saved)==SAVE_MORE && saved && device.storage_fault);
        SaveStep step=SAVE_MORE;
        for (unsigned i=0;i<100 && step==SAVE_MORE;++i) step=device_checkpoint(&saved);
        assert(step==SAVE_DONE && store_events()>before);
        puts("PASS independent balance writes and SOC/log checkpoints");
        return 0;
    }
    if (argc>1 && !strcmp(argv[1],"protection")) {protection_test();return 0;}
    if (argc>1 && !strncmp(argv[1],"sleep-",6)) {sleep_test(argv[1]);return 0;}
    if (argc>1 && !strcmp(argv[1],"afe-reset")) {
        busy_ota=true;
        samples_for(200);
        assert(!drive);
        busy_ota=false;
        fail_drive_once=true;
        samples_for(200);
        assert(!drive && device.valid && !device.hw_applied && device.afe_fault);
        run_for(6000);
        assert(drive==15 && device.valid);

        chip[0x77]=0xc0; /* 正常工作的 AFE 中途掉电，MCU 的缓存仍在。 */
        samples_for(200);
        assert(!drive && !device.valid && !device.hw_applied);
        unsigned reads=dvc_reads;
        uint8_t hw[]={1,3,0x25,0x40,0,35,0,0}, reply[256];
        RtuSession session={0};
        assert(exchange(&session,hw,sizeof(hw),reply)==75 && reply[3]==255);
        samples_for(1000);
        assert(reads==dvc_reads); /* 查询和采样均不能越过静默期。 */
        run_for(5000);
        assert(drive==15 && device.valid && device.hw_applied);
        sample_error=true;
        samples_for(200);
        assert(drive==15 && !device.afe_fault);
        sample_error=false;
        samples_for(200);
        assert(drive==15 && device.valid);
        cell_mv=0;
        samples_for(200);
        assert(!drive && device.valid && !device.afe_fault && device.sample.min_mv==0);
        puts("PASS AFE reset: safe fallback, watchdog silence, bus recovery and zero voltage");
        return 0;
    }

    if (argc>1 && !strcmp(argv[1],"retired-factory-command")) {
        unsigned before=history_count(), writes=flash_writes;
        Config original=device.config;
        RtuSession session={.token=1,.opened_ms=ms};
        uint8_t command[]={1,6,0x2e,0x10,0xfa,0xc7,0,0}, response[256];
        assert(exchange(&session,command,sizeof(command),response)==5);
        assert(response[1]==0x86 && response[2]==3);
        assert(device_restore(9,ms)==WRITE_FAILED);
        assert(device_restore(0xfac7,ms)==WRITE_FAILED);
        assert(!memcmp(&original,&device.config,sizeof(original)));
        run_for(1000);
        assert(drive==15 && device.valid && flash_writes==writes);
        assert(device.soc.state.percent==70 && soc_cycles(&device.soc,&device.config)==5);
        assert(history_count()==before && stored_event(0x55ab));

        /* 独立软件保护参数恢复仍有效，不修改 SOC 或日志。 */
        Config modified=device.config;
        modified.sw[OV].alarm2=3590;
        assert(device_set_config(&modified)==WRITE_DONE);
        assert(device.config.sw[OV].alarm2==3590);
        assert(device_restore(RESET_SW,ms)==WRITE_DONE);
        assert(device.config.sw[OV].alarm2==3600 && drive==15);
        assert(device.soc.state.percent==70 && soc_cycles(&device.soc,&device.config)==5);
        assert(history_count()==before && stored_event(0x55ab));
        puts("PASS lifecycle: retired factory command rejected, group restore retained");
        return 0;
    }

    Config c=device.config;
    c.capacity_dah=300;
    device.soc.state.remaining_uas+=1000000;
    fail_verify=true;
    assert(device_set_config(&c)==WRITE_FAILED && device.configured && drive==15);
    assert(device.config.capacity_dah!=300 && device.storage_fault);
    Config denied=device.config;
    denied.hw_sc_us+=8;
    assert(device_set_config(&denied)==WRITE_FAILED && drive==15);
    assert(device.config.hw_sc_us!=denied.hw_sc_us);
    run_for(6500);
    assert(device.configured && device.valid && drive==15 && device.config.capacity_dah==300);
    assert(device.soc.state.percent==70 && device.soc.state.remaining_uas==75601500000LL);

    c=device.config;
    c.hw_sc_a10=5600;
    fail_setup=true;
    assert(device_set_config(&c)==WRITE_DONE && !device.valid && !drive && device.config.hw_sc_a10==5600);
    run_for(300);
    assert(!device.hw_applied && device.hw_error==4 && !drive);
    fail_setup=false;
    run_for(6000);
    assert(device.valid && drive==15 && device.config.hw_sc_a10==5600);
    fail_off=true;
    device_prepare_ota();
    assert(!drive && device.afe_fault);
    unsigned quiet_reads=dvc_reads;
    run_for(5200);
    assert(dvc_reads==quiet_reads);
    device_release_ota();
    fail_off=false;
    run_for(6000);
    unsigned pending=history_count();
    assert(pending>=2);
    for (unsigned i=0;i<100;++i) history_note(6+i%2,ms+i);
    assert(history_count()==100);
    unsigned writes=flash_writes;
    run_for(3000);
    assert(flash_writes>writes && store_events()>1 && history_pending());
    device_prepare_ota();
    assert(!drive);
    bool soc_saved=false;
    fail_verify_log=true;
    assert(device_checkpoint(&soc_saved)==SAVE_MORE);
    assert(device_checkpoint(&soc_saved)==SAVE_ERROR);
    SaveStep step=SAVE_MORE;
    for (unsigned i=0;i<100 && step!=SAVE_DONE;++i) {
        step=device_checkpoint(&soc_saved);
        assert(step==SAVE_MORE || step==SAVE_DONE);
    }
    assert(step==SAVE_DONE && store_events()==100 && history_count()==100);
    uint8_t frames[8]={1,3,0xc0,8,0,100,0,0}, reply[256];
    RtuSession logs={0};
    assert(exchange(&logs,frames,sizeof(frames),reply)==205 && reply[3]==7);
    writes=flash_writes;
    busy_ota=true;
    device_release_ota();
    run_for(2000);
    assert(!drive && flash_writes==writes && !device_request_shutdown(ms));
    busy_ota=false;
    run_for(400);
    assert(drive==15);

    for (unsigned i=0;i<99;++i) history_note(6+i%2,ms+i);
    connected=true;
    assert(device_request_shutdown(ms));
    run_for(100);
    assert(!drive && !power_cut && terminate);
    connected=false;
    deny_writes=save_fails;
    device.soc.state.remaining_uas-=1000;
    run_for(900);
    assert(power_cut && shutdown_count==1 && !drive);
    assert(device.soc.state.percent==70);
    if (!save_fails) {
        assert(store_events()==100 && store_event_at(0,&event) && (event>>8)==2);
        assert(store_event_at(99,&event) && (event>>8)==6);
    }
    puts("PASS lifecycle: AFE recovery, unknown commit, full OTA and shutdown checkpoints");
    return 0;
}
