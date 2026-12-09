# Hardware

> Status: architecture and values of the first boards. Nothing here has been
> built yet. Lines marked **VERIFY** need a datasheet check or a bench
> measurement.
>
> Two layouts exist. The 4-layer board (`hardware/kicad`, branch
> `feat/pcb-layout`) carries the whole RF path below. The 2-layer control
> board (`hardware/kicad_ctrl`, branch `feat/control-2l`) has no RF parts: it
> keeps the bias-T, power, MCU and lamps, and hands the switch controls to a
> later RF board through J6 (see [Control board](#control-board-2-layers-no-rf)).

## Block diagram

```mermaid
flowchart LR
  ANT[Antenna<br/>20 kHz-2 GHz] --> PROT[GDT + limiter<br/>100k bleed]
  PROT --> S1{SPDT<br/>PE42520}
  S1 -- LNA --> PRE[HPF 25 MHz<br/>LPF 2.2 GHz] --> FMN{FM notch<br/>opt.} --> LNA[QPL9547 LNA<br/>65 mA] --> S2{SPDT<br/>PE42520}
  S1 -- bypass --> S2
  S2 --> SW1[PE42582<br/>SP8T] --> F[8 filters<br/>bandplan.json] --> SW2[PE42582<br/>SP8T] --> BT[Bias-T<br/>broadband]
  BT <== RF + DC + OOK ==> COAX[(coax to<br/>RTL-SDR V3)]

  BT -- VCOAX --> BL[680R bleeder<br/>PWR lamp<br/>sense divider]
  BT -- VCOAX --> ID[LM66100<br/>ideal diode] -- VMAIN --> LSW[TPS2553<br/>load switch] --> SH[0.39R + INA180] --> LNA
  ID -- VMAIN --> LEDV[ferrite + 47uF] --> LAMPS[48 lamps]
  ID -- VMAIN --> HOLD[100R/BAT54/330uF<br/>220R/BAT54/0.1F SCAP] --> LDO[MCP1700 3V3]
  LDO --> MCU[EFM8BB21<br/>QFN20]
  MCU --> SR[6x 74HC595] --> LAMPS
  MCU --> SW1 & SW2 & S1 & S2 & FMN & LSW
  MCU -- LED_SER = BEACON 12.25 MHz --> PAD[4k7/51R pad<br/>1k + 100p] -.-> BT
```

## Power tree

```
coax centre ──► broadband choke ──► VCOAX ─┬─ 680 Ω bleeder ── GND           (6.3 mA, sets fall time)
                                           ├─ 3.3 kΩ + PWR LED ── GND        (0.7 mA)
                                           ├─ 11 k / 22 k ── SENSE, VC_ADC   (to MCU, 2.93 V @ 4.4 V)
                                           └─ LM66100 ──► VMAIN ─┬─ TPS2553 (EN, ILIM, FAULT) ─ 0.39 Ω ─ LNA
                                                                 ├─ ferrite ─ 47 µF ─ LED anodes
                                                                 ├─ 100 Ω ─ BAT54 ─┐
                                                                 └─ 220 Ω ─ BAT54 ─ SCAP 0.1 F ─ BAT54 ─┤
                                                                                         VHOLD (330 µF) ┴─ MCP1700-3.3 ─ 3V3
```

Why it is split like this:

* **SENSE sits ahead of every bulk capacitor.** Only the bleeder, the PWR
  lamp and about 100 nF hang on VCOAX, so the falling edge depends on the
  coax and on the capacitance on the RTL-SDR side, not on the LNA or LED
  state. Earlier drafts let the LNA pull the rail down. A tripped LNA would
  then have slowed every falling edge to over 100 ms and broken the link.
* **The ideal diode** (LM66100, about 80 mΩ) stops VMAIN, the lamps and the
  hold-up from back-feeding VCOAX during a gap. Its CE pin must be tied to
  VOUT, not GND. Only then does its comparator block reverse current. With CE
  on GND it would just be an always-on switch. ST is unused and goes to GND.
* **Two hold-up stages are diode-OR'ed.**
  * The 330 µF stage charges in about 30 ms, so the MCU boots fast.
  * The 0.1 F supercap charges slowly (τ ≈ 22 s, ≤ 18 mA). It carries the
    3V3 domain (about 0.6 mA) through a dropout for roughly 4 minutes, and
    the switches keep their state.
  * The HOLD lamp shows the supercap state.
* **The lamps hang on VMAIN, not on the hold-up.** They go dark during gaps
  and dropouts instead of draining the supercap.

### Fall-time budget (VERIFY on the bench)

The decoder accepts up to about 10 ms of delay between the host switching
the bias off and SENSE going low. With only the bleeder, the PWR lamp and
the divider as load, the delay is about 1.1 × R_eff × C_total:

* R_eff is the bleeder in parallel with the PWR lamp and the divider: about
  560 Ω with the 680 Ω bleeder.
* C_total is the bias-T output capacitance on the RTL side, plus the coax
  (about 100 pF/m), plus the 100 nF here.

| C on RTL side | 680 Ω bleeder | 470 Ω bleeder |
|---|---|---|
| 1 µF | 0.6 ms | 0.45 ms |
| 10 µF | 6.2 ms | 4.5 ms |
| 22 µF | 13.5 ms ✗ | 9.9 ms |

Measure it as described in bring-up step 1, and lower the bleeder if you
need to. Every 100 Ω costs about 0.6 mA more.

## Power budget (RTL-SDR V3 bias-T: 4.5 V, about 180 mA)

| Load | Rail | Steady | Peak |
|---|---|---|---|
| LNA (QPL9547, 65 mA default; budget kept at 100 mA) | VMAIN | 65–100 mA | — |
| Lamps (1 mA each) | VMAIN | 8–15 mA typical, 23 mA worst | 48 mA during the lamp test (LNA still off) |
| Bleeder + PWR + divider | VCOAX | 7 mA | |
| 3V3 domain: MCU, INA180, PE42582 ×2, PE42520 ×2 (+2 DNP), 595s | VHOLD | 0.6 mA (Snooze) – 1.5 mA (active) | |
| Hold-up charging | VMAIN | 0 | 40 mA (330 µF, about 0.1 s) + 18 mA (SCAP, decays over about 1 min) |
| **Total** | | **about 120 mA typical, 132 mA worst** | **about 140 mA** right after boot while the SCAP is still charging |

The RTL-SDR Blog V3 itself sags under load: measured 4.06 V at 135 mA
with a short SMA link (2026-11-07), not the 4.5 V it gives unloaded. The
box's DC feed adds L5 0.1 Ω + L6 0.39 Ω + L7 0.47 Ω (control board: plus
the 0.1 Ω coax shunt), about 0.13 V at 135 mA, so VCOAX ≈ 3.9 V with a
short cable. The cable drop is about 50 mΩ/m loop for RG58: at 30 m and
140 mA another 0.2 V, VCOAX ≈ 3.7 V. The LOW lamp lights below 3.6 V;
the SENSE input still reads a logic 1 down to 3.53 V (VIH = 0.7 VDD
through 11 k / 22 k).

On the control board L7 is a 470 µH, 0.47 Ω YJYCOIN YPRH1209-471M (still
5 kΩ at 160 m) and L5 a Murata LQW18CNR10K0ZD (0.1 Ω, SRF ≥ 1.26 GHz).
The RF board still has the 1 mH SRR1260 (1.7 Ω) and the LQW18AN (0.68 Ω);
swap them at its next layout.
**VERIFY** that the QPL9547 still meets its gain and OIP3 at about 4.2 V
(it is specified for 3.3–5 V).

## MCU: EFM8BB21F16G-C-QFN20

The EFM8BB2 replaces the BB1 in the original sketch. The BB2 has a
**Snooze** mode (about 26 µA) with the high-frequency oscillator stopped. It
wakes on a port-match edge or a Timer 4 event, and Timer 4 runs from the
80 kHz LFOSC. While the box sits on a band, no MCU clock runs at all, so
there are no MCU spurs in the receiver. The BB1 can only Idle with a running
clock (Stop exits only through reset).

The QSOP24 package is end of life (Silicon Labs PCN 2402211513, last order
2024-08-27); its successor is the QFN20 (3 × 3 mm, 16 port pins). All 16 are
used: the old TP_TX test point is gone and FMN shares P2.0 with the C2 debug
data line through R30 (1 kΩ), so the debugger can override it.

| Pin | Port | Net | Dir | Note |
|---|---|---|---|---|
| 2 | P0.0 | SENSE | in | VCOAX divider; port-match wake on both edges |
| 1 | P0.1 | VC_ADC | ana | same divider node |
| 20 | P0.2 | SCAP_ADC | ana | 1 M / 1 M + 100 nF |
| 19 | P0.3 | ILNA_ADC | ana | INA180A2 out (19.5 mV/mA) |
| 18 | P0.4 | LED_OE_N | out | 10 k pull-up: lamps dark until the first write |
| 17 | P0.5 | FAULT_N | in | TPS2553 FAULT, 100 k pull-up to 3V3, port-match wake |
| 16 | P0.6 | LNA_EN | out | 10 k pull-down: LNA off during reset |
| 15 | P0.7 | LNA_PATH | out | input SPDT U6; 1 = through LNA; 10 k pull-down = bypass. hal_rf() switches it together with LNA_PATH_OUT (P1.3) |
| 14, 13, 11 | P1.0–P1.2 | SW_V1..V3 | out | both PE42582 in parallel; 10 k pull-downs = branch 0 (THRU) |
| 10 | P1.3 | LNA_PATH_OUT | out | output SPDT U7 (its own line, same polarity as LNA_PATH); 10 k pull-down = bypass |
| 9 | P1.4 | LED_SER | out | 595 chain data; also BEACON: PCA CEX0 clock into the coax tap during a reply (the 595s ignore SER without SCK), low when idle |
| 8 | P1.5 | LED_SCK | out | |
| 7 | P1.6 | LED_RCK | out | |
| 6 | P2.0 / C2D | FMN | out | FM-notch SPDTs (DNP option); through R30 1 k; 10 k pull-down |
| 5 | RSTb / C2CK | RST_N | | 10 k pull-up, C2 clock |
| 3, 12, EP | GND | | | |
| 4 | VDD | +3V3 | | |

During reset and boot the pull-downs give a safe state: THRU, bypass, LNA
unpowered, lamps off. The box then behaves like a plain cable until the
firmware runs.

## MCU for the next revision: EFM8BB52F32G-C-QFN32

The QFN20 has no spare pin left, and the EFM8BB2 family is ageing (QSOP
end of life, BB3 end of life). The next board moves to the EFM8BB52F32G-C-QFN32
(newest EFM8, same 8051 core and SDCC toolchain):

* 32 kB flash (30 kB code in 2 kB pages), 2304 B RAM, 29 GPIO, 1.8–5.5 V,
  5 × 5 mm QFN32.
* Snooze about 10 µA with the LFOSC running (80 kHz ±3 %), woken by a Timer 4
  event or a port match. Same scheme as on the BB2.
* 12-bit ADC (the BB2 has 10). The firmware uses the precision reference,
  2.4 V (±1.4 %) on the VREF pin (P0.0, 100 nF), switched on only while
  measuring, at gain 0.5: 4.8 V full scale, independent of VDD.
* Factory UART bootloader on P0.4/P0.5, entered when P3.7/C2D is low at reset
  (AN945). Buy revision C: its only open erratum (BL_E201) concerns the
  20-pin packages; the Snooze/prefetch, ADC-mux and clock-switch errata are
  fixed since revision B.

`make -C firmware MCU=bb52` builds it (`hal_efm8bb52.c`,
`include/efm8bb52_sfr.h`; register details from the EFM8BB52 Reference
Manual rev 0.3). The control board (`hardware/kicad_ctrl`) uses it and it is
the default build; the 4-layer RF board is still routed for the QFN20 and
needs `make MCU=bb21`.

The control board netlist was checked against the firmware (2026-11-06): all
33 MCU pins, the 595 chain U14→U19 with every one of the 48 lamps in the row
and column `hal_panel()` drives (cathodes to the 595s), the pull-ups and
pull-downs, both dividers and the beacon tap R31–R33/C47 to J3.
Without an RF board on J6 the LNA supply has no load, so the box reports
about 0 mA and lights I-LO; that is expected.

JLC part: EFM8BB52F32**I**-C-QFN32 (C3225443, −40…125 °C, same die and
pinout). The G grade (C6033318) had 1 in stock on 2026-11-02, the I grade 13.

| Pin | Port | Net | Dir | Note |
|---|---|---|---|---|
| 1 | P0.0 | VREF | ana | precision reference 2.4 V, C50 100 nF |
| 32 | P0.1 | FAULT_N | in | TPS2553 FAULT, 100 k pull-up, port-match wake |
| 31 | P0.2 | SENSE | in + ana | VCOAX divider: port-match wake on both edges and ADC0.0 at once (PRTDRV.COEX); C2 10 nF |
| 30 | P0.3 | SCAP_ADC | ana | 1 M / 1 M + 100 nF (ADC0.1) |
| 29 | P0.4 | TP_TX | out | UART0 TX: TP7, → R40 4k7 → CH340C RXD (bootloader, telemetry) |
| 28 | P0.5 | TP_RX | in | UART0 RX: TP8, ← R39 4k7 ← CH340C TXD |
| 27 | P0.6 | LNA_EN | out | 10 k pull-down: LNA off during reset |
| 26 | P0.7 | LNA_PATH | out | input SPDT U6; 10 k pull-down = bypass |
| 25, 24, 23 | P1.0–P1.2 | SW_V1..V3 | out | both PE42582; 10 k pull-downs = THRU |
| 22 | P1.3 | LNA_PATH_OUT | out | output SPDT U7; 10 k pull-down = bypass |
| 21 | P1.4 | FMN | out | FM notch SPDTs (DNP option); 10 k pull-down |
| 20 | P1.5 | USB_DET | in | VBUS 47 k / 68 k (2.96 V with USB plugged): the UART only transmits when high |
| 19 | P1.6 | — | out | spare, driven low; keeps distance to the beacon |
| 18 | P1.7 | BEACON | out | PCA CEX0 into the coax tap during a reply, low otherwise |
| 17–14 | P2.0–P2.3 | LED_SER, LED_SCK, LED_RCK, LED_OE_N | out | lamp chain; 10 k pull-up on OE_N |
| 13 | P2.4 | ILNA_ADC | ana | INA180A2 out (ADC0.13; not a crossbar pin) |
| 12 | P2.5 | ITOT_ADC | ana | INA180A3 on the coax shunt R35, through R36 1 k / C48 100 nF (ADC0.14) |
| 11 | P2.6 | — | out | spare, driven low |
| 10–6 | P3.0–P3.4 | — | out | spare, driven low |
| 5 | P3.7 / C2D | C2D | | debug; 10 k pull-up so the bootloader is not entered by accident |
| 4 | RSTb / C2CK | RST_N | | 10 k pull-up, C2 clock |
| 3 | VDD | +3V3 | | 1 µF + 100 nF at the pin (AN203) |
| 2 | N/C | | | |
| EP | GND | | | the only ground pin: solder it, with vias |

With its own BEACON pin, the panel's shift bursts no longer reach the coax
tap.

### Coax current and accuracy (control board)

The RTL-SDR V3 bias-T limits at roughly 180–200 mA. What matters is the
whole box, not only the LNA, so the control board measures both:

* **I_TOT:** R35 0.1 Ω (1 %, 1206) between the coax DC feed (L7) and VCOAX,
  before every load: bleeder, PWR lamp, sense divider, the ideal diode and
  everything behind it (LNA, lamps, hold-up charging). U20 INA180A3
  (100 V/V) gives 10 mV/mA, up to about 320 mA, with 20 mV of drop at
  200 mA. At ≥ 170 mA the box sets BUDGET and lights LOW.
* **I_LNA:** R7 0.39 Ω / U3 INA180A2 as before, for the LNA's own health
  window and trip.
* Both shunts are Kelvin-connected. The INA180 sits right next to its shunt,
  with IN+/IN− over the shunt pads, and two short stubs run into the pads.
  The load current never flows in a sense lead. `hardware/twin/twin_analog.py`
  checks this by cutting the shunt pads out of the copper: the sense pin must
  then lose contact with the load side.

Uncalibrated, a reading is good to about ±2–3 %: the reference ±1.4 %, the
1 % resistors and the INA180 gain error. One calibration against a meter per
channel (`coaxolotl.py cal`, the GUI, `docs/protocol.md`) takes that down to
the reporting step (20 mV, 1 mA, 2 mA). The factors live in the flash
settings page, next to the panel mode.

## RF notes

* **Switches.**
  * 2× PE42582 SP8T (9 kHz–8 GHz, absorptive, QFN-24 4×4 mm). LS (pin 1,
    internal 1 MΩ pull-up) is tied to GND, and so is V4 (V4 = 1 would turn
    all ports off). With LS = 0 the V3 V2 V1 code per RF port is
    RF1 000, RF2 100, RF3 010, RF4 110, RF5 001, RF6 101, RF7 011, RF8 111,
    so it is not binary.
  * Branch Fk is wired to RF(k+1) on both switches. `port` in
    `bandplan.json` is that RF port index (0 = RF1), and
    `tools/gen_bandplan.py` turns it into the switch code. Routing order and
    the truth table live in data, not in code.
  * VSS_EXT goes to GND, which selects the internal negative-voltage
    generator. If its spur shows up on the waterfall, feed −3.3 V on VSS_EXT
    (bypass mode).
  * RF ports sit at 0 V DC, so no DC blocks are needed around the switches.
* **LNA bypass.** 2× PE42520 SPDT (9 kHz–13 GHz, 2.3–5.5 V, QFN-16
  3×3 mm, C500478). CTRL = 0 selects bypass, CTRL = 1 the LNA branch, on
  both switches. U6 (input, LNA_PATH) has LS = VDD: CTRL = 0 → RF1. U7
  (output, LNA_PATH_OUT) has LS = GND (CTRL = 0 → RF2), so its RF ports swap
  and the board needs no crossing; the schematic draws it as `PE42520R`.
* **LNA: Qorvo QPL9547** (0.1–6 GHz, NF 0.3 dB and OIP3 about +39 dBm at
  1.9 GHz, 3.3–5 V, DFN-8 2×2 mm). The stage copies one stage of the SWL434
  (Spacewalker LNA, 434 MHz):
  * VBIAS through 3.32 kΩ (R25) from LNA_VCC, with 100 pF at the VCC end;
  * VDD into RF_OUT through 560 nH (L4), 100 pF to GND, then a ferrite bead
    (FB2) and another 100 pF;
  * SHDN and the NC pins 4, 5 and 8 go to GND, pin 3 stays open.
  * The DC blocks are 1 nF C0G instead of the SWL434's 100 pF, because the
    branch has to work from 25 MHz (100 pF is 64 Ω there).
  * **VERIFY** the 25–100 MHz gain and match: the part is specified from
    100 MHz, and 560 nH is only about 90 Ω at 25 MHz.
* **The preselector sits only in the LNA branch.** It is an HPF at 25 MHz
  (5–7th order LC) plus an LTCC LPF at about 2.2 GHz, so the HF/LF branches
  stay untouched. Branches F1–F4 force bypass and light **AUTO**. Below
  30 MHz the external noise is far above the RTL noise figure, and an LNA
  there only adds IMD.
* **The FM notch is a population option.** It is a PE42520 pair (U9, U10) around an
  88–108 MHz LC notch (56 nH ‖ 47 pF, f0 ≈ 98 MHz) inside the LNA branch, and it is used only by branches
  with `fm_notch` (F6 by default). Fit 0 Ω links first and populate it only
  if you measure FM-driven IMD.
* **Bias-T in the box.** It must pass DC and 20 kHz–2 GHz. A starting point:
  * series choke chain 1 mH (≥ 200 mA) → 10 µH → 100 nH, with 220 Ω across
    the 10 µH to damp resonances
  * DC block 2.2 µF ‖ 1 nF ‖ 22 pF
  * **VERIFY** S21 with a VNA.
  * The RTL-SDR V3's own bias-T choke and its ~500 kHz direct-sampling floor
    limit the LF branch anyway, so F1 is mostly a demo with a V3.
* **Protection.** At the antenna: 90 V GDT, a low-C limiter diode pair, and
  100 kΩ to ground. Use a resistor here, not a choke: 1 mH would shunt 20 kHz.
  On VCOAX: a 5 V TVS. **VERIFY** that its clamp voltage stays below the
  LM66100 / TPS2553 absolute maximum ratings. If not, add 1 Ω plus a 5.6 V
  zener.

## Back-channel injection

The reply (docs/protocol.md) is a 3.3 Vpp, 12.25 MHz square wave, keyed on
and off. The QFN20 has no free pin, so it comes out on P1.4 (LED_SER): the
crossbar puts PCA CEX0 there for 0.8 s, and the 74HC595s ignore SER while
SCK and RCK stay still. It is coupled onto the RF line on the coax side of SW2,
after the filter bank, so the dongle hears it whatever branch is selected:

```
P1.4 LED_SER ── R_BCN1 4k7 ──┬── R_BCN3 1k ── C_BCN 100p C0G ── BCN_RF → SW2 common / bias-T RF port
                          R_BCN2 51
                         GND
```

* The 3rd harmonic at 36.75 MHz is 0.70 V peak at the pin. The pad gives
  7.5 mV, and 1 kΩ into the 25 Ω of the line (RTL-SDR ‖ switch port) about
  0.18 mV, i.e. **about −65 dBm**. That is 40 dB above the noise in a 2 kHz
  bin and far below the dongle's overload point. Raise R_BCN1 for less, lower it
  for more. **VERIFY** the level on the bench.
* The 1 kΩ keeps the tap from loading the RF line: < 0.25 dB at 2 GHz,
  also with the parasitic capacitance of an 0603.
* LED_SER idles low (hal_panel ends with SER = 0) and the crossbar releases
  it between replies, so no DC sits on the pad.
* The tap also sees the panel's shift bursts (48 bits at about 3 MHz, 0.5 ms,
  only when a lamp changes). In idle, and in quiet or panel-off mode, nothing
  shifts. If those bursts show up on the waterfall during frames, lower the
  tap level or give the beacon its own pin in the next revision.
