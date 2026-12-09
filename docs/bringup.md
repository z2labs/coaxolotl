# Bring-up checklist

Work through these in order. Each step proves one assumption, so a failure
points to one thing.

## 0. Power only (MCU not programmed)

* Feed the coax from the V3 with the bias-T on, and put a current probe in
  the line.
  * The peak should stay below 160 mA.
  * VCOAX should read about 4.2–4.4 V, and 3V3 should read 3.30 V.
  * PWR lights.
* The supercap reaches 3.6 V in about 50 s.

## 1. Falling-edge time (sets the bleeder)

1. Scope P0.0 (SENSE).
2. Toggle the bias: `rtl_biast -b 0`, then `rtl_biast -b 1`.
3. Measure the time from the USB command to SENSE < 1 V. It must be under
   about 8 ms.
4. If it is slower, lower `R_BLEED` (680 → 470 → 330 Ω). See the table in
   `hardware.md`.
5. The rising edge is fast because the bias-T drives it.

## 2. First light: classic-register build

```
make -C firmware clean && make -C firmware SNOOZE=0
commander flash firmware/build/coaxolotl.hex --device EFM8BB52F32I    # MCU=bb21: EFM8BB21F16G
```

This build uses only Timer2, Idle mode and port match. It has no Snooze and
no Timer 4.

* Expected: all 48 lamps for 0.7 s → chaser → THRU and BYP light, the LNA
  powers on, and I-OK lights. HOLD blinks until the supercap is charged.
* No lamps at all: check the 595 chain order, OE_N and the LED polarity. The
  outputs **sink**.

## 3. Link

```
python3 host/coaxolotl.py send --bank 6 --lna --backend rtl_biast
```

* You should see the FRAME row fill bit by bit, and the 0/1 lamps flicker.
  Then OK lights, the bank lamp walks to 2m/AIR, and LNA and FMN light.
* Put a logic analyzer on P1.0–P1.3 and P0.7 (on the control board: J6
  pins 3–7). Check the PE42582 / PE42520 truth tables against the routing. If the branch order is wrong, edit the
  `port` fields in `bandplan.json` (RF port index, 0 = RF1) and run
  `make -C firmware bandplan`.
* For bad timing, the tool prints its own latency and jitter.

## 3b. Back-channel

```
python3 host/coaxolotl.py send --bank 6 --lna --listen
```

* Scope BEACON (P1.7 on the EFM8BB52, P1.4 / LED_SER on the EFM8BB21): 300 ms after the last gap you should see 0.8 s of
  bursts of a 12.25 MHz square wave, 5 ms per chip. It is low otherwise.
* The tool prints the reply, for example
  `ACK seq=1 F6 LNA+FMN  Vcoax=4.28 V  I_lna=101 mA  Vscap=3.92 V  flags=HOLD`,
  plus the frequency it heard (HFOSC0 error) and the on/off ratio. Expect
  about 30–40 dB.
* No reply but a scope trace: check R_BCN1–3 / C_BCN and the BCN_RF connection.
  Record the band with
  `rtl_sdr -f 36.75e6 -s 2.4e6 -n 4e6 cap.cu8` while you send a frame from
  another dongle or with `--backend rtl_biast`, then run
  `python3 host/coaxolotl.py decode cap.cu8`.
* No scope trace: the PCA, CLKSEL or crossbar setup is wrong (the VERIFY
  items in `efm8bb2_sfr.h`). A trace at 1.53 MHz instead of 12.25 MHz means
  SYSCLK stayed at 3 MHz (CLKSEL).
* `make -C firmware BEACON=0` builds the firmware without replies.

## 4. Health monitoring

* Compare the I-OK window against a DMM in series with the LNA. Trim
  `I_UV_PER_MA` in `config.h` if needed.
* Trip test: load the LNA rail with about 22 Ω. TPS2553 limits the current
  and raises FAULT → TRIP lights, and the box drops to BYP. Then send
  `--clr` → the LNA comes back.
* Lower the bias (long cable or a lab supply): below 3.6 V, LOW lights.

### Lamp as a dummy LNA (control board)

Without an RF board, put a small filament lamp on LNA_VCC: J6 pin 2 to pin 9
or 10 (GND). Solder a 2.54 mm pitch screw terminal block into J6 (10 poles,
or 2-pole blocks side by side); the board needs no change. The lamp sees
about 4.15 V (VMAIN minus the TPS2553 and the 0.39 Ω shunt), and draws
roughly I_rated × (4.15 V / V_rated)^0.55:

| Lamp | Draws at 4.15 V | Box shows |
|---|---|---|
| 5 V 60 mA | ~55 mA | I-LO |
| 5 V 100 mA, 6 V 100 mA | ~90 / ~80 mA | I-OK |
| 4.5 V 300 mA (torch bulb) | over the limit | TPS2553 limits, TRIP after the soft start, the lamp goes dark; Clear brings it back |

