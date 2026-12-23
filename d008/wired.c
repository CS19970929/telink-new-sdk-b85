#ifdef D008_WIRED_HOST
#include "tests/wired_mock.h"
#else
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#endif
#include "board.h"
#include "registers.h"
#ifndef D008_ENABLE_UART_MODE
#define D008_ENABLE_UART_MODE 0
#endif
#include "link.h"
#include "sif.h"

enum { RX=GPIO_PC3, TX=GPIO_PC2 };
#if D008_ENABLE_UART_MODE
typedef struct {uint32_t size; uint8_t data[268];} DmaPacket;
static DmaPacket rx __attribute__((aligned(4))), tx __attribute__((aligned(4)));
static RtuSession session;
static volatile bool uart_mode,rx_ready;
static volatile unsigned edges;
static volatile uint32_t first_edge;
#endif
static volatile bool transmitting;
static bool high_seen,pad_armed;
#if D008_ENABLE_UART_MODE
static uint32_t last_uart_ms, uart_tx_ms;
static uint8_t uart_stream[512];
static unsigned uart_size;
static bool uart_waiting;
enum { UART_FRAME_MAX=RTU_MAX_ADU, UART_PARTIAL_MS=5, UART_IDLE_MS=10000, UART_TX_MS=50,
       UART_ENTRY_EDGE_WINDOW_TICKS=40000, UART_ENTRY_EDGES=3 };
#endif
static uint32_t last_cell_ms;
static volatile uint32_t frame_due;
/* System Timer 16 MHz；波形每次 IRQ 为 0.5 ms。 */
enum { SIF_IDLE_TICKS=16000000, SIF_HALF_MS_TICKS=8000,
       A133_CELL_INTERVAL_MS=60000,
       A133_STARTUP_FRAMES=3, A133_FIRST_SERIAL_FRAMES=3 };
enum { LS_SYNC_TICKS=128, LS_SYNC_LOW=124, LS_BIT_TICKS=12,
       LS_ONE_LOW=4, LS_ZERO_LOW=8, LS_TAIL_TICKS=54, LS_TAIL_LOW=50,
       A133_SYNC_TICKS=22, A133_SYNC_LOW=20, A133_BIT_TICKS=4,
       A133_ONE_LOW=1, A133_ZERO_LOW=3, A133_TAIL_TICKS=11, A133_TAIL_LOW=10 };
static unsigned startup,identity_count;
static uint8_t wave[SIF_FRAME_MAX];
static volatile unsigned wave_size,position,phase_ticks;

