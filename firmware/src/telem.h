/*
 * Coaxolotl - UART telemetry for bench debugging (docs/bringup.md, "USB debug port").
 *
 * One ASCII line per event, CR LF terminated, written into the HAL's transmit ring
 * (hal_uart_putc, never blocks). The HAL sends only while a USB host is attached
 * (USB_DET); otherwise these calls cost a flag test.
 *
 *   B <ver> <mcu> rst=<0|1>                              boot
 *   F <t> <n> <bits:hex4> p=<payload:hex2> b<bank> l<lna> frame decoded
 *   X <t> <ERR> <n>                                      frame error (SYNC CHK GAP RUNT TMO DROP)
 *   G <t>                                                glitch tolerated
 *   D <t> 1 | D <t> 0                                    bias dropout begins / ends
 *   M <t> vc=<mV> sc=<mV> il=<mA> it=<mA> s=<flags:hex2> measurement
 *        flags: 1 link, 2 trip, 4 rail_low, 8 budget, 0x10 scap_ok, 0x60 i_class
 *   T <t>                                                LNA over-current trip
 *
 * <t> is the HAL tick (TICK_HZ) in decimal, wrapping at 65536.
 */
#ifndef COAX_TELEM_H
#define COAX_TELEM_H

#include <stdint.h>
#include "config.h"
#include "decoder.h"
#include "app.h"

#define TELEM_VER "0.3"

/* provided by the HAL (hal_efm8bb52.c) or the host harness */
uint8_t hal_uart_on(void);               /* 1 = a USB host is attached, lines go out */
void    hal_uart_putc(uint8_t c);        /* queue one byte, drop it if the ring is full */

void telem_boot(uint8_t rst_abnormal);
void telem_event(uint8_t ev, const dec_t XPTR *d, const app_t XPTR *a, uint16_t now);
void telem_meas(const app_t XPTR *a, uint16_t now);
void telem_trip(uint16_t now);

#endif
