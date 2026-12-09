/*
 * Coaxolotl - EFM8BB52F32G (QFN32) hardware layer, SDCC.
 *
 * Pin map (docs/hardware.md):
 *   P0.0 VREF      ana  precision reference 2.4 V, 100 nF (C50); on only while measuring
 *   P0.1 FAULT_N   in   TPS2553 FAULT, port-match wake
 *   P0.2 SENSE     in+ana  VCOAX divider: port-match wake (both edges) and
 *                       ADC0.0 at the same time (PRTDRV.COEX)
 *   P0.3 SCAP_ADC  ana  supercap / 2                 (ADC0.1)
 *   P0.4 TP_TX     out  UART0 TX -> 4k7 -> CH340C RXD (USB J8); low while no USB host
 *   P0.5 TP_RX     in   UART0 RX <- 4k7 <- CH340C TXD (also the factory bootloader UART)
 *   P0.6 LNA_EN    out  TPS2553 EN        (10k pull-down: off in reset)
 *   P0.7 LNA_PATH  out  input SPDT U6, 1=LNA (10k pull-down: bypass)
 *   P1.0..2 SW_V1..3   both PE42582      (10k pull-downs: THRU in reset)
 *   P1.3 LNA_PATH_OUT out output SPDT U7, same polarity (10k pull-down)
 *   P1.4 FMN       out  FM notch SPDTs   (10k pull-down: out in reset)
 *   P1.5 USB_DET   in   USB VBUS through 47k/68k: 1 = a USB host is on J8, telemetry on
 *   P1.6           spare, driven low
 *   P1.7 BEACON    out  PCA CEX0 during a reply, low otherwise
 *   P2.0 LED_SER, P2.1 LED_SCK, P2.2 LED_RCK, P2.3 LED_OE_N (10k pull-up)
 *   P2.4 ILNA_ADC  ana  INA180A2 output              (ADC0.13)
 *   P2.5 ITOT_ADC  ana  INA180A3 on the coax shunt R35 (ADC0.14)
 *   P2.6, P3.0..P3.4  spare, driven low
 *   P3.7 C2D       debug; held low at reset = factory bootloader
 *
 * SYSCLK stays at the reset default, HFOSC0/8 = 3.0625 MHz, except while a
 * back-channel reply is on the air: then HFOSC0 24.5 MHz feeds the PCA,
 * whose CEX0 toggles at 12.25 MHz on P1.7.
 * The ADC always runs its SAR clock from HFO/2 = 24.5 MHz (it needs
 * 12.5-25 MHz) with the precision reference (2.4 V +/-1.4 % on the VREF
 * pin) at gain 0.5: 4.8 V full scale, independent of VDD. Inputs stay
 * below VDD anyway.
 */
#include <stdint.h>
#include "efm8bb52_sfr.h"
#include "config.h"
#include "bandplan.h"
#include "hal.h"

#define PIN_SENSE  0x04u
#define PIN_USBDET 0x20u    /* P1.5 */
#define PIN_FAULT  0x02u

SBIT(LNA_EN,       0x86);   /* P0.6 */
SBIT(LNA_PATH,     0x87);   /* P0.7 */
SBIT(LNA_PATH_OUT, 0x93);   /* P1.3 */
SBIT(FMN,          0x94);   /* P1.4 */
SBIT(BEACON,       0x97);   /* P1.7 */
SBIT(LED_SER,      0xA0);   /* P2.0 */
SBIT(LED_SCK,      0xA1);   /* P2.1 */
SBIT(LED_RCK,      0xA2);   /* P2.2 */
SBIT(LED_OE_N,     0xA3);   /* P2.3 */

/* ADC0MX channels (RM table 13.1, QFN32) */
#define ADC_CH_VC    0u     /* P0.2 */
#define ADC_CH_SCAP  1u     /* P0.3 */
#define ADC_CH_ILNA  13u    /* P2.4 */
#define ADC_CH_ITOT  14u    /* P2.5 */
#define ADC_REF_MV   4800ul /* VREF 2.4 V / gain 0.5 */
#define ADC_FS12     4095u

