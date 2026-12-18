#pragma once
/**
 * @file dual_is_shim.hpp
 * @brief Olympus OM-D E-M1 (v4.6) IBIS <-> MFT Panasonic Dual I.S. Async Protocol Shim.
 *
 * Asynchronous SSC Bus Architecture
 * ---------------------------------
 * On the Olympus E-M1 v4.6, `oly_mft_ssc_submit(a0 = pkt)` is asynchronous:
 * it records `pkt` at `[0x606B0DC4]`, starts the SSC hardware transfer, and returns
 * immediately. When the lens responds, the SSC completion handler invokes
 * `pkt->callback(pkt, status)`.
 *
 * Therefore, `DualIsShim`:
 *   1. Keeps its single `OlyMftPkt active_pkt` in persistent RAM (never on the stack).
 *   2. Guarantees at most one SSC transaction is in flight (`FLAG_XFER_IN_FLIGHT`).
 *   3. Chains mount-time MFT handshake commands (`0x81ed` -> `0xe0fd` -> `0x81e8` ->
 *      `0x81eb` -> `0x81ea` -> `0x81ec` -> `0xe0ff` -> `0xe0fe` -> `0x81ee`) purely
 *      via `pkt->callback`.
 *   4. Coalesces overlapping runtime `0x81ee` updates (`FLAG_CTRL_PENDING`) so the
 *      newest control word is transmitted as soon as the in-flight transfer finishes.
 *
 * Activation (`Lens I.S. Priority` Menu Setting)
 * ----------------------------------------------
 * - Olympus lenses: shim never runs (100% stock behavior).
 * - Switchless Panasonic Dual I.S. lenses:
 *     * `Lens I.S. Priority = Off`: stock Olympus 5-axis Body IBIS only (lens OIS parked).
 *     * `Lens I.S. Priority = On`:  coordinated 5-axis Dual I.S. (Dual I.S. 1 or 2).
 */

#include "mft_protocol.hpp"
#include <stddef.h>
#include <stdint.h>

namespace mft {

/// Compact cached summary of a lens's 0x81ea (optical OIS angular stroke in Q10 deg) and
/// 0x81ec (image circle in um) tables, stored in unused uncached RAM (0xA0A7E9C0) on target.
struct DynamicLutCache {
    uint8_t  valid_share;      ///< 1 if 0x81ea table cached
    uint8_t  valid_circle;     ///< 1 if 0x81ec image-circle samples cached
    uint8_t  src_n_focus;      ///< original 0x81ea n_focus (buf[0])
    uint8_t  src_n_zoom;       ///< original 0x81ea n_zoom  (buf[1])
    uint8_t  stored_n_focus;   ///< <= 64 when src_n_zoom == 1, else <= 8
    uint8_t  stored_n_zoom;    ///< 1 when src_n_zoom == 1, else <= 8
    uint8_t  circle_n_zoom;    ///< <= 8 zoom samples of image circle (um)
    uint8_t  src_circle_zoom;  ///< original 0x81ec n_zoom
    uint16_t share_q10[64];    ///< 128 B: exact 1D focus LUT (primes) or 8x8 focus x zoom grid
    uint16_t circle_um[8];     ///<  16 B: wide-open image-circle radius (um) across zoom
};
static_assert(sizeof(DynamicLutCache) == 152u, "DynamicLutCache size check");

/// Result of computing the live complementary Pitch/Yaw split for a lens at (fl, zoom, focus).
struct DynamicSplitResult {
    uint16_t ois_deg_q10;      ///< Lens OIS optical angular stroke (Q10 degrees)
    uint16_t lens_cap_um;      ///< Lens OIS image-plane stroke (um)
    uint16_t body_cap_um;      ///< Body IBIS image-plane stroke budget (um)
    uint8_t  raw_lens_200;     ///< Unclamped ratio (0..200)
    uint8_t  lens_share_200;   ///< Final lens share (0..200: 0, 62..160, or 200)
    uint8_t  body_share_128;   ///< Complementary body IBIS share (0..128 Q7)
};

/// Hardware/firmware abstraction callbacks (bound to MN10300 ROM/RAM on target,
/// or to a deferred-IRQ async bus mock in the host test suite).
struct PlatformHooks {
    /// Submit an asynchronous raw MFT packet over the E-M1 SSC bus.
    /// `pkt` remains owned by the SSC driver until `pkt->callback(pkt, status)` is invoked.
    bool (*mft_submit)(OlyMftPkt* pkt, void* user_ctx);

