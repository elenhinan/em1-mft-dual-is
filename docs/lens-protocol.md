# MFT Lens Communication Protocol for Dual I.S. Synchronization

This document describes the Micro Four Thirds (MFT) serial communication interface used to coordinate optical image stabilization (OIS) in compatible Panasonic lenses with in-body image stabilization (IBIS), strictly from a wire-protocol and interoperability perspective.

---

## 1. Wire Transport & Packet Framing

Communication between an MFT camera body and an attached lens occurs over the mount's synchronous serial channel (SSC). Each protocol transaction begins with a **4-byte command header**:

| Byte | Field | Description |
|---:|---|---|
| `0` | `cmd_type` | Command group (`0x81` = lens query / Dual I.S. control, `0xE0` = body configuration, `0x60` = per-frame Live View actuator control) |
| `1` | `cmd_code` | Operation code within the group |
| `2` | `arg_lo` | Little-endian 16-bit argument low byte |
| `3` | `arg_hi` | Little-endian 16-bit argument high byte |

Depending on the command, the 4-byte header is followed by an optional lens-to-body RX payload or body-to-lens TX payload. All transactions are strictly serialized on the MFT bus — only **one** command may be in flight at any instant.

---

## 2. Mount-Time Handshake Sequence

When a lens reporting Panasonic MFT private-protocol support is mounted, the body discovers Dual I.S. support and exchanges optical geometry parameters using the following asynchronous command sequence:

| Step | Opcode (`type/code`) | Direction | Payload / Argument | Purpose |
|---:|---|---|---|---|
| 1 | `0x81ed` | Body → Lens (RX 2 B) | `arg = 0x0000` | Read 16-bit **Dual I.S. capability bitfield** (`pana_caps`) |
| 2 | `0xe0fd` | Body → Lens | `arg = body_caps` | Announce body Dual I.S. capabilities (Dual I.S. 2 lenses only) |
| 3 | `0x81e8` | Body → Lens (RX 8 B) | `arg = 0x0000` | Read 8-byte IS tuning header (`3 × u16 tuning`, `u16 gain_q10`) |
| 4 | `0x81eb` | Body → Lens (RX ≤256 B) | `arg = 0x0000` | Optional extended IS metadata block (when `pana_caps & 0x0800`) |
| 5 | `0x81ea` | Body → Lens (RX ≤2048 B) | `arg = 0x0000` | Optional 2D `focus × zoom` optical OIS angular-stroke table in Q10 degrees (when `pana_caps & 0x0080`) |
| 6 | `0x81ec` | Body → Lens (RX ≤4096 B) | `arg = grid_mask` | Optional 3D `aperture × focus × zoom` image-circle table in µm (when `pana_caps & 0x0020`) |
| 7 | `0xe0ff` | Body → Lens | `arg = stroke_budget_um` | Send body IBIS stroke budget (axis 2, in µm) when `pana_caps & 0x0003` |
| 8 | `0xe0fe` | Body → Lens | `arg = stroke_budget_um` | Send body IBIS stroke budget (axis 1, in µm) when `pana_caps & 0x0003` |
| 9 | `0x81ee` | Body → Lens (RX 9 B) | `arg = ctrl_word` | Activate Dual I.S. coordination mode & read initial 9-byte OIS telemetry |

### Capability Bitfield (`0x81ed`)

| Bit(s) | Mask | Meaning |
|---|---|---|
| `0..1` | `0x0003` | Lens accepts body IBIS stroke budget (`0xe0ff` / `0xe0fe`) |
| `2..3` | `0x000C` | **Dual I.S. 2** gain-split control supported (`0x81e8`, `0x81ee` 0..200 gain scaling, extended `SetActLv`) |
| `5` | `0x0020` | Primary 3D optical image-circle table (`0x81ec`) available |
| `6` | `0x0040` | Secondary 3D optical image-circle grid available |
| `7` | `0x0080` | 2D `focus × zoom` optical OIS angular-stroke table (`0x81ea`, Q10 degrees) available |
| `11` | `0x0800` | Extended IS metadata block (`0x81eb`) available |