* C_BCN blocks the 1.65 V average during a reply; the PE42582 ports
  must stay at 0 V DC.
* What leaks back out of the antenna is the reverse isolation of SW2, the
  filter and the LNA or bypass switch below −65 dBm, for 0.7 s per command.
* Keep the BEACON trace short and away from the LNA input.

## Lamp driver

* 6× 74HC595 (TSSOP-16) powered from 3V3, with the outputs sinking.
* LED anodes go through 2.2 kΩ to VMAIN (via a ferrite and 47 µF). Use
  4-way resistor arrays (12 of them; JLC part 4D03WGJ0222T5E, C12001).
* Use 2 V LEDs only (amber, yellow, green, red). Blue and white need too
  much headroom at about 4.2 V.
* When a 595 output is high (3.3 V) the LED sees at most 1.2 V, so it stays
  off. During a gap VMAIN drops to 0 V and the LEDs see −3.3 V reverse,
  which is within their 5 V rating.
* The panel is written only when something changes. Updates are bit-banged
  at 3 MHz and take about 0.5 ms.

## Control board (2 layers, no RF)

`hardware/kicad_ctrl`, generated from the same `build.py` with
`COAX_VARIANT=ctrl` (`pcb_build_ctrl.py`, `route.py`). 100 × 70 mm, two
layers, every part on top.

