# Olympus OM-D E-M1 (Mark I) — Panasonic Dual I.S. 1 & 2 Interoperability Patch

An experimental firmware patch and freestanding C++20 / MN10300 protocol shim that enables simultaneous, coordinated **Panasonic lens OIS** and **Olympus 5-axis body IBIS** synchronization (**Dual I.S. 1 & Dual I.S. 2**) on the **Olympus OM-D E-M1 (Mark I)** running **firmware Version 4.6**.

Normally, when a Panasonic OIS lens is mounted on an Olympus Micro Four Thirds (MFT) body, the camera forces an either/or choice via the `Lens I.S. Priority` setting: either body IBIS runs alone (lens OIS off) or lens OIS runs alone (body IBIS off). This patch bridges the MFT Dual I.S. handshake and scales the camera's IBIS pitch/yaw axes so both stabilizers work together across all 5 axes without over-compensating.

---

## Tested Hardware & Scope

| Component | Tested Version / Model |
|---|---|
| **Camera Body** | Olympus OM-D E-M1 (Mark I) |
| **Camera Firmware** | **Version 4.6** (`E1099999.BIN`, stock or with community Focus Stacking / AF-MF patch) |
| **Dual I.S. 1 Lens** | Panasonic LUMIX G VARIO 45–150mm f/4.0–5.6 ASPH. MEGA O.I.S. (`H-FS45150`, switchless) |
| **Dual I.S. 2 Lens** | Panasonic LUMIX G MACRO 30mm f/2.8 ASPH. MEGA O.I.S. (`H-HS030`, switchless) |
| **Control Lens** | Olympus M.ZUIKO DIGITAL ED 12–40mm f/2.8 PRO (verifies stock IBIS behavior is untouched) |

> **Scope note:** Mode selection currently hooks the **switchless Panasonic OIS lens** branch controlled by the camera's `Lens I.S. Priority` menu setting (`Off` = stock 5-axis Body IBIS only; `On` = coordinated Dual I.S., switchable live in the menu without power-cycling). Panasonic lenses with a physical OIS switch on the barrel have not been tested.

---

## Dual I.S. 1 vs. Dual I.S. 2 Status

| Mode | Protocol Behavior | Current Implementation in This Patch |
|---|---|---|
| **Dual I.S. 1** | Lens OIS handles **100% of Pitch/Yaw** with optical-center synchronization; body IBIS handles **Roll + X/Y shift** only (`0%` body Pitch/Yaw). | **Fully implemented.** Automatically detected via MFT capability handshake (`0x81ed`), sends stroke budget (`0xe0ff` / `0xe0fe`) and center-sync activation (`0x81ee`), and scales body IBIS Pitch/Yaw gain to `0/128` while keeping body Roll/X/Y active. |
| **Dual I.S. 2** | Lens OIS and body IBIS **dynamically share Pitch/Yaw** complementarily (summing to 100%) alongside body Roll/X/Y, based on each lens's reported optical OIS angular-stroke table (`0x81ea`), image-circle table (`0x81ec`), live focal length, focus distance, and zoom index. | **Dynamic weighting implemented (v1.3).** Completes the full mount handshake (`0x81ed` → `0xe0fd` → `0x81e8`/`0x81ea`/`0x81ec` → `0xe0ff`/`0xe0fe` → `0x81ee`), caches `0x81ea`/`0x81ec` in RAM, dynamically computes the complementary split using the MFT `31%` / `80%` optical-authority thresholds, and delivers per-frame control words via `SetActLv` (`0x6010`) + IBIS MCU `setprm`. |

**What is still missing / untested:**
- **Hardware testing on telephoto Dual I.S. 2 lenses:** Dynamic weighting has been verified on real hardware with the **30mm f/2.8 Macro** (where the optical-stroke ratio is `7.5%–20.5%`, below the `31%` threshold, cleanly snapping to `0% Lens / 100% Body` and fixing the 150% over-correction seen with a static 50/50 split) and unit-tested against synthetic wide-to-telephoto optical curves (`12mm` through `300mm`). Real-camera validation on a telephoto Dual I.S. 2 lens operating inside the active `31%–80%` split band has not yet been performed.
- **Closed-loop optical displacement bias:** Feeding the 9-byte `0x81ee` OIS displacement telemetry (`axis_0`/`axis_1`) into the body IBIS MCU's gyro-bias registers (`param 0xF9` / `0xFA`) is not yet implemented (`0xF9/0xFA` are currently zeroed).

See [docs/lens-protocol.md](docs/lens-protocol.md) for a full explanation of the `0x81ea` focus/zoom table, `0x81ec` image-circle table, stroke-ratio formula, and `31%` / `80%` thresholds.

---

## Results & Comparison

