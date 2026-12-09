/*
 * Coaxolotl - UART telemetry lines (telem.h). No printf: a few digit writers keep the
 * 8051 image small.
 */
#include <stdint.h>
#include "telem.h"

#if CFG_TELEM

static void put(uint8_t c)
{
    hal_uart_putc(c);
}

static void puts_c(const char CODE *s)
{
    while (*s)
        put((uint8_t)*s++);
}

static void dec16(uint16_t v)
{
    uint8_t buf[5], n = 0;
    do {
        buf[n++] = (uint8_t)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        put(buf[--n]);
}

static void hex4(uint8_t v)
{
    v &= 0x0Fu;
    put((uint8_t)(v < 10u ? (uint8_t)(0x30u + v) : (uint8_t)(0x37u + v)));
}

static void hex8(uint8_t v)
{
    hex4((uint8_t)(v >> 4));
    hex4(v);
}

static void sp(void)
{
    put(' ');
}

static void eol(void)
{
    put('\r');
    put('\n');
}

static void head(uint8_t tag, uint16_t now)
{
    put(tag);
    sp();
    dec16(now);
}

static const char CODE *const CODE err_txt[] = { "-", "SYNC", "CHK", "GAP", "RUNT", "TMO", "DROP" };

void telem_boot(uint8_t rst_abnormal)
{
    if (!hal_uart_on())
        return;
    puts_c("B " TELEM_VER " ");
#if defined(MCU_BB52)
    puts_c("bb52");
#elif defined(MCU_BB21)
    puts_c("bb21");
#else
    puts_c("host");
#endif
    puts_c(" rst=");
    put(rst_abnormal ? '1' : '0');
    eol();
}

void telem_event(uint8_t ev, const dec_t XPTR *d, const app_t XPTR *a, uint16_t now)
{
    if (!hal_uart_on())
        return;
    switch (ev) {
    case EV_FRAME_OK:
        head('F', now);
        sp();
        dec16(d->nbits);
        sp();
        hex8((uint8_t)(d->bits >> 8));
        hex8((uint8_t)d->bits);
        puts_c(" p=");
        hex8(d->payload);
        puts_c(" b");
        dec16(a->bank);
        puts_c(" l");
        dec16(a->lna_path);
        break;
    case EV_FRAME_ERR:
        head('X', now);
        sp();
        puts_c(d->err < 7u ? err_txt[d->err] : "?");
        sp();
        dec16(d->nbits);
        break;
    case EV_GLITCH:
        head('G', now);
        break;
    case EV_DROP_BEGIN:
    case EV_DROP_END:
        head('D', now);
        sp();
        put(ev == EV_DROP_BEGIN ? '1' : '0');
        break;
    default:
        return;                          /* FRAME_START, BIT: too chatty */
    }
    eol();
}

void telem_meas(const app_t XPTR *a, uint16_t now)
{
    uint8_t f;

    if (!hal_uart_on())
        return;
    f = (uint8_t)((a->link ? 0x01u : 0u) | (a->trip ? 0x02u : 0u) | (a->rail_low ? 0x04u : 0u) |
                  (a->budget ? 0x08u : 0u) | (a->scap_ok ? 0x10u : 0u) | ((a->i_class & 3u) << 5));
    head('M', now);
    puts_c(" vc=");
    dec16(a->vc_mv);
    puts_c(" sc=");
    dec16(a->scap_mv);
    puts_c(" il=");
    dec16(a->i_ma);
    puts_c(" it=");
    dec16(a->it_ma);
    puts_c(" s=");
    hex8(f);
    eol();
}

void telem_trip(uint16_t now)
{
    if (!hal_uart_on())
        return;
    head('T', now);
    eol();
}

#else
/* the RF board (EFM8BB21, no USB port, 16 kB) builds without telemetry */
void telem_boot(uint8_t rst_abnormal) { (void)rst_abnormal; }
void telem_event(uint8_t ev, const dec_t XPTR *d, const app_t XPTR *a, uint16_t now)
{ (void)ev; (void)d; (void)a; (void)now; }
void telem_meas(const app_t XPTR *a, uint16_t now) { (void)a; (void)now; }
void telem_trip(uint16_t now) { (void)now; }
#endif