* MCU: EFM8BB52F32I-C-QFN32 (U5, pin map above), with R34 (10 k C2D
  pull-up, keeps the factory bootloader out) and TP7/TP8 (UART0 TX/RX).
* USB debug / flash port J8 (USB-C on the left edge), see below.
* Back-channel tap at J3: BEACON (P1.7) → R31 4k7 / R32 51 Ω pad next to
  the MCU, → R33 1 kΩ → C47 100 pF C0G at the J3 centre pin. Firmware and
  docs name them R_BCN1–3 and C_BCN.
* Kept: bias-T (L5–L7, R24) and the RTL-SDR SMA J3 (BWSMA-KE-P001 air launch)
  on the right edge, the whole power tree, the MCU, the lamp strip and its
  snap-off tab.
* Dropped: antenna SMA, protection, both SPDTs, LNA, preselector, FM notch,
  both PE42582 and the eight filters.
* **J6**, a 1×10 plated hole row (2.54 mm, not fitted), takes the RF switch
  controls to a later RF board. The pull-downs stay on this board, so every
  line is in its safe state with nothing plugged in.

| J6 pin | Net | |
|---|---|---|
| 1 | +3V3 | switch supply |
| 2 | LNA_VCC | after TPS2553 and the 0.39 Ω shunt |
| 3–5 | SW_V1..V3 | SP8T code, 10 k pull-downs |
| 6 | LNA_PATH | input SPDT, 10 k pull-down |
| 7 | LNA_PATH_OUT | output SPDT, 10 k pull-down |
| 8 | FMN | FM notch, 10 k pull-down |
| 9, 10 | GND | |

