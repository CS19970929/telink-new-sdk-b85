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
static int32_t cc2;
static bool sample_error;
static unsigned defer_programs, defer_erases;
static bool hold_erase;
static unsigned setup_steps, shutdown_count, flash_writes, dvc_reads;
static uint32_t ms, fail_read_once;
static bool powered, fail_setup, fail_verify, busy_ota, preparing_ota, blackout_log, deny_writes;
static bool connected, terminate, power_cut, fail_off, fail_drive_once;
static bool wrote_config, write_before_setup, fail_verify_log;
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
    if (deny_writes) return false;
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
    if (!powered || (reg==6 && fail_off) || (reg==0x70 && n==4 && fail_setup) ||
        (reg==0x0f && sample_error)) return false;
    unsigned fet=((drive&3u)==3u?CHARGE:0) | ((drive>>2)==3u?DISCHARGE:0);
    if (reg==0 && n==7) {
        memset(data,0,n);
        data[0]=chip[0]; data[1]=0x50;
        uint32_t bits=(uint32_t)cc2&0xfffffu;
        data[4]=bits>>12; data[5]=bits>>4; data[6]=(bits<<4)|fet;
    } else if (reg==6 && n==1) data[0]=fet;
    else if (reg==0x0f && n==10) {
        const uint8_t therm[]={0x46,0x50,0x27,0x10,0x27,0x10,0x27,0x10,0x27,0x10};
        memcpy(data,therm,n);
    } else if (reg>=0x1d && reg<0x4d) {
        for (unsigned i=0;i<n;i+=2) {
            data[i]=(cell_mv*10u)>>8;
            data[i+1]=cell_mv*10u;
        }
    } else if (reg==0x7e) data[0]=0x9c;
    else memcpy(data,chip+reg,n);
    return true;
}
bool dvc_write(uint8_t reg,const uint8_t *data,uint8_t n)
{
    if (!powered) return false;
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
        if (value) assert(device.configured && !(device.config.factory_generation&1u) && !busy_ota);
        drive=value;
        if (value && fail_drive_once) {fail_drive_once=false;return false;}
    }
    chip[reg]=(chip[reg]&~mask)|(value&mask);
    ++setup_steps;
    return true;
}

uint32_t pm_get_32k_tick(void) {return ms*32u;}
void gpio_write(unsigned pin,unsigned value) {if (pin==GPIO_PC4 && !value) power_cut=true;}
unsigned gpio_read(unsigned pin) {(void)pin;return 0;}
void start_reboot(void) {assert(0);}
void cpu_set_gpio_wakeup(unsigned pin,unsigned level,unsigned enabled) {(void)pin;(void)level;(void)enabled;}
void cpu_sleep_wakeup(unsigned mode,unsigned source,unsigned tick) {(void)mode;(void)source;(void)tick;}
void bls_ll_setAdvEnable(unsigned enable) {(void)enable;}
void bls_pm_setSuspendMask(unsigned mask) {(void)mask;}
void bls_pm_setAppWakeupLowPower(uint32_t tick,unsigned enabled) {(void)tick;(void)enabled;}
void bls_ll_terminateConnection(unsigned reason) {(void)reason;terminate=true;}
unsigned blc_ll_getCurrentState(void) {return connected?BLS_LINK_STATE_CONN:0;}
void blt_sdk_main_loop(void) {}
void wired_stop(void) {}
void wired_init(void) {}
bool wired_busy(void) {return false;}
bool wired_reply_pending(void) {return false;}
bool product_radio_reply_pending(void) {return false;}
bool update_active(void) {return busy_ota;}
bool update_preparing(void) {return preparing_ota;}

static void run_for(unsigned duration)
{
    uint32_t end=ms+duration;
    while (ms<end) {
        ms+=5;
        if (!(ms%200)) device_measure(ms*TICKS_PER_MS,ms);
        device_service(ms);
    }
}

