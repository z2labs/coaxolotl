/*
 * Host unit tests for the decoder, app logic and panel power budget.
 * Build/run: make -C firmware test
 */
#include "harness.h"
#include "bandplan.h"

#define G0 30.0   /* host nominal timing, see config.h */
#define G1 70.0
#define ON 100.0

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static sim_t S;
static edge_t E[8192];

static void sim_defaults(void)
{
    memset(&S, 0, sizeof S);
    S.vc_mv = 4300; S.scap_mv = 3900; S.i_ma = 100; S.it_ma = 140; S.fault_at = -1;
}

static int count_ev(uint8_t ev) { int i, c = 0; for (i = 0; i < S.nev; i++) c += S.ev[i].ev == ev; return c; }
static const evrec_t *last_ev(uint8_t ev)
{ int i; for (i = S.nev - 1; i >= 0; i--) if (S.ev[i].ev == ev) return &S.ev[i]; return NULL; }

/* one frame after 400 ms idle, nominal or distorted */
static void one_frame(uint8_t p, double g0, double g1, double on)
{
    int n = 0;
    double t;
    E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, p, g0, g1, on);
    sim_run(&S, E, n, t + 500);
}

static void test_all_payloads(void)
{
    int p;
    for (p = 0; p < 64; p++) {
        const evrec_t *ok;
        sim_defaults();
        one_frame((uint8_t)p, G0, G1, ON);
        ok = last_ev(EV_FRAME_OK);
        CHECK(count_ev(EV_FRAME_OK) == 1 && count_ev(EV_FRAME_ERR) == 0,
              "payload 0x%02X: ok=%d err=%d", p, count_ev(EV_FRAME_OK), count_ev(EV_FRAME_ERR));
        CHECK(ok && ok->payload == p, "payload 0x%02X decoded as 0x%02X", p, ok ? ok->payload : 0xFF);
    }
}

static double urand(void) { return (double)rand() / RAND_MAX; }

/* clock skew x fall delay x jitter: every frame must decode */
static void test_robustness(void)
{
    static const double scale[] = { 0.9, 1.0, 1.1 };
    static const double fall[]  = { 0, 5, 10 };
    int si, fi, r, bad = 0, total = 0;
    srand(12345);
    for (si = 0; si < 3; si++)
        for (fi = 0; fi < 3; fi++)
            for (r = 0; r < 200; r++) {
                int n = 0, i;
                uint8_t p = (uint8_t)(rand() & 63);
                double t;
                sim_defaults();
                E[n++] = (edge_t){ 0, 1 };
                t = add_frame(E, &n, 400, p, G0, G1, ON);
                for (i = 1; i < n; i++) {          /* distort like the real link */
                    E[i].t = E[i].t * scale[si] + (urand() * 6.0 - 3.0);
                    if (!E[i].lvl) E[i].t += fall[fi];
                }
                sim_run(&S, E, n, t * scale[si] + 600);
                total++;
                if (!(count_ev(EV_FRAME_OK) == 1 && last_ev(EV_FRAME_OK)->payload == p)) {
                    bad++;
                    if (bad < 5) printf("  robust miss: scale %.1f fall %.0f p=0x%02X\n",
                                        scale[si], fall[fi], p);
                }
            }
    CHECK(bad == 0, "robustness: %d of %d frames lost", bad, total);
    printf("  robustness: %d frames, skew +/-10%%, fall delay 0..10 ms, jitter +/-3 ms: %d lost\n",
           total, bad);
}