**RF passthrough (J7, U.FL).** A U.FL jack (Hirose U.FL-R-SMT-1, C88373)
sits about 7 mm in from the SMA (the line runs along the J3 axis, then turns up through C51). An external RF switch filter
bank can be inserted into the RTL-SDR's RF path this way: its output goes to J7,
and the signal leaves through J3 to the RTL-SDR.
- C51, a 100 nF DC block, keeps the coax bias off the bank. Shunt parts there
  (HPF inductors, switch ports) would otherwise short the bias-T. Its reactance
  is 12 Ω at 136 kHz (about 0.1 dB of loss) and about 5 Ω of ESL at 1.7 GHz.
- The DC feed L5 and the beacon cap C47 tap the line on the J3 side of C51.
- The line is a 50 Ω grounded CPWG: 1.4 mm wide, with a 0.3 mm gap to the GND
  pour. B.Cu under it is solid GND, and a GND via fence runs either side.
- With nothing on J7, the line is a 10 mm open stub, which is negligible up
  to 1.8 GHz.
- **VERIFY** S21 and S11 between J3 and J7 with a VNA and a U.FL pigtail.

**USB debug / flash port (J8).** A USB-C receptacle (HRO TYPE-C-31-M-12)
on the left edge carries a CH340C USB-UART to the MCU's UART0. It is built so
the bias-T supply and its current reading stay untouched while you watch the
box:

