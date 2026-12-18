/**
 * @file mn103_hooks.S
 * @brief MN10300 target hooks and ABI trampolines for Olympus OM-D E-M1 (Mark I, v4.6).
 *
 * Placement:
 *   - Section 0 unused 0xFF code cave: offset 0x0DEFF0..0x0E6FE0 (VA 0x6DBD0010, 32,752 bytes).
 *   - Coexists cleanly with community Focus Stacking / Panasonic AF-MF patches.
 *
 * Target ABI (Olympus E-M1 Mark I v4.6 MN10300):
 *   - Callee-saved registers: {d2, d3, a2, a3}
 *   - Caller-saved registers: {d0, d1, a0, a1}
 *   - Inline hooks patch 5-6 bytes with `jmp cave` (0xDC rel32) + 0xCB nop padding,
 *     save/restore all 8 GP registers around C++ calls, execute displaced instructions,
 *     and jump back to the original continuation site.
 */

#ifdef __MN10300__
    .section .text.shim_trampolines, "ax"
    .global _oly_stage2_mount_complete_hook
    .global _oly_stage3_is_select_hook
    .global _oly_stage3_is_select_sw_hook
    .global _oly_stage3_ibis_gain_3a
    .global _oly_stage3_ibis_gain_3a2
    .global _oly_stage3_ibis_gain_3b
    .global _oly_stage3_ibis_gain_3c
    .global _oly_stage3_ibis_gain_3d
    .global _oly_stage3_bc_param_4a
    .global _oly_stage3_bc_param_4b
    .global _oly_stage3_bc_param_4c
    .global _oly_stage3_set_act_lv_ext
    .global _oly_target_mft_submit
    .global _oly_target_ssc_callback_entry
    .global _oly_target_read_blc_state
    .global _oly_target_is_lens_is_priority_on
    .global _oly_target_get_deb1_raw
    .global _oly_target_acquire_scratch
    .global _oly_target_release_scratch
    .global _oly_target_release_mft_bus_lock
    .global _oly_target_try_acquire_mft_bus_lock
    .global _oly_target_notify_stage3_ready

/* Safe inline-hook register save/restore macros.
 * Reserves (0..11, sp) as MN10300 outgoing call area (return-PC slot at (0,sp) + spill area). */
.macro SHIM_SAVE_ALL_REGS
    add     -48, sp
    mov     d0, (12, sp)
    mov     d1, (16, sp)
    mov     d2, (20, sp)
    mov     d3, (24, sp)
    mov     a0, (28, sp)
    mov     a1, (32, sp)
    mov     a2, (36, sp)
    mov     a3, (40, sp)
.endm

.macro SHIM_RESTORE_ALL_REGS
    mov     (12, sp), d0
    mov     (16, sp), d1
    mov     (20, sp), d2
    mov     (24, sp), d3
    mov     (28, sp), a0
    mov     (32, sp), a1
    mov     (36, sp), a2
    mov     (40, sp), a3
    add     48, sp
.endm