Observed capability values on tested lenses:
- **Dual I.S. 1** (e.g., LUMIX G VARIO 45–150mm f/4.0–5.6): `caps = 0x0002` (bits `2..3` clear → skips steps 2–6, executes `0x81ed → 0xe0ff → 0xe0fe → 0x81ee`).
- **Dual I.S. 2** (e.g., LUMIX G MACRO 30mm f/2.8): `caps = 0x04E5` (bits `2..3` set → executes full handshake including `0xe0fd`, `0x81e8`, `0x81ea`, `0x81ec`, `0xe0ff`, `0xe0fe`, `0x81ee`).
- **Non-Dual-I.S. lenses:** Either return `caps` with `(caps & 0x000F) == 0` or NAK `0x81ed`, causing the handshake to abort cleanly and leave stabilization in stock behavior.

### Body Stroke Budget Calculation (`0xe0ff` / `0xe0fe`)

To ensure the combined sensor shift and optical shift never vignette outside the lens's image circle, the body computes the usable per-axis sensor-shift margin from the Four Thirds sensor half-diagonal ($10\,909.8\,\mu\text{m}$) and the lens's reported image-circle radius $R_{\text{circle}}$ (defaulting to $11\,505\,\mu\text{m}$ when `0x81ec` is absent):

$$\text{budget}_{\mu\text{m}} = \min\!\left(600,\ \left\lfloor\frac{R_{\text{circle}} - 10909.8}{\sqrt{2}}\right\rfloor\right)$$

In integer Q16 fixed-point (`DualIsShim::calc_stroke_budget_um()` in [src/dual_is_shim.cpp](../src/dual_is_shim.cpp)), this evaluates to `420 µm` for the default `11,505 µm` circle with zero floating-point operations.

---

## 3. Runtime Control (`0x81ee` & `SetActLv`) and Telemetry

### Runtime Command `0x81ee`

Command `0x81ee` transmits a 16-bit control argument and receives a **9-byte OIS telemetry reply**:

- **Dual I.S. 1 (`(caps & 0x000C) == 0`):**
  - `arg = 0x0002` — enable Dual I.S. 1 optical center-offset synchronization.
  - `arg = 0x0000` — standby / standalone lens OIS.
- **Dual I.S. 2 (`(caps & 0x000C) != 0`):**
  - `arg_lo = 0x40` — Dual I.S. 2 scaled-gain mode active.
  - `arg_hi = lens_share_200` — lens Pitch/Yaw gain share on a **`0..200`** (`0x00..0xC8`) scale in **0.5% steps**:
    - `200` (`0xC8`) = `100.0%` lens OIS (standby / standalone)
    - `100` (`0x64`) = `50.0%` lens OIS (paired with `50.0%` body IBIS)
    - `0` (`0x00`) = `0.0%` lens OIS (`100.0%` body IBIS)

### 9-Byte `0x81ee` Reply Layout

| Bytes | Type | Field | Description |
|---|---|---|---|
| `0` | `uint8_t` | `status` | Lens OIS state (`0x01` = centered/reset, `0x02` = Dual I.S. 1 active, `0x40` = Dual I.S. 2 active) |
| `1..4` | `int32_t` LE | `axis_1` | Lens OIS optical-element displacement on axis 1 |
| `5..8` | `int32_t` LE | `axis_0` | Lens OIS optical-element displacement on axis 0 |

### Per-Frame Live View Actuator Control (`SetActLv` `0x6010` / `0x6080` / `0x6081`)

Standard MFT bodies issue `SetActLv` each frame to command lens focus, aperture, and OIS state. For Dual I.S. 2 lenses, the OIS control slot in `SetActLv` is extended from 2 bytes (`[ois_act, ois_mode]`) to **4 bytes** by appending the 2-byte Panasonic Dual I.S. 2 control word `[lens_share_200, flags]`:

| Byte Offset (within OIS slot) | Field | Meaning |
|---:|---|---|
| `+0` | `ois_act` | `0x01` = OIS actuator ON, `0x00` = OIS actuator parked/OFF |
| `+1` | `ois_mode` | Lens OIS operating mode (`0x00` when parked) |
| `+2` | `lens_share_200` | Live lens Pitch/Yaw share (`0..200`, in `0.5%` steps) |
| `+3` | `flags` | `0x80` = Dual I.S. 2 scaled-gain mode active; `0x00` = parked / standalone |