- The CH340C (U21) runs from its own MCP1700 (U22, `3V3_USB`) fed by VBUS,
  never from the board's 3V3. Unplugged, it is dead and draws nothing.
- R39/R40 (4k7) sit in TXD/RXD, so neither side can back-feed the other
  through the I/O clamp diodes.
- The firmware keeps P0.4 low and the UART off unless USB_DET (P1.5, VBUS
  47 k / 68 k) is high, so the TX line never feeds an unpowered CH340C.
- VBUS reaches the box only through the **JP1** jumper (2.54 mm header, hand
  fitted) and D6 (B5819W) into VMAIN, after the LM66100 ideal diode: it can
  never get into VCOAX or the coax. **JP1 open** (normal): the box runs from
  the bias-T, USB is data only. **JP1 fitted**: the box runs from USB with no
  RTL-SDR at all (I_TOT then reads 0, the LNA still gets about 4.6 V).
- The coax shunt R35 is in the centre conductor (high side), so the USB
  ground does not change I_TOT. The ground loop PC → RTL-SDR → coax shield →
  box → USB → PC is closed, though: harmless at DC, but if HF noise from the
  PC shows up, use a USB isolator (ADuM3160/4160) in front of J8.
- Q1/Q2 (MMBT3904, 10 k bases) are the usual DTR/RTS auto-boot pair: RTS#
  pulls RSTb, DTR# pulls C2D, so `host/coax_uart.py --boot` (or `efm8load.py`)
  can enter the factory bootloader without touching the board.
