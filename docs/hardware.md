# Google Home (2016, Gen 1) Top Daughterboard (`650-00987-01`) — Hardware Reverse-Engineering & Bring-Up Guide

> **Disclaimer:** Independent, clean-room hardware reverse-engineering and interoperability documentation for lawfully owned hardware. Not affiliated with, endorsed by, or derived from proprietary schematics or firmware of Google LLC.

*Board marking:* `650-00987-01` *(silkscreen `"A2"` also visible)*

---

## 1. Board Architecture & Identified Components
* **Top Daughterboard (`650-00987-01`):** Mates to the parent mainboard (`650-00988-01`) via top FFC / fine-pitch board-to-board connector `J1`. Disconnecting `J1` isolates the top board from the mainboard SoC and removes the mainboard-side I2C pull-up resistors and `INTREQ` pull-up.
* **LED Drivers (`U8`, `U9`):** Dual 38-pin HTSSOP NXP `PCA9956BTW` 24-channel constant-current LED sink drivers (`48` total channels; `36` used for `D1–D12`, `12` unused).
  * **7-bit I2C Addresses:** `0x15` (drives `D3–D8`) and `0x17` (drives `D1–D2`, `D9–D12`). *(Which physical IC package is `U8` vs. `U9` can be verified via continuity from `U8` Pin 6 `LED0` to `D8` Red vs. `D2` Red.)*
  * **Other Bus Addresses Seen on Daughterboard:**
    * `0x70`: LED All-Call address (power-up default `E0h`).
    * `0x77`: LED Sub-Call 1 address (power-up default `EEh`).
    * `0x12`: Capacitive touch & ambient light controller I2C slave interface implemented on `U1` (`ATSAMD21G18A`). Exposes a 256-byte register space (`0x00–0xFF` all ACK). Boots into a dormant/uninitialized state (`0x00 = 0x12`, `0x0B = 0x83`, all other registers `0x00`) until woken by writing `0x08` to register `0x0B`.
  * **Mainboard-Side I2C Devices Observed During Bus Sniffing (Not on Daughterboard):**
    * `0x19`: Polled at boot (register `0x24` $\rightarrow$ `0x11`).
    * `0x6C`: Event-driven mainboard peripheral (reads registers `0x01`, `0x04`, `0x08`; writes `0x08 = 0x00` and `0x01 = 0xFC`).
* **Onboard Microcontroller (`U1`):** Microchip/Atmel **`ATSAMD21G18A`** (48-pin QFN Cortex-M0+). Directly interfaces with the circular capacitive touch electrodes etched onto the front face of the PCB (via series resistors `R64–R73`), digitizes the ambient light sensor (`ALS`), manages the `0x12` I2C slave interface, and controls the `PCA9956BTW` `RESET`/`OE` lines.
* **Audio Sensors (`U4`, `U5`):** Dual InvenSense `INMP621` bottom-port PDM MEMS microphones sharing `PDM_CLK1` (`TP5`) and `PDM_D00` (`TP6`) in stereo-multiplexed configuration. When viewed upright from the component side (QR code center, `U1` bottom-left), `U5` is at top-left and `U4` is at the bottom.
* **Secondary / Supporting Components:**
  * `U3`: Local `5.0V` $\rightarrow$ `3.3V` step-down/LDO regulator circuit near `U1` (accompanied by inductor and `C49`/`C53`/`C92`, `R79`), generating the local `3.3V` domain from `PWR_5P0`.
  * `L7`: Ferrite bead / inductor adjacent to `TP20` (`VDDANA`) filtering the analog supply to `U1`.
  * `D13–D20`: Tiny two-pad components around the board rim and microphone acoustic ports (`D13`/`D14` near `U4`, `D15–D20` around the perimeter); likely ESD protection diodes, not driven by `U8`/`U9`.
  * `ALS`: Ambient light sensor routed to `TP1` (`ALS_OUT`) and digitized internally by `U1` (`ATSAMD21G18A`), reported over I2C `0x12` in registers `0x08:0x09`.