/* Olympus E-M1 v4.6 section_0 ROM symbols provided by scripts/mn103_cave.ld.
 * Each ROM callee uses caller-side `call TARGET, [regs], framesize` matching its `ret`. */
    .extern OLY_GET_MENU_SETTING    /* 0x6DB33907: ret [d2,d3], 12 */
    .extern OLY_RTOS_WORK_POST      /* 0x6DB3BEAA: ret [d2,a2,a3], 24 */
    .extern OLY_IRQ_LOCK            /* 0x6DB2581C: ret [d2], 8     */
    .extern OLY_IRQ_UNLOCK          /* 0x6DB25861: ret [d2], 8     */
    .extern OLY_MFT_SSC_SUBMIT      /* 0x6DC333CC: ret [d2,a2], 16 */
    .extern OLY_MFT_RX_BUF_ALLOC    /* 0x6DC10321: ret [], 16      */
    .extern OLY_MFT_RX_BUF_FREE     /* 0x6DC10356: ret [], 16      */
    .extern OLY_MFT_CMD_QUEUE_DRAIN /* 0x6DC2909D: ret [], 4       */
    .extern OLY_BC_STORE_SYNC_FLAGS /* 0x6DC41F77: retf [], 0      */
    .extern OLY_BC_PARAM_ALLOC      /* 0x6DC46A3F: ret [], 4       */
    .extern OLY_BC_PARAM_FREE       /* 0x6DC46A51: ret [], 4       */
    .extern OLY_BC_SIO_ADD_PARAM    /* 0x6DC46A5B: ret [d2], 24    */
    .extern OLY_BC_SEND_PARAM_PKT   /* 0x6DC4695E: ret [a2], 8     */
    .extern OLY_BC_SIO_TX_ENQUEUE   /* 0x6DC46BB0: ret [d2,a2], 12 */
    .extern OLY_BC_SET_BLCIS_LENS   /* 0x6DC4A5E9: ret [d2,d3,a2,a3], 20 */
    .extern OLY_IS_START_LV_TIMER   /* 0x6DC5EA77: ret [], 8             */
    .extern OLY_IS_SELECT_MODE      /* 0x6DC5EC51: ret [d2,d3,a2], 20    */
    .extern OLY_RET_IS_SELECT_STOCK /* 0x6DC5ECA5 */
    .extern OLY_RET_IS_SELECT_STORE /* 0x6DC5ECBE */
    .extern OLY_RET_IBIS_GAIN_3A    /* 0x6DC48E2C */
    .extern OLY_RET_IBIS_GAIN_3A2   /* 0x6DC48E3F */
    .extern OLY_RET_IBIS_GAIN_3B    /* 0x6DC48EE6 */
    .extern OLY_RET_IBIS_GAIN_3C    /* 0x6DC496C5 */
    .extern OLY_RET_IBIS_GAIN_3D    /* 0x6DC48C62 */
    .extern OLY_RET_BC_PARAM_4A     /* 0x6DC48D56 */
    .extern OLY_RET_BC_PARAM_4B     /* 0x6DC427B4 */
    .extern OLY_RET_BC_PARAM_4C     /* 0x6DC43619 */
    .extern _shim_ssc_callback_trampoline
    .extern _shim_on_mount_complete
    .extern _shim_is_stage3_active
    .extern _shim_refresh_dynamic_split
    .extern _shim_patch_set_act_lv_6010

/* Hooks 1a/1b @ 0x6DC252A1 (0xC1FA) & 0x6DC25360 (0xC1FB) — MFT mount-complete callbacks.
 * Both sites displace `call 0x6DC2909D, [], 4` and end with `ret [d2,a2], 16`.
 * At entry, E-M1's high-level MFT queue lock (0x606B0898) is held. If our C++ mount
 * handler returns 1, the async chain holds the lock until completion and releases it via
 * _oly_target_release_mft_bus_lock (0x6DC2909D), preventing concurrent SSC collisions. */
_oly_stage2_mount_complete_hook:
    exthu   d2
    cmp     0, d2                      /* skip handshake if mount command returned an error */
    bne     .L_stage2_drain_now
    mov     (0x606B0DC4), d0           /* SSC_ACTIVE_PKT_PTR == 0? */
    cmp     0, d0
    bne     .L_stage2_drain_now
    SHIM_SAVE_ALL_REGS
    call    _shim_on_mount_complete, [], 0
    cmp     0, d0
    bne     .L_mount_owns_lock
    SHIM_RESTORE_ALL_REGS
.L_stage2_drain_now:
    call    OLY_MFT_CMD_QUEUE_DRAIN, [], 4
    ret     [d2,a2], 16
.L_mount_owns_lock:
    SHIM_RESTORE_ALL_REGS
    ret     [d2,a2], 16

/* MN10300 ABI rule: `call TARGET, [regs], imm8` writes the return PC into *(sp + 0)
 * without decrementing sp first. Every non-leaf function allocates a stack frame (`add -12, sp`)
 * before any `call` and returns via `ret [regs], framesize` (`rets` is strictly leaf-only). */

/* void oly_target_release_mft_bus_lock(void* unused) */
_oly_target_release_mft_bus_lock:
    add     -12, sp
    call    OLY_MFT_CMD_QUEUE_DRAIN, [], 4
    ret     [], 12