- CC1/CC2 have 5.1 k Rd, so a C-to-C cable works; USBLC6-2SC6 (U23) on D+/D−.

Telemetry is 38400 Bd 8N1, one ASCII line per event (`firmware/src/telem.h`):
`F` decoded frames, `X` errors, `D` bias dropouts, `M` measurements, `T`
trips. `host/coax_uart.py PORT` prints them decoded.

The board is checked by the digital twin in `hardware/twin` (README there):
pad → net against the data sheets, the lamp map, the analog set-points against
the firmware constants, mechanics and the JLC DFM rules. Design rules come from
the JLC 2-layer 1 oz capability file (srouter `fab/`). The board is routed with
the srouter B line (`-style oct`, via cost 5000).

## Open items

1. QPL9547 VDD feed: 18 nH at the pin + 560 nH (VERIFY S21 above 1 GHz); filter LC networks F1–F7 (simulated in openEMS, branch `feat/filter-sim`; F7 retuned).
2. TPS2553 ILIM resistor. Allowed range 15–232 kΩ, and ILIM tied to IN gives
   75 mA typical, which is too low. R5 = 150 kΩ is a placeholder: read IOS(min)
   > 130 mA off Eq. 1 / Fig. 22 in the PDF. FAULT deglitch is 8 ms.
3. Supercap ESR (coin cells are 30–100 Ω). This is fine at about 1 mA.
4. The bias discharge time with your V3 and coax (fall-time budget above).
5. The EFM8BB2 register fields marked VERIFY in `firmware/include/efm8bb2_sfr.h`.
   `docs/bringup.md` has a test for each.
6. Back-channel tap: on the control board as R31–R33 / C47 from BEACON
   (P1.7) to the J3 centre pin. On the 4-layer RF board (QFN20, from
   LED_SER P1.4 to SW2 common) it is **not in the schematic or the PCB yet**.
   Verify the beacon level and harmonic content at the coax connector.
