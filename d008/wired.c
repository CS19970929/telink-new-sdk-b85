#ifdef D008_WIRED_HOST
#include "tests/wired_mock.h"
#else
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#endif
#include "sci_upper.h"
#include "app.h"
#include "link.h"
#include "sif.h"

enum { RX=GPIO_PC3, TX=GPIO_PC2 };
typedef struct {uint32_t size; uint8_t data[268];} DmaPacket;
static DmaPacket rx __attribute__((aligned(4))), tx __attribute__((aligned(4)));
static RtuSession session;
static volatile bool uart_mode,rx_ready,transmitting;
static volatile unsigned edges;
static volatile uint32_t first_edge;
static bool high_seen,pad_armed;
static uint32_t last_uart_ms,last_frame_ms,last_cell_ms, uart_tx_ms;
static uint8_t uart_stream[512];
static unsigned uart_size;
static bool uart_waiting;
static uint8_t priority_response[8];
static unsigned priority_size;
enum { UART_FRAME_MAX=256, UART_PARTIAL_MS=5, UART_IDLE_MS=10000, UART_TX_MS=50 };
static volatile uint32_t frame_due;
enum { LISHEN_IDLE_TICKS=16000000 };
static unsigned startup,identity_count;
static uint8_t wave[64];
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
    dma_chn_irq_enable(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX,0);
    dma_chn_enable(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX,0);
    uart_dma_enable(0,0); uart_irq_enable(0,0);
    dma_chn_irq_status_clr(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX);
    cpu_set_gpio_wakeup(RX,Level_High,0); pad_armed=false;
    gpio_set_func(TX,AS_GPIO); gpio_set_output_en(TX,0); gpio_write(TX,0);
    uart_mode=rx_ready=false; edges=0;
    uart_size=priority_size=0; uart_waiting=false;
    irq_restore(irq);
}
void wired_init(void)
{
    wired_stop(); rtu_reset(&session);
    gpio_set_func(RX,AS_GPIO); gpio_set_input_en(RX,1); gpio_set_output_en(RX,0);
    gpio_setup_up_down_resistor(RX,PM_PIN_PULLDOWN_100K);
    gpio_set_interrupt_risc0(RX,POL_FALLING); gpio_en_interrupt_risc0(RX,1);
    high_seen=false; startup=3; identity_count=0;
}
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
/* 第 0 段为同步，剩余位置每次只处理一个位的一个半毫秒电平。 */
_attribute_ram_code_ static void wave_irq(void)
{
    unsigned duration,low;
    if (!position) {
        duration=D008_LISHEN?128:22; low=D008_LISHEN?124:20;
    } else if (position<=wave_size*8) {
        unsigned bit=position-1;
        unsigned set=(wave[bit/8]>>(D008_LISHEN?(7-bit%8):bit%8))&1;
        duration=D008_LISHEN?12:4; low=D008_LISHEN?(set?4:8):(set?1:3);
    } else {
        duration=D008_LISHEN?54:10; low=D008_LISHEN?50:10;
    }
    gpio_write(TX,phase_ticks>=low);
    if (++phase_ticks==duration) {
        phase_ticks=0;
        if (++position>wave_size*8+1) {
            stop_timer(); gpio_write(TX,1);
            if (D008_LISHEN) frame_due=clock_time()+LISHEN_IDLE_TICKS;
            else gpio_set_output_en(TX,0);
        }
    }
}
_attribute_ram_code_ void wired_irq(void)
{
    if (reg_irq_src&FLD_IRQ_GPIO_RISC0_EN) {
        reg_irq_src=FLD_IRQ_GPIO_RISC0_EN;
        uint32_t now=clock_time();
        if (!edges || now-first_edge>40000u) {edges=0; first_edge=now;}
        if (++edges>=3) gpio_en_interrupt_risc0(RX,0);
    }
    if (reg_tmr_sta&FLD_TMR_STA_TMR0) {
        reg_tmr_sta=FLD_TMR_STA_TMR0;
        if (transmitting) wave_irq();
    }
    if (uart_mode) {
        u8 flags=dma_chn_irq_status_get();
        if (flags&FLD_DMA_CHN_UART_RX) {
            dma_chn_enable(FLD_DMA_CHN_UART_RX,0); rx_ready=true;
        }
        dma_chn_irq_status_clr(flags&(FLD_DMA_CHN_UART_RX|FLD_DMA_CHN_UART_TX));
    }
}
static bool line_present(void)
{
    return gpio_read(RX)!=0;
}
bool wired_transmitting(void) {return transmitting;}
bool wired_reply_pending(void) {return uart_mode && (uart_tx_is_busy() || priority_size);}
void wired_pause_frame(void)
{
    u8 irq=irq_disable();
    if (transmitting) {
        stop_timer(); gpio_write(TX,1); gpio_set_output_en(TX,0);
        high_seen=false;
    }
    irq_restore(irq);
}