static void test_errors(void)
{
    int n, b[16];
    double t;

    /* flipped data bit -> CHK. Bit k: fall = E[1+2k], rise = E[2+2k]. */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x2A, G0, G1, ON);
    frame_bits(0x2A, b);
    { int i; for (i = 2 + 2 * 4; i < n; i++) E[i].t += 30; }   /* k=4: 0 -> 1 */
    sim_run(&S, E, n, t + 600);
    CHECK(b[4] == 0 && count_ev(EV_FRAME_ERR) == 1 && last_ev(EV_FRAME_ERR)->err == ERR_CHK,
          "flipped bit -> CHK");

    /* bad sync: first gap short -> SYNC */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x15, G0, G1, ON);
    { int i; for (i = 2; i < n; i++) E[i].t -= 30; }
    sim_run(&S, E, n, t + 600);
    CHECK(count_ev(EV_FRAME_ERR) == 1 && last_ev(EV_FRAME_ERR)->err == ERR_SYNC, "bad sync -> SYNC");
    CHECK(count_ev(EV_FRAME_START) == 1, "aborted frame tail must be ignored (starts=%d)",
          count_ev(EV_FRAME_START));

    /* 150 ms gap mid-frame -> GAP */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x33, G0, G1, ON);
    { int i; for (i = 2 * 7 + 2; i < n; i++) E[i].t += 120; }
    sim_run(&S, E, n, t + 800);
    CHECK(count_ev(EV_FRAME_ERR) == 1 && last_ev(EV_FRAME_ERR)->err == ERR_GAP, "long gap -> GAP");

    /* 3 ms spike inside a gap -> RUNT */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    E[n++] = (edge_t){ 400, 0 }; E[n++] = (edge_t){ 470, 1 };          /* sync 1 */
    E[n++] = (edge_t){ 570, 0 }; E[n++] = (edge_t){ 600, 1 };          /* sync 0 */
    E[n++] = (edge_t){ 700, 0 }; E[n++] = (edge_t){ 770, 1 };          /* sync 1 */
    E[n++] = (edge_t){ 870, 0 }; E[n++] = (edge_t){ 900, 1 };          /* spike  */
    E[n++] = (edge_t){ 903, 0 }; E[n++] = (edge_t){ 940, 1 };
    sim_run(&S, E, n, 1500);
    CHECK(count_ev(EV_FRAME_ERR) == 1 && last_ev(EV_FRAME_ERR)->err == ERR_RUNT, "spike -> RUNT");

    /* 450 ms of power mid-frame -> TMO, then a clean frame is accepted */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x21, G0, G1, ON);
    { int i; for (i = 2 * 6 + 1; i < n; i++) E[i].t += 350; }
    t = add_frame(E, &n, t + 350 + 400, 0x0C, G0, G1, ON);
    sim_run(&S, E, n, t + 600);
    CHECK(count_ev(EV_FRAME_ERR) >= 1 && S.ev[0].ev == EV_FRAME_START, "TMO frame starts");
    { const evrec_t *er = NULL; int i;
      for (i = 0; i < S.nev; i++) if (S.ev[i].ev == EV_FRAME_ERR) { er = &S.ev[i]; break; }
      CHECK(er && er->err == ERR_TMO, "long on-time -> TMO"); }
    CHECK(last_ev(EV_FRAME_OK) && last_ev(EV_FRAME_OK)->payload == 0x0C, "frame after TMO decodes");

    /* 1 s dropout mid-frame -> DROP, ride-through, DROP lamp sticky */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    E[n++] = (edge_t){ 400, 0 }; E[n++] = (edge_t){ 470, 1 };
    E[n++] = (edge_t){ 570, 0 }; E[n++] = (edge_t){ 1570, 1 };
    sim_run(&S, E, n, 2500);
    CHECK(count_ev(EV_FRAME_ERR) == 1 && last_ev(EV_FRAME_ERR)->err == ERR_DROP, "dropout -> DROP");
    CHECK(count_ev(EV_DROP_BEGIN) == 1 && count_ev(EV_DROP_END) == 1, "dropout begin/end");
    CHECK(S.app.st_drop && S.app.link, "DROP sticky, link back");

    /* 2 ms crackle on the rail: GLT lamp, frame still fine */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    E[n++] = (edge_t){ 200, 0 }; E[n++] = (edge_t){ 202, 1 };
    t = add_frame(E, &n, 600, 0x3E, G0, G1, ON);
    sim_run(&S, E, n, t + 600);
    CHECK(count_ev(EV_GLITCH) == 1 && count_ev(EV_FRAME_OK) == 1 && S.app.st_glt, "glitch tolerated");

    /* no frame start without 300 ms of steady power */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 150, 0x10, G0, G1, ON);
    sim_run(&S, E, n, t + 600);
    CHECK(count_ev(EV_FRAME_START) == 0, "frame right after power-up is ignored");
}

