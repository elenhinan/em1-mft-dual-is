# Olympus OM-D E-M1 (Mark I, Firmware v4.6) Camera Patch Architecture

This document covers the camera-side architecture, memory layout, hooked routines, and IBIS microcontroller (MCU) integration required to build and apply the Dual I.S. patch to **Olympus OM-D E-M1 (Mark I) firmware Version 4.6**.

---

## 1. Firmware Image & Memory Layout

The E-M1 Mark I firmware update container (`E1099999.BIN`, `69,206,016` bytes) consists of 4 sections (`OE\x10\x90` magic header, payload, and 32-byte checksum footer where `sum32(hdr + decoded_payload + ftr) == 0`). Only **Section 0** (main MN10300 RTOS firmware, load address `0x40300000`, runtime virtual base `0x6DAF1020`, `17,825,728` bytes) is modified; Sections 1–3 remain byte-for-byte identical.

### Code Cave & Uncached RAM Placement

| Region | Address / Offset | Size | Purpose |
|---|---|---|---|
| **ROM Code Cave** | `sec0 + 0x0DEFF0` (`VA 0x6DBD0010`) | 32,752 B available (~8.1 KiB used) | Unused `0xFF` region in Section 0; holds compiled C++20 shim and MN10300 assembly hooks (does not overlap community Focus Stacking / AF-MF patches at `0x026FF0..0x027C28`) |
| **Shim `.bss` RAM** | `0xA0A7E800..0xA0A7E93F` | 320 B (64-byte aligned) | Uncached RAM inside unused `OlyLensInfoBlcIs::l_is_sense_s0..s2`; holds `g_shim` singleton & 64B-aligned `rx_81ee_buf` (`.data == 0`, zero startup copier needed) |
| **Control & Sync State** | `0xA0A7E950..0xA0A7E95D` | 14 B | `done_magic` (`+0`: `0x50524F42`), `done_lens_id` (`+4`), `sync_calls` (`+6`), `rx_81ee_cnt` (`+7`), `fast_active` (`+8`), `body_share_128` (`+9`), `bc_sync_armed` (`+10`), `lens_share_200` (`+11`), `dual_is_2_mode` (`+12`), `set_act_lv_flags` (`+13`) |
| **Async IBIS Param Buf** | `0xA0A7E970..0xA0A7E9AF` | 64 B | Static 36-byte `bc_sio_req` + `param_ids[5]` + `param_vals[5]` inside unused `LENS_INFO_BLC_MACRO` for non-blocking FIFO `cmd 0x23` packets |
| **Dynamic LUT Cache** | `0xA0A7E9C0..0xA0A7EA57` | 152 B | `DynamicLutCache` inside unused `LENS_INFO_BLC_MACRO`; holds cached `0x81ea` (`ois_deg_q10[64]`) and `0x81ec` (`circle_margin_8[8]`) tables for zero-allocation dynamic Dual I.S. 2 split lookups |

---

## 2. Hooked & Patched Functions (13 Hooks Total)

All 13 hooks are 5- or 6-byte inline `jmp` patches (`0xDC <rel32>` + optional `0xCB` nop) applied by [scripts/patch_em1_dual_is.py](../scripts/patch_em1_dual_is.py) and implemented in [src/mn103_hooks.S](../src/mn103_hooks.S).

### A. Mount Handshake & IS Mode Selection

| Hook | Section 0 Off | Runtime VA | Target Function | Behavior |
|---|---:|---:|---|---|
| **1a** | `0x134281` | `0x6DC252A1` | `oly_mft_mount_c1fa_done()` | Intercepts standard MFT lens mount completion (`0xC1FA`). Passes Olympus lenses straight through (`pana_flag & 1 == 0`); for Panasonic lenses, keeps the MFT queue lock (`0x606B0898`) held while running the async `0x81ed → ... → 0x81ee` handshake, then drains the queue (`0x6DC2909D`). |
| **1b** | `0x134340` | `0x6DC25360` | `oly_mft_mount_c1fb_done()` | Same hook for the extended mount callback (`0xC1FB`). |
| **2** | `0x16DC7F` | `0x6DC5EC9F` | `oly_is_select_mode()` | Reached only for switchless Panasonic OIS lenses when Custom Menu `Lens I.S. Priority` (`0xDEB1`) is `On`. Overrides stock Lens-OIS-only (`is#type = 1`) to enable **both** Body IBIS (`is#type = 0`) and Lens OIS (`is#lens#en = 1`, `is#lens#act = 1`, `is#lens#typ = 2`). |
| **2b** | `0x16DC97` | `0x6DC5ECB7` | `oly_is_select_mode()` | **[EXPERIMENTAL / UNTESTED ON HARDWARE]** Reached only for Panasonic OIS lenses with a physical barrel OIS switch when the switch is `ON` (`lens_info[+0x2114]` bits 0–2 set). Enables **both** Body IBIS (`is#type = 0`) and Lens OIS (`is#lens#en = 1`, `is#lens#act = 1`, `is#lens#typ = 1`). Flipping the barrel switch `OFF` bypasses this hook and runs stock 5-axis Body IBIS only. |