* A cold filament takes about 10× its hot current. The TPS2553 holds it at
  its limit (R5) while it warms up, and the firmware ignores FAULT and
  over-current samples for 500 ms after the LNA supply comes on
  (`T_LNA_SOFT`). A lamp that is still over the limit after that trips.
* Keep the lamp ≤ 100 mA: the bias-T budget is about 180 mA in total.
* The LNA supply is on whenever the box runs and is not tripped; the LNA
  checkbox only moves the RF switches. So the lamp lights after the boot
  show and goes dark on TRIP.

## 5. Snooze build (the real one)

```
make -C firmware clean && make -C firmware          # CFG_SNOOZE=1
```

Three register guesses are checked here (see `include/efm8bb2_sfr.h`):

| Symptom | Wrong guess | Fix |
|---|---|---|
| Every frame fails with SYNC or TMO, or none decode | Timer 4 is not ticking at 10 kHz (`TMR4CN0_T4XCLK_LFO`, `LFO0CN`) | Check the T4XCLK code for LFOSC0/8 in the RM |
| RUN never goes dark in idle | `PCON1_SNOOZE` is the wrong bit | Check the PCON1 layout |
| RST lights after about 15 s of idle | Snooze does not wake on the Timer 4 wrap, so the watchdog bites | Enable the Timer 4 interrupt (EIE2) with an empty ISR at the BB2 Timer 4 vector |

When it works:
* In idle, RUN is dark with a 50 ms blip about every 6.5 s (show mode). With
  `--quiet` it stays dark.
* The 3V3 current is about 0.5–0.7 mA, mostly the INA180 and the two
  PE42582.
* Spur check: watch the HF waterfall. The 3.0625 MHz SYSCLK comb
  (3.06 / 6.13 / 9.19 … MHz) must appear only while RUN is lit.

## 6. Ride-through

* Pull the coax for 10 s. The lamps go dark.
* Plug it back. The previous bank and LNA state are still active, and DROP
  lights. A `--clr` frame clears it.
* With the supercap removed, the same test causes a power-on reset, and the
  box comes back in THRU and bypass.

## EFM8BB52 (control board)

```
make -C firmware clean && make -C firmware SNOOZE=0   # bring-up (MCU=bb52 is the default)
make -C firmware clean && make -C firmware            # Snooze
```

The register values come from the Reference Manual, so the BB2 VERIFY table
in step 5 does not apply. What to look at instead:

* RUN goes dark in idle and blips every 6.5 s: Snooze and the Timer 4 wake
  (interrupt-driven on this part) work.
* VREF (P0.0, C50) shows 2.4 V while the box measures (a short pulse every
  second when awake), 0 V otherwise.
* VCOAX, I_TOT, I_LNA and VSCAP read within about ±3 % without trimming.
  Check each against a meter, then calibrate (`docs/host.md`). Cross-check:
  I_TOT ≈ I_LNA + lamps (~1 mA each) + 7 mA (bleeder, PWR, divider) + the
  3V3 domain; right after boot add the hold-up charging current.
* BUDGET: load J6 pin 2 until I_TOT passes 170 mA: LOW lights and the
  reply carries BUDGET; it clears below 160 mA.
* Programming: C2 on J1 as before, or the factory UART bootloader over the
  USB port J8: `python host/coax_uart.py PORT --boot` (DTR/RTS pull C2D low
  through a reset), then `efm8load.py` at 115200 Bd (AN945). Erase the
  security page and lock the flash for a finished box.

### USB debug port (J8)

1. JP1 open, box on the bias-T. Note I_TOT, plug USB in: the PC sees a CH340
   and I_TOT must not move (±1 mA). `B` then `M` lines appear about once per
   second: `python host/coax_uart.py PORT`.
2. Send a few commands from the host: every frame shows as `F` (or `X` with
   the reason), and `D` marks each bias gap the decoder saw.
3. Unplug USB: no change on the box (TX stays low, the CH340C is unpowered).
4. RTL-SDR off, JP1 fitted, USB in: the box boots from USB (the PWR lamp
   stays dark, VCOAX ≈ 0, LNA_VCC ≈ 4.6 V). Remove JP1 again before relying
   on the current readings.
5. `--reset` pulses RSTb only; the box must come back running, not in the
   bootloader.

## Panel modes and the flash log

* Send `coaxolotl.py panel bands`, then `panel off`, then power-cycle the
  bias. The box must come back in the stored mode (PWR lamp only for off).
* **VERIFY** the flash write path in `hal_efm8bb2.c` (PSCTL/FLKEY
  addresses, VDD monitor as reset source) with a debugger: the byte at
  0x3C00 must read 0x51, then 0x52 at 0x3C01 after the two commands.
* `panel full` brings everything back.