This per-frame extension is critical for Dual I.S. 2 interoperability: if a body only sends the mount-time `0x81ee` command and leaves the 2-byte `SetActLv` extension unpopulated (`0x00, 0x00`), a Dual I.S. 2 lens can revert its internal gain scaler to `200` (`100%` lens OIS) during Live View / capture transitions. Explicitly appending `[lens_share_200, 0x80]` (or parking `[0x00, 0x00, 0x00, 0x00]` when the dynamic split snaps to `0%` lens) keeps lens OIS gain strictly synchronized on every frame.

### Timing & Bus Serialization Requirements

- **Strict single-in-flight serialization:** The MFT SSC bus must not receive overlapping submissions. During mount, our shim holds the camera's high-level MFT command queue lock until the final async `0x81ee` callback completes, then drains queued camera commands cleanly.
- **64-byte DMA alignment:** On the Olympus E-M1, all SSC RX DMA buffers must be 64-byte aligned in uncached RAM.
- **Latency:** The full mount handshake takes ~15 ms (4 async packets for Dual I.S. 1; 8 async packets for Dual I.S. 2), completing before the user's first half-press.

---

## 4. Dual I.S. 1 vs. Dual I.S. 2 — Architecture & Known Gaps

### How Dual I.S. 1 and Dual I.S. 2 Differ

Both modes provide **5-axis stabilization** by combining lens OIS and body IBIS, but they divide **Pitch and Yaw** differently:

- **Dual I.S. 1:**
  - The lens OIS actuator does **not** expose a fractional `0..200` Pitch/Yaw gain scaler — it always performs **100% of Pitch/Yaw** correction on its own internal gyro.
  - The body IBIS scales its own **Pitch/Yaw** correction down to **0%** and dedicates the sensor-shift actuator exclusively to **Roll + X/Y translational shift** (`100%`).
  - Because Pitch/Yaw is handled strictly by the lens (where optical leverage is strongest at telephoto focal lengths) and Roll/X/Y strictly by the body, there is zero overlap or over-compensation.
- **Dual I.S. 2:**
  - The lens supports fractional Pitch/Yaw gain scaling (`0..200` in 0.5% steps via `0x81ee` / `SetActLv`), allowing both the lens OIS and body IBIS to share Pitch and Yaw simultaneously so long as their shares sum to 100%:
    $$\text{share}_{\text{lens}} + \text{share}_{\text{body}} = 100\%$$
  - In addition, the lens reports a 2D `focus × zoom` optical OIS angular-stroke table (`0x81ea`) and a 3D `aperture × focus × zoom` image-circle table (`0x81ec`). Native Dual I.S. 2 bodies convert both optical limits into image-plane stroke (µm) at the current focal length, zoom position, and focus distance, then apply thresholded dynamic weighting so wide/macro focal lengths favor the body IBIS while telephoto focal lengths shift Pitch/Yaw authority to the lens OIS.

---

## 5. Dual I.S. 2 Dynamic Weighting: Focus/Zoom Table (`0x81ea`), Image-Circle Table (`0x81ec`), and Thresholds

### 5.1 Wire Format of `0x81ea` (2D Optical OIS Angular-Stroke Table)

When `pana_caps & 0x0080` is set, command `0x81ea` returns a 2D table of the lens's maximum optical OIS angular correction in **Q10 degrees** (`value / 1024` degrees):

| Byte Offset | Type | Field | Description |
|---:|---|---|---|
| `0` | `uint8_t` | `n_focus` | Outer axis length (focus distance bins: `0` = infinity, `n_focus - 1` = minimum focus distance). Typical values: `42` (macro prime) or `12` (zooms & primes). |
| `1` | `uint8_t` | `n_zoom` | Inner stride (zoom position bins: `1` for primes, `32` for zooms). |
| `2 .. 2 + 2·n_focus·n_zoom - 1` | `uint16_t[]` LE | `ois_deg_q10[f][z]` | Maximum optical OIS angular throw at focus bin `f`, zoom bin `z`, in `1/1024°` units (e.g., `307 = 0.300°`, `410 = 0.400°`). |