### B. IBIS MCU Pitch/Yaw Gain Scaling (All 5 Start Sites)

The E-M1 drives its external `bc` (Blurring Correction) IBIS MCU through a 6-level state ladder (`u16 bc_level @ 0x606B27C6`, Levels `0..6`). Stock firmware passes hardcoded `[128, 128]` (`100%` Yaw, `100%` Pitch) into every IBIS start command. Hooks 3a–3d substitute the live `body_share_128` (`0` for Dual I.S. 1; dynamically weighted `0..128` for Dual I.S. 2) whenever Dual I.S. is active (`done_magic == 0x50524F42`, `fast_active == 1`, `is#lens#act @ 0x606B2E35 == 1`):

| Hook | Section 0 Off | Runtime VA | Target Function | IBIS Command |
|---|---:|---:|---|---|
| **3a** | `0x157E06` | `0x6DC48E26` | `oly_bc_start_ibis_main()` | `cmd 0x12` still-capture IBIS start (`Level 5 → 6`) |
| **3a2** | `0x157E1A` | `0x6DC48E3A` | `oly_bc_start_ibis_main()` | `cmd 0x18` movie / LV IBIS start (`Level 5 → 6`) |
| **3b** | `0x157EC1` | `0x6DC48EE1` | `oly_bc_start_ibis_exposure()` | `cmd 0x12` shutter-curtain exposure window (`Level 6`) |
| **3c** | `0x15869F` | `0x6DC496BF` | `oly_bc_cmd16_start_lv_async()` | `cmd 0x16` async Live View / S1 half-press start (`Level 3 → 4`) + non-blocking FIFO `cmd 0x23` arm/disarm |
| **3d** | `0x157C3D` | `0x6DC48C5D` | `oly_bc_cmd16_start_lv_sync()` | `cmd 0x16` sync Live View / S1 start (`Level 3 → 4`) + non-blocking FIFO `cmd 0x23` arm/disarm |

### C. IBIS MCU `setprm` (`cmd 0x23`) Sync-IS Parameter Injection

Hardware testing showed that the E-M1's external IBIS MCU ignores the `[yaw, pitch]` gain bytes in `cmd 0x12 / 0x16 / 0x18` unless its Sync-IS scaling parameters are explicitly armed via `cmd 0x23` (`setprm`):

- **`param 0x4C (76) = 1`** — enable Sync-IS Pitch/Yaw gain scaling (`0` = standalone 5-axis IBIS)
- **`param 0xF7 (247) = body_share_128`** — Body Yaw gain (`0..128`)
- **`param 0xF8 (248) = body_share_128`** — Body Pitch gain (`0..128`)
- **`param 0xF9 (249) = 0`, `param 0xFA (250) = 0`** — Sync-IS lens-gyro bias inputs (zeroed)

To ensure these parameters are armed before the very first half-press (including after cold boot and after menu open/close, which reloads IBIS EEPROM defaults at Level `1 → 2`) and cleanly disarmed (`0x4C = 0, 0xF7 = 128, 0xF8 = 128`) when switching to `Lens I.S. Priority = Off` or an Olympus lens, all three blocking parameter-packet sites plus Hooks 3c/3d are hooked:

| Hook | Section 0 Off | Runtime VA | Target Function | Purpose |
|---|---:|---:|---|---|
| **4a** | `0x157D31` | `0x6DC48D51` | `oly_bc_start_ibis_main()` | Piggybacks `0x4C/0xF7/0xF8/0xF9/0xFA` (or disarm) onto pre-exposure `oly_bc_send_param_pkt` |
| **4b** | `0x15178F` | `0x6DC427AF` | `oly_bc_send_lens_params()` | Piggybacks Sync-IS params during initial lens-to-IBIS parameter upload |
| **4c** | `0x1525F4` | `0x6DC43614` | `oly_bc_send_eeprom_params()` | Appends Sync-IS params at the **end** of Level `1 → 2` EEPROM defaults (boot & menu exit), synchronously ACKed before `cmd 0x08` and `cmd 0x16` |

In addition, **Hooks 3c and 3d** (as well as post-mount `_oly_target_notify_stage3_ready`, eliminating frame-1 stale gain carryover across lens hot-swaps) call `_oly_stage3_bc_sync_params_async()`, which refreshes the dynamic split (`_shim_refresh_dynamic_split`) and enqueues a non-blocking `cmd 0x23` packet onto the IBIS MCU's FIFO SIO work queue (`oly_bc_sio_tx_enqueue @ 0x6DC46BB0`) strictly ahead of `cmd 0x16` with zero blocking semaphores. Whenever the dynamic split snaps to `100%` Body (`body_share_128 >= 128`), both the async and blocking paths cleanly disarm `0x4C = 0, 0xF7 = 128, 0xF8 = 128`.