    /// Read E-M1's live Q7 lens share `u8[0x606b18ba]` (0..128) and active flag.
    void (*read_oly_blc_state)(uint8_t* out_lens_share_128,
                               bool* out_blc_active,
                               void* user_ctx);

    /// Return true when E-M1 Custom Menu `Lens I.S. Priority` (setting 0xDEB1) is ON.
    bool (*is_lens_is_priority_on)(void* user_ctx);

    /// Acquire a temporary mount-time DMA RX scratch buffer (64-byte aligned).
    uint8_t* (*acquire_mount_scratch)(size_t* out_cap_bytes, void* user_ctx);

    /// Release the temporary mount-time DMA RX scratch buffer on completion or error.
    void (*release_mount_scratch)(uint8_t* buf, void* user_ctx);

    /// Release E-M1's high-level MFT command queue lock once the async handshake finishes.
    void (*release_mft_bus_lock)(void* user_ctx);

    /// Optional pointer to E-M1's `OlyLensInfoBlcIs` table (nullptr in direct IBIS-MCU mode).
    OlyLensInfoBlcIs* oly_blc_info;

    /// Optional pointer to E-M1's `blc_valid` flag (nullptr in direct IBIS-MCU mode).
    uint8_t* oly_blc_valid_flag;

    /// Optional pointer to E-M1's runtime `OlyLensStateBlcIs` (nullptr in direct IBIS-MCU mode).
    OlyLensStateBlcIs* oly_blc_state;

    /// Optional diagnostic EXIF ASCII buffers (nullptr in production builds to preserve stock EXIF).
    char* exif_lens_serial_12;
    char* exif_lens_name_32;

    /// Optional external DynamicLutCache slot (0xA0A7E9C0 on MN10300 target; host may pass nullptr).
    DynamicLutCache* lut_cache;

    /// Opaque context forwarded to callbacks (nullptr on MN10300 target).
    void* user_ctx;
};

/// Async mount-time MFT handshake stages (advanced on each `pkt->callback`).
enum class MountStage : uint8_t {
    Idle = 0,
    ReadCaps_81ED,
    SendBodyCaps_E0FD,
    ReadHeader_81E8,
    ReadMeta_81EB,
    ReadShareLut_81EA,
    ReadCircleTable_81EC,
    SendStrokeBudget_E0FF,
    SendStrokeBudget_E0FE,
    Ready,
    Error,
};

/**
 * @brief Persistent runtime state (<= 256 bytes on 32-bit MN10300, placed in
 *        guaranteed-allocated uncached 64-byte-aligned RAM at 0xA0A7E800..0xA0A7E967).
 *
 *        `rx_81ee_buf` is placed first with `alignas(64)` because E-M1's SSC DMA
 *        engine enforces 64-byte alignment on every `pkt->rx_dma_buf`.
 *        All members are zero-initialized so the singleton lives strictly in `.bss`
 *        (`.data == 0`, requiring no ROM->RAM startup copier).
 */
struct DualIsShimState {
    alignas(64) uint8_t rx_81ee_buf[64]; ///< 64-byte-aligned DMA RX buffer (0x81ee 9-B reply & 0x81e8 8-B hdr)
    MountStage          stage;
    uint8_t             flags;
    PanaDualIsCtrlWord  last_ctrl;
    PanaDualIsCtrlWord  pending_ctrl;
    uint16_t            pana_caps;
    uint16_t            lens_fw_ver;
    uint16_t            lens_id;
    uint16_t            last_stroke_budget_um;
    uint16_t            base_circle_um;
    uint8_t             circle_n_zoom;
    uint8_t             probe_pad;
    Pana81e8Header      hdr_81e8;
    int16_t             ois_base_0;
    int16_t             ois_base_1;
    uint16_t            ois_clamp_param;
    uint16_t            mount_scratch_cap;
    uint8_t*            mount_scratch;
    OlyMftPkt           active_pkt;
};
static_assert(sizeof(void*) != 4 || sizeof(DualIsShimState) <= 256u,
              "On 32-bit MN10300, DualIsShimState must fit inside SHIM_RAM!");
static_assert(offsetof(DualIsShimState, rx_81ee_buf) == 0,
              "rx_81ee_buf must be at offset 0 for 64-byte DMA alignment!");

/**
 * @brief Freestanding Async MFT Dual I.S. <-> Olympus E-M1 IBIS Protocol Shim.
 */
class DualIsShim {
public:
    static constexpr uint8_t FLAG_CTRL_INIT       = 0x01u;
    static constexpr uint8_t FLAG_OIS_BASE_VALID  = 0x02u;
    static constexpr uint8_t FLAG_HAS_CIRCLE_81EC = 0x04u;
    static constexpr uint8_t FLAG_XFER_IN_FLIGHT  = 0x08u;
    static constexpr uint8_t FLAG_CTRL_PENDING    = 0x10u;
    static constexpr uint8_t FLAG_BUS_LOCK_HELD   = 0x20u;