Index layout is focus-major (`entry = data[f * n_zoom + z]`):
- **Macro primes** show a steep focus-distance taper because close-focus magnification reduces effective optical stabilization throw — for example, a 30 mm f/2.8 macro reports `307` (`0.300°`) at infinity tapering smoothly across 42 focus bins down to `102` (`0.100°`) at 1:1 macro.
- **Telephoto zooms** (e.g., 100–300 mm) are near-flat across most of the grid (`307` = `0.300°`) with a localized taper at maximum zoom and minimum focus distance (`307 → 285`).
- **Higher-throw lenses** (e.g., 35–100 mm f/2.8 II, 200 mm f/2.8) report `~409–410` (`0.400°`).

To fit cleanly inside fixed uncached camera RAM (`DynamicLutCache`, 152 bytes at `0xA0A7E9C0`), our shim stores up to 64 `uint16_t` entries: primes (`n_zoom == 1`, `n_focus ≤ 64`) are stored **losslessly** (1:1 per focus bin), while larger 2D zoom grids (e.g., `12 × 32`) are endpoint-preservingly downsampled to `8 × 8`.

### 5.2 Wire Format of `0x81ec` (3D Image-Circle Table)

When `pana_caps & 0x0020` is set, command `0x81ec` returns a 6-byte header (`[n_zoom, n_focus, ..., n_aperture, ...]`) followed by little-endian `uint16_t` image-circle radii $R_{\text{circle}}$ in **µm** (typically `11,440 µm .. 14,900 µm`). From $R_{\text{circle}}$, the shim extracts the per-zoom-bin sensor-shift margin relative to the Four Thirds sensor half-diagonal ($10\,910\,\mu\text{m}$), capped at the body's reference IBIS stroke limit ($600\,\mu\text{m}$):

$$\text{body\_cap}_{\mu\text{m}} = \min\!\big(\max(R_{\text{circle}} - 10910,\ 0),\ 600\big)$$

### 5.3 Converting Angular OIS Throw to Image-Plane Stroke & Computing the Ratio

Because angular shake translates to larger linear image-plane motion at longer focal lengths ($\Delta x = f \cdot \theta$), the lens's angular OIS throw (`ois_deg_q10`) is converted into equivalent **image-plane stroke in µm** at the live focal length $f_{\text{mm}}$:

$$\text{lens\_cap}_{\mu\text{m}} = \left\lfloor \frac{\text{ois\_deg\_q10}}{1024} \cdot \frac{\pi}{180} \cdot 1000 \cdot f_{\text{mm}} \right\rfloor \approx \frac{\text{ois\_deg\_q10} \cdot f_{\text{mm}} \cdot 1117}{65536}$$

The raw optical-authority ratio on Panasonic's `0..200` (`0.5%`) scale is then the lens's share of total combined Pitch/Yaw stroke capacity:

$$\text{raw\_lens}_{200} = \left\lfloor \frac{200 \cdot \text{lens\_cap}_{\mu\text{m}}}{\text{body\_cap}_{\mu\text{m}} + \text{lens\_cap}_{\mu\text{m}}} \right\rfloor$$

### 5.4 The `31%` and `80%` Snap Thresholds

Rather than running both actuators continuously down to tiny percentages (where a low-authority actuator contributes phase lag or calibration error without meaningfully extending total stroke), the MFT Dual I.S. 2 split applies two optical-authority snap thresholds:

| Raw Ratio (`raw_lens_200`) | Effective Lens Share | Effective Body Pitch/Yaw Share | Practical Behavior |
|---|---:|---:|---|
| **`< 31%` (`< 62 / 200`)** | **`0%`** (`0 / 200`) | **`100%`** (`128 / 128`) | **Body-only Pitch/Yaw + Roll/XY.** Lens OIS is parked via `SetActLv` (`[0, 0, 0, 0]`) and the body IBIS MCU Sync-IS scaler is disarmed (`0x4C = 0`). Used at wide/short focal lengths and macro distances where body IBIS dominates. |
| **`31% .. 80%` (`62 .. 160 / 200`)** | **`raw_lens_200 / 200`** | **`round((200 - raw) * 128 / 200)`** | **Active Dual I.S. 2 split.** Both stabilizers share Pitch/Yaw complementarily ($\text{lens} + \text{body} = 100\%$) plus `100%` body Roll/X/Y. Delivered per-frame in `SetActLv` (`[lens_share_200, 0x80]`) and IBIS MCU `0x4C = 1, 0xF7/0xF8 = body_share_128`. |
| **`> 80%` (`> 160 / 200`)** | **`100%`** (`200 / 200`) | **`0%`** (`0 / 128`) | **Lens-only Pitch/Yaw + Body Roll/XY.** At super-telephoto focal lengths where optical leverage overwhelms sensor shift, lens OIS takes 100% of Pitch/Yaw while body IBIS focuses entirely on Roll + X/Y. |