/* bool oly_target_try_acquire_mft_bus_lock(void) */
_oly_target_try_acquire_mft_bus_lock:
    movm    [d2], (sp)
    add     -12, sp
    mov     3, d0
    call    OLY_IRQ_LOCK, [d2], 8
    mov     d0, d2
    mov     (0x606B0898), a0           /* MFT_QUEUE_ACTIVE_CMD == 0? */
    cmp     0, a0
    bne     .L_bus_lock_busy
    mov     (0x606B0DC4), a0           /* SSC_ACTIVE_PKT_PTR == 0? */
    cmp     0, a0
    bne     .L_bus_lock_busy
    mov     0xA0A7E800, a0             /* valid non-zero sentinel */
    mov     a0, (0x606B0898)
    clr     d0
    movhu   d0, (0x606B083C)           /* clear pending cancel flag */
    mov     d2, d0
    call    OLY_IRQ_UNLOCK, [d2], 8
    mov     1, d0
    ret     [d2], 16
.L_bus_lock_busy:
    mov     d2, d0
    call    OLY_IRQ_UNLOCK, [d2], 8
    clr     d0
    ret     [d2], 16

/* void oly_target_notify_stage3_ready(void)
 * Re-runs oly_is_select_mode(), arms the 800ms half-press IBIS timer on boot, and
 * immediately enqueues a non-blocking FIFO cmd 0x23 (setprm) so IBIS MCU gains reflect
 * the newly mounted lens on frame 1 (preventing stale state across lens hot-swaps). */
_oly_target_notify_stage3_ready:
    add     -12, sp
    call    OLY_IS_SELECT_MODE, [d2,d3,a2], 20
    call    OLY_IS_START_LV_TIMER, [], 8
    movbu   (0xA0A7E958), d0           /* stage3_active_fast (1 == menu ON, 0 == menu OFF) */
    call    _oly_stage3_bc_sync_params_async, [], 0
    ret     [], 12

/* bool oly_target_mft_submit(OlyMftPkt* pkt [d0 -> a0], void* unused) */
_oly_target_mft_submit:
    mov     (0x606B0DC4), a1           /* active SSC packet ptr (0 == bus idle) */
    cmp     0, a1
    bne     .L_ssc_busy
    add     -12, sp
    mov     d0, a0                     /* ROM expects OlyMftPkt* in a0 */
    call    OLY_MFT_SSC_SUBMIT, [d2,a2], 16
    mov     1, d0
    ret     [], 12
.L_ssc_busy:
    clr     d0
    rets

/* void oly_target_ssc_callback_entry(a0 = OlyMftPkt* pkt, d0 = uint16_t status)
 * Adapts ROM callback ABI (a0=pkt, d0=status) -> GCC ABI (d0=pkt, d1=status). */
_oly_target_ssc_callback_entry:
    mov     d0, d1
    mov     a0, d0
    jmp     _shim_ssc_callback_trampoline

/* uint8_t* oly_target_acquire_scratch(size_t* out_cap [d0], void* unused) */
_oly_target_acquire_scratch:
    movm    [a2], (sp)
    add     -12, sp
    mov     d0, a2
    call    OLY_MFT_RX_BUF_ALLOC, [], 16
    cmp     0, a0
    beq     .L_alloc_fail
    mov     4096, d0
    mov     d0, (a2)
    ret     [a2], 16
.L_alloc_fail:
    clr     d0
    mov     d0, (a2)
    ret     [a2], 16

/* void oly_target_release_scratch(uint8_t* buf [d0 -> a0], void* unused) */
_oly_target_release_scratch:
    mov     d0, a0
    cmp     0, a0
    beq     .L_free_done
    add     -12, sp
    call    OLY_MFT_RX_BUF_FREE, [], 16
    ret     [], 12
.L_free_done:
    rets