static void test_app(void)
{
    int n = 0;
    double t;

    sim_defaults();
    E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (2 << 3) | 4, G0, G1, ON);     /* 160/80 + LNA */
    sim_run(&S, E, n, t + 800);
    CHECK(S.app.bank == 2 && S.app.auto_byp && !S.app.lna_path, "HF branch forces bypass (AUTO)");

    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);     /* 2m/AIR + LNA */
    sim_run(&S, E, n, t + 800);
    CHECK(S.app.bank == 6 && S.app.lna_path && S.app.fmn && !S.app.auto_byp, "2m: LNA + FM notch");
    CHECK(S.app.i_class == I_OK, "LNA current window OK");

    S.fault_at = 3000;                                          /* LNA fault */
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, 4000);
    CHECK(S.app.trip && !S.app.lna_en && !S.app.lna_path, "fault trips LNA to bypass");

    S.fault_at = 3000;                                          /* ... CLR retries it */
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    t = add_frame(E, &n, 4000, (6 << 3) | 4 | 1, G0, G1, ON);
    S.fault_at = 3000;
    sim_run(&S, E, n, t + 800);
    CHECK(!S.app.trip && S.app.lna_path && !S.app.st_drop, "CLR clears trip and stickies");

    /* soft start: a FAULT right after the LNA supply comes on (cold lamp,
     * charging caps) is ignored; the same FAULT later trips */
    sim_defaults();
    n = 0; E[n++] = (edge_t){ 0, 1 };
    sim_run(&S, E, n, 1400);
    { uint16_t t_on = S.app.t_lna; double ms_on = (double)t_on * 1000.0 / TICK_HZ;
      CHECK(S.app.lna_en && S.app.lna_soft, "LNA on after boot, soft start running");
      sim_defaults(); S.fault_at = ms_on + 100;
      n = 0; E[n++] = (edge_t){ 0, 1 };
      sim_run(&S, E, n, ms_on + 800);
      CHECK(!S.app.trip && S.app.lna_en && !S.app.lna_soft, "FAULT 100 ms after LNA on ignored");
      sim_defaults(); S.fault_at = ms_on + 700;
      n = 0; E[n++] = (edge_t){ 0, 1 };
      sim_run(&S, E, n, ms_on + 1200);
      CHECK(S.app.trip && !S.app.lna_en, "FAULT 700 ms after LNA on trips"); }

    sim_defaults();                                             /* over-current by measurement */
    S.i_ma = 170;
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (5 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 3000);
    CHECK(S.app.trip && !S.app.lna_path, "measured over-current trips");

    sim_defaults();                                             /* quiet mode */
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (7 << 3) | 4 | 2, G0, G1, ON);
    sim_run(&S, E, n, t + 800);
    CHECK(S.app.quiet && !app_busy(&S.app), "quiet mode settles (MCU may snooze)");
}

static int lit(void)
{
    uint8_t img[PANEL_BYTES];
    panel_render(&S.app, img);
    return panel_count(img);
}