/* SYSCLK/12 = 255.2 kHz -> 1 ms; 2.042 MHz while the beacon runs */
#define T2_RELOAD      ((uint16_t)(65536u - 255u))
#define T2_RELOAD_FAST ((uint16_t)(65536u - 2042u))

#define EBUF 8u
static volatile uint8_t  e_head, e_tail, e_lvl[EBUF];
static volatile uint16_t e_t[EBUF];
static volatile uint8_t  g_lvl, g_fault, g_rst, g_hk;
#if !CFG_SNOOZE
static volatile uint16_t g_ms, g_hk_ms;
#endif

static const CODE uint8_t port_map[8] = BP_PORT_INIT;
static void uart_drain(void);

/* Timer4 runs from LFOSC0/8, asynchronous to SYSCLK. After a wake by
 * another source it is unreadable for up to 3 timer clocks (STSYNC). */
#define T4_READ(dst) do {                                   \
        uint8_t _sp = SFRPAGE, _h, _l;                      \
        SFRPAGE = SFRPAGE_10;                               \
        while (TMR4CN1 & TMR4CN1_STSYNC)                    \
            ;                                               \
        do { _h = TMR4H; _l = TMR4L; } while (_h != TMR4H); \
        SFRPAGE = _sp;                                      \
        (dst) = (uint16_t)(((uint16_t)_h << 8) | _l);       \
    } while (0)

/* ------------------------------------------------------------------ */

/* runs before the C runtime clears XRAM: the reset-default watchdog
 * must not bite while 2 kB are zeroed at 3 MHz */
unsigned char __sdcc_external_startup(void)
{
    WDTCN = 0xDE;
    WDTCN = 0xAD;
    return 0;
}

void hal_isr_pmatch(void) __interrupt(8)
{
    uint8_t p = P0;
    uint8_t lvl, n;
    uint16_t t;

    P0MAT = p;                          /* re-arm on the opposite level */
    if (!(p & PIN_FAULT))
        g_fault = 1;

    lvl = (p & PIN_SENSE) ? 1u : 0u;
    if (lvl == g_lvl)
        return;
    g_lvl = lvl;
#if CFG_SNOOZE
    T4_READ(t);
#else
    t = g_ms;
#endif
    n = (uint8_t)((e_head + 1u) & (EBUF - 1u));
    if (n != e_tail) {
        e_t[e_head] = t;
        e_lvl[e_head] = lvl;
        e_head = n;
    }
}

void hal_isr_timer2(void) __interrupt(5)
{
    TF2H = 0;
#if !CFG_SNOOZE
    g_ms++;
    if (++g_hk_ms >= 6554u) {           /* same period as a Timer4 wrap */
        g_hk_ms = 0;
        g_hk = 1;
    }
#endif
}

#if CFG_SNOOZE
/* Timer4 wrap (~6.5 s): housekeeping. Enabled as an interrupt so that it
 * is a Snooze wake source whatever "Timer 4 event" means in the RM. */
void hal_isr_timer4(void) __interrupt(17)
{
    uint8_t sp = SFRPAGE;
    SFRPAGE = SFRPAGE_10;
    TMR4CN0 &= (uint8_t)~TMR4CN0_TF4H;
    SFRPAGE = sp;
    g_hk = 1;
}
#endif

/* ------------------------------------------------------------------ */