---

## 2. Dual-Rail Power Architecture (Verified)
The daughterboard uses **two independent power domains** that must both be supplied for full standalone operation:

1. **`PWR_5P0` (`TP17`, `5.0V` Input):**
   * Feeds the common anodes of RGB LEDs `D1–D12` (`~1 mA` idle when LEDs are off).
   * Powers an onboard `5.0V` $\rightarrow$ `3.3V` regulator (likely `U3`) that generates the local `3.3V` rail (`TP14`/`TP20` `VDDANA`, `TP15`, `TP16`) for `U1` (`ATSAMD21G18A`), the `U4`/`U5` PDM microphones, capacitive touch sensing, and the ambient light sensor.
2. **`PWR_3P3` (`TP12`, `3.3V` Host Input):**
   * Host-side `3.3V` reference/logic supply input (`~10 mA` idle; reads `~0.5V` when left floating with `5.0V` alone).
   * Powers the two `PCA9956BTW` LED drivers (`U8`/`U9` Pin 38 `VDD`) and host-side pull-up domains (`PER_EN` on `TP11`).
3. **Power-Sequencing & Bus-Clamping Rule:**
   * Always apply `5.0V` (`TP17`) **first or simultaneously** with `3.3V` (`TP12`).
   * If `3.3V` is applied while `5.0V` is off, the unpowered `ATSAMD21G18A`'s I2C ESD protection diodes clamp `SDA`/`SCL` low, causing the entire I2C bus (`0x12`, `0x15`, `0x17`) to disappear (`PCA9956B` pins are fail-safe, `ATSAMD21` pins are not).

---

## 3. Test Points & Pinout Reference

| Test Point | Net / Pin Mapping | Function & Electrical Behavior |
| :--- | :--- | :--- |
| **`TP1`** | `ALS_OUT` | Analog ambient light sensor output (monitored internally by `U1` and exposed digitally in `0x12` registers `0x08:0x09`). |
| **`TP4`** | `GND` | Common ground. |
| **`TP5`** | `PDM_CLK1` | Shared PDM microphone clock input (`3.3V` logic). |
| **`TP6`** | `PDM_D0` (`PDM_D00`) | Shared multiplexed stereo PDM microphone data output (`3.3V` logic). |
| **`TP8`** | `SCL` | I2C clock (`~2.2V` idle on original mainboard; `3.3V` with external host pull-up). |
| **`TP9`** | `INTREQ` | Open-drain active-low interrupt output from `U1` (`ATSAMD21G18A`). Floats when unpulled (picking up `~170–650 kHz` crosstalk from the `~2 MHz` PDM clock if left high-Z); requires a host pull-up to `3.3V`. Asserts `LOW` (`~30 ms` cadence while touched, plus one release frame) and clears `HIGH` `~1 ms` after a 10-byte read of `0x00–0x09`. |
| **`TP10`** | `SDA` | I2C data (`~2.2V` idle on original mainboard; `3.3V` with external host pull-up). |
| **`TP11`** | `PER_EN` | Peripheral enable; pulls up naturally to `3.3V` via a weak internal pull-up once `PWR_3P3` is powered (**do not drive `3.3V` directly into `TP11`**, as it triggers current-limit foldback to `~2.33V`). |
| **`TP12`** | `PWR_3P3` | Host `3.3V` supply input (powers `U8`/`U9` `VDD` and `PER_EN`). |
| **`TP13`** | `GND` | Common ground. |
| **`TP14`** | `VDDANA` (`U1` Pin 6) | Same `3.3V` analog supply net as `TP20` (generated from `5.0V` rail). |
| **`TP15`** | Local `3.3V` Rail A | Derived from `5.0V` supply (`0.15V` when `5.0V` is off; separate net from `TP16`). |
| **`TP16`** | Local `3.3V` Rail B | Derived from `5.0V` supply (`0.15V` when `5.0V` is off; separate net from `TP15`). |
| **`TP17`** | `PWR_5P0` | `5.0V` isolated LED anode & local regulator supply input. |
| **`TP20`** | `VDDANA` | `U1` (`ATSAMD21G18A`) analog supply (`3.3V` via `L7` when `5.0V` is powered). |
| **`TP22`** | `U1` Pin 1 (`PA00`) | `EXTINT0` / `XIN32`. |
| **`TP27`** | `U1` Pin 20 (`PB11`) | `SERCOM4 PAD3`; likely `PCA9956B` `OE` net (`~0.18–0.32V` active-low; **do not load or drive**). |
| **`TP28`** | `U1` Pin 19 (`PB10`) | `SERCOM4 PAD2`; weakly pulled-up `PCA9956B` `RESET` net (**do not connect external loads or pull-downs**, which holds `U8`/`U9` in reset). |