/* void oly_target_read_blc_state(uint8_t* out_share [d0], bool* out_active [d1], void*) */
_oly_target_read_blc_state:
    mov     d0, a0
    mov     d1, a1
    movbu   (0x606B18BA), d0           /* u8 oly_lens_share_128 (0..128) */
    movbu   d0, (a0)
    movhu   (0x606B18B4), d0           /* u16 bc_blc_enabled (0 == enabled) */
    cmp     0, d0
    bne     .L_inactive
    movbu   (0x606B191F), d0           /* u8 bc_blc.blcis_mode (!= 0 == active) */
    cmp     0, d0
    beq     .L_inactive
    movhu   (0x606B1CD4), d0           /* u16 bc_blc.sync_flags */
    cmp     0, d0
    beq     .L_inactive
    mov     1, d0
    bra     .L_store
.L_inactive:
    clr     d0
.L_store:
    movbu   d0, (a1)
    rets

/* Hook 2 @ 0x6DC5EC9F (oly_is_select_mode, displaced 6B: movbu (0x606b2e3e), d0)
 * Reached for switchless Panasonic OIS lenses when Lens I.S. Priority == ON (0xDEB1 == 1).
 * Enables BOTH Body IBIS (is#type = 0) AND Lens OIS (is#lens#en = 1, is#lens#act = 1,
 * is#lens#typ = 2) instead of stock Lens-OIS-only (is#type = 1). */
_oly_stage3_is_select_hook:
    SHIM_SAVE_ALL_REGS
    call    _shim_is_stage3_active, [], 0
    cmp     0, d0
    bne     .L_s3_select_sync_is
    SHIM_RESTORE_ALL_REGS
    movbu   (0x606B2E3E), d0
    jmp     OLY_RET_IS_SELECT_STOCK    /* 0x6DC5ECA5 */
.L_s3_select_sync_is:
    SHIM_RESTORE_ALL_REGS
    movbu   (0x606B2E3E), d0           /* mode_anti_shake: 1 == IS ON, 0 == IS OFF */
    clr     d1                         /* is#type = 0 (Body IBIS enabled) */
    mov     1, d2
    movbu   d2, (4, sp)                /* is#lens#en = 1 */
    clr     d3                         /* is#lens#act = 0 when IS OFF */
    cmp     1, d0
    bne     .L_s3_is_off
    mov     1, d3                      /* is#lens#act = 1 (Lens OIS motor ON) */
.L_s3_is_off:
    mov     2, d2                      /* is#lens#typ = 2 (menu-controlled OIS) */
    jmp     OLY_RET_IS_SELECT_STORE    /* 0x6DC5ECBE */

/* Hook 2b @ 0x6DC5ECB7 (oly_is_select_mode switched-lens branch, displaced 5B:
 * mov 1, d1; movbu d1, (4, sp)). EXPERIMENTAL / UNTESTED ON HARDWARE.
 * Reached only for Panasonic OIS lenses with a physical barrel OIS switch when the
 * barrel switch is ON (lens_info[+0x2114] bits 0, 1, and 2 all set).
 * When the Dual I.S. shim is active, enables BOTH Body IBIS (is#type = 0) AND Lens OIS
 * (is#lens#en = 1, is#lens#act = 1, is#lens#typ = 1) instead of stock Lens-OIS-only.
 * When the barrel switch is flipped OFF, stock ROM @ 0x6DC5ECB5 skips this site and
 * runs standalone 5-axis Body IBIS (is#type = 0, is#lens#act = 0). */
_oly_stage3_is_select_sw_hook:
    SHIM_SAVE_ALL_REGS
    call    _shim_is_stage3_active, [], 0
    cmp     0, d0
    bne     .L_s3_sw_sync_is
    SHIM_RESTORE_ALL_REGS
    mov     1, d1                      /* stock fallback: is#type = 1 (Lens OIS only) */
    movbu   d1, (4, sp)                /* is#lens#en = 1 */
    mov     d1, d3                     /* is#lens#act = 1 */
    mov     d3, d2                     /* is#lens#typ = 1 (switched lens) */
    jmp     OLY_RET_IS_SELECT_STORE    /* 0x6DC5ECBE */