### D. Per-Frame `SetActLv` (`0x6010`) Dual I.S. 2 Extension

| Hook | Section 0 Off | Runtime VA | Target Function | Purpose |
|---|---:|---:|---|---|
| **5** | `0x135536` | `0x6DC26556` | `oly_mft_append_set_act_lv_ois_0x6010()` | For Dual I.S. 2 lenses (`dual_is_2_mode == 1`), refreshes the dynamic split from live zoom/focus/focal length (`LENS_INFO_GLOBAL +0x2C/+0x32/+0x3A/+0x24A`), appends the 2-byte `[lens_share_200, flags]` control word (returning `4` bytes instead of `2`), and parks lens OIS (`[0, 0, 0, 0]`) when the split snaps to `0%` Lens / `100%` Body. Leaves Dual I.S. 1 and Olympus lenses completely untouched (`2` bytes). |

---

## 3. Runtime Synchronization Flow

```mermaid
flowchart TD
    MNT["Power On / Lens Mount<br/>(0xC1FA / 0xC1FB)"] --> H1["Hooks 1a/1b<br/>shim_on_mount_complete()"]
    H1 --> CHK{"Panasonic MFT lens?<br/>(lens_info +0x2114 bit 0)"}
    CHK -- "No (Olympus lens)" --> STK["Clear flags, drain MFT queue<br/>(100% stock IBIS)"]
    CHK -- "Yes" --> HS["Hold MFT queue lock (0x606B0898)<br/>Async handshake: 0x81ed -> ... -> 0x81ee<br/>Cache 0x81ea & 0x81ec into DynamicLutCache"]
    HS --> SPLIT{"Dual I.S. 2 (caps & 0x0C)<br/>or Dual I.S. 1?"}
    SPLIT -- "Dual I.S. 2" --> D2["Compute dynamic split (31%/80% snap)<br/>lens_share_200 + body_share_128"]
    SPLIT -- "Dual I.S. 1" --> D1["body_share_128 = 0 (0%)<br/>lens: 0x81ee(0x0002) (100%)"]
    D2 --> RDY["Set fast_active, re-run oly_is_select_mode()<br/>Enqueue immediate cmd 0x23 sync, release MFT lock"]
    D1 --> RDY

    RDY --> SEL["oly_is_select_mode() — Hook 2"]
    SEL --> MENU{"Lens I.S. Priority<br/>(0xDEB1) == On?"}
    MENU -- "Off" --> OFF["is#type=0, is#lens#act=0<br/>Hooks 3c/4a-c disarm 0x4C=0, 0xF7/F8=128"]
    MENU -- "On" --> ON["is#type=0 (Body ON), is#lens#act=1 (Lens ON)"]

    ON --> LV["Per-Frame Live View & Half-Press S1<br/>Hook 5 (SetActLv 0x6010: [lens_share, flags] or park)<br/>Hook 4c (Lv 1->2) + Hooks 3c/3d (Lv 3->4): refresh split + cmd 0x23 -> cmd 0x16"]
    LV --> S2["Full-Press S2 Exposure<br/>Hook 4a (refresh split + cmd 0x23) -> Hooks 3a/3b (cmd 0x12)"]
```

---

## 4. MN10300 ABI & Build Constraints

- **Classic MN10300 ISA only:** The E-M1 Mark I's main CPU executes classic MN10300 instructions (`d0..d3`, `a0..a3`). Do **not** compile with `-mam33` / `-mam33-2` (`r0..r7` / `e0..e7` extended registers will fault on hardware).
- **Caller-side frame ABI:** E-M1 ROM callees expect the caller's `call TARGET, [regs], framesize` to match the callee's `ret [regs], framesize`. Every non-leaf assembly wrapper allocates its own stack frame (`add -12, sp`) before any `call` and returns via `ret` (never `rets`).
- **Zero `.data` / zero heap:** All C++ state is zero-initialized in `.bss` (`320 B`), compiled with `-ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -nostdlib`.
- **Direct IBIS-MCU control (no native `bc_blc` semaphore coupling):** Native Olympus Sync-IS (`bc_blc`, controlled by `0x606B2841`) expects an Olympus `0x67` private-protocol lens reply and blocks on an internal semaphore if that lens-side reply never arrives. Keeping `0x606B2841 = 0` and driving the IBIS MCU directly via `cmd 0x23` + `cmd 0x12/0x16/0x18` avoids any semaphore deadlock while retaining full 5-axis coordination.