* **Unlabeled / Uninvestigated Pads:** `TP21`, `TP23–TP26`, `TP29–TP30` (include `U1` SWD `PA30`/`PA31` [Pins 45/46], `RESETN` [Pin 40], and touch electrode test points).

### `PCA9956BTW` Control Pins (Right Side, Top-to-Bottom)
* **Pin 38 (1st down):** `VDD = 3.3V` (from `PWR_3P3` / `TP12`)
* **Pin 37 (2nd down):** `SDA`
* **Pin 36 (3rd down):** `SCL`
* **Pin 35 (4th down):** `RESET` (active-LOW) `= 3.3V` (awake; tied to `TP28` / `PB10`)
* **Pin 34 (5th down):** `OE` (active-LOW) `= 0V` (outputs enabled; tied to `TP27` / `PB11`)
* **Pins 6–17 (bottom-left) & Pins 22–33 (bottom-right):** Open-drain `LED0–LED23` constant-current sinks.

---

## 4. Standalone Host Interface Wiring (Tested on `ESP32-S3`)
* **I2C Bus (`100 kHz – 400 kHz`, `3.3V` logic):**
  * Host `SDA` (`GPIO11`) $\rightarrow$ `TP10` (`SDA`), with external `5 kΩ` pull-up (`10 kΩ || 10 kΩ`) to `3.3V`
  * Host `SCL` (`GPIO12`) $\rightarrow$ `TP8` (`SCL`), with external `5 kΩ` pull-up (`10 kΩ || 10 kΩ`) to `3.3V`
* **Touch & ALS Interrupt (`3.3V` open-drain):**
  * Host `GPIO` (e.g., `GPIO42`, `INPUT_PULLUP`) $\leftarrow$ `TP9` (`INTREQ`)
* **Stereo PDM Microphone Bus (`3.3V` logic):**
  * Host `PDM_CLK` (`GPIO13`) $\rightarrow$ `TP5` (`PDM_CLK1`) — clock out
  * Host `PDM_DATA` (`GPIO14`) $\leftarrow$ `TP6` (`PDM_D0` / `PDM_D00`) — multiplexed stereo data in
  * *Wiring note:* For longer jumpers, twist `PDM_CLK1` and `PDM_D00` individually with dedicated `GND` return wires and keep them separated from the `5.0V` LED rail to minimize crosstalk.
* **Power Rails:**
  * External `5.0V` $\rightarrow$ `TP17` (`PWR_5P0`) — **isolated supply**, kept separate from host USB `5V` (power on first or together with `3.3V`)
  * Host `3.3V` $\rightarrow$ `TP12` (`PWR_3P3`)
  * `GND` $\rightarrow$ `TP4` / `TP13` — shared common ground across host MCU, `5.0V` supply, and daughterboard

---

## 5. Capacitive Touch & Ambient Light Controller (`0x12` — `ATSAMD21G18A`) Protocol
The top surface implements a **circular (angular) capacitive touch ring** plus an integrated **ambient light sensor**, all reported over I2C address `0x12` via `INTREQ`-driven 10-byte packet reads.