.L_s3_sw_sync_is:
    SHIM_RESTORE_ALL_REGS
    clr     d1                         /* is#type = 0 (Body IBIS enabled) */
    mov     1, d2
    movbu   d2, (4, sp)                /* is#lens#en = 1 */
    mov     1, d3                      /* is#lens#act = 1 (Lens OIS motor ON) */
    /* d2 == 1 -> is#lens#typ = 1 (physical barrel OIS switch) */
    jmp     OLY_RET_IS_SELECT_STORE    /* 0x6DC5ECBE */

/* Hooks 3a, 3a2, 3b, 3c, 3d — IBIS MCU Pitch/Yaw Gain Scaling Hooks.
 * Replaces default 128 (100% Body Pitch/Yaw) with live body_share_128 (0xA0A7E959:
 * dynamically weighted 0..128 for Dual I.S. 2, 0 for Dual I.S. 1) across all 5 IBIS MCU
 * start commands (0x12, 0x16, 0x18). */

/* Hook 3a @ 0x6DC48E26 (cmd 0x12 still start, displaced 6B: mov 128,d0; movbu d0,(1,a1)) */
_oly_stage3_ibis_gain_3a:
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_g3a_stock
    movbu   (0xA0A7E958), d0
    cmp     1, d0
    bne     .L_g3a_stock
    movbu   (0x606B2E35), d0           /* is#lens#act == 1? */
    cmp     1, d0
    bne     .L_g3a_stock
    movbu   (0xA0A7E956), d0
    inc     d0
    movbu   d0, (0xA0A7E956)
    movbu   (0xA0A7E959), d0           /* d0 = body_share_128 */
    movbu   d0, (1, a1)
    jmp     OLY_RET_IBIS_GAIN_3A
.L_g3a_stock:
    mov     128, d0
    movbu   d0, (1, a1)
    jmp     OLY_RET_IBIS_GAIN_3A

/* Hook 3a2 @ 0x6DC48E3A (cmd 0x18 LV/movie start, displaced 5B: mov 128,d0; movbu d0,(a1)) */
_oly_stage3_ibis_gain_3a2:
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_g3a2_stock
    movbu   (0xA0A7E958), d0
    cmp     1, d0
    bne     .L_g3a2_stock
    movbu   (0x606B2E35), d0
    cmp     1, d0
    bne     .L_g3a2_stock
    movbu   (0xA0A7E956), d0
    inc     d0
    movbu   d0, (0xA0A7E956)
    movbu   (0xA0A7E959), d0
    movbu   d0, (a1)
    jmp     OLY_RET_IBIS_GAIN_3A2
.L_g3a2_stock:
    mov     128, d0
    movbu   d0, (a1)
    jmp     OLY_RET_IBIS_GAIN_3A2

/* Hook 3b @ 0x6DC48EE1 (cmd 0x12 exposure start, displaced 5B: mov 128,d2; cmp 0,d1) */
_oly_stage3_ibis_gain_3b:
    mov     (0xA0A7E950), d2
    cmp     0x50524F42, d2
    bne     .L_g3b_stock
    movbu   (0xA0A7E958), d2
    cmp     1, d2
    bne     .L_g3b_stock
    movbu   (0x606B2E35), d2
    cmp     1, d2
    bne     .L_g3b_stock
    movbu   (0xA0A7E956), d2
    inc     d2
    movbu   d2, (0xA0A7E956)
    movbu   (0xA0A7E959), d2
    cmp     0, d1
    jmp     OLY_RET_IBIS_GAIN_3B
.L_g3b_stock:
    mov     128, d2
    cmp     0, d1
    jmp     OLY_RET_IBIS_GAIN_3B

/* Hook 3c @ 0x6DC496BF (cmd 0x16 async LV/S1 start, displaced 6B: mov 128,d0; movbu d0,(12,sp))
 * Unconditionally enqueues non-blocking FIFO cmd 0x23 (setprm: 0x4C/0xF7/0xF8/0xF9/0xFA)
 * strictly ahead of cmd 0x16 when active, or disarms once when switching back to stock IBIS. */