    static constexpr uint16_t SSC_STATUS_OK_ZERO  = 0x0000u; ///< Normal SSC completion
    static constexpr uint16_t SSC_STATUS_OK_6CF0  = 0x6CF0u; ///< Valid short SSC completion

    /// Bind platform hooks (and optionally an external state slot).
    void init(const PlatformHooks& hooks, DualIsShimState* external_state = nullptr);

    /// Reset runtime state and release any active mount scratch buffer.
    void reset();

    // ------------------------------------------------------------------------
    // Pure Protocol & Geometry Conversion Primitives
    // ------------------------------------------------------------------------

    static uint16_t calc_stroke_budget_um(uint32_t lens_circle_um,
                                          uint16_t body_limit_um = geom::BODY_STROKE_LIMIT_UM);

    static PanaDualIsCtrlWord translate_oly_share_to_pana(uint8_t oly_lens_share_128,
                                                          bool blc_active,
                                                          bool still_flag = false,
                                                          bool yaw_panning = false,
                                                          bool pitch_panning = false);

    static Pana81eeReply unpack_81ee_reply(const uint8_t raw[9]);

    static uint16_t lookup_lens_circle_um(const uint8_t* circle_buf, size_t buf_len,
                                          uint8_t zoom_idx,
                                          uint8_t focus_enc = 0,
                                          uint16_t ap_val = 0);

    static uint16_t lookup_share_permille(const uint8_t* share_buf, size_t buf_len,
                                          uint8_t zoom_idx, uint8_t focus_idx);

    static bool cache_81ea_table(const uint8_t* share_buf, size_t buf_len, DynamicLutCache* cache);
    static bool cache_81ec_table(const uint8_t* circle_buf, size_t buf_len, DynamicLutCache* cache);

    static uint16_t lookup_cached_ois_deg_q10(const DynamicLutCache* cache,
                                              uint8_t zoom_idx,
                                              uint8_t focus_enc,
                                              uint8_t total_zoom_steps = 0);

    static uint16_t lookup_cached_circle_um(const DynamicLutCache* cache,
                                            uint8_t zoom_idx,
                                            uint8_t total_zoom_steps = 0);

    static DynamicSplitResult compute_dynamic_split(uint16_t pana_caps,
                                                    uint16_t focal_len_mm,
                                                    uint16_t ois_deg_q10,
                                                    uint16_t lens_circle_um,
                                                    uint16_t body_limit_um = geom::BODY_STROKE_LIMIT_UM);

    DynamicSplitResult evaluate_live_split(uint16_t focal_len_mm,
                                           uint8_t zoom_idx,
                                           uint8_t focus_enc,
                                           uint8_t total_zoom_steps = 0,
                                           uint16_t body_limit_um = geom::BODY_STROKE_LIMIT_UM) const;

    const DynamicLutCache* lut_cache() const { return lut_cache_; }

    // ------------------------------------------------------------------------
    // Async Lifecycle & Runtime Hook Handlers
    // ------------------------------------------------------------------------

    /**
     * @brief Kick off the asynchronous mount-time Dual I.S. handshake.
     *
     * When `pana_cap_flags == 0`, starts by querying `0x81ed` to read the lens's
     * 16-bit capability bitfield, then chains the appropriate Dual I.S. 1 or 2
     * initialization sequence purely via `on_mft_pkt_complete()`.
     */
    bool on_pana_lens_mount_start(uint16_t pana_cap_flags,
                                  uint16_t lens_fw_ver,
                                  uint16_t lens_id);

    /**
     * @brief SSC completion callback invoked when `st_->active_pkt` finishes on the MFT bus.
     */
    void on_mft_pkt_complete(OlyMftPkt* pkt, uint16_t status);

    /// Runtime TX hook (coalesces overlapping updates while an SSC transfer is in flight).
    bool on_blc_is_send_ctrl(bool still_flag = false,
                             bool yaw_panning = false,
                             bool pitch_panning = false,
                             bool force_send = false);