### Initialization & Interrupt Handling
1. **Check Status (`0x0B`):** Read register `0x0B` (`S 12W 0B Sr 12R`). At power-up (or after reset), `0x0B` returns **`0x83`** (uninitialized / needs init).
2. **Send Wake Command:** Write **`0x08`** to register `0x0B` (`S 12W 0B 08`).
3. **Confirm Activation (`~90 ms` later):** Read register `0x0B`; it returns **`0x00`** once active.
4. **Initial Interrupt & Packet Read (`~45 ms` later):** `INTREQ` (`TP9`, with host pull-up) pulls `LOW`. Read 10 bytes starting from `0x00` (`S 12W 00 Sr 12R [10 bytes]`):
   * Initial packet: `12 00 00 00 3B 01 [r6] [r7] [L_lo] [L_hi]`.
   * `INTREQ` (`TP9`) releases `HIGH` `~1 ms` after the 10-byte read completes.
5. **Runtime Event Cadence & Heartbeat:**
   * While touched, `INTREQ` fires roughly every **`30 ms`**, followed by one final frame upon finger release.
   * Poll register `0x0B` (expect `0x00`) and register `0x00` (expect `0x12`) every `2.0 s` as a heartbeat; if `0x0B` ever returns `0x83`, re-issue `0x0B = 0x08`.

### 10-Byte Interrupt Packet Map (`0x00–0x09`)
| Offset | Name | Format | Description |
| :--- | :--- | :--- | :--- |
| **`0x00`** | `ID` | `uint8` | Constant `0x12` device/slave identifier. |
| **`0x01`** | Reserved | `uint8` | `0x00`. |
| **`0x02:0x03`** | `A` | `uint16` LE | Touch contact presence / amplitude metric (`0x0000` at rest; rises to `~48–252` while touched; returns to `0x0000` on release). Use `A != 0` as the primary touch-active flag. |
| **`0x04:0x05`** | `B` | `uint16` LE | Secondary circular touch axis (`0x013B` = `315` at rest; varies between `~95` and `~295` around the ring). *(Note: `0x05` is the high byte of `B`, not a standalone boolean flag.)* |
| **`0x06`** | `r6` | `uint8` bitfield | `bit 3` (`0x08`): Touch-down / touch-up transition marker (`0x08` on initial contact and release frames; `0x00` during steady hold).<br>`bit 1` (`0x02`): Circular swipe active flag (`0x02` = counter-clockwise swipe, `0x03` = clockwise swipe). |
| **`0x07`** | `r7` | `uint8` | Swipe step/size magnitude (`0x00` at rest/hold; non-zero, e.g. `0x05–0x55`, during circular swipe gestures). |
| **`0x08:0x09`** | `L` | `uint16` LE | **Ambient Light Sensor (`ALS`) count** (`~12-bit` range, reaching `2555+` under direct flashlight illumination vs. `~900–1000` in room light). Updates on interrupt events. |