_oly_stage3_ibis_gain_3c:
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_g3c_stock
    movbu   (0xA0A7E958), d0
    cmp     1, d0
    bne     .L_g3c_stock
    movbu   (0x606B2E35), d0
    cmp     1, d0
    bne     .L_g3c_stock
    SHIM_SAVE_ALL_REGS
    mov     1, d0
    call    _oly_stage3_bc_sync_params_async, [], 0
    SHIM_RESTORE_ALL_REGS
    movbu   (0xA0A7E956), d0
    inc     d0
    movbu   d0, (0xA0A7E956)
    movbu   (0xA0A7E959), d0
    movbu   d0, (12, sp)
    jmp     OLY_RET_IBIS_GAIN_3C
.L_g3c_stock:
    movbu   (0xA0A7E95A), d0
    cmp     0, d0
    beq     .L_g3c_disarmed
    SHIM_SAVE_ALL_REGS
    clr     d0
    call    _oly_stage3_bc_sync_params_async, [], 0
    SHIM_RESTORE_ALL_REGS
.L_g3c_disarmed:
    mov     128, d0
    movbu   d0, (12, sp)
    jmp     OLY_RET_IBIS_GAIN_3C

/* Hook 3d @ 0x6DC48C5D (cmd 0x16 sync LV/S1 start, displaced 5B: mov 128,d0; movbu d0,(a1)) */
_oly_stage3_ibis_gain_3d:
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_g3d_stock
    movbu   (0xA0A7E958), d0
    cmp     1, d0
    bne     .L_g3d_stock
    movbu   (0x606B2E35), d0
    cmp     1, d0
    bne     .L_g3d_stock
    SHIM_SAVE_ALL_REGS
    mov     1, d0
    call    _oly_stage3_bc_sync_params_async, [], 0
    SHIM_RESTORE_ALL_REGS
    movbu   (0xA0A7E956), d0
    inc     d0
    movbu   d0, (0xA0A7E956)
    movbu   (0xA0A7E959), d0
    movbu   d0, (a1)
    jmp     OLY_RET_IBIS_GAIN_3D
.L_g3d_stock:
    movbu   (0xA0A7E95A), d0
    cmp     0, d0
    beq     .L_g3d_disarmed
    SHIM_SAVE_ALL_REGS
    clr     d0
    call    _oly_stage3_bc_sync_params_async, [], 0
    SHIM_RESTORE_ALL_REGS
.L_g3d_disarmed:
    mov     128, d0
    movbu   d0, (a1)
    jmp     OLY_RET_IBIS_GAIN_3D

/* void _oly_stage3_bc_sync_params_async(d0 = 1 to arm / 0 to disarm)
 * Enqueues a non-blocking, FIFO-ordered cmd 0x23 (setprm) packet onto E-M1's IBIS MCU
 * SIO queue (oly_bc_sio_tx_enqueue @ 0x6DC46BB0) using unused uncached RAM at 0xA0A7E970..0xA0A7E9AF. */
_oly_stage3_bc_sync_params_async:
    movm    [d2, a2], (sp)
    add     -12, sp
    mov     d0, d2                     /* save arm flag across dynamic split refresh */
    cmp     0, d2
    beq     .L_async_prep_pkt
    call    _shim_refresh_dynamic_split, [], 0