static void seed_flash(bool restart)
{
    memset(flash,255,sizeof(flash));
    Config c;
    config_defaults(&c,16,false);
    Soc s={0};
    soc_manual(&s,&c,restart?50:70,0);
    if (restart) {
        c.factory_generation=1;
        s.factory_id=1;
        assert(store_open_config(&device.config,&c)==STORE_BLANK);
        assert(store_append(CONFIG_DATA,&c,sizeof(c)));
        powered=true;
    } else {
        memset(flash,0x51,8192);
        soc_set_cycles(&s,&c,5);
        s.factory_id=9;
    }
    SocSnapshot saved=soc_snapshot(&s,&c);
    assert(store_open(SOC_DATA,0,sizeof(saved))==STORE_BLANK && store_append(SOC_DATA,&saved,sizeof(saved)));
    assert(store_open_log()==STORE_BLANK);
    if (!restart) assert(store_log_clear(0,9));
    assert(store_log_append(0x55ab));
    wrote_config=write_before_setup=false;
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
    assert(store_open_config(&saved,&device.config)==STORE_VALID);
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
    assert(exchange(&session,write_hw,sizeof(write_hw),response)==RTU_PENDING);
    assert(!drive && device.hw_applied && device.config.hw_ov_release_mv==3550);
    assert(wait_reply(&session,write_hw,sizeof(write_hw),response)==8);
    assert(device.hw_applied && device.config.hw_ov_release_mv==3549 && !defer_erases);
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && !memcmp(response+3,write_hw+7,70));
    read_hw[3]=0x40;
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[4+2*11]==104);
    assert(device.hw_profile.current[2]==12);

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

    chip[0x63]^=1; /* 芯片实际内容偏离时不能继续报告数学量化值。 */
    assert(exchange(&session,read_hw,sizeof(read_hw),response)==75 && response[3]==255);
    assert(!device.hw_applied && !drive);
    puts("PASS protection: all software groups, deferred NOR, direct and fragmented hardware writes, real register readback");
}