void hal_init(void)
{
    EA = 0;
    WDTCN = 0xDE;                       /* watchdog off during init */
    WDTCN = 0xAD;
    SFRPAGE = SFRPAGE_0;

    g_rst = RSTSRC;                     /* supply monitor is always on (RM 9.3.3) */

    /* latches first: safe RF state, lamps dark, spares low */
    P0 = 0x2Fu;                         /* VREF, FAULT, SENSE, SCAP, RX high-Z; TX, LNA_EN, LNA_PATH low */
    P1 = 0x20u;                         /* V=000 (THRU), LNA_PATH_OUT, FMN, BEACON low; P1.5 USB_DET input */
    P2 = 0x38u;                         /* lamp chain idle, OE_N=1, P2.4/P2.5 analog */
    P3 = 0x80u;                         /* P3.0..P3.4 low, C2D released */
    P0MDIN  = 0xF6u;                    /* P0.0 (VREF), P0.3 analog; P0.2 digital + ADC (COEX) */
    P0MDOUT = 0xD0u;                    /* P0.4, P0.6, P0.7 push-pull           */
    P1MDIN  = 0xFFu;
    P1MDOUT = 0xDFu;                    /* all push-pull but P1.5 (USB_DET, open-drain high = input) */
    P2MDOUT = 0x4Fu;                    /* all but P2.4/P2.5 (analog) push-pull */
    P0SKIP  = 0xFFu;                    /* no crossbar peripherals              */
    P1SKIP  = 0xFFu;
    SFRPAGE = SFRPAGE_20;
    P2MDIN  = 0xCFu;                    /* P2.4, P2.5 analog                    */
    PRTDRV |= PRTDRV_COEX;              /* P0.2: port match and ADC together    */
    P2SKIP  = 0x0Fu;
    P3MDOUT = 0x1Fu;                    /* P3.0..P3.4 push-pull                 */
    SFRPAGE = SFRPAGE_0;
    XBR0 = 0x00u;
    XBR1 = 0x00u;
    XBR2 = XBR2_WEAKPUD | XBR2_XBARE;   /* external pulls only, enable drivers  */

    /* ADC: SARCLK 24.5 MHz, internal 1.8 V at gain 0.5, 4x averaging, off */
    CLKGRP0 = CLKGRP0_SAR_HFO2;
    ADC0CF1 = ADC0CF1_TRACK | ADC0CF1_RPCE;
    ADC0CF2 = ADC0CF2_EXTREF;
    ADC0CN1 = ADC0CN1_AVG4;
    ADC0CN2 = 0x00u;                    /* start on ADBUSY                      */
    ADC0CN0 = ADC0CN0_GAIN_0P5;         /* ADEN = 0                             */

    /* Timer2: 1 ms tick (wakes Idle; is the time base when !CFG_SNOOZE) */
    TMR2CN0 = 0x00u;                    /* SYSCLK/12, 16-bit auto-reload        */
    TMR2RLL = (uint8_t)T2_RELOAD;
    TMR2RLH = (uint8_t)(T2_RELOAD >> 8);
    TMR2L   = (uint8_t)T2_RELOAD;
    TMR2H   = (uint8_t)(T2_RELOAD >> 8);
    ET2 = 1;
    TR2 = 1;

#if CFG_SNOOZE
    /* Timer4: free-running 16-bit from LFOSC0/8 = 10 kHz, runs in Snooze */
    LFO0CN = (uint8_t)((LFO0CN & 0x3Cu) | LFO0CN_OSCLEN | LFO0CN_LFODIV_1);
    SFRPAGE = SFRPAGE_10;
    TMR4CN0 = 0x00u;
    CKCON1  = 0x00u;                    /* T4ML = 0: use T4XCLK source          */
    TMR4CN1 = TMR4CN1_RLF_NONE;
    TMR4RLL = 0x00u;
    TMR4RLH = 0x00u;
    TMR4L   = 0x00u;
    TMR4H   = 0x00u;
    TMR4CN0 = TMR4CN0_TR4 | TMR4CN0_T4XCLK_LFO;
    SFRPAGE = SFRPAGE_0;
    EIE2   |= EIE2_ET4;
#endif

    /* edge capture on SENSE and FAULT_N */
    g_lvl = (P0 & PIN_SENSE) ? 1u : 0u;
    P0MASK = PIN_SENSE | PIN_FAULT;
    P0MAT  = P0;
    EIE1  |= EIE1_EMAT;

    /* watchdog: longest interval (4^10 LFOSC clocks, ~13 s) */
    WDTCN = 0x07u;
    WDTCN = 0xA5u;

    EA = 1;
}

uint8_t hal_reset_abnormal(void)
{
    if (g_rst & RSTSRC_PORSF)
        return 0;                       /* power-on / brown-out: normal start */
    return (uint8_t)((g_rst & (RSTSRC_WDTRSF | RSTSRC_MCDRSF |
                               RSTSRC_FERROR | RSTSRC_SWRSF)) != 0u);
}

uint16_t hal_now(void)
{
    uint16_t t;
#if CFG_SNOOZE
    T4_READ(t);
#else
    ET2 = 0;
    t = g_ms;
    ET2 = 1;
#endif
    return t;
}