static void test_panel_modes(void)
{
    int n, m;
    double t;
    uint8_t img[PANEL_BYTES];
    static const double scale[] = { 0.9, 1.1 };

    /* every config frame decodes as CONFIG and leaves the RF state alone */
    for (m = 0; m < 4; m++) {
        sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
        t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
        t = add_config(E, &n, t + 400, (uint8_t)m, G0, G1, ON);
        sim_run(&S, E, n, t + 800);
        CHECK(count_ev(EV_FRAME_OK) == 2 && count_ev(EV_FRAME_ERR) == 0, "config %d: ok=%d err=%d",
              m, count_ev(EV_FRAME_OK), count_ev(EV_FRAME_ERR));
        CHECK(last_ev(EV_FRAME_OK)->ftype == FT_CONFIG, "config %d decoded as config", m);
        CHECK(S.app.bank == 6 && S.app.lna_path, "config %d keeps bank and LNA", m);
        CHECK(S.app.panel == (m == 3 ? 0 : m), "config %d -> panel %u", m, S.app.panel);
        CHECK(S.app.nv_dirty == (m == 1 || m == 2), "config %d: flash save request %u", m, S.app.nv_dirty);
    }

    /* clock skew on config frames */
    for (m = 0; m < 2; m++) {
        sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
        t = add_config(E, &n, 1500, PANEL_OFF, G0 * scale[m], G1 * scale[m], ON * scale[m]);
        sim_run(&S, E, n, t + 800);
        CHECK(S.app.panel == PANEL_OFF, "config frame at %.0f %% clock", scale[m] * 100);
    }

    /* BANDS: only the bank lamp, even with errors and stickies around */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    E[n++] = (edge_t){ 200, 0 }; E[n++] = (edge_t){ 202, 1 };            /* GLT sticky */
    t = add_config(E, &n, 1500, PANEL_BANDS, G0, G1, ON);
    t = add_frame(E, &n, t + 400, (5 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    panel_render(&S.app, img);
    CHECK(S.app.st_glt && lit() == 1 && img[0] == (1u << 5), "BANDS shows F5 only (lit=%d)", lit());

    /* OFF: nothing, and no animation keeps the MCU awake */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    S.scap_mv = 2000;                                                   /* HOLD would blink */
    t = add_config(E, &n, 1500, PANEL_OFF, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    CHECK(lit() == 0 && !app_busy(&S.app), "OFF: dark and idle (lit=%d busy=%d)", lit(), app_busy(&S.app));

    /* back to FULL */
    n = 0; E[n++] = (edge_t){ 0, 1 };
    S.init_panel = PANEL_OFF; S.scap_mv = 3900;
    t = add_config(E, &n, 1500, PANEL_FULL, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    CHECK(S.app.panel == PANEL_FULL && lit() >= 3, "FULL again (lit=%d)", lit());

    /* boot with a stored mode: lamp test is masked too */
    sim_defaults();
    app_init(&S.app, 0, 0); app_set_panel(&S.app, PANEL_BANDS);
    CHECK(S.app.boot == BOOT_LAMPTEST && lit() == 8, "BANDS lamp test lights F0..F7 only");
    app_set_panel(&S.app, PANEL_OFF);
    CHECK(lit() == 0, "OFF lamp test is dark");
    app_tick(&S.app, MS2T(800));
    CHECK(S.app.boot == BOOT_DONE, "no chaser sweep outside FULL");
    CHECK(S.app.nv_dirty == 0, "boot-time mode does not rewrite flash");
}

/* manchester-decode a chip string back into bytes (host decoder mirror) */
static int chips_to_pkt(const uint8_t *pkt_in, uint8_t *out)
{
    uint8_t ch[BCN_NCHIPS + 4], i, c;
    int n = 0, k, bits = (BCN_PRE_BITS + 8 + 8 * BCN_LEN);
    for (i = 0; (c = bcn_chip(pkt_in, i)) != BCN_END; i++) ch[n++] = c;
    if (n != (int)BCN_NCHIPS || ch[n - 1] != 1) return -1;
    memset(out, 0, BCN_LEN);
    for (k = 0; k < bits; k++) {
        int a = ch[2 * k], b = ch[2 * k + 1], v;
        if (a == b) return -2;                         /* not manchester */
        v = a;
        if (k < (int)BCN_PRE_BITS) { if (!v) return -3; continue; }
        if (k < (int)BCN_PRE_BITS + 8) {
            if (v != (int)((BCN_SYNC >> (7 - (k - BCN_PRE_BITS))) & 1u)) return -4;
            continue;
        }
        k -= BCN_PRE_BITS + 8;
        out[k >> 3] |= (uint8_t)(v << (7 - (k & 7)));
        k += BCN_PRE_BITS + 8;
    }
    return 0;
}

static void test_beacon(void)
{
    static const uint8_t check[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    uint8_t back[BCN_LEN];
    const txrec_t *r;
    int n;
    double t;

    CHECK(bcn_crc8(check, 9) == 0xFB, "CRC-8 check value 0x%02X (want 0xFB)", bcn_crc8(check, 9));
    CHECK(BCN_NCHIPS == 161u, "chip count %u", BCN_NCHIPS);

    /* boot alone: one HELLO once the show is over */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    sim_run(&S, E, n, 3000);
    CHECK(S.ntx == 1 && (S.tx[0].pkt[0] >> 6) == REPLY_HELLO, "HELLO after boot (ntx=%d)", S.ntx);

    /* good frame: ACK 300 ms after the last gap, state and readings inside */
    sim_defaults(); S.i_ma = 97; S.vc_mv = 4212; S.scap_mv = 3611;
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    CHECK(S.ntx == 2, "HELLO + ACK (ntx=%d)", S.ntx);
    r = &S.tx[S.ntx - 1];
    CHECK((r->pkt[0] >> 6) == REPLY_ACK && ((r->pkt[0] >> 3) & 7) == ERR_NONE && (r->pkt[0] & 7) == 1,
          "ACK header 0x%02X", r->pkt[0]);
    CHECK(r->pkt[1] == 0xDC, "state byte 0x%02X (F6 LNA FMN)", r->pkt[1]);
    CHECK(r->pkt[3] == 211 && r->pkt[4] == 97 && r->pkt[5] == 181 && r->pkt[6] == 70,
          "readings %u %u %u %u", r->pkt[3], r->pkt[4], r->pkt[5], r->pkt[6]);
    CHECK(bcn_crc8(r->pkt, 7) == r->pkt[7], "CRC in packet");
    { double last_rise = E[n - 1].t;
      CHECK(r->t - last_rise >= 299 && r->t - last_rise <= 302, "reply %.0f ms after last gap",
            r->t - last_rise); }
    CHECK(chips_to_pkt(r->pkt, back) == 0 && !memcmp(back, r->pkt, BCN_LEN), "chips round-trip");

    /* bad frame: NAK carries the error code */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, 0x15, G0, G1, ON);
    { int i; for (i = 2; i < n; i++) E[i].t -= 30; }
    sim_run(&S, E, n, t + 1500);
    r = &S.tx[S.ntx - 1];
    CHECK((r->pkt[0] >> 6) == REPLY_NAK && ((r->pkt[0] >> 3) & 7) == ERR_SYNC,
          "NAK SYNC header 0x%02X", r->pkt[0]);
    CHECK(r->t > E[n - 1].t + 299, "NAK only after the host's frame tail");

    /* two frames back to back: one reply each, no reply in mid-frame */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (5 << 3) | 4, G0, G1, ON);
    t = add_frame(E, &n, t + 1300, (7 << 3) | 4 | 1, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    CHECK(S.ntx == 3 && (S.tx[2].pkt[0] & 7) == 2 && (S.tx[2].pkt[1] >> 5) == 7,
          "two ACKs, seq 2, bank 7 (ntx=%d)", S.ntx);

    /* trip shows in the flags, current is reported raw */
    sim_defaults(); S.i_ma = 170;
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (5 << 3) | 4, G0, G1, ON);
    t = add_frame(E, &n, t + 1300, (5 << 3) | 4, G0, G1, ON);   /* poll */
    sim_run(&S, E, n, t + 1500);
    r = &S.tx[S.ntx - 1];
    CHECK((r->pkt[2] & 0x80) && !(r->pkt[2] & 0x02) && !(r->pkt[1] & 0x08) && r->pkt[4] == 170,
          "trip flags 0x%02X state 0x%02X I %u", r->pkt[2], r->pkt[1], r->pkt[4]);

    /* config frame: ACK too, switches untouched */
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    t = add_config(E, &n, t + 1300, PANEL_BANDS, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    r = &S.tx[S.ntx - 1];
    CHECK(S.ntx == 3 && (r->pkt[0] >> 6) == REPLY_ACK && (r->pkt[0] & 7) == 2 && r->pkt[1] == 0xDC &&
          S.app.panel == PANEL_BANDS, "config frame ACKed, state F6 LNA kept (ntx=%d)", S.ntx);
}

/* config frame PM = 3: one calibration nibble per frame */
static double add_nibble(double t, int *n, uint8_t nib)
{
    return add_frame_t(E, n, t, 1, (uint8_t)(0x30u | (nib & 0xFu)), G0, G1, ON);
}

static void test_measure_cal(void)
{
    const txrec_t *r;
    int n;
    double t;
    uint8_t img[PANEL_BYTES];

    /* coax current near the bias-T limit: BUDGET flag and the LOW lamp */
    sim_defaults(); S.it_ma = 182;
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    r = &S.tx[S.ntx - 1];
    panel_render(&S.app, img);
    CHECK((r->pkt[2] & 0x01) && r->pkt[6] == 91 && !S.app.rail_low && ((img[L_LOW >> 3] >> (L_LOW & 7)) & 1),
          "BUDGET: flags 0x%02X I_TOT %u, LOW lamp", r->pkt[2], r->pkt[6]);
    sim_defaults(); S.it_ma = 150;
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 1500, (6 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    CHECK(!(S.tx[S.ntx - 1].pkt[2] & 0x01), "no BUDGET at 150 mA");

    /* VCOAX +2 % (v = 655 = 0x028F), then the reading follows */
    sim_defaults();
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = 1500;
    t = add_nibble(t, &n, 0x0) + 500;
    t = add_nibble(t, &n, 0x0) + 500;
    t = add_nibble(t, &n, 0x2) + 500;
    t = add_nibble(t, &n, 0x8) + 500;
    t = add_nibble(t, &n, 0xF) + 500;
    t = add_frame(E, &n, t, (6 << 3) | 4, G0, G1, ON);
    sim_run(&S, E, n, t + 1500);
    r = &S.tx[S.ntx - 1];
    CHECK(S.app.cal[CAL_VCOAX] == 33423 && S.app.cal_dirty == 1 && S.app.cal_ch == 0xFF,
          "cal factor %u dirty %u", S.app.cal[CAL_VCOAX], S.app.cal_dirty);
    CHECK(r->pkt[3] == 219 && S.app.vc_mv == 4385, "calibrated VCOAX %u mV (pkt %u)", S.app.vc_mv, r->pkt[3]);
    CHECK(S.app.panel == PANEL_FULL, "calibration frames leave the panel mode alone");

    /* a state frame in the middle drops the sequence; reset nibble sets 1.0 */
    sim_defaults();
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_nibble(1500, &n, 0x3) + 500;               /* adjust I_TOT ... */
    t = add_nibble(t, &n, 0x7) + 500;
    t = add_frame(E, &n, t, (6 << 3) | 4, G0, G1, ON) + 500;   /* ... interrupted */
    t = add_nibble(t, &n, 0x1) + 500;                  /* lone value nibble: header (adjust ch 1) */
    sim_run(&S, E, n, t + 1500);
    CHECK(S.app.cal[CAL_ITOT] == CAL_ONE && S.app.cal_ch == 1, "interrupted sequence dropped");
    S.app.cal[CAL_ILNA] = 30000;
    S.app.cal_ch = 0xFF;
    app_event(&S.app, EV_NONE, &S.dec, 0);
    { dec_t d = S.dec; d.ftype = FT_CONFIG; d.payload = 0x30 | 0x8 | CAL_ILNA;
      app_event(&S.app, EV_FRAME_OK, &d, 0); }
    CHECK(S.app.cal[CAL_ILNA] == CAL_ONE && (S.app.cal_dirty & (1 << CAL_ILNA)), "reset nibble");
}

/* nvlog on a RAM page: writes can only clear bits, like flash */
static void test_nvlog(void)
{
    nv_t nv;
    int i, ok = 1;

    nv_flash_reset();
    nv_load(&nv, 0);
    CHECK(nv.panel == 0 && nv.cal[0] == CAL_ONE && nv.cal[3] == CAL_ONE, "empty page: defaults");
    nv_put_panel(&nv, 2);
    nv_put_cal(&nv, CAL_ITOT, 31000);
    nv_put_cal(&nv, CAL_VCOAX, 33000);
    nv_load(&nv, 0);
    CHECK(nv.panel == 2 && nv.cal[CAL_ITOT] == 31000 && nv.cal[CAL_VCOAX] == 33000, "records read back");
    for (i = 0; i < 1000; i++) {                       /* many changes: page rolls over */
        nv_put_cal(&nv, CAL_ILNA, (uint16_t)(30000 + i));
        nv_put_panel(&nv, (uint8_t)(i % 3));
    }
    nv_load(&nv, 0);
    ok = nv.panel == (999 % 3) && nv.cal[CAL_ILNA] == 30999 && nv.cal[CAL_ITOT] == 31000 &&
         nv.cal[CAL_VCOAX] == 33000 && nv_flash_erases() > 0 && !nv_flash_violations();
    CHECK(ok, "rollover keeps every setting (erases %d, bad writes %d)", nv_flash_erases(),
          nv_flash_violations());
    /* power cut after the value bytes of a cal record, before its header */
    nv_flash_cut_after(2);
    nv_put_cal(&nv, CAL_VSCAP, 12345);
    nv_flash_cut_after(-1);
    nv_load(&nv, 0);
    CHECK(nv.cal[CAL_VSCAP] == CAL_ONE && nv.cal[CAL_ILNA] == 30999, "torn record ignored");
}

static void test_budget(void)
{
    /* worst plausible panel: every sticky, errors, LNA lamps, show mode */
    app_t a;
    uint8_t img[PANEL_BYTES];
    int p, e, worst = 0;
    for (p = 0; p < 64; p++)
        for (e = 0; e <= (int)ERR_DROP; e++) {
            memset(&a, 0, sizeof a);
            a.bank = PL_BANK(p); a.lna_path = 1; a.auto_byp = 1; a.fmn = 1;
            a.i_class = I_HI; a.trip = 1; a.active = 1; a.scap_ok = 1; a.rail_low = 1;
            a.st_drop = a.st_glt = a.st_rst = 1; a.bit_lamp = 1; a.last_bit = 1;
            a.frame_n = 15;
            { int b[16], k; frame_bits((uint8_t)p, b); for (k = 0; k < 15; k++) if (b[k]) a.frame_bits |= 1u << k; }
            a.result = e ? RES_ERR : RES_OK; a.err = (uint8_t)e;
            panel_render(&a, img);
            if (panel_count(img) > worst) worst = panel_count(img);
        }
    printf("  panel worst case outside lamp test: %d lamps\n", worst);
    CHECK(worst <= 24, "LED budget: %d lamps > 24", worst);
}


/* ---- UART telemetry (telem.c) -------------------------------------- */
static int count_lines(const char *tag)
{
    int n = 0;
    const char *p = tlm_buf;
    while (*p) {
        if (strncmp(p, tag, strlen(tag)) == 0)
            n++;
        p = strchr(p, '\n');
        if (!p)
            break;
        p++;
    }
    return n;
}

static void test_telemetry(void)
{
    int n;
    double t;
    const char *f;

    /* no USB host: nothing goes out */
    tlm_reset(0);
    sim_defaults();
    one_frame(0x15, G0, G1, ON);
    CHECK(tlm_len == 0, "telemetry silent without a USB host (%zu bytes)", tlm_len);

    /* USB host attached: boot line, one F line with the payload, measurement lines, all CR LF */
    tlm_reset(1);
    telem_boot(0);
    sim_defaults();
    n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x15, G0, G1, ON);
    sim_run(&S, E, n, t + 2500);
    CHECK(strncmp(tlm_buf, "B " TELEM_VER " host rst=0\r\n", strlen("B " TELEM_VER " host rst=0\r\n")) == 0,
          "boot line: %.24s", tlm_buf);
    CHECK(count_lines("F ") == 1, "one F line per good frame (%d)\n%s", count_lines("F "), tlm_buf);
    f = strstr(tlm_buf, "F ");
    CHECK(f && strstr(f, " p=15 ") != NULL, "F line carries the payload: %.60s", f ? f : "-");
    CHECK(count_lines("M ") >= 2, "measurement lines (%d)", count_lines("M "));
    CHECK(strstr(tlm_buf, "vc=4300 sc=3900 il=100 it=140 s=") != NULL, "M line values: %s", tlm_buf);
    {
        size_t i; int bare = 0;
        for (i = 0; i < tlm_len; i++)
            if (tlm_buf[i] == '\n' && (i == 0 || tlm_buf[i - 1] != '\r'))
                bare++;
        CHECK(bare == 0, "every line ends CR LF (%d bare LF)", bare);
    }

    /* a flipped data bit: the X line names CHK */
    tlm_reset(1);
    sim_defaults(); n = 0; E[n++] = (edge_t){ 0, 1 };
    t = add_frame(E, &n, 400, 0x2A, G0, G1, ON);
    { int i; for (i = 2 + 2 * 4; i < n; i++) E[i].t += 30; }
    sim_run(&S, E, n, t + 600);
    CHECK(count_lines("X ") == 1 && strstr(tlm_buf, "X ") && strstr(strstr(tlm_buf, "X "), " CHK "),
          "X line names the error: %s", tlm_buf);
    tlm_reset(0);
}

int main(void)
{
    printf("Coaxolotl host tests (TICK_HZ=%u)\n", TICK_HZ);
    test_all_payloads();
    test_robustness();
    test_errors();
    test_app();
    test_panel_modes();
    test_beacon();
    test_measure_cal();
    test_nvlog();
    test_budget();
    test_telemetry();
    printf("%s: %d/%d checks passed\n", fails ? "FAILED" : "OK", checks - fails, checks);
    return fails ? 1 : 0;
}