static void samples_for(unsigned duration)
{
    for (unsigned elapsed=0;elapsed<duration;elapsed+=200) {
        ms+=200;
        device_measure(ms*TICKS_PER_MS,ms);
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
        samples_for(60000);
        assert(device.valid && !power_cut);
        samples_for(200);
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
        cell_mv=2700;
        chip[0]|=CUV;
        samples_for(179200);
        assert(device.valid && !power_cut);
        set_current(-200);
        cell_mv=3200;
        samples_for(1400);
        assert(!(device.control.hw_faults&CUV));
        cell_mv=2700;
        chip[0]|=CUV;
        set_current(-200);
        samples_for(180400);
        assert(device.valid && !power_cut && (device.control.hw_faults&CUV));
        set_current(0);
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
    assert(store_open_config(&unused,&c)==STORE_BLANK && store_append(CONFIG_DATA,&c,sizeof(c)));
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
    assert(!store_events() && store_log_update_id()==13);
    assert(device_set_soc(78,ms)==WRITE_DONE && device_set_cycle(14)==WRITE_DONE);
    run_for(10000);
    assert(device.soc.state.percent==78 && soc_cycles(&device.soc,&c)==14);
    assert(store_open(SOC_DATA,&saved,sizeof(saved))==STORE_VALID && saved.soc_id==11 && saved.cycle_id==12);
    puts("PASS lifecycle updates: SOC, cycle and log receipts persist and preserve customer edits");
}

int main(int argc,char **argv)
{
    if (argc>1 && !strcmp(argv[1],"updates")) {deployment_updates_test();return 0;}
    if (argc>1 && (!strcmp(argv[1],"assembly-change") || !strcmp(argv[1],"chemistry-change") ||
                   !strcmp(argv[1],"assembly-interrupted"))) {
        memset(flash,255,sizeof(flash));
        Config old, next, saved;
        bool chemistry_change=!strcmp(argv[1],"chemistry-change");
        config_defaults(&old,chemistry_change?D008_CELLS:D008_CELLS==16?23:16,
                        chemistry_change?!D008_NMC:D008_NMC);
        config_defaults(&next,D008_CELLS,D008_NMC);
        old.sn[0]='X'; old.offset_ma=123;
        assert(store_open_config(&saved,&old)==STORE_BLANK);
        assert(store_append(CONFIG_DATA,&old,sizeof(old)));
        Soc prior={0};
        soc_manual(&prior,&old,76,0); soc_set_cycles(&prior,&old,5);
        SocSnapshot snapshot=soc_snapshot(&prior,&old);
        assert(store_open(SOC_DATA,NULL,sizeof(snapshot))==STORE_BLANK);
        assert(store_append(SOC_DATA,&snapshot,sizeof(snapshot)));
        if (!strcmp(argv[1],"assembly-interrupted")) {
            SocSnapshot invalid={0};
            assert(store_append(SOC_DATA,&invalid,sizeof(invalid)));
        }
        assert(store_open_log()==STORE_BLANK && store_log_append(0x55ab));
        powered=true;
        device_init();
        assert(!device.configured && device.config.cells==D008_CELLS && device.config.nmc==D008_NMC);
        assert(device.config.sw[PACK_OV].trip==next.sw[PACK_OV].trip);
        assert(device.config.sn[0]=='X' && device.config.offset_ma==123);
        run_for(6000);
        assert(device.configured && device.valid && drive==15);
        assert(store_open_config(&saved,&next)==STORE_VALID && saved.cells==D008_CELLS && saved.nmc==D008_NMC);
        assert(device.soc.initialized && device.soc.state.percent!=76 && soc_cycles(&device.soc,&next)==0);
        uint16_t event=0;
        assert(store_event_at(0,&event) && event==0x55ab);
        puts("PASS lifecycle: assembly rebuild, SOC invalidation, board identity and independent log");
        return 0;
    }
    if (argc>1 && (!strcmp(argv[1],"ota-unconfigured") || !strcmp(argv[1],"ota-no-proof"))) {
        memset(flash,255,sizeof(flash));
        bool no_proof=!strcmp(argv[1],"ota-no-proof");
        powered=!no_proof;
        deny_writes=true;
        device_init();
        run_for(1000);
        assert(!device.configured && !drive);
        assert(device_request_shutdown(ms));
        preparing_ota=true;
        run_for(200);
        assert(!power_cut && !terminate);
        /* AFE 从未应答也不阻断传输；故障标记与实际反馈不得伪造。 */
        if (no_proof) device.sample.fet=3;
        assert(device_prepare_ota());
        if (no_proof) assert(device.afe_fault && !device.valid && device.sample.fet==3);
        bool saved=false;
        assert(device_checkpoint(&saved)==SAVE_ERROR);
        busy_ota=true;
        preparing_ota=false;
        unsigned reads=dvc_reads, writes=flash_writes;
        run_for(6000);
        assert(!power_cut && !drive && dvc_reads==reads && flash_writes==writes);
        busy_ota=false;
        device_release_ota();
        powered=true;
        deny_writes=false;
        run_for(6500);
        assert(device.configured && device.valid && drive==15);
        puts("PASS lifecycle: OTA with invalid business data, shutdown preemption and safe recovery");
        return 0;
    }
    bool restart=argc>1 && !strcmp(argv[1],"factory-restart");
    bool save_fails=argc>1 && !strcmp(argv[1],"shutdown-io");
    seed_flash(restart);
    device_init();
    if (restart) {
        blackout_log=true;
        run_for(1000);
        assert(device.config.factory_generation==1 && !drive && device.soc.factory_id==1);
        blackout_log=false;
        run_for(6000);
        assert(device.config.factory_generation==2 && drive==15);
        for (unsigned i=0;i<store_events();++i) {
            uint16_t event=0;
            assert(store_event_at(i,&event) && event!=0x55ab);
        }
        puts("PASS lifecycle: restart resumes factory after SOC receipt");
        return 0;
    }
    run_for(1000);
    assert(!device.configured && !drive && !wrote_config);
    powered=true;
    deny_writes=true;
    run_for(5000);
    assert(!device.configured && !drive);
    deny_writes=false;
    run_for(6000);
    assert(device.configured && device.valid && drive==15 && !write_before_setup);
    assert(device.soc.state.percent==70 && soc_cycles(&device.soc,&device.config)==5);
    uint16_t event=0;
    assert(store_events()==1 && store_event_at(0,&event) && event==0x55ab);
    assert(history_count()>=2 && history_at(history_count()-2,&event) && event==0x0100);

    if (argc>1 && !strcmp(argv[1],"ota-shutdown-save")) {
        connected=true;
        assert(device_request_shutdown(ms));
        run_for(100);
        assert(device_powering_down() && !power_cut && !terminate && !drive);
        preparing_ota=true;
        run_for(300);
        assert(!power_cut && !terminate);
        assert(device_prepare_ota() && !device_powering_down());
        preparing_ota=false;
        busy_ota=true;
        unsigned reads=dvc_reads, writes=flash_writes;
        run_for(3000);
        assert(!power_cut && !terminate && !drive && dvc_reads==reads && flash_writes==writes);
        busy_ota=false;
        device_release_ota();
        run_for(1000);
        assert(device.valid && drive==15 && !power_cut);
        puts("PASS lifecycle: OTA preempts connected shutdown-save and restores wired/BMS");
        return 0;
    }
    if (argc>1 && !strcmp(argv[1],"protection")) {protection_test();return 0;}
    if (argc>1 && !strncmp(argv[1],"sleep-",6)) {sleep_test(argv[1]);return 0;}
    if (argc>1 && !strcmp(argv[1],"afe-reset")) {
        assert(device_prepare_ota());
        busy_ota=true;
        samples_for(200);
        assert(!drive);
        busy_ota=false;
        device_release_ota();
        fail_drive_once=true;
        run_for(400);
        assert(!drive && !device.valid && device.afe_fault);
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
        cell_mv=0;
        samples_for(200);
        assert(!drive && !device.valid && device.afe_fault);
        puts("PASS AFE reset: safe fallback, watchdog silence, bus recovery and missing cell");
        return 0;
    }

    if (argc>1 && !strcmp(argv[1],"factory-generation")) {
        assert(device_restore(RESET_FACTORY,ms)==WRITE_DONE);
        assert(device.config.factory_generation==11 && !drive);
        run_for(1000);
        assert(device.config.factory_generation==12 && drive==15);
        assert(device.soc.factory_id==11 && soc_cycles(&device.soc,&device.config)==0);
        puts("PASS lifecycle: new factory generation after independent CONFIG reset");
        return 0;
    }

    Config c=device.config;
    c.capacity_dah=300;
    device.soc.state.remaining_uas+=1000000;
    fail_verify=true;
    assert(device_set_config(&c)==WRITE_FAILED && !device.configured && !drive);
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
    assert(device_prepare_ota() && device.afe_fault && !device.valid);
    unsigned quiet_reads=dvc_reads;
    fail_off=false;
    busy_ota=true;
    run_for(5000);
    assert(dvc_reads==quiet_reads && device_prepare_ota());
    busy_ota=false;
    device_release_ota();
    run_for(6000);
    unsigned pending=history_count();
    for (unsigned i=0;i<100;++i) history_note(6+i%2,ms+i);
    assert(history_count()==100 && store_events()==1);
    unsigned writes=flash_writes;
    run_for(3000);
    assert(flash_writes==writes && store_events()==1 && pending>=2);
    assert(device_prepare_ota() && !drive);
    bool soc_saved=false;
    fail_verify_log=true;
    assert(device_checkpoint(&soc_saved)==SAVE_MORE);
    assert(device_checkpoint(&soc_saved)==SAVE_ERROR);
    for (unsigned i=0;i<100;++i) {
        SaveStep step=device_checkpoint(&soc_saved);
        assert(step==(i<98?SAVE_MORE:SAVE_DONE));
        if (step==SAVE_DONE) break;
    }
    assert(store_events()==100 && history_count()==100);
    uint8_t frames[8]={1,3,0xc0,8,0,100,0,0}, reply[256];
    RtuSession logs={0};
    assert(exchange(&logs,frames,sizeof(frames),reply)==205 && reply[3]==7);
    writes=flash_writes;
    busy_ota=true;
    run_for(2000);
    assert(!drive && flash_writes==writes && !device_request_shutdown(ms));
    busy_ota=false;
    device_release_ota();
    run_for(400);
    assert(drive==15);

    for (unsigned i=0;i<99;++i) history_note(6+i%2,ms+i);
    connected=true;
    assert(device_request_shutdown(ms));
    run_for(300);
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
