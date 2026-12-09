/*
 * Coaxolotl - main loop (EFM8BB2).
 *
 *   edges (ISR, timestamped) -> decoder -> app -> RF switches + panel
 *
 * Sleep policy: while anything is time-critical (frame in progress, gap
 * in progress, animation running) the MCU idles with a 1 ms tick.
 * Otherwise it Snoozes: HFOSC stopped, woken only by a bias edge, the
 * LNA fault line or the ~6.5 s Timer4 wrap. The RUN lamp shows which.
 *
 * Back-channel: once a frame is done and the link is idle again, the
 * reply (beacon.h) is keyed onto the coax. That takes ~0.73 s and is the
 * only time the MCU clock runs at 24.5 MHz.
 */
#include <stdint.h>
#include "config.h"
#include "decoder.h"
#include "app.h"
#include "panel.h"
#include "beacon.h"
#include "nvlog.h"
#include "telem.h"
#include "hal.h"

static dec_t   dec;
static app_t   app;
static uint8_t img[PANEL_BYTES];

static void pump(uint8_t ev, uint16_t now)
{
    while (ev != EV_NONE) {
        app_event(&app, ev, &dec, now);
        telem_event(ev, &dec, &app, now);
        ev = dec_poll(&dec, now);
    }
}

static nv_t nv;

static void refresh(void)
{
    uint8_t k;

    if (app.nv_dirty) {
        app.nv_dirty = 0;
        nv_put_panel(&nv, app.panel);
    }
    if (app.cal_dirty) {
        for (k = 0; k < CAL_N; k++)
            if (app.cal_dirty & (1u << k))
                nv_put_cal(&nv, k, app.cal[k]);
        app.cal_dirty = 0;
    }
    if (app.rf_dirty) {
        app.rf_dirty = 0;
        hal_rf(app.bank, app.lna_path, app.fmn, app.lna_en);
    }
    if (app.dirty) {
        app.dirty = 0;
        panel_render(&app, img);
        hal_panel(img);
    }
}

#if CFG_BEACON
static uint8_t pkt[BCN_LEN];

/* measure, then key the reply chip by chip on an absolute schedule.
 * A bias edge means the host is talking again: stop and listen. */
static void reply(void)
{
    uint16_t t0, vc, sc, ia, it;
    uint8_t i, c;

    hal_measure(&vc, &sc, &ia, &it);
    app_measure(&app, vc, sc, ia, it);
    telem_meas(&app, hal_now());
    bcn_build(pkt, &app);
    app.reply = REPLY_NONE;
    refresh();

    hal_beacon_on();
    t0 = hal_now();
    for (i = 0; (c = bcn_chip(pkt, i)) != BCN_END; i++) {
        hal_beacon_key(c);
        while ((uint16_t)(hal_now() - t0) < (uint16_t)((uint16_t)(i + 1u) * T_CHIP))
            if (hal_edge_pending())
                break;
        if (hal_edge_pending())
            break;
    }
    hal_beacon_off();
}
#endif

void main(void)
{
    uint16_t now, t_meas, te, vc, sc, ia, it;
    uint8_t lvl;

    hal_init();
    hal_uart_poll();
    now = hal_now();
    app_init(&app, now, hal_reset_abnormal());
    telem_boot(hal_reset_abnormal());
    nv_load(&nv, CFG_DEFAULT_PANEL);
    app_set_panel(&app, nv.panel);
    app_set_cal(&app, nv.cal);
    dec_init(&dec, hal_sense(), now);
    t_meas = now;
    refresh();

    for (;;) {
        hal_wdt_kick();
        hal_uart_poll();

        while (hal_edge_pop(&lvl, &te))
            pump(dec_edge(&dec, lvl, te), te);

        now = hal_now();
        pump(dec_poll(&dec, now), now);

        if (hal_take_fault()) {
            app_fault(&app);
            telem_trip(now);
        }

        if (hal_take_hk() || (uint16_t)(now - t_meas) >= T_MEAS_ACT) {
            t_meas = now;
            if (hal_sense() || hal_uart_on()) {   /* on the USB supply there may be no bias at all */
                hal_measure(&vc, &sc, &ia, &it);
                app_measure(&app, vc, sc, ia, it);
                telem_meas(&app, now);
            }
        }

        app_tick(&app, now);
        refresh();

#if CFG_BEACON
        if (bcn_due(&app, &dec)) {
            reply();
            continue;
        }
#endif

        if (dec_busy(&dec) || app_busy(&app)) {
            hal_idle();
        } else {
#if CFG_SNOOZE
            app_set_active(&app, 0, now);
            refresh();
            hal_snooze();
            app_set_active(&app, 1, hal_now());
#else
            hal_idle();
#endif
        }
    }
}