### 5.5 Resulting Splits Across Representative Focal-Length Regimes

Assuming typical optical OIS angular throws (`0.30°–0.40°`) and a `600 µm` body IBIS stroke budget:

| Lens Regime | Typical `0x81ea` Throw | Focal Length / Focus | `lens_cap` vs `body_cap` | Raw Ratio | Final Split (Lens / Body P/Y) |
|---|---|---|---:|---:|---|
| **Short macro prime (`30 mm`, tested)** | `307` (`0.30°`) → `102` (`0.10°`) | 30 mm @ ∞ / 1:1 Macro | `156` / `52 µm` vs `600 µm` | `20.5%` / `7.5%` | **`0%` / `100%`** (`< 31%` snap) |
| **Standard zoom (`12–60 mm`)** | `307` (`0.30°`) | 12 mm / 60 mm | `62` / `313 µm` vs `540`/`600 µm` | `10.0%` / `34.0%` | **`0%` / `100%`** @ 12 mm → **`34%` / `66%`** @ 60 mm |
| **Medium telephoto zoom (`35–100 mm`)** | `410` (`0.40°`) | 35 mm / 50 mm / 100 mm | `244` / `349` / `698 µm` vs `600 µm` | `28.5%` / `36.5%` / `53.5%` | **`0%` / `100%`** @ 35 mm → **`36.5%` / `63.5%`** @ 50 mm → **`53.5%` / `46.5%`** @ 100 mm |
| **Telephoto zoom (`100–300 mm`)** | `307` (`0.30°`) → `285` | 100 mm / 300 mm | `523` / `1457 µm` vs `600 µm` | `46.5%` / `70.5%` | **`46.5%` / `53.5%`** @ 100 mm → **`70.5%` / `29.5%`** @ 300 mm |
| **Telephoto prime (`200 mm`)** | `409` (`0.40°`) | 200 mm @ ∞ | `1394 µm` vs `595 µm` | `70.0%` | **`70.0%` / `30.0%`** |
| **Dual I.S. 1 telephoto (`45–150 mm`, tested)** | n/a | 45–150 mm | — | — | **`100%` / `0%`** (Pitch/Yaw) + `100%` Body Roll/XY |

---

## 6. Current Implementation & Remaining Gaps

### Implemented (v1.3)
- **Dual I.S. 1 (`(caps & 0x000C) == 0`):** Full mount handshake (`0x81ed → 0xe0ff → 0xe0fe → 0x81ee(0x0002)`), Body Pitch/Yaw `0/128`, Body Roll/X/Y `100%`, immediate post-mount IBIS MCU sync (zero hot-swap stale-frame carryover).
- **Dual I.S. 2 (`(caps & 0x000C) != 0`):** Full mount handshake + `0x81ea`/`0x81ec` caching (`DynamicLutCache`), live dynamic split computation (`DualIsShim::compute_dynamic_split()`), per-frame `SetActLv` (`0x6010`) 2-byte control-word injection (`[lens_share_200, 0x80]` or `[0, 0, 0, 0]` park), and synchronized IBIS MCU `setprm` (`0x4C/0xF7/0xF8`) arming/disarming.

### Remaining Gaps
1. **Closed-loop `0x81ee` optical-displacement bias:** The 9-byte `0x81ee` reply's `axis_0`/`axis_1` optical displacement values are currently unpacked for telemetry, while the body IBIS MCU bias parameters (`param 0xF9` / `0xFA`) remain `0`. Feeding live lens displacement into `0xF9/0xFA` could further tighten multi-second drift cancellation.
2. **Real-camera validation inside the `31%–80%` active split band:** Dynamic weighting has been verified on real hardware with the 30 mm Macro (`< 31%` band) and unit-tested against synthetic wide-to-telephoto optical curves (`12 mm` through `300 mm`), but has not yet been field-tested on a telephoto Dual I.S. 2 lens.