All comparison shots below were taken handheld on the **Olympus OM-D E-M1 (Mark I, Firmware Version 4.6)**, toggling only `Lens I.S. Priority` (`Off` = Body IBIS only vs. `On` = Dual I.S. patch active). Each pair is a **100% pixel crop (`1600×1200`) co-registered to the exact same pixel framing** (integer crop shift, zero resampling) and stripped of private metadata.

### Dual I.S. 1 — Telephoto Handheld (`150mm` / `300mm` FF equiv., `1/10s`)

To avoid cherry-picking or overselling the patch, both images below are the **median-ranked frames** (7th of 14 by objective sharpness score) from back-to-back 14-shot handheld continuous bursts at `1/10s`.

| Body IBIS Only (`Lens I.S. Priority = Off`, median) | Dual I.S. 1 Enabled (`Lens I.S. Priority = On`, median) |
| :---: | :---: |
| ![150mm 1/10s Body IBIS only](assets/dual_is_1_150mm_ibis_only.jpg) | ![150mm 1/10s Dual I.S. 1 enabled](assets/dual_is_1_150mm_dual_is.jpg) |

#### 150mm Handheld Burst Summary (`1/10s`, 14 Continuous Shots Each)

Each frame's central region was scored on a `0–100` composite sharpness scale (Laplacian variance, Tenengrad gradient energy, and top-2% edge magnitude, normalized to the sharpest frame in the session):

| Mode (`FocusInfo 0x1600`) | Shots | Median Score | Mean Score | Peak Score | Sharp Keepers (`≥70`) | Notes |
|---|---:|---:|---:|---:|---:|---|
| **Body IBIS only** (`0x01`) | 14 | **73.1** | **74.9** | 99.9 | 7 / 14 (`50%`) | All 6 body IBIS axes active |
| **Dual I.S. 1** (`0x19`) | 14 | **75.1** | **69.3** *(75.7 excl. first/last press)* | 96.0 | **8 / 14 (`57%`)** | Body Pitch/Yaw = `0`, Lens OIS Pitch/Yaw = `100%`, Body Roll/XY = `100%` |

In steady handheld bursts at `150mm` (`300mm` equiv.), Dual I.S. 1 and the E-M1's 5-axis IBIS perform very closely (median `75.1` vs. `73.1`, keepers `57%` vs. `50%`) — confirming that Dual I.S. 1 cleanly hands Pitch/Yaw to the lens while keeping Body Roll/X/Y active, without double-correction or over-compensation.

### Dual I.S. 2 — Close-Range Verification & Why the 30mm Macro Uses Body IBIS Only (`30mm` / `60mm` FF equiv., `1/10s`)

| Body IBIS Only (`Lens I.S. Priority = Off`) | Dual I.S. 2 Enabled (`Lens I.S. Priority = On`) |
| :---: | :---: |
| ![30mm 1/10s Body IBIS only](assets/dual_is_2_30mm_ibis_only.jpg) | ![30mm 1/10s Dual I.S. 2 enabled](assets/dual_is_2_30mm_dual_is.jpg) |

**Why the 30mm f/2.8 Macro uses Body IBIS only in v1.3:**
In MFT Dual I.S. 2, the lens reports its maximum optical OIS angular throw via the `0x81ea` focus/zoom table (`0.300°` at infinity on the 30mm Macro, tapering down to `0.100°` at 1:1 macro). Converting angular throw to linear image-plane stroke ($\Delta x = f \cdot \theta$) at `30mm` gives only **`156 µm`** at infinity (and **`52 µm`** at 1:1 macro), compared to the body IBIS's **`600 µm`** stroke limit — meaning the lens contributes only **`20.5%`** (down to **`7.5%`**) of total combined Pitch/Yaw capacity. Because this falls below the Dual I.S. 2 **`31%` engagement threshold**, v1.3 dynamic weighting intentionally parks the lens OIS via `SetActLv` (`0x6010`) and lets the body IBIS handle **100% of all 5 axes** (delivering 10/10 sharp burst frames at `1/10s`, median `95.8` vs. `90.6` stock), rather than letting a small-stroke lens add phase lag. At longer focal lengths (e.g., `50–300mm` Dual I.S. 2 lenses where optical stroke exceeds `31%`), the same formula automatically engages an active complementary lens+body split (`31%–80%`). See [docs/lens-protocol.md](docs/lens-protocol.md) for the full math and lens table.

### Test Shot EXIF Parameters