.L_async_prep_pkt:
    mov     0xA0A7E970, a2
    clr     d1
    mov     d1, (a2)                   /* cb = nullptr */
    mov     d1, (4, a2)
    mov     d1, (8, a2)
    mov     35, d1                     /* cmd 0x0023 (setprm) */
    movhu   d1, (12, a2)
    mov     0xA0A7E998, d1
    mov     d1, (20, a2)               /* param_ids ptr */
    mov     0xA0A7E9A0, d1
    mov     d1, (24, a2)               /* param_vals ptr */
    mov     0xA0A7E998, a0
    mov     0xA0A7E9A0, a1
    cmp     0, d2
    beq     .L_async_disarm
    movbu   (0xA0A7E959), d2           /* d2 = live body_share_128 (0..128) */
    cmp     128, d2                    /* if dynamic split snapped to 100% Body, disarm Sync-IS scaler */
    bge     .L_async_disarm
    mov     5, d1
    movhu   d1, (16, a2)               /* count = 5 */
    mov     76, d1                     /* 0x4C = Sync-IS gain scaling enable */
    movbu   d1, (a0)
    mov     247, d1                    /* 0xF7 = Body Yaw gain */
    movbu   d1, (1, a0)
    mov     248, d1                    /* 0xF8 = Body Pitch gain */
    movbu   d1, (2, a0)
    mov     249, d1                    /* 0xF9 = lens gyro bias X */
    movbu   d1, (3, a0)
    mov     250, d1                    /* 0xFA = lens gyro bias Y */
    movbu   d1, (4, a0)
    mov     1, d1
    movhu   d1, (a1)                   /* 0x4C = 1 */
    movhu   d2, (2, a1)                /* 0xF7 = body_share_128 */
    movhu   d2, (4, a1)                /* 0xF8 = body_share_128 */
    clr     d1
    movhu   d1, (6, a1)                /* 0xF9 = 0 */
    movhu   d1, (8, a1)                /* 0xFA = 0 */
    mov     0xA5, d2
    bra     .L_async_send
.L_async_disarm:
    mov     3, d1
    movhu   d1, (16, a2)               /* count = 3 */
    mov     76, d1
    movbu   d1, (a0)
    mov     247, d1
    movbu   d1, (1, a0)
    mov     248, d1
    movbu   d1, (2, a0)
    clr     d1
    movhu   d1, (a1)                   /* 0x4C = 0 */
    mov     128, d1
    movhu   d1, (2, a1)                /* 0xF7 = 128 */
    movhu   d1, (4, a1)                /* 0xF8 = 128 */
    clr     d2
.L_async_send:
    mov     a2, a0
    call    OLY_BC_SIO_TX_ENQUEUE, [d2, a2], 12
    exthu   d0
    cmp     0, d0
    bne     .L_async_ret
    movbu   d2, (0xA0A7E95A)
.L_async_ret:
    ret     [d2, a2], 20

/* void _oly_stage3_bc_append_sync_params(d0 = bc_param_pkt*)
 * Appends IBIS MCU Sync-IS parameters (0x4C, 0xF7, 0xF8, 0xF9, 0xFA) onto an existing
 * bc_param_pkt in Hooks 4a, 4b, and 4c (or disarms cleanly when inactive). */
_oly_stage3_bc_append_sync_params:
    movm    [d2, a2], (sp)
    add     -12, sp
    mov     d0, a2
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_bp_check_disarm
    movbu   (0xA0A7E958), d0
    cmp     1, d0
    bne     .L_bp_check_disarm
    movbu   (0x606B2E35), d0
    cmp     1, d0
    bne     .L_bp_check_disarm
    call    _shim_refresh_dynamic_split, [], 0
    movbu   (0xA0A7E959), d2
    cmp     128, d2                    /* 100% Body IBIS -> disarm Sync-IS scaler cleanly */
    bge     .L_bp_check_disarm
    mov     a2, a0
    mov     76, d0
    mov     1, d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     247, d0
    mov     d2, d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     248, d0
    mov     d2, d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     249, d0
    clr     d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     250, d0
    clr     d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     0xA5, d0
    movbu   d0, (0xA0A7E95A)
    ret     [d2, a2], 20
.L_bp_check_disarm:
    movbu   (0xA0A7E95A), d0
    cmp     0, d0
    beq     .L_bp_done
    mov     a2, a0
    mov     76, d0
    clr     d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     247, d0
    mov     128, d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    mov     a2, a0
    mov     248, d0
    mov     128, d1
    call    OLY_BC_SIO_ADD_PARAM, [d2], 24
    clr     d0
    movbu   d0, (0xA0A7E95A)
.L_bp_done:
    ret     [d2, a2], 20

/* Hook 4a @ 0x6DC48D51 (oly_bc_start_ibis_main, displaced 5B: call oly_bc_send_param_pkt,[a2],8) */
_oly_stage3_bc_param_4a:
    SHIM_SAVE_ALL_REGS
    mov     a0, d0
    call    _oly_stage3_bc_append_sync_params, [], 0
    mov     (28, sp), a0
    call    OLY_BC_SEND_PARAM_PKT, [a2], 8
    mov     d0, (12, sp)
    SHIM_RESTORE_ALL_REGS
    jmp     OLY_RET_BC_PARAM_4A

