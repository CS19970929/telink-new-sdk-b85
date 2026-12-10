#define D008_ENABLE_UART_MODE 1
#define D008_LISHEN 0
#define D008_WIRED_HOST 1
#include "../wired.c"
#include <assert.h>
#include <stdio.h>

Device device;
static bool updating;
void rtu_reset(RtuSession *s) {memset(s,0,sizeof(*s));}
bool update_active(void) {return updating;}
bool update_preparing(void) {return false;}
unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{(void)s;(void)p;(void)n;(void)out;(void)ms;return 0;}

static unsigned get16(const uint8_t *p) {return p[0]|((unsigned)p[1]<<8);}
static void checksum(const uint8_t *p,unsigned n)
{
    unsigned sum=0;
    for (unsigned i=0;i<n-1;++i) sum+=p[i];
    assert((uint8_t)sum==p[n-1]);
}
static void half_ms(unsigned expected)
{
    simulated_tick+=8000;
    reg_irq_src=0; reg_tmr_sta=FLD_TMR_STA_TMR0;
    wired_irq(); reg_tmr_sta=0;
    assert(pin_tx==expected && tx_enable);
}
static uint32_t frame(uint32_t ms,uint8_t type)
{
    assert(transmitting && reg_tmr0_capt==8000 && wave[0]==type);
    unsigned n=wave_size;
    uint8_t p[SIF_FRAME_MAX]; memcpy(p,wave,n);
    assert(p[1]==0x13);
    assert(n==(type==SIF_A133_STARTUP?20u:(unsigned)p[2]+4u));
    checksum(p,n);
    for (unsigned i=0;i<22;++i) half_ms(i>=20);
    for (unsigned i=0;i<n*8;++i) {
        unsigned bit=(p[i/8]>>(i%8))&1;
        for (unsigned j=0;j<4;++j) half_ms(j>=(bit?1u:3u));
    }
    for (unsigned i=0;i<10;++i) {half_ms(0);assert(transmitting);}
    half_ms(1);
    assert(!transmitting && tx_enable && pin_tx && !(reg_tmr_ctrl&FLD_TMR0_EN));
    assert(frame_due==simulated_tick+16000000u);
    ms+=(22+4*n*8+11+1)/2;
    simulated_tick+=15992000; wired_poll(ms+999); assert(!transmitting);
    simulated_tick+=8000; wired_poll(ms+1000); assert(transmitting);
    return ms+1000;
}
int main(void)
{
    device.valid=device.soc.initialized=true; device.soc.state.percent=50;
    device.config.cells=20; device.config.capacity_dah=500;
    memcpy(device.config.sn,"D008-TEST",9);
    Sample *s=&device.sample;
    s->sum_mv=66000; s->ma=-12300;
    s->max_mv=3400; s->min_mv=3200; s->max_index=19; s->min_index=0;
    s->temp_x10[NTC_BAT1]=650; s->temp_x10[NTC_BAT2]=640; s->temp_x10[NTC_MOS]=700;
    for (unsigned i=0;i<20;++i) s->mv[i]=3300;
    soc_set_cycles(&device.soc,&device.config,123);
    uint8_t p[SIF_FRAME_MAX];
    assert(sif_frame(&device,false,SIF_A133_STARTUP,p)==20);
    const uint8_t public_body[]={1,0x13,0xff,0xff,1,0xff,0xff,0xf4,1,100,0x94,2,0x0d,0x13,65,64,70,0,1};
    assert(!memcmp(p,public_body,sizeof(public_body))); checksum(p,20);
    assert(sif_frame(&device,false,SIF_A133_STATUS,p)==33);
    assert(p[2]==29 && p[3]==100 && get16(p+4)==660 && get16(p+6)==4877 &&
           p[8]==65 && p[9]==64 && p[10]==70 && p[12]==1 && get16(p+14)==123 &&
           get16(p+16)==3400 && get16(p+18)==3200 && p[20]==20 && p[21]==1);
    assert(p[13]==255 && p[22]==255 && p[27]==0); checksum(p,33);
    device.control.alarm[0]=1u<<OV;
    sif_frame(&device,false,SIF_A133_STATUS,p); assert(p[11]==0x27);
    device.control.alarm[1]=1u<<CHARGE_HOT;
    sif_frame(&device,false,SIF_A133_STATUS,p); assert(p[11]==0x14);
    device.control.latched=1u<<UV;
    sif_frame(&device,false,SIF_A133_STATUS,p); assert(p[11]==0x06);
    device.control=(Control){0};
    assert(sif_frame(&device,false,SIF_A133_CELLS,p)==44 && p[2]==40 && get16(p+3)==3300);
    s->mv[0]=NO_CELL; sif_frame(&device,false,SIF_A133_CELLS,p); assert(get16(p+3)==UINT16_MAX);
    s->mv[0]=3300;
    assert(sif_frame(&device,false,SIF_A133_SERIAL,p)==13 && p[2]==9 && !memcmp(p+3,"D008-TEST",9));
    checksum(p,13);
    s->sum_mv=1000001u; s->max_mv=NO_CELL; s->max_index=24; s->temp_x10[NTC_MOS]=1901;
    sif_frame(&device,false,SIF_A133_STATUS,p);
    assert(get16(p+4)==UINT16_MAX && get16(p+16)==UINT16_MAX && p[20]==255 && p[10]==255);
    device.valid=false; sif_frame(&device,false,SIF_A133_STATUS,p);
    assert(p[3]==255 && get16(p+6)==UINT16_MAX && get16(p+14)==123);
    device.valid=true; s->sum_mv=66000; s->max_mv=3400; s->max_index=19; s->temp_x10[NTC_MOS]=700;
    /* 接入等待、System Timer 回绕、每半毫秒波形及完整启动序列。 */
    simulated_tick=UINT32_MAX-10000000u; wired_init(); pin_rx=0;
    wired_poll(0); assert(!wired_busy() && !tx_enable);
    pin_rx=1; wired_poll(0); assert(wired_busy() && !transmitting);
    simulated_tick+=15992000; wired_poll(999); assert(!transmitting);
    simulated_tick+=8000; wired_poll(1000); assert(transmitting);
    uint32_t ms=1000;
    for (unsigned i=0;i<3;++i) ms=frame(ms,SIF_A133_STARTUP);
    ms=frame(ms,SIF_A133_CELLS);
    for (unsigned i=0;i<3;++i) ms=frame(ms,SIF_A133_SERIAL);
    ms=frame(ms,SIF_A133_STATUS);
    /* 60 s 周期以及 OTA 抢占；暂停不影响 UART 所有权。 */
    while (ms-last_cell_ms<60000u && wave[0]==SIF_A133_STATUS) ms=frame(ms,SIF_A133_STATUS);
    assert(wave[0]==SIF_A133_CELLS);
    wired_pause_frame(); assert(!transmitting && !tx_enable);
    updating=true; wired_poll(ms); assert(!transmitting);
    updating=false; wired_poll(ms); simulated_tick+=16000000; ms+=1000; wired_poll(ms);
    assert(transmitting && wave[0]==SIF_A133_STARTUP);
    /* 在帧间 OTA 暂停时也必须释放 PC2。 */
    unsigned n=wave_size;
    for (unsigned i=0;i<22+32*n+11;++i) {
        simulated_tick+=8000; reg_tmr_sta=FLD_TMR_STA_TMR0; wired_irq();
    }
    assert(!transmitting && tx_enable);
    wired_pause_frame(); assert(!tx_enable);
    pin_rx=0; wired_poll(ms); assert(!wired_busy());
    for (unsigned i=0;i<3;++i) {
        simulated_tick+=900; reg_irq_src=FLD_IRQ_GPIO_RISC0_EN; reg_tmr_sta=0;
        wired_irq(); wired_poll(ms);
    }
    assert(uart_mode);
    wired_pause_frame(); assert(uart_mode);
    puts("A133: packet fields, SUM, startup order, 500us waveform, 1s gap, 60s cycle, wrap, OTA and UART handover OK");
}
