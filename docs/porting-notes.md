# Porting Notes: Adapting Dual I.S. Synchronization to Other Camera Models or Firmware Versions

This document is a concise technical reference for a developer or AI system porting this Dual I.S. interoperability shim to a different Olympus/OM System camera body or a different firmware version.

> **Reminder:** The code and hardcoded addresses in this repository target **Olympus OM-D E-M1 (Mark I) firmware v4.6** exclusively. Every camera-specific address, struct offset, and calling convention must be re-identified for any other model or firmware version.

---

## 1. Camera-Side Functional Requirements

Regardless of CPU architecture (MN10300, ARMv7, ARM64) or RTOS, a target camera firmware needs **six** integration points to coordinate Panasonic Dual I.S. 1 & 2 lenses with body IBIS:

### Requirement 1 — Asynchronous MFT Wire Transport & Bus Serialization
- **What is needed:** A callable low-level MFT packet submission routine (equivalent to E-M1's `oly_mft_ssc_submit`), a DMA-safe RX buffer allocator, and a way to serialize custom packets against the camera's own MFT command queue so two packets are never in flight simultaneously.
- **How E-M1 v4.6 implements it:**
  - Hooks the end of the mount-complete callbacks (`0xC1FA` / `0xC1FB` @ `0x6DC252A1` & `0x6DC25360`) **before** `oly_mft_cmd_queue_drain()` releases the queue lock (`0x606B0898`).
  - Uses a persistent `OlyMftPkt` struct and 64-byte-aligned uncached DMA buffer (`0xA0A7E800`), advancing the mount state machine strictly from the SSC completion callback (`on_mft_pkt_complete()`), and calling `oly_mft_cmd_queue_drain()` only when the final `0x81ee` completes or fails.
  - **Thread/IRQ context:** `on_mft_pkt_complete()` runs inside the SSC completion callback — never block, sleep, or allocate from non-IRQ-safe heaps inside it.

### Requirement 2 — Lens Identification & Vendor Gating
- **What is needed:** Read-only access to the attached lens descriptor (`LENS_INFO_CHARACTER` + vendor protocol flag) so the shim activates **only** for Panasonic MFT lenses, re-runs cleanly on hot-swaps, and never interferes with Olympus/OM or third-party lenses.
- **How E-M1 v4.6 implements it:**
  - Checks `lens_info[+0x2114] & 1` (Panasonic MFT private protocol flag).
  - Reads the 16-bit **model ID** at `LENS_INFO_CHARACTER + 0x06` (`+0x242`; note `+0x240` is the 2-byte maker ID `0x0002`, identical across all Panasonic lenses — using the maker ID by mistake breaks hot-swapping between two Panasonic lenses!) and firmware version at `+0x27C`.

### Requirement 3 — Simultaneous Body IBIS + Lens OIS Mode Selection
- **What is needed:** A hook in the camera's IS policy/mode selector so that when a compatible Panasonic OIS lens is attached and enabled by user preference (e.g. `Lens I.S. Priority = On`), the body keeps **both** Body IBIS enabled **and** Lens OIS active (via `SetActLv` `0x6080`) instead of forcing mutual exclusion.
- **How E-M1 v4.6 implements it:**
  - Hooks `oly_is_select_mode()` (`0x6DC5EC9F`, switchless Panasonic + `Lens I.S. Priority == On` branch).
  - Sets `is#type = 0` (Body IBIS enabled) while preserving `is#lens#en = 1`, `is#lens#act = 1` (Lens OIS motor enabled when IS is on), and `is#lens#typ = 2`.
  - Reads menu setting `0xDEB1` (`Lens I.S. Priority`) live via `oly_get_menu_setting()` so toggling `Off ↔ On` works without rebooting.
  - Note on boot race: if the camera's UI/IS app initializes before the ~15 ms async mount handshake finishes, return active optimistically for Panasonic lenses and revert via `oly_is_select_mode()` if `0x81ed` fails (`MountStage::Error`).

### Requirement 4 — Body IBIS Pitch/Yaw Gain Scaling (Without Breaking Roll/X/Y)
- **What is needed:** Every path that starts or configures body IBIS (Live View / half-press S1, still pre-release, exposure curtain window, movie mode) must scale **Body Pitch & Yaw** to the complement of the lens's Pitch/Yaw share (`0%` for Dual I.S. 1; dynamically weighted `0..100%` for Dual I.S. 2), while keeping **Body Roll + X/Y shift at 100%**.
- **How E-M1 v4.6 implements it:**
  - Patches all 5 IBIS MCU start-command gain sites (`cmd 0x12`, `cmd 0x16` async/sync, `cmd 0x18`) from hardcoded `128` (`100%`) to live `body_share_128` (`0..128`).
  - **Critical hardware insight:** On E-M1, modifying only the start-command gain bytes is **not sufficient** — the external IBIS MCU ignores them unless its Sync-IS scaling parameter (`param 0x4C = 1`) and axis gain parameters (`param 0xF7 = body_share_128`, `param 0xF8 = body_share_128`, `param 0xF9 = 0`, `param 0xFA = 0`) are sent via `cmd 0x23` (`setprm`) **before** `cmd 0x16` / `cmd 0x12`.
  - **Clean disarm & hot-swap safety:** Whenever switching to `Lens I.S. Priority = Off`, mounting an Olympus lens, or when dynamic weighting snaps to `100%` Body (`body_share_128 >= 128`), explicitly send `param 0x4C = 0`, `0xF7 = 128`, `0xF8 = 128`. Also enqueue an immediate post-mount `cmd 0x23` update inside `_oly_target_notify_stage3_ready` so hot-swapping lenses never carries stale IBIS gains into frame 1.

### Requirement 5 — Surviving IBIS Sleep / Menu Wake Cycles
- **What is needed:** Camera bodies frequently power down or reset the IBIS MCU (or reload EEPROM defaults) when entering menus, playback, or sleep. Any cached "already armed" flag in main-CPU RAM will go stale across a menu open/close cycle!
- **How E-M1 v4.6 implements it:**
  - Hooks `oly_bc_send_eeprom_params()` (`0x6DC43614`) at Level `1 → 2` wake so `0x4C/0xF7/0xF8/0xF9/0xFA` are appended at the **end** of EEPROM defaults and synchronously ACKed before servo start (`cmd 0x08`).
  - Unconditionally enqueues a non-blocking FIFO `cmd 0x23` packet ahead of `cmd 0x16` in `oly_bc_cmd16_start_lv_async()` (`0x6DC496BF`) and `oly_bc_cmd16_start_lv_sync()` (`0x6DC48C5D`) using the camera's own SIO work queue (`oly_bc_sio_tx_enqueue @ 0x6DC46BB0`) — zero blocking semaphores, zero deadlock risk.
  - **Deadlock caution:** Never call a semaphore-blocking `bc` SIO routine from inside a work-queue callback that runs on the same worker thread that processes SIO completions. Use the non-blocking FIFO enqueue path instead.

### Requirement 6 — Per-Frame `SetActLv` Control-Word Extension & Live Zoom/Focus Reads (Dual I.S. 2)
- **What is needed:** For Dual I.S. 2 lenses, mount-time `0x81ee` alone is not sufficient — the body must also append the 2-byte `[lens_share_200, flags]` control word to the per-frame `SetActLv` OIS packet (`0x6010` / `0x6080`), or park lens OIS (`[0, 0, 0, 0]`) when dynamic weighting snaps below the `31%` threshold. Computing the live split requires read-only access to the current focal length, zoom index, and focus distance.
- **How E-M1 v4.6 implements it:**
  - Persists `0x81ea` (optical OIS angular throw, Q10 degrees) and `0x81ec` (image-circle margins) into a static 152-byte `DynamicLutCache` (`0xA0A7E9C0`) during mount.
  - Reads live `focal_len_mm`, `zoom_pos`, `focus_pos`, and `wide_fl_mm` from `LENS_INFO_GLOBAL` (`+0x3A`, `+0x2C`, `+0x32`, `+0x24A`).
  - Hooks `oly_mft_append_set_act_lv_ois_0x6010()` (`0x6DC26556`, Hook 5) to refresh the split and append `[lens_share_200, 0x80]` (returning `4` bytes) or park `[0x00, 0x00, 0x00, 0x00]` when `lens_share_200 == 0`.

---

## 2. How to Validate That Lens OIS & Body IBIS Are Synchronized (Not Fighting)

Never judge stabilization solely by listening for IBIS actuator noise — two uncoordinated stabilizers running at 100% each produce **200% over-compensation** (a twitchy viewfinder and double-blurred exposures). Validate using all three checks:

1. **Native Olympus EXIF MakerNote Telemetry (`FocusInfo` tag `0x1600`, 192-byte blob):**
   - **Byte `3` (active IS bitmask):**
     - `0x01` / `0x09` = Body IBIS only
     - `0x18` = Lens OIS only
     - **`0x19`** (`0x10 | 0x08 | 0x01`) = **Both Body IBIS and Lens OIS active simultaneously**
   - **Bytes `0x29..0x34` (six signed `int16_t` LE actuator counters — Body Pitch/Yaw + Roll/X/Y):**
     - **Dual I.S. 1 (`body_share = 0`):** The first four values **must be `(0, 0, 0, 0)`** while the last two (Roll/X/Y) are non-zero. If the first four are non-zero, the IBIS MCU did not latch `param 0x4C = 1 / 0xF7 = 0 / 0xF8 = 0`.
     - **Dual I.S. 2 (`body_share = 64`):** All six values are non-zero, with Pitch/Yaw amplitude roughly halved relative to standalone IBIS.
     - **Olympus lens or `Lens I.S. Priority = Off`:** Byte `3` reverts to `0x01`/`0x09` and all six counters return to full 100% standalone range.
2. **Telephoto Point-Light / Live View Shake Test (Dual I.S. 1):**
   - Zoom to ≥150 mm (`300 mm` equiv.) and half-press the shutter in Live View. Over-compensation (`100% + 100%`) is immediately visible as a jumpy/twitchy viewfinder that calms down when you release half-press. Properly synchronized Dual I.S. 1 feels calm and locked on the very first half-press after both cold boot and menu `Off → On`.
   - Shoot handheld at `1/10 s` on distant point lights or high-contrast text, comparing `Off` vs. `On`.
3. **Transition Matrix Test (Single Power Cycle):**
   - Boot with `Off` → shoot → toggle `On` (no reboot) → verify **shot #1** logs `0x19` and `(0, 0, 0, 0, ...)` → toggle `Off` → verify immediate return to `0x01` → hot-swap to a Dual I.S. 2 lens → toggle `On` → hot-swap to an Olympus control lens → verify stock EXIF and IBIS.

---

## 3. Porting Checklist (Constants & Offsets to Re-Identify)

When targeting a different camera body or firmware version, every item below must be located and verified against the new firmware image:

- [ ] **Firmware container format & checksum:** Header magic, section count, payload transform (if any), and checksum algorithm/location.
- [ ] **CPU ISA & calling convention:** Exact instruction set variant (e.g. MN10300 vs. AM33 vs. ARMv7/ARM64), caller- vs. callee-saved registers, and stack-frame ABI.
- [ ] **Unused ROM code cave:** Guaranteed-unused (`0xFF` or `0x00`) executable space and its runtime virtual load base.
- [ ] **Guaranteed-allocated uncached RAM:** Persistent 64-byte-aligned (or DMA-aligned) RAM for `DualIsShimState` (~256–320 B), control flags (~16 B), async IBIS parameter packet (~64 B), and `DynamicLutCache` (~152 B).
- [ ] **Lens info structure:** Global pointer to `lens_info`, offsets to Panasonic private-protocol flag, 16-bit MFT model ID, firmware version, live focal length / zoom / focus positions, and (if using optional diagnostic mode) lens name/serial buffers.
- [ ] **Per-frame `SetActLv` OIS builder:** Function that packs the lens OIS actuator bytes into `SetActLv` (`0x6010` / `0x6080`) so Dual I.S. 2 lenses receive the 2-byte `[lens_share_200, flags]` extension (or park bytes).
- [ ] **MFT SSC wire layer:** `mft_submit` entry point & packet descriptor layout, completion callback ABI & OK status codes, DMA RX buffer alloc/free, active-packet busy pointer, high-level MFT command queue lock, and queue drain routine.
- [ ] **IS mode selector & menu setting:** Menu getter routine + setting ID for `Lens I.S. Priority` (or equivalent), IS mode selection function, `is#type` and `is#lens#act` RAM flags, and half-press LV timer arm function.
- [ ] **IBIS MCU command & parameter pipeline:** All start-command gain sites (`cmd 0x12`, `0x16` async/sync, `0x18`, or model-equivalent), blocking `setprm` (`cmd 0x23`) sites (exposure start, lens init, and Level `1 → 2` EEPROM reload), non-blocking FIFO SIO enqueue routine, and exact Sync-IS enable/gain parameter IDs (`0x4C`, `0xF7`, `0xF8`, `0xF9`, `0xFA` on E-M1 v4.6).
- [ ] **Physical OIS switch lenses (optional extension):** On E-M1 v4.6, Hook 2 targets only the switchless-lens branch of `oly_is_select_mode()`. Supporting Panasonic lenses with physical barrel OIS switches requires also hooking the switched-lens branch and gating `0x81ee` scaling on the physical switch state (`G_OIS_SW_INFO`).