bool wired_busy(void)
{
    return uart_mode || transmitting || edges ||
        (D008_LISHEN ? high_seen!=line_present() : gpio_read(RX)!=0);
}
uint32_t wired_wakeup(uint32_t sample_tick)
{
    if (D008_LISHEN && high_seen && !transmitting && !uart_mode &&
        (int32_t)(frame_due-sample_tick)<0) return frame_due;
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

static void uart_priority(uint32_t ms)
{
    if (!uart_waiting || priority_size) return;
    unsigned n=rtu_frame_size(uart_stream,uart_size);
    if (n>uart_size) return;
    for (unsigned offset=n;offset<uart_size;) {
        unsigned available=uart_size-offset;
        unsigned size=rtu_frame_size(uart_stream+offset,available);
        if (!size || size>available) return;
        if (rtu_priority(uart_stream+offset,size)) {
            priority_size=rtu_channel(&session,uart_stream+offset,size,priority_response,ms);
            for (unsigned i=0;i<available-size;++i)
                uart_stream[offset+i]=uart_stream[offset+size+i];
            uart_size-=size;
            return;
        }
        offset+=size;
    }
}

static void uart_poll(uint32_t ms)
{
    if (rx_ready) {
        unsigned n=rx.size;
        bool parity_error=uart_is_parity_error();
        bool valid=n<=UART_FRAME_MAX && !parity_error;
        unsigned buffered=rtu_frame_size(uart_stream,uart_size);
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
    uart_priority(ms);
    if (uart_tx_is_busy()) {
        if (ms-uart_tx_ms>=UART_TX_MS) wired_init();
        return;
    }
    if (priority_size) {
        memcpy(tx.data,priority_response,priority_size);
        tx.size=priority_size;
        priority_size=0;
        uart_tx_ms=ms;
        uart_send_dma((u8 *)&tx);
        return;
    }
    unsigned size=rtu_frame_size(uart_stream,uart_size);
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

void wired_poll(uint32_t ms)
{
    wired_cancel_suspend();
    if (uart_mode) {
        uart_poll(ms);
        return;
    }
    u8 irq=irq_disable();
    unsigned count=edges;
    if (count && count<3 && clock_time()-first_edge>40000u) edges=0;
    irq_restore(irq);
    if (count>=3) {uart_enter(ms);return;}
    if (transmitting || update_active() || update_preparing() || SystemStatus.shutting_down) return;
    if (!line_present()) {
        if (high_seen) gpio_set_output_en(TX,0);
        high_seen=false; startup=3; identity_count=0; return;
    }
    if (!high_seen) {
        high_seen=true; last_frame_ms=ms;
        frame_due=clock_time()+LISHEN_IDLE_TICKS;
    }
    if (D008_LISHEN) {
        if ((int32_t)(clock_time()-frame_due)<0) return;
    } else if (ms-last_frame_ms<50) return;
    uint8_t type=0x3a;
    if (startup) type=1;
    else if (identity_count) type=0x3c;
    else if (ms-last_cell_ms>=60000 || !last_cell_ms) type=0x3b;
    unsigned size=sif_frame(D008_LISHEN,type,wave);
    last_frame_ms=ms;
    if (!size) {
        if (D008_LISHEN) frame_due=clock_time()+LISHEN_IDLE_TICKS;
        return;
    }
    if (type==1 && !--startup) last_cell_ms=0;
    if (type==0x3c) --identity_count;
    if (type==0x3b) {identity_count=last_cell_ms?1:3; last_cell_ms=ms;}
    irq=irq_disable();
    wave_size=size; position=phase_ticks=0; transmitting=true;
    gpio_write(TX,1); gpio_set_output_en(TX,1);
    reg_tmr0_tick=0; reg_tmr0_capt=8000; reg_tmr_sta=FLD_TMR_STA_TMR0;
    reg_irq_mask|=FLD_IRQ_TMR0_EN; reg_tmr_ctrl|=FLD_TMR0_EN;
    irq_restore(irq);
}
