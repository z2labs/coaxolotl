/*
 * Coaxolotl - hardware abstraction. Implemented by hal_efm8bb2.c.
 */
#ifndef COAX_HAL_H
#define COAX_HAL_H

#include <stdint.h>
#include "config.h"

void     hal_init(void);
uint8_t  hal_reset_abnormal(void);       /* WDT / missing clock / pin reset */
uint16_t hal_now(void);                  /* free-running ticks @ TICK_HZ    */
uint8_t  hal_sense(void);                /* 1 = bias present on the coax    */
uint8_t  hal_edge_pop(uint8_t XPTR *level, uint16_t XPTR *t);
uint8_t  hal_take_fault(void);           /* TPS2553 FAULT seen since last   */
uint8_t  hal_take_hk(void);              /* ~6.5 s housekeeping tick        */
void     hal_measure(uint16_t XPTR *vc_mv, uint16_t XPTR *scap_mv, uint16_t XPTR *i_ma,
                     uint16_t XPTR *it_ma);   /* raw; it_ma = 0 where not fitted */
void     hal_rf(uint8_t bank, uint8_t lna_path, uint8_t fmn, uint8_t lna_en);
void     hal_panel(const uint8_t XPTR *img);
/* settings page primitives (nvlog.h): byte i of NV_PAGE */
uint8_t  hal_nv_read(uint16_t i);
void     hal_nv_write(uint16_t i, uint8_t b);
void     hal_nv_erase(void);
uint8_t  hal_edge_pending(void);         /* bias edge queued, not popped    */
void     hal_beacon_on(void);            /* SYSCLK 24.5 MHz, PCA clock on P1.4 */
void     hal_beacon_key(uint8_t on);     /* carrier on / off                */
void     hal_beacon_off(void);           /* pin low, SYSCLK back to 3 MHz   */
void     hal_wdt_kick(void);
void     hal_idle(void);                 /* sleep until next interrupt      */
void     hal_snooze(void);               /* deep sleep: edge or Timer4 wrap */
/* telemetry UART (telem.h declares hal_uart_on / hal_uart_putc) */
void     hal_uart_poll(void);            /* follow USB_DET: port on while a USB host is attached */
uint8_t  hal_uart_busy(void);            /* bytes still going out */

#ifdef __SDCC
/* SDCC needs the ISR prototypes visible in the file that holds main() */
void hal_isr_pmatch(void) __interrupt(8);
void hal_isr_timer2(void) __interrupt(5);
#if defined(MCU_BB52)
void hal_isr_uart0(void) __interrupt(4);
#endif
#if defined(MCU_BB52) && CFG_SNOOZE
void hal_isr_timer4(void) __interrupt(17);
#endif
#endif

#endif