static void stop_timer(void)
{
    reg_tmr_ctrl &= ~FLD_TMR0_EN; reg_irq_mask &= ~FLD_IRQ_TMR0_EN;
    reg_tmr_sta=FLD_TMR_STA_TMR0; transmitting=false;
}
void wired_stop(void)
{
    u8 irq=irq_disable();
    stop_timer(); gpio_en_interrupt_risc0(RX,0);
#if D008_ENABLE_UART_MODE
    dma_chn_irq_enable(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX,0);
    dma_chn_enable(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX,0);
    uart_dma_enable(0,0); uart_irq_enable(0,0);
    dma_chn_irq_status_clr(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX);
#endif
    cpu_set_gpio_wakeup(RX,Level_High,0); pad_armed=false;
    gpio_set_func(TX,AS_GPIO); gpio_set_output_en(TX,0); gpio_write(TX,0);
#if D008_ENABLE_UART_MODE
    uart_mode=rx_ready=false; edges=0;
    uart_size=0; uart_waiting=false;
#endif
    irq_restore(irq);
}
void wired_init(void)
{
    wired_stop();
#if D008_ENABLE_UART_MODE
    rtu_reset(&session);
#endif
    gpio_set_func(RX,AS_GPIO); gpio_set_input_en(RX,1); gpio_set_output_en(RX,0);
    gpio_setup_up_down_resistor(RX,PM_PIN_PULLDOWN_100K);
#if D008_ENABLE_UART_MODE
    gpio_set_interrupt_risc0(RX,POL_FALLING); gpio_en_interrupt_risc0(RX,1);
#endif
    high_seen=false; startup=A133_STARTUP_FRAMES; identity_count=0;
}
#if D008_ENABLE_UART_MODE
static void uart_enter(uint32_t ms)
{
    u8 irq=irq_disable(); stop_timer(); gpio_en_interrupt_risc0(RX,0);
    uart_gpio_set(TX,RX); uart_reset(); uart_init(9,13,PARITY_NONE,STOP_BIT_ONE);
    rx.size=0; uart_recbuff_init((u8 *)&rx,sizeof(rx));
    uart_dma_enable(1,1); uart_irq_enable(0,0);
    dma_chn_irq_status_clr(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX);
    dma_chn_irq_enable(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX,1);
    irq_set_mask(FLD_IRQ_DMA_EN); rx_ready=false; uart_mode=true; last_uart_ms=uart_tx_ms=ms;
    irq_restore(irq);
}
#endif
/* 第 0 段为同步，剩余位置每次只处理一个位的一个半毫秒电平。 */
_attribute_ram_code_ static void wave_irq(void)
{
    unsigned duration,low;
    if (!position) {
        duration=D008_LISHEN?LS_SYNC_TICKS:A133_SYNC_TICKS; low=D008_LISHEN?LS_SYNC_LOW:A133_SYNC_LOW;
    } else if (position<=wave_size*8) {
        unsigned bit=position-1;
        unsigned set=(wave[bit/8]>>(D008_LISHEN?(7-bit%8):bit%8))&1;
        duration=D008_LISHEN?LS_BIT_TICKS:A133_BIT_TICKS; low=D008_LISHEN?(set?LS_ONE_LOW:LS_ZERO_LOW):(set?A133_ONE_LOW:A133_ZERO_LOW);
    } else {
        duration=D008_LISHEN?LS_TAIL_TICKS:A133_TAIL_TICKS; low=D008_LISHEN?LS_TAIL_LOW:A133_TAIL_LOW;
    }
    gpio_write(TX,phase_ticks>=low);
    if (++phase_ticks==duration) {
        phase_ticks=0;
        if (++position>wave_size*8+1) {
            stop_timer(); gpio_write(TX,1);
            /* A1.3.3 停止低电平满 5 ms 后才拉高；两种协议均保持帧间输出。 */
            frame_due=clock_time()+SIF_IDLE_TICKS;
        }
    }
}
_attribute_ram_code_ void wired_irq(void)
{
#if D008_ENABLE_UART_MODE
    if (reg_irq_src&FLD_IRQ_GPIO_RISC0_EN) {
        reg_irq_src=FLD_IRQ_GPIO_RISC0_EN;
        uint32_t now=clock_time();
        if (!edges || now-first_edge>UART_ENTRY_EDGE_WINDOW_TICKS) {edges=0; first_edge=now;}
        if (++edges>=UART_ENTRY_EDGES) gpio_en_interrupt_risc0(RX,0);
    }
#endif
    if (reg_tmr_sta&FLD_TMR_STA_TMR0) {
        reg_tmr_sta=FLD_TMR_STA_TMR0;
        if (transmitting) wave_irq();
    }
#if D008_ENABLE_UART_MODE
    if (uart_mode) {
        u8 flags=dma_chn_irq_status_get();
        if (flags&FLD_DMA_CHN_UART_RX) {
            dma_chn_enable(FLD_DMA_CHN_UART_RX,0); rx_ready=true;
        }
        dma_chn_irq_status_clr(flags&(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX));
    }
#endif
}
static bool line_present(void)
{
    return gpio_read(RX)!=0;
}
bool wired_transmitting(void) {return transmitting;}
bool wired_reply_pending(void)
{
#if D008_ENABLE_UART_MODE
    return uart_mode && uart_tx_is_busy();
#else
    return false;
#endif
}
void wired_pause_frame(void)
{
    u8 irq=irq_disable();
#if D008_ENABLE_UART_MODE
    if (!uart_mode && (transmitting || (!D008_LISHEN && high_seen))) {
#else
    if (transmitting || (!D008_LISHEN && high_seen)) {
#endif
        stop_timer(); gpio_write(TX,1); gpio_set_output_en(TX,0);
        high_seen=false;
        if (!D008_LISHEN) {startup=A133_STARTUP_FRAMES; identity_count=0;}
    }
    irq_restore(irq);
}

bool wired_busy(void)
{
#if D008_ENABLE_UART_MODE
    return uart_mode || transmitting || edges ||
        (D008_LISHEN ? high_seen!=line_present() : gpio_read(RX)!=0);
#else
    return transmitting || (D008_LISHEN ? high_seen!=line_present() : gpio_read(RX)!=0);
#endif
}
uint32_t wired_wakeup(uint32_t sample_tick)
{
#if D008_ENABLE_UART_MODE
    if (D008_LISHEN && high_seen && !transmitting && !uart_mode &&
        (int32_t)(frame_due-sample_tick)<0) return frame_due;
#else
    if (D008_LISHEN && high_seen && !transmitting &&
        (int32_t)(frame_due-sample_tick)<0) return frame_due;
#endif
    return sample_tick;
}
void wired_cancel_suspend(void)
{
    if (pad_armed) {cpu_set_gpio_wakeup(RX,Level_High,0);pad_armed=false;}
}

bool wired_prepare_suspend(void)
{
    if (wired_busy()) return false;
    bool high=line_present();
    cpu_set_gpio_wakeup(RX,high?Level_Low:Level_High,1);
    pad_armed=true;
    bls_pm_setWakeupSource(PM_WAKEUP_PAD);
    if (line_present()!=high || wired_busy()) {
        wired_cancel_suspend();
        return false;
    }
    return true;
}

#if D008_ENABLE_UART_MODE
/* DMA 可能在 RTU 尾部前报告短空窗，也可能带回多条请求。 */
static unsigned uart_frame_size(const uint8_t *p,unsigned n)
{
    if (n<2) return 0;
    switch (p[1]) {
    case RTU_FC_READ: case RTU_FC_WRITE: return RTU_FIXED_REQUEST_BYTES;
    case RTU_FC_WRITE_MULTIPLE: return n<RTU_MULTI_HEADER_BYTES ? 0 : RTU_MULTI_OVERHEAD+p[6];
    case RTU_FC_MAINTENANCE:
        if (n<3) return 0;
        if (p[2]==RTU_MAINT_OPEN) return RTU_MAINT_OPEN_BYTES;
        if (p[2]==RTU_MAINT_FRAGMENT) return n<RTU_MULTI_HEADER_BYTES ? 0 : RTU_MULTI_OVERHEAD+p[6];
        return RTU_MAINT_FIXED_BYTES;
    default: return n<4 ? 0 : n;
    }
}

static void uart_poll(uint32_t ms)
{
    if (rx_ready) {
        unsigned n=rx.size;
        bool parity_error=uart_is_parity_error();
        bool valid=n<=UART_FRAME_MAX && !parity_error;
        unsigned buffered=uart_frame_size(uart_stream,uart_size);
        if (!uart_waiting && (!buffered || buffered>uart_size) &&
            (!valid || ms-last_uart_ms>=UART_PARTIAL_MS)) uart_size=0;
        if (valid && n<=sizeof(uart_stream)-uart_size) {
            memcpy(uart_stream+uart_size,rx.data,n);
            uart_size+=n;
        }
        u8 irq=irq_disable();
        if (parity_error) uart_clear_parity_error();
        rx_ready=false;
        rx.size=0;
        uart_recbuff_init((u8 *)&rx,sizeof(rx));
        irq_restore(irq);
        last_uart_ms=ms;
    }
    if (uart_tx_is_busy()) {
        if (ms-uart_tx_ms>=UART_TX_MS) wired_init();
        return;
    }
    unsigned size=uart_frame_size(uart_stream,uart_size);
    if (size>UART_FRAME_MAX) uart_size=0;
    else if (size && size<=uart_size) {
        unsigned reply=rtu_channel(&session,uart_stream,size,tx.data,ms);
        uart_waiting=reply==RTU_PENDING;
        if (uart_waiting) return;
        uart_size-=size;
        for (unsigned i=0;i<uart_size;++i) uart_stream[i]=uart_stream[i+size];
        tx.size=reply;
        if (reply) {
            uart_tx_ms=ms;
            uart_send_dma((u8 *)&tx);
        }
        return;
    } else if (ms-last_uart_ms>=UART_PARTIAL_MS) uart_size=0;
    if (ms-last_uart_ms>=UART_IDLE_MS && !rx_ready) wired_init();
}

#endif

void wired_poll(uint32_t ms)
{
    u8 irq;
    wired_cancel_suspend();
#if D008_ENABLE_UART_MODE
    if (uart_mode) {
        uart_poll(ms);
        return;
    }
    irq=irq_disable();
    unsigned count=edges;
    if (count && count<UART_ENTRY_EDGES && clock_time()-first_edge>UART_ENTRY_EDGE_WINDOW_TICKS) edges=0;
    irq_restore(irq);
    if (count>=UART_ENTRY_EDGES) {uart_enter(ms);return;}
#endif
    if (transmitting || update_active() || update_preparing()) return;
    if (!line_present()) {
        if (high_seen) gpio_set_output_en(TX,0);
        high_seen=false; startup=A133_STARTUP_FRAMES; identity_count=0; return;
    }
    /* A133 接入资格期间的下降沿也重新开始等待，不跨过 UART 活动/毛刺。 */
#if D008_ENABLE_UART_MODE
    if (!D008_LISHEN && count && startup==A133_STARTUP_FRAMES) high_seen=false;
#endif
    if (!high_seen) {
        high_seen=true;
        frame_due=clock_time()+SIF_IDLE_TICKS;
    }
    /* 接入后及每帧结束后等待 1 s，兼容已经实测的旧版 A133 时序。 */
    if ((int32_t)(clock_time()-frame_due)<0) return;
    uint8_t type=SIF_A133_STATUS;
    if (startup) type=SIF_A133_STARTUP;
    else if (identity_count) type=SIF_A133_SERIAL;
    else if (ms-last_cell_ms>=A133_CELL_INTERVAL_MS || !last_cell_ms) type=SIF_A133_CELLS;
    unsigned size=sif_frame(&device,D008_LISHEN,type,wave);
    if (!size) {
        frame_due=clock_time()+SIF_IDLE_TICKS;
        return;
    }
    if (type==SIF_A133_STARTUP && !--startup) last_cell_ms=0;
    if (type==SIF_A133_SERIAL) --identity_count;
    if (type==SIF_A133_CELLS) {identity_count=last_cell_ms?1:A133_FIRST_SERIAL_FRAMES; last_cell_ms=ms;}
    irq=irq_disable();
    wave_size=size; position=phase_ticks=0; transmitting=true;
    gpio_write(TX,1); gpio_set_output_en(TX,1);
    reg_tmr0_tick=0; reg_tmr0_capt=SIF_HALF_MS_TICKS; reg_tmr_sta=FLD_TMR_STA_TMR0;
    reg_irq_mask|=FLD_IRQ_TMR0_EN; reg_tmr_ctrl|=FLD_TMR0_EN;
    irq_restore(irq);
}