uint8_t hal_sense(void)
{
    return (P0 & PIN_SENSE) ? 1u : 0u;
}

uint8_t hal_edge_pop(uint8_t XPTR *level, uint16_t XPTR *t)
{
    uint8_t i = e_tail;
    if (i == e_head)
        return 0;
    *t = e_t[i];
    *level = e_lvl[i];
    e_tail = (uint8_t)((i + 1u) & (EBUF - 1u));
    return 1;
}

uint8_t hal_take_fault(void)
{
    uint8_t f;
    EA = 0;
    f = g_fault;
    g_fault = 0;
    EA = 1;
    return (uint8_t)(f || !(P0 & PIN_FAULT));
}

uint8_t hal_take_hk(void)
{
    uint8_t f;
    EA = 0;
    f = g_hk;
    g_hk = 0;
    EA = 1;
    return f;
}

static uint16_t adc_read(uint8_t ch)
{
    uint16_t guard;

    ADC0MX = ch;
    ADINT = 0;
    ADBUSY = 1;                          /* 4 conversions, averaged in hardware */
    for (guard = 0; !ADINT && guard < 2000u; guard++)
        ;
    return (uint16_t)((((uint16_t)ADC0H << 8) | ADC0L) & 0x0FFFu);
}

static uint16_t adc_mv(uint16_t code)
{
    return (uint16_t)(((uint32_t)code * ADC_REF_MV) / ADC_FS12);
}

void hal_measure(uint16_t XPTR *vc_mv, uint16_t XPTR *scap_mv, uint16_t XPTR *i_ma,
                 uint16_t XPTR *it_ma)
{
    uint16_t vc, sc, ia, it, guard;

    REF0CN = (uint8_t)((REF0CN & 0x0Fu) | REF0CN_EN_2V4);
    for (guard = 0; guard < 400u; guard++)
        ;                               /* VREF settles into 100 nF: 110 us typ */
    ADEN = 1;
    for (guard = 0; !(ADC0CN1 & ADC0CN1_POWERUP) && guard < 2000u; guard++)
        ;                               /* ADPWR delay, about 10 us */
    vc = adc_mv(adc_read(ADC_CH_VC));
    sc = adc_mv(adc_read(ADC_CH_SCAP));
    ia = adc_mv(adc_read(ADC_CH_ILNA));
    it = adc_mv(adc_read(ADC_CH_ITOT));
    ADEN = 0;
    REF0CN &= 0x0Fu;

    *vc_mv   = (uint16_t)(((uint32_t)vc * VC_DIV_NUM) / VC_DIV_DEN);
    *scap_mv = (uint16_t)(((uint32_t)sc * SC_DIV_NUM) / SC_DIV_DEN);
    *i_ma    = (uint16_t)(((uint32_t)ia * 1000u) / I_UV_PER_MA);
    *it_ma   = (uint16_t)(((uint32_t)it * 1000u) / IT_UV_PER_MA);
}

void hal_rf(uint8_t bank, uint8_t lna_path, uint8_t fmn, uint8_t lna_en)
{
    uint8_t code = port_map[bank & 7u];

    /* break before make: leave the LNA path first, enter it last */
    if (!lna_path)
        LNA_PATH = LNA_PATH_OUT = 0;
    if (!lna_en)
        LNA_EN = 0;
    P1 = (uint8_t)((P1 & 0xF8u) | (code & 7u));
    FMN = fmn ? 1 : 0;
    if (lna_en)
        LNA_EN = 1;
    if (lna_path)
        LNA_PATH = LNA_PATH_OUT = 1;
}

void hal_panel(const uint8_t XPTR *img)
{
    uint8_t p = 48u, id, b;

    /* chain position p = 8 * register + output (U14 = register 0, nearest the MCU). Register k sits under strip
     * columns 4k..4k+3: QA-QD drive row 1 (lamps 0-23), QE-QH row 2 (lamps 24-47) - docs/panel.md */
    while (p--) {                        /* U19.QH first, U14.QA last */
        id = (uint8_t)(((p & 4u) ? 24u : 0u) + ((p >> 3) << 2) + (p & 3u));
        b = (uint8_t)((img[id >> 3] >> (id & 7u)) & 1u);
        LED_SER = b ? 0 : 1;             /* sink outputs: 0 = lamp on */
        LED_SCK = 1;
        LED_SCK = 0;
    }
    LED_RCK = 1;
    LED_RCK = 0;
    LED_SER = 0;
    /* all dark (panel OFF): outputs Hi-Z, not just high */
    LED_OE_N = (img[0] | img[1] | img[2] | img[3] | img[4] | img[5]) ? 0 : 1;
}