/* Hook 4b @ 0x6DC427AF (oly_bc_send_lens_params, displaced 5B: call oly_bc_send_param_pkt,[a2],8) */
_oly_stage3_bc_param_4b:
    SHIM_SAVE_ALL_REGS
    mov     a0, d0
    call    _oly_stage3_bc_append_sync_params, [], 0
    mov     (28, sp), a0
    call    OLY_BC_SEND_PARAM_PKT, [a2], 8
    mov     d0, (12, sp)
    SHIM_RESTORE_ALL_REGS
    jmp     OLY_RET_BC_PARAM_4B

/* Hook 4c @ 0x6DC43614 (oly_bc_send_eeprom_params, Level 1->2 wake on boot & menu exit,
 * displaced 5B: call oly_bc_send_param_pkt,[a2],8). Appends Sync-IS params at the end
 * of the EEPROM defaults packet so defaults never overwrite 0x4C/0xF7/0xF8 before cmd 0x08/0x16. */
_oly_stage3_bc_param_4c:
    SHIM_SAVE_ALL_REGS
    mov     a0, d0
    call    _oly_stage3_bc_append_sync_params, [], 0
    mov     (28, sp), a0
    call    OLY_BC_SEND_PARAM_PKT, [a2], 8
    mov     d0, (12, sp)
    SHIM_RESTORE_ALL_REGS
    jmp     OLY_RET_BC_PARAM_4C

/* Hook 5 @ 0x6DC26556 (oly_mft_append_set_act_lv_ois_0x6010, displaced 5B:
 * movbu d0,(1,a2); mov 2,d0; followed by ret [a2,a3],12).
 * For Dual I.S. 2 lenses (0xA0A7E95C == 1), appends the 2-byte Panasonic OIS control word
 * [lens_share_200, flags] at +0x0C/+0x0D (returning d0 = 4 bytes appended) and parks lens OIS
 * cleanly when dynamic weighting snaps to 0% Lens / 100% Body. */
_oly_stage3_set_act_lv_ext:
    movbu   d0, (1, a2)                /* displaced original instruction @ 0x6DC26556 */
    mov     (0xA0A7E950), d0
    cmp     0x50524F42, d0
    bne     .L_s3_sal_stock
    movbu   (0xA0A7E95C), d0           /* dual_is_2_mode == 1? */
    cmp     1, d0
    bne     .L_s3_sal_stock
    SHIM_SAVE_ALL_REGS
    mov     a2, d0                     /* arg0 (d0) = uint8_t* ois_slot (&tx_buf[+0x0A]) */
    call    _shim_patch_set_act_lv_6010, [], 0
    mov     d0, (12, sp)               /* preserve appended byte count (2 or 4) in d0 */
    SHIM_RESTORE_ALL_REGS
    ret     [a2, a3], 12
.L_s3_sal_stock:
    mov     2, d0                      /* displaced original instruction @ 0x6DC26559 */
    ret     [a2, a3], 12

/* uint8_t oly_target_get_deb1_raw(void) */
_oly_target_get_deb1_raw:
    add     -12, sp
    mov     57009, d0                  /* 0xDEB1 = Custom Menu Lens I.S. Priority */
    mov     0, a0
    clr     d1
    call    OLY_GET_MENU_SETTING, [d2,d3], 12
    extbu   d0
    ret     [], 12

/* bool oly_target_is_lens_is_priority_on(void* unused) */
_oly_target_is_lens_is_priority_on:
    add     -12, sp
    mov     57009, d0                  /* 0xDEB1 = Custom Menu Lens I.S. Priority */
    mov     0, a0
    clr     d1
    call    OLY_GET_MENU_SETTING, [d2,d3], 12
    extbu   d0
    cmp     1, d0
    bne     .L_prio_off
    mov     1, d0
    ret     [], 12
.L_prio_off:
    clr     d0
    ret     [], 12
#endif