### Circular Touch Angle Geometry (Viewed From Top Exterior)
The `(A, B)` coordinates trace a circle centered near **`(A0 = 141.5, B0 = 179.5)`** with radius $r = \sqrt{(A - A_0)^2 + (B - B_0)^2} \approx 90\text{–}130$:
* **12 o'clock (top, above `D12`):** `A ≈ 192, B ≈ 103`
* **3 o'clock (right, `D3`):** `A ≈ 252, B ≈ 230`
* **6 o'clock (bottom, `D6`):** `A ≈ 74, B ≈ 290`
* **9 o'clock (left, `D9`):** `A ≈ 48, B ≈ 95`
* **Clockwise Angle Formula (`0°` = 12 o'clock):**
  $$\theta_{\text{deg}} = \operatorname{atan2}(B - 179.5,\; A - 141.5) \times \frac{180}{\pi} + 56.6^\circ \pmod{360^\circ}$$
* **Supported Gestures:** Position taps around the ring (`±10°–15°` accuracy), touch down/up/hold duration, clockwise/counter-clockwise angular drag, and firmware-detected `SWIPE CW` / `SWIPE CCW` events (`r6`/`r7`). Straight-line left/right swipes are not separately classified because the sensor geometry is purely annular.

### Additional Live Registers (`0x0A–0xFF` When Active)
* `0x0B`: Control / status register (`0x83` at power-up; write `0x08` to wake; reads `0x00` when active; R/W).
* `0x10–0x11` & `0x54–0x55`: 16-bit touch calibration reference counts (`0x0DB4` and `0x11A4` observed at idle).
* `0x14–0x15`: Touch status word (`0xFFFF` idle $\rightarrow$ `0x0000` while touched).
* `0x16–0x18`, `0x1A`: Secondary raw touch channel/strength metrics (`0x00` idle; non-zero during touch).
* `0x1E–0x1F`: Free-running 16-bit internal timer/counter (increments by `~0x19` every `30 ms`).
* `0x20`: Frame/heartbeat toggle bit.

---

## 6. `PCA9956BTW` Register & Control Reference (NXP Rev. 1.2)
* **Valid Register Range:** `0x00–0x46` (both `0x15` and `0x17` NACK any register access above `0x46`).
* **Control Byte:** `bit 7` = `AIF` (Auto-Increment Flag; send `0x80 | reg` with `AI1:AI0 = 00` to burst-write consecutive registers), `bits 6:0` = register address.
* `0x00` (`MODE1`): Power-up default reads `0x09` (`SUB1` + `ALLCALL` enabled, `SLEEP = 0`). Writing `0x80` clears `SUB1`/`ALLCALL` (removing `0x70` and `0x77` from subsequent scans) while keeping normal mode active. *(Parent mainboard writes `0x40` at boot.)*
* `0x01` (`MODE2`): Mode register 2 (`0x05` written by parent mainboard).
* `0x02–0x07` (`LEDOUT0–LEDOUT5`): 2 bits/channel (`00` = off, `01` = fully on, `10` = individual PWM [`0xAA`], `11` = PWM + group dimming [`0xFF`, used by parent mainboard]).
* `0x08` (`GRPPWM`) / `0x09` (`GRPFREQ`): Group duty cycle and frequency.
* `0x0A–0x21` (`PWM0–PWM23`): Individual 8-bit PWM duty cycle (`0x00` off to `0xFF` full; updated via `0x8A` burst write at `~50 Hz` by parent mainboard).
* `0x22–0x39` (`IREF0–IREF23`): Per-channel current gain (`0x00` at power-up = no current / dark).
* `0x3A` (`OFFSET`), `0x3B–0x3D` (`SUBADR1–3`), `0x3E` (`ALLCALLADR`).
* `0x3F` (`PWMALL`, write-only): Sets all 24 PWM registers simultaneously.
* `0x40` (`IREFALL`, write-only): Sets all 24 `IREF` registers simultaneously. **Critical:** `0x45` is read-only `EFLAG4`, **not** `IREFALL`—LEDs remain completely dark unless `0x40` is written.
* `0x41–0x46` (`EFLAG0–EFLAG5`, read-only): Output error flags (2 bits per channel). With `PWM = 0x00` and `IREF = 0x40`, observed `EFLAG0–EFLAG4` bytes are `51 55 55 55 05` on `0x15` and `01 01 05 44 01` on `0x17`.
* **Output Current Formula:** $I_{\text{out}}\text{ (mA)} = \text{IREF} \times \frac{0.9}{4} / R_{\text{ext}}\text{ (k}\Omega\text{)}$. Typical safe test gain is `IREF = 0x40` (25% of max; onboard $R_{\text{ext}}$ value is not yet measured).

---

## 7. Complete Verified LED Channel Map & Ring Geometry (`D1–D12`)
* **Physical Geometry:** Viewed upright from the component side, `D1–D12` silkscreen numbering runs **counter-clockwise** (`D1` at top, `D2` top-left, `D3–D8` down the left and bottom, `D9–D12` up the right). Viewed from the top exterior housing, `D12` sits at 12 o'clock, `D3` at 3 o'clock, `D6` at 6 o'clock, and `D9` at 9 o'clock.
* **Clockwise Sequence from Top (`D1`):** `D1, D12, D11, D10, D9, D8, D7, D6, D5, D4, D3, D2`.
* **Unused Channels:** `0x15` channels `18–23` and `0x17` channels `18–23` (`12` total unused).
* **Channel Routing Note:** Color-to-channel ordering varies across LEDs (`RGB`, `BRG`, `BGR`, `GBR`, `RBG`), requiring a per-LED lookup table.

| LED | Driver | Red (`ch`) | Green (`ch`) | Blue (`ch`) | Color Order | Empirically Tuned White-Balance Gain (`R, G, B`) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **D1** | `0x17` | `04` | `05` | `03` | `BRG` | `0.80, 0.90, 0.95` |
| **D2** | `0x17` | `00` | `01` | `02` | `RGB` | `0.90, 1.00, 1.00` |
| **D3** | `0x15` | `15` | `16` | `17` | `RGB` | `0.60, 0.85, 1.00` |
| **D4** | `0x15` | `14` | `13` | `12` | `BGR` | `1.00, 1.00, 1.00` |
| **D5** | `0x15` | `09` | `10` | `11` | `RGB` | `1.00, 0.90, 0.90` |
| **D6** | `0x15` | `06` | `07` | `08` | `RGB` | `0.60, 0.85, 1.00` |
| **D7** | `0x15` | `03` | `04` | `05` | `RGB` | `0.90, 1.00, 1.00` |
| **D8** | `0x15` | `00` | `01` | `02` | `RGB` | `0.60, 0.90, 0.70` |
| **D9** | `0x17` | `08` | `06` | `07` | `GBR` | `0.60, 0.80, 1.00` |
| **D10** | `0x17` | `09` | `11` | `10` | `RBG` | `1.00, 1.00, 1.00` |
| **D11** | `0x17` | `16` | `17` | `15` | `BRG` | `1.00, 1.00, 1.00` |
| **D12** | `0x17` | `13` | `14` | `12` | `BRG` | `0.70, 0.85, 1.00` |

*(Note: Per-LED white-balance gains were tuned visually post-gamma `2.2` with global brightness capped at `50%`.)*

---

## 8. PDM Microphones (`U4`, `U5` — InvenSense `INMP621`) Measured Characteristics
* **Power Dependency:** Powered from the local `3.3V` rail generated by `PWR_5P0` (`TP17`), not from `PWR_3P3` (`TP12`).
* **Interface:** Stereo-multiplexed 1-bit PDM sharing `PDM_CLK1` (`TP5`) and `PDM_D0` (`TP6`), tested at `32 kHz` PCM sample rate (`~2.05 MHz` PDM clock at `64x` oversampling, 16-bit stereo).
* **Measured Baseline & Acoustic Response:**
  * **Cleaner capsule:** Idle RMS `~4` (peak-to-peak `~25`); clap RMS `~70–120` (peak-to-peak `2800–4900`).
  * **Noisier capsule:** Idle RMS `~12–15` (peak-to-peak `~100`); clap RMS `~35–65`.
  * **Noise Isolation:** Halting I2C LED traffic, sweeping sample rates (`16 kHz` to `48 kHz`), and inverting PDM clock sampling polarity (which swaps left/right channels) all leave the higher noise floor tied to the same physical microphone capsule rather than electrical bus interference.
  * **Signal Conditioning:** Raw digital levels are relatively low and benefit from software gain amplification for voice or wake-word processing.

---

## 9. Remaining Hardware Details (Optional Future Reference)
1. Onboard $R_{\text{ext}}$ resistor value on `U8`/`U9` (to compute exact per-channel current in `mA`) and physical IC assignment (`U8` vs. `U9` for `0x15` vs. `0x17`).
2. Exact component identities for `U3` (local `5V` $\rightarrow$ `3.3V` regulator) and `D13–D20` (perimeter ESD protection diodes).
3. Pin assignments for remaining unlabeled test pads (`TP21`, `TP23–TP26`, `TP29–TP30`).