/* ---- settings page (nvlog.c) ----------------------------------------
 * Byte primitives on NV_PAGE. Sequence per AN201: interrupts off, key,
 * PSCTL, MOVX, PSCTL = 0; bounds-checked; the address is kept in DATA. */
static __data uint16_t nv_addr;

uint8_t hal_nv_read(uint16_t i)
{
    return i < NV_PAGE_SIZE ? *(const __code uint8_t *)(NV_PAGE + i) : 0xFFu;
}

static void nv_op(uint8_t v, uint8_t erase)
{
    uint8_t ea = EA;
    if (nv_addr < NV_PAGE || nv_addr >= NV_PAGE + NV_PAGE_SIZE)
        return;                         /* bounds check (AN201) */
    EA = 0;
    if (PSCTL & PSCTL_OKVDDF) {
        FLKEY = 0xA5u;
        FLKEY = 0xF1u;
        PSCTL = erase ? (PSCTL_PSEE | PSCTL_PSWE) : PSCTL_PSWE;
        *(__xdata uint8_t *)nv_addr = v;
        PSCTL = 0x00u;
    }
    EA = ea;
}

void hal_nv_write(uint16_t i, uint8_t b)
{
    nv_addr = (uint16_t)(NV_PAGE + i);
    nv_op(b, 0);
}

void hal_nv_erase(void)
{
    nv_addr = NV_PAGE;
    nv_op(0xFFu, 1);
}

/* ---- back-channel beacon ------------------------------------------ */

uint8_t hal_edge_pending(void)
{
    return (uint8_t)(e_head != e_tail);
}

static void t2_reload(uint16_t r)
{
    TMR2RLL = (uint8_t)r;               /* takes effect on the next wrap */
    TMR2RLH = (uint8_t)(r >> 8);
}

void hal_beacon_on(void)
{
    uart_drain();                       /* no byte half out across the clock switch */
    CKCON0 = (uint8_t)((CKCON0 & 0xF4u) | CKCON0_SCA_DIV4);   /* Timer1 = SYSCLK/4: same baud at 24.5 MHz */
    CLKSEL = CLKSEL_HFOSC0_1;           /* 24.5 MHz: FLRT may stay 0 (< 25 MHz) */
    while (!(CLKSEL & CLKSEL_DIVRDY))
        ;
    t2_reload(T2_RELOAD_FAST);          /* keep the 1 ms tick of the !SNOOZE build */

    CR = 0;
    PCA0MD   = PCA0MD_CPS_SYS;
    PCA0L    = 0;
    PCA0H    = 0;
    PCA0CPL0 = BCN_PCA_CPH;
    PCA0CPH0 = BCN_PCA_CPH;             /* toggle every CPH clocks */
    PCA0CPM0 = PCA0CPM_FREQOUT;
    BEACON = 0;
    P1SKIP = 0x7Fu;                     /* only P1.7 left for the crossbar (P0 all skipped) */
    XBR1   = XBR1_CEX0;
}

void hal_beacon_key(uint8_t on)
{
    CR = on ? 1 : 0;                    /* counter stopped = CEX0 frozen = no carrier */
}

void hal_beacon_off(void)
{
    CR = 0;
    PCA0CPM0 = 0;
    XBR1   = 0x00u;                     /* P1.7 back to its latch (0): no DC into the pad */
    P1SKIP = 0xFFu;
    uart_drain();
    CLKSEL = CLKSEL_HFOSC0_8;
    while (!(CLKSEL & CLKSEL_DIVRDY))
        ;
    CKCON0 = (uint8_t)((CKCON0 & 0xF4u) | CKCON0_T1M);        /* Timer1 = SYSCLK again */
    t2_reload(T2_RELOAD);
}