| Image Crop | Camera Body & Firmware | Lens | Focal Length | Shutter | Aperture | ISO | Stabilization Mode (`FocusInfo 0x1600`) |
|---|---|---|---|---|---|---|---|
| `assets/dual_is_1_150mm_ibis_only.jpg` | Olympus E-M1 (v4.6) | LUMIX G VARIO 45–150/F4.0–5.6 | 150 mm | 1/10 s | f/6.3 | 400 | Body IBIS only (`0x01`, median of 14-shot burst) |
| `assets/dual_is_1_150mm_dual_is.jpg` | Olympus E-M1 (v4.6) | LUMIX G VARIO 45–150/F4.0–5.6 | 150 mm | 1/10 s | f/5.6 | 320 | Dual I.S. 1 (`0x19`, Body Pitch/Yaw = `0`, median of 14-shot burst) |
| `assets/dual_is_2_30mm_ibis_only.jpg` | Olympus E-M1 (v4.6) | LUMIX G MACRO 30/F2.8 | 30 mm | 1/10 s | f/3.2 | 200 | Body IBIS only (`0x01`, all 6 body axes active) |
| `assets/dual_is_2_30mm_dual_is.jpg` | Olympus E-M1 (v4.6) | LUMIX G MACRO 30/F2.8 | 30 mm | 1/10 s | f/3.2 | 200 | Dual I.S. 2 (`0x19`, close-range verification) |

---

## Building & Applying the Patch

No vendor firmware binaries are distributed in this repository. You must supply your own **Olympus OM-D E-M1 (Mark I) Version 4.6** firmware file (`E1099999.BIN`).

1. **Build the freestanding `mn10300-elf` cross-compiler** (one-time setup, ~5 min):
   ```bash
   ./scripts/build_mn103_toolchain.sh
   ```
2. **Run the host C++20 unit test suite** (80 async SSC, state-machine, and multi-lens dynamic weighting assertions):
   ```bash
   g++ -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude src/dual_is_shim.cpp tests/test_shim_host.cpp -o build/test_shim_host
   ./build/test_shim_host
   ```
3. **Compile and link the MN10300 code-cave payload:**
   ```bash
   ./scripts/build_target_mn103.sh
   ```
4. **Apply the patch to your E-M1 v4.6 firmware file and verify checksums:**
   ```bash
   python3 ./scripts/patch_em1_dual_is.py /path/to/E1099999.BIN /path/to/output/E1099999.BIN
   ```
   The patcher automatically verifies the input header, code-cave integrity (`0xFF`), all 12 hook-site original byte sequences, zero stray byte edits, and valid 32-bit checksums across all 4 firmware sections before completing.
5. **In-camera usage:** Flash via standard SD-card firmware update (`DCOLYMP/E1099999.BIN`), then use **Custom Menu C → `Lens I.S. Priority`**:
   - **`On`**: Dual I.S. 1 or 2 active on compatible switchless Panasonic OIS lenses.
   - **`Off`**: Stock 5-axis Body IBIS only (toggles live without power-cycling).

---

## Documentation

- **[docs/lens-protocol.md](docs/lens-protocol.md)** — MFT Dual I.S. wire protocol, mount handshake, `0x81ea`/`0x81ec` optical tables, dynamic weighting formula & `31%`/`80%` thresholds, `SetActLv` (`0x6010`), and remaining gaps.
- **[docs/camera-patch.md](docs/camera-patch.md)** — Olympus E-M1 (v4.6) firmware patch architecture, memory layout, all 12 hook sites, IBIS MCU parameter control, and lifecycle flowcharts.
- **[docs/porting-notes.md](docs/porting-notes.md)** — Functional & structural porting reference for developers or AI systems adapting this shim to another camera body or firmware version.

---

## Disclaimers & Support Policy

1. **Risk of Bricking:** Modifying and flashing custom camera firmware carries a **real risk of permanently bricking your camera** or causing hardware/actuator malfunction. You build, patch, and flash this software **entirely at your own risk**, with no warranty of any kind.
2. **Tested Scope Only:** This patch has **only** been tested on the **Olympus OM-D E-M1 (Mark I)** running **firmware Version 4.6** with the specific lenses listed above. Applying it to any other camera model or any other firmware version is completely untested and **likely unsafe** (the patcher will reject mismatched bytes, and forcing it will corrupt firmware).
3. **No Porting Support:** The author **cannot help implement, adapt, debug, or port this patch to other camera models or firmware versions**. Issues or requests asking for ports to other bodies or firmware versions will not be fulfilled. Developers interested in porting on their own should consult [docs/porting-notes.md](docs/porting-notes.md).
4. **AI-Assisted Development:** The source code, build scripts, and documentation in this repository were developed collaboratively by the author and AI (**Antigravity**). You should carefully review the code, build outputs, and patcher verification logs yourself before flashing anything to a camera.
5. **No Affiliation / Interoperability Notice:** This is an independent, unofficial interoperability project created purely to enable cross-vendor Micro Four Thirds stabilization compatibility. It is **not affiliated with, endorsed by, or sponsored by** Panasonic Corporation, Olympus Corporation, or OM Digital Solutions Corporation. All trademarks belong to their respective owners.