    /// Atomic runtime TX hook with cross-task MFT bus lock acquisition.
    bool on_blc_is_sync_tick(bool (*try_acquire_bus_lock)(),
                             bool still_flag = false,
                             bool yaw_panning = false,
                             bool pitch_panning = false);

    /// Optional runtime SetActLv packet extension helper (+0x0c standard / +0x10 power-zoom).
    bool patch_set_act_lv_packet(uint8_t* tx_buf, size_t buf_cap, bool is_ez_lens) const;

    /// Unpack a 9-byte `0x81ee` lens telemetry reply.
    void on_pana_81ee_reply(const uint8_t raw_reply[9]);

    /// Optional diagnostic telemetry formatter (no-op when EXIF buffers are nullptr).
    void write_probe_to_exif() const;

    // ------------------------------------------------------------------------
    // Accessors
    // ------------------------------------------------------------------------

    MountStage stage() const { return st_ ? st_->stage : MountStage::Idle; }
    bool is_ready() const { return st_ && st_->stage == MountStage::Ready; }
    bool is_xfer_in_flight() const { return st_ && (st_->flags & FLAG_XFER_IN_FLIGHT) != 0; }
    bool is_enabled_by_menu() const;
    uint16_t pana_caps() const { return st_ ? st_->pana_caps : 0; }
    uint16_t last_stroke_budget_um() const { return st_ ? st_->last_stroke_budget_um : 0; }
    PanaDualIsCtrlWord last_ctrl_word() const {
        return st_ ? st_->last_ctrl : PanaDualIsCtrlWord{200u, 0x00u};
    }
    const Pana81e8Header& header_81e8() const { return st_->hdr_81e8; }
    const uint8_t* last_81ee_raw() const { return st_ ? st_->rx_81ee_buf : nullptr; }

    /// Mark that the caller transferred ownership of E-M1's MFT bus queue lock to this chain.
    void acquire_bus_lock_ownership() {
        if (st_) st_->flags |= FLAG_BUS_LOCK_HELD;
    }

    /// Evaluates whether Dual I.S. should be active for a mounted Panasonic MFT lens:
    ///   - Switchless lens (bit 1 == 0): gated by Custom Menu `Lens I.S. Priority` (ON/OFF).
    ///   - Physical barrel-switch lens (bit 1 == 1): gated by barrel OIS switch (bit 2 == 1).
    ///     [EXPERIMENTAL / UNTESTED ON HARDWARE]
    static bool is_dual_is_enabled_for_lens(uint8_t pana_flag, bool menu_priority_on);

    static void ssc_callback_trampoline(OlyMftPkt* pkt, uint16_t status);

private:
    bool submit_async_mft(uint8_t cmd_type, uint8_t cmd_code,
                          uint16_t arg, void* rx_dma_buf, uint16_t host_rx_cap);
    bool submit_runtime_81ee(PanaDualIsCtrlWord ctrl);
    void advance_mount_from(MountStage completed);
    void populate_olympus_blc_table(uint16_t stroke_budget_um);
    void release_mount_scratch();
    void release_bus_lock_if_held();
    void fail_mount(uint16_t ssc_status);

    PlatformHooks    hooks_{};
    DualIsShimState  local_state_{};
    DualIsShimState* st_{nullptr};
    DynamicLutCache* lut_cache_{nullptr};
};

} // namespace mft

// ============================================================================
// C-Linkage Entry Points for MN10300 Code-Cave Hooks & Host Tests
// ============================================================================

extern "C" {

mft::DualIsShim* shim_get_instance();
int  shim_hook_mount_pana_start(uint16_t pana_cap_flags, uint16_t lens_fw_ver, uint16_t lens_id);
int  shim_hook_blc_send_ctrl(uint8_t still_flag, uint8_t yaw_pan, uint8_t pitch_pan, uint8_t force);
int  shim_hook_patch_set_act_lv(uint8_t* tx_buf, uint32_t buf_cap, uint8_t is_ez_lens);
void shim_hook_on_81ee_reply(const uint8_t raw_reply[9]);
void shim_ssc_callback_trampoline(mft::OlyMftPkt* pkt, uint16_t status);
int  shim_on_mount_complete();
int  shim_is_stage3_active();
void shim_stage3_on_0x67_cmd(void* req_ptr);
void shim_refresh_dynamic_split();
int  shim_patch_set_act_lv_6010(uint8_t* ois_slot);

} // extern "C"