/* ---- telemetry UART (telem.h) ---------------------------------------
 * UART0 on its fixed pins P0.4 TX / P0.5 RX, 38400 8N1 from Timer1 in 8-bit auto-reload, TH1 = 256 - 40:
 *   SYSCLK 3.0625 MHz direct (T1M = 1): 3.0625 MHz / (2 x 40) = 38281 Bd (-0.3 %)
 *   SYSCLK 24.5 MHz / 4 while the beacon runs (T1M = 0, SCA = /4): the same 38281 Bd
 * (Timer2 counts SYSCLK/12 through T2XCLK, not the SCA prescaler, so it is not affected.)
 * The port is on only while USB_DET is high. With no USB host the TX pin stays at its latch (low): no current
 * into an unpowered CH340C, nothing on the bias-T budget. */
#define TX_N 128u
static volatile uint8_t tx_buf[TX_N];
static volatile uint8_t tx_h, tx_t, tx_busy, uart_en;

void hal_isr_uart0(void) __interrupt(4)
{
    if (TI) {
        TI = 0;
        if (tx_t != tx_h) {
            SBUF0 = tx_buf[tx_t];
            tx_t = (uint8_t)((tx_t + 1u) & (TX_N - 1u));
        } else {
            tx_busy = 0;
        }
    }
    if (RI)
        RI = 0;                          /* no commands yet */
}

static void uart_set(uint8_t on)
{
    if (on) {
        TR1 = 0;
        CKCON0 = (uint8_t)((CKCON0 & 0xF4u) | CKCON0_T1M);
        TMOD = (uint8_t)((TMOD & 0x0Fu) | TMOD_T1_8BIT_AR);
        TH1 = (uint8_t)(256u - 40u);
        TL1 = TH1;
        TR1 = 1;
        SCON0 = SCON0_REN;
        tx_h = tx_t = 0;
        tx_busy = 0;
        XBR0 |= XBR0_URT0E;
        ES0 = 1;
    } else {
        ES0 = 0;
        XBR0 &= (uint8_t)~XBR0_URT0E;    /* P0.4 back to its latch: low */
        SCON0 = 0;
        TR1 = 0;
        tx_busy = 0;
    }
    uart_en = on;
}

void hal_uart_poll(void)
{
    uint8_t on = (P1 & PIN_USBDET) ? 1u : 0u;
    if (on != uart_en)
        uart_set(on);
}

uint8_t hal_uart_on(void)
{
    return uart_en;
}

void hal_uart_putc(uint8_t c)
{
    uint8_t n;
    if (!uart_en)
        return;
    n = (uint8_t)((tx_h + 1u) & (TX_N - 1u));
    if (n == tx_t)
        return;                          /* ring full: drop */
    ES0 = 0;
    if (!tx_busy) {
        tx_busy = 1;
        SBUF0 = c;
    } else {
        tx_buf[tx_h] = c;
        tx_h = n;
    }
    ES0 = 1;
}

uint8_t hal_uart_busy(void)
{
    return (uint8_t)(uart_en && (tx_busy || tx_h != tx_t));
}

static void uart_drain(void)
{
    uint16_t guard;
    for (guard = 0; hal_uart_busy() && guard < 60000u; guard++)
        ;                                /* <= 128 bytes at 38 kBd: 34 ms */
}

/* ------------------------------------------------------------------ */

void hal_wdt_kick(void)
{
    WDTCN = 0xA5u;
}

void hal_idle(void)
{
    PCON0 |= PCON0_IDLE;
    PCON0 = PCON0;                       /* SiLabs recommended dummy write */
}

void hal_snooze(void)
{
#if CFG_SNOOZE
    if (hal_uart_busy()) {               /* Snooze stops SYSCLK: let the line finish first */
        hal_idle();
        return;
    }
    TR2 = 0;
    if (e_head == e_tail && !g_hk) {     /* nothing arrived meanwhile */
        PCON1 |= PCON1_SNOOZE;          /* SYSCLK is HFOSC0 (/8): allowed */
        __asm nop __endasm;
        __asm nop __endasm;
        SFRPAGE = SFRPAGE_10;
        PSTAT0 = 0x00u;                  /* wake flags, informational only */
        SFRPAGE = SFRPAGE_0;
    }
    TR2 = 1;
#else
    hal_idle();
#endif
}
