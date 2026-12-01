#define D008_LISHEN 1
#define D008_WIRED_HOST 1
#include "../wired.c"
#include <assert.h>
#include <stdio.h>

BmsParameters Parameters;
CellInfoReport g_stCellInfoReport;
SocEstimate SOC_Enhance_Element;
Protection FaultState;
BmsStatus SystemStatus;
static bool updating;
static unsigned mock_rtu_size, rtu_calls, priority_calls;
unsigned rtu_frame_size(const uint8_t *p,unsigned n) {(void)p;return n>=2 ? 8 : 0;}
bool rtu_priority(const uint8_t *p,unsigned n) {return n==8 && p[2]==0x11 && p[3]==3;}
void rtu_reset(RtuSession *s) {memset(s,0,sizeof(*s));}
bool update_active(void) {return updating;}
bool update_preparing(void) {return false;}
unsigned rtu_channel(RtuSession *s,const uint8_t *p,unsigned n,uint8_t *out,uint32_t ms)
{
    (void)s; (void)ms;
    if (rtu_priority(p,n)) {
        ++priority_calls;
        memcpy(out,p,n);
        return n;
    }
    ++rtu_calls;
    return mock_rtu_size;
}
static unsigned ticks;
static void half_ms(unsigned level)
{
    simulated_tick+=8000; ++ticks;
    reg_irq_src=0; reg_tmr_sta=FLD_TMR_STA_TMR0;
    wired_irq(); reg_tmr_sta=0;
    assert(pin_tx==level && tx_enable);
}
static void expected_frame(const uint8_t data[6])
{
    assert(transmitting && wired_busy() && reg_tmr0_capt==8000);
    for (unsigned i=0;i<128;++i) half_ms(i>=124);
    for (unsigned i=0;i<48;++i) {
        unsigned bit=(data[i/8]>>(7-i%8))&1;
        for (unsigned j=0;j<12;++j) half_ms(j>=(bit?4:8));
        Soc_SetPercent(&SOC_Enhance_Element,90);
    }
    for (unsigned i=0;i<54;++i) half_ms(i>=50);
    assert(!transmitting && !wired_busy() && !(reg_tmr_ctrl&FLD_TMR0_EN));
}
int main(void)
{
    SystemStatus.sample_ok=true; Soc_Init(&SOC_Enhance_Element,200);
    g_stCellInfoReport.sum_mv=48000; g_stCellInfoReport.u16TempMax=300;
    simulated_tick=UINT32_MAX-15000000; wired_init(); pin_rx=0;
    wired_poll(0); assert(wired_prepare_suspend() && wake_enabled && wake_pol==Level_High);
    pin_rx=1; wired_poll(0); assert(!wired_busy() && !wake_enabled);
    assert(wired_prepare_suspend() && wake_enabled && wake_pol==Level_Low);
    assert(wired_wakeup(simulated_tick+3200000)==simulated_tick+3200000);
    simulated_tick+=15992000;
    assert(wired_wakeup(simulated_tick+3200000)==simulated_tick+8000);
    wired_poll(999); assert(!transmitting);
    simulated_tick+=8000; wired_poll(1000);
    uint32_t start=simulated_tick;
    const uint8_t first[]={0,50,48,246,0,0x58};
    expected_frame(first);
    simulated_tick+=15992000; wired_poll(2378); assert(!transmitting);
    simulated_tick+=8000; wired_poll(2379);
    assert(simulated_tick-start==1379u*16000);
    const uint8_t second[]={0,90,48,246,0,0x80};
    expected_frame(second);
    SystemStatus.sample_ok=false; simulated_tick+=16000000;
    wired_poll(3758); assert(!transmitting && !wired_busy());
    pin_rx=0; wired_poll(3759); assert(!tx_enable && !wired_busy());
    for (unsigned i=0;i<3;++i) {
        reg_irq_src=FLD_IRQ_GPIO_RISC0_EN; reg_tmr_sta=0; simulated_tick+=900;
        wired_irq(); wired_poll(3760);
    }
    assert(uart_mode && wired_busy());
    const uint8_t reads[]={1,3,0x21,0,0,65,0,0,1,6,0x21,4,0,100,0,0};
    memcpy(rx.data,reads,4); rx.size=4; rx_ready=true;
    wired_poll(3760);
    assert(!rx_ready && uart_size==4 && !rtu_calls);
    memcpy(rx.data,reads+4,12); rx.size=12; rx_ready=true;
    mock_rtu_size=RTU_PENDING;
    wired_poll(3762);
    assert(!rx_ready && uart_size==16 && uart_waiting && rtu_calls==1);
    const uint8_t off[]={1,6,0x11,3,0,3,0,0};
    memcpy(rx.data,off,8); rx.size=8; rx_ready=true;
    wired_poll(3762);
    assert(priority_calls==1 && uart_waiting && uart_size==16 && !memcmp(tx.data,off,8));
    mock_rtu_size=8; wired_poll(3763);
    assert(!uart_waiting && uart_size==8 && rtu_calls==2 && tx.size==8);
    wired_poll(3764);
    assert(!uart_size && rtu_calls==3);
    rx.size=260; rx_ready=true;
    wired_poll(3765);
    assert(!rx_ready && !uart_size && rtu_calls==3);
    memcpy(rx.data,reads,4); rx.size=4; rx_ready=true;
    wired_poll(3766); wired_poll(3771);
    assert(!uart_size && rtu_calls==3);
    memcpy(rx.data,reads,8); rx.size=8; rx_ready=true;
    wired_poll(3772);
    assert(rtu_calls==4 && tx.size==8);
    wired_poll(13772); assert(!uart_mode && !wired_busy());
    pin_rx=1; SystemStatus.sample_ok=true;
    wired_poll(14000); simulated_tick+=16000000;
    wired_poll(15000); assert(wired_transmitting());
    updating=true; wired_pause_frame();
    assert(!wired_transmitting() && !tx_enable);
    simulated_tick+=32000000; wired_poll(17000); assert(!wired_transmitting());
    updating=false; wired_poll(17001); simulated_tick+=16000000;
    wired_poll(18001); assert(wired_transmitting());
    assert(ticks==1516);
    puts("Lishen: 1516 output levels, 1379 ms spacing, wrap, Suspend pad polarity, UART handover, fragmented and adjacent frames OK");
}
