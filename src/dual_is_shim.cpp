/**
 * @file dual_is_shim.cpp
 * @brief Freestanding C++20 asynchronous implementation of the Olympus OM-D E-M1 (v4.6)
 *        IBIS <-> MFT Panasonic Dual I.S. interoperability shim.
 */

#include "dual_is_shim.hpp"

#ifdef __MN10300__
// Minimal freestanding memcpy/memset required by GCC struct assignment under -nostdlib.
extern "C" {
__attribute__((optimize("no-tree-loop-distribute-patterns")))
void* memset(void* dst, int val, size_t n) {
    auto* p = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(val);
    return dst;
}

__attribute__((optimize("no-tree-loop-distribute-patterns")))
void* memcpy(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
void oly_target_notify_stage3_ready(void);
}
#endif

namespace mft {

namespace {

inline void zero_bytes(void* dst, size_t n) {
    auto* p = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

inline uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

inline int32_t read_s32_le(const uint8_t* p) {
    const uint32_t u = static_cast<uint32_t>(p[0]) |
                       (static_cast<uint32_t>(p[1]) << 8) |
                       (static_cast<uint32_t>(p[2]) << 16) |
                       (static_cast<uint32_t>(p[3]) << 24);
    return static_cast<int32_t>(u);
}

inline int16_t clamp_s16(int32_t v, int16_t lo, int16_t hi) {
    if (v > hi) return hi;
    if (v < lo) return lo;
    return static_cast<int16_t>(v);
}

inline void write_u16_le(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

// Statically allocated singleton (zero heap, zero __cxa_atexit runtime).
DualIsShim g_shim;
#ifndef __MN10300__
DynamicLutCache g_host_lut_cache;
#endif

} // namespace

/// Freestanding uppercase hex encoder (no libc / snprintf). Writes 2*n chars + '\0'.
void encode_hex_upper(const uint8_t* src, size_t n, char* dst) {
    static constexpr char HEX[16] = {
        '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F'
    };
    for (size_t i = 0; i < n; ++i) {
        dst[i * 2u]      = HEX[(src[i] >> 4) & 0x0Fu];
        dst[i * 2u + 1u] = HEX[src[i] & 0x0Fu];
    }
    dst[n * 2u] = '\0';
}

// ============================================================================
// Lifecycle
// ============================================================================

void DualIsShim::init(const PlatformHooks& hooks, DualIsShimState* external_state) {
    hooks_ = hooks;
    st_ = external_state ? external_state : &local_state_;
#ifndef __MN10300__
    lut_cache_ = hooks.lut_cache ? hooks.lut_cache : &g_host_lut_cache;
#else
    lut_cache_ = hooks.lut_cache;
#endif
    zero_bytes(st_, sizeof(DualIsShimState));
    if (lut_cache_) {
        zero_bytes(lut_cache_, sizeof(DynamicLutCache));
    }
    st_->last_ctrl       = PanaDualIsCtrlWord{200u, 0x00u};
    st_->pending_ctrl    = PanaDualIsCtrlWord{200u, 0x00u};
    st_->hdr_81e8        = Pana81e8Header{{0, 0, 0}, 0x0400u};
    st_->ois_clamp_param = 50u;
}

void DualIsShim::reset() {
    if (!st_) {
        st_ = &local_state_;
    }
    release_mount_scratch();
    zero_bytes(st_, sizeof(DualIsShimState));
    if (lut_cache_) {
        zero_bytes(lut_cache_, sizeof(DynamicLutCache));
    }
    st_->last_ctrl       = PanaDualIsCtrlWord{200u, 0x00u};
    st_->pending_ctrl    = PanaDualIsCtrlWord{200u, 0x00u};
    st_->hdr_81e8        = Pana81e8Header{{0, 0, 0}, 0x0400u};
    st_->ois_clamp_param = 50u;
}

void DualIsShim::release_mount_scratch() {
    if (st_->mount_scratch && hooks_.release_mount_scratch) {
        hooks_.release_mount_scratch(st_->mount_scratch, hooks_.user_ctx);
    }
    st_->mount_scratch = nullptr;
    st_->mount_scratch_cap = 0;
}

bool DualIsShim::is_dual_is_enabled_for_lens(uint8_t pana_flag, bool menu_priority_on) {
    if ((pana_flag & 0x01u) == 0u) {
        return false; // Not a Panasonic OIS lens
    }
    if ((pana_flag & 0x02u) != 0u) {
        // Physical barrel OIS switch present: active when barrel switch is ON (bit 2 == 1).
        // EXPERIMENTAL / UNTESTED ON HARDWARE.
        return (pana_flag & 0x04u) != 0u;
    }
    // Switchless Panasonic OIS lens: controlled by Custom Menu `Lens I.S. Priority`.
    return menu_priority_on;
}

bool DualIsShim::is_enabled_by_menu() const {
    if (!hooks_.is_lens_is_priority_on) {
        return true;
    }
    return hooks_.is_lens_is_priority_on(hooks_.user_ctx);
}

// ============================================================================
// Pure Protocol & Geometry Conversion Primitives
// ============================================================================

uint16_t DualIsShim::calc_stroke_budget_um(uint32_t lens_circle_um,
                                           uint16_t body_limit_um) {
    // Computes per-axis sensor-shift stroke budget inside the lens image circle:
    //   min(body_limit_um, floor((lens_circle_um - 10909.801877) / sqrt(2)))
    // Pure 32-bit Q16 integer math (no floating point, no 64-bit libgcc helpers):
    //   ((lens_circle_um - 10910) * 46341 + 9181) >> 16
    if (lens_circle_um <= 10909u) {
        return 0;
    }
    const uint32_t diff_um = lens_circle_um - 10910u;
    const uint32_t budget_um = (diff_um * geom::INV_SQRT2_Q16 + 9181u) >> 16;
    return (budget_um < body_limit_um)
               ? static_cast<uint16_t>(budget_um)
               : body_limit_um;
}

PanaDualIsCtrlWord DualIsShim::translate_oly_share_to_pana(uint8_t oly_lens_share_128,
                                                           bool blc_active,
                                                           bool still_flag,
                                                           bool yaw_panning,
                                                           bool pitch_panning) {
    if (!blc_active) {
        return PanaDualIsCtrlWord{200u, 0x00u};
    }
    const uint32_t clamped = (oly_lens_share_128 > 128u) ? 128u : oly_lens_share_128;
    const uint8_t byte0 = static_cast<uint8_t>((clamped * 200u + 64u) >> 7);
    const uint8_t byte1 =
        static_cast<uint8_t>(0x80u |
                             (still_flag    ? 0x40u : 0x00u) |
                             (yaw_panning   ? 0x20u : 0x00u) |
                             (pitch_panning ? 0x10u : 0x00u));
    return PanaDualIsCtrlWord{byte0, byte1};
}

Pana81eeReply DualIsShim::unpack_81ee_reply(const uint8_t raw[9]) {
    return Pana81eeReply{
        raw[0],
        read_s32_le(&raw[1]),
        read_s32_le(&raw[5]),
    };
}

uint16_t DualIsShim::lookup_share_permille(const uint8_t* share_buf, size_t buf_len,
                                           uint8_t zoom_idx, uint8_t focus_idx) {
    if (!share_buf || buf_len < 4u) return 0;
    // Wire layout of 0x81ea: buf[0] = n_focus (outer axis), buf[1] = n_zoom (inner stride).
    const uint8_t n_focus = share_buf[0];
    const uint8_t n_zoom  = share_buf[1];
    if (n_zoom == 0 || n_focus == 0) return 0;
    const uint8_t fi = (focus_idx < n_focus) ? focus_idx : static_cast<uint8_t>(n_focus - 1);
    const uint8_t zi = (zoom_idx  < n_zoom)  ? zoom_idx  : static_cast<uint8_t>(n_zoom - 1);
    const size_t offset = 2u + (static_cast<size_t>(fi) * n_zoom + zi) * 2u;
    if (offset + 2u > buf_len) return 0;
    const uint16_t raw_q10 = read_u16_le(&share_buf[offset]);
    return static_cast<uint16_t>((static_cast<uint32_t>(raw_q10) * 1000u) >> 10);
}

bool DualIsShim::cache_81ea_table(const uint8_t* share_buf, size_t buf_len, DynamicLutCache* cache) {
    if (!share_buf || !cache || buf_len < 4u) return false;
    const uint8_t n_focus = share_buf[0];
    const uint8_t n_zoom  = share_buf[1];
    if (n_focus == 0u || n_zoom == 0u) return false;
    const size_t needed = 2u + static_cast<size_t>(n_focus) * n_zoom * 2u;
    if (needed > buf_len) return false;

    cache->src_n_focus = n_focus;
    cache->src_n_zoom  = n_zoom;

    if (n_zoom == 1u) {
        const uint8_t sf = (n_focus <= 64u) ? n_focus : 64u;
        cache->stored_n_focus = sf;
        cache->stored_n_zoom  = 1u;
        for (uint8_t fi = 0u; fi < sf; ++fi) {
            const uint8_t src_f = (sf > 1u)
                ? static_cast<uint8_t>((static_cast<uint16_t>(fi) * (n_focus - 1u)) / (sf - 1u))
                : 0u;
            cache->share_q10[fi] = read_u16_le(&share_buf[2u + static_cast<size_t>(src_f) * 2u]);
        }
    } else {
        const uint8_t sf = (n_focus <= 8u) ? n_focus : 8u;
        const uint8_t sz = (n_zoom  <= 8u) ? n_zoom  : 8u;
        cache->stored_n_focus = sf;
        cache->stored_n_zoom  = sz;
        for (uint8_t fi = 0u; fi < sf; ++fi) {
            const uint8_t src_f = (sf > 1u)
                ? static_cast<uint8_t>((static_cast<uint16_t>(fi) * (n_focus - 1u)) / (sf - 1u))
                : 0u;
            for (uint8_t zi = 0u; zi < sz; ++zi) {
                const uint8_t src_z = (sz > 1u)
                    ? static_cast<uint8_t>((static_cast<uint16_t>(zi) * (n_zoom - 1u)) / (sz - 1u))
                    : 0u;
                const size_t off = 2u + (static_cast<size_t>(src_f) * n_zoom + src_z) * 2u;
                cache->share_q10[static_cast<size_t>(fi) * sz + zi] = read_u16_le(&share_buf[off]);
            }
        }
    }
    cache->valid_share = 1u;
    return true;
}

bool DualIsShim::cache_81ec_table(const uint8_t* circle_buf, size_t buf_len, DynamicLutCache* cache) {
    if (!circle_buf || !cache || buf_len < 8u) return false;
    const uint8_t n_zoom = circle_buf[0];
    if (n_zoom == 0u) return false;
    const uint8_t sz = (n_zoom <= 8u) ? n_zoom : 8u;
    cache->src_circle_zoom = n_zoom;
    cache->circle_n_zoom   = sz;
    for (uint8_t zi = 0u; zi < sz; ++zi) {
        const uint8_t src_z = (sz > 1u)
            ? static_cast<uint8_t>((static_cast<uint16_t>(zi) * (n_zoom - 1u)) / (sz - 1u))
            : 0u;
        cache->circle_um[zi] = lookup_lens_circle_um(circle_buf, buf_len, src_z, 0u, 0u);
    }
    cache->valid_circle = 1u;
    return true;
}

uint16_t DualIsShim::lookup_cached_ois_deg_q10(const DynamicLutCache* cache,
                                               uint8_t zoom_idx,
                                               uint8_t focus_enc,
                                               uint8_t total_zoom_steps) {
    if (!cache || cache->valid_share == 0u || cache->stored_n_focus == 0u || cache->stored_n_zoom == 0u) {
        return geom::DEFAULT_OIS_DEG_Q10;
    }
    uint8_t fi = 0u;
    if (cache->stored_n_focus > 1u) {
        const uint8_t max_src_f = (cache->src_n_focus > 1u)
            ? static_cast<uint8_t>(cache->src_n_focus - 1u)
            : 1u;
        const uint8_t clamped_f = (focus_enc <= max_src_f) ? focus_enc : max_src_f;
        fi = static_cast<uint8_t>(
            (static_cast<uint16_t>(clamped_f) * (cache->stored_n_focus - 1u) + (max_src_f / 2u)) / max_src_f);
    }
    uint8_t zi = 0u;
    if (cache->stored_n_zoom > 1u) {
        const uint8_t src_z_cnt = (total_zoom_steps > 1u) ? total_zoom_steps : cache->src_n_zoom;
        const uint8_t max_src_z = (src_z_cnt > 1u) ? static_cast<uint8_t>(src_z_cnt - 1u) : 1u;
        const uint8_t clamped_z = (zoom_idx <= max_src_z) ? zoom_idx : max_src_z;
        zi = static_cast<uint8_t>(
            (static_cast<uint16_t>(clamped_z) * (cache->stored_n_zoom - 1u) + (max_src_z / 2u)) / max_src_z);
    }
    return cache->share_q10[static_cast<size_t>(fi) * cache->stored_n_zoom + zi];
}

uint16_t DualIsShim::lookup_cached_circle_um(const DynamicLutCache* cache,
                                             uint8_t zoom_idx,
                                             uint8_t total_zoom_steps) {
    if (!cache || cache->valid_circle == 0u || cache->circle_n_zoom == 0u) {
        return geom::DEFAULT_LENS_CIRCLE_UM;
    }
    uint8_t zi = 0u;
    if (cache->circle_n_zoom > 1u) {
        const uint8_t src_z_cnt = (total_zoom_steps > 1u) ? total_zoom_steps : cache->src_circle_zoom;
        const uint8_t max_src_z = (src_z_cnt > 1u) ? static_cast<uint8_t>(src_z_cnt - 1u) : 1u;
        const uint8_t clamped_z = (zoom_idx <= max_src_z) ? zoom_idx : max_src_z;
        zi = static_cast<uint8_t>(
            (static_cast<uint16_t>(clamped_z) * (cache->circle_n_zoom - 1u) + (max_src_z / 2u)) / max_src_z);
    }
    return cache->circle_um[zi];
}

DynamicSplitResult DualIsShim::compute_dynamic_split(uint16_t pana_caps,
                                                     uint16_t focal_len_mm,
                                                     uint16_t ois_deg_q10,
                                                     uint16_t lens_circle_um,
                                                     uint16_t body_limit_um) {
    DynamicSplitResult r{};
    r.ois_deg_q10 = ois_deg_q10;

    // Dual I.S. 1 (caps & 0x000C == 0): lens runs 100% Pitch/Yaw, body runs 0% Pitch/Yaw + 100% Roll/X/Y.
    if ((pana_caps & pana_cap::DUAL_IS_CTRL_MASK) == 0u) {
        r.raw_lens_200   = 200u;
        r.lens_share_200 = 200u;
        r.body_share_128 = 0u;
        return r;
    }

    // Dual I.S. 2: image-plane stroke-capacity ratio in pure 32-bit integer arithmetic:
    //   lens_cap_um = floor((ois_deg_q10 / 1024) * 1000 * (pi / 180) * focal_len_mm)
    //               = (ois_deg_q10 * focal_len_mm * 1117) >> 16
    const uint32_t lens_cap_32 =
        (static_cast<uint32_t>(ois_deg_q10) * static_cast<uint32_t>(focal_len_mm) *
         geom::OIS_DEG_Q10_TO_UM_Q16) >> 16;
    const uint16_t lens_cap = (lens_cap_32 > 0xFFFFu) ? 0xFFFFu : static_cast<uint16_t>(lens_cap_32);

    const uint16_t margin_um = (lens_circle_um > geom::FT_SENSOR_HALF_DIAG_UM)
                                   ? static_cast<uint16_t>(lens_circle_um - geom::FT_SENSOR_HALF_DIAG_UM)
                                   : 0u;
    const uint16_t body_cap = (margin_um < body_limit_um) ? margin_um : body_limit_um;

    r.lens_cap_um = lens_cap;
    r.body_cap_um = body_cap;

    const uint32_t denom = static_cast<uint32_t>(body_cap) + static_cast<uint32_t>(lens_cap);
    if (denom == 0u) {
        r.raw_lens_200   = 0u;
        r.lens_share_200 = 0u;
        r.body_share_128 = 128u;
        return r;
    }

    const uint8_t raw_200 = static_cast<uint8_t>((200u * static_cast<uint32_t>(lens_cap)) / denom);
    r.raw_lens_200 = raw_200;

    // Optical-authority snap thresholds (31% = 62/200, 80% = 160/200):
    if (raw_200 < geom::DUAL_IS_MIN_LENS_200) {
        r.lens_share_200 = 0u;
    } else if (raw_200 > geom::DUAL_IS_MAX_LENS_200) {
        r.lens_share_200 = 200u;
    } else {
        r.lens_share_200 = raw_200;
    }

    r.body_share_128 = static_cast<uint8_t>(
        ((200u - static_cast<uint32_t>(r.lens_share_200)) * 128u + 100u) / 200u);
    return r;
}

DynamicSplitResult DualIsShim::evaluate_live_split(uint16_t focal_len_mm,
                                                   uint8_t zoom_idx,
                                                   uint8_t focus_enc,
                                                   uint8_t total_zoom_steps,
                                                   uint16_t body_limit_um) const {
    const uint16_t ois_q10   = lookup_cached_ois_deg_q10(lut_cache_, zoom_idx, focus_enc, total_zoom_steps);
    const uint16_t circle_um = lookup_cached_circle_um(lut_cache_, zoom_idx, total_zoom_steps);
    return compute_dynamic_split(st_->pana_caps, focal_len_mm, ois_q10, circle_um, body_limit_um);
}

uint16_t DualIsShim::lookup_lens_circle_um(const uint8_t* circle_buf, size_t buf_len,
                                           uint8_t zoom_idx,
                                           uint8_t focus_enc,
                                           uint16_t ap_val) {
    if (!circle_buf || buf_len < 8u) return geom::DEFAULT_LENS_CIRCLE_UM;
    const uint8_t n_zoom  = circle_buf[0];
    const uint8_t n_focus = circle_buf[1];
    if (n_zoom == 0 || n_focus == 0) return geom::DEFAULT_LENS_CIRCLE_UM;
    const size_t ap_cnt_off = 2u + n_focus;
    if (ap_cnt_off >= buf_len) return geom::DEFAULT_LENS_CIRCLE_UM;
    const uint8_t n_ap = circle_buf[ap_cnt_off];
    if (n_ap == 0) return geom::DEFAULT_LENS_CIRCLE_UM;
    const size_t ap_brk_off = ap_cnt_off + 1u;
    const size_t grid_off   = ap_brk_off + static_cast<size_t>(n_ap) * 2u;

    uint8_t fi = 0;
    for (uint8_t i = 0; i < n_focus; ++i) {
        if (circle_buf[2u + i] <= focus_enc) fi = i;
    }
    uint8_t ai = 0;
    for (uint8_t i = 0; i < n_ap; ++i) {
        if (ap_brk_off + i * 2u + 2u <= buf_len &&
            read_u16_le(&circle_buf[ap_brk_off + i * 2u]) <= ap_val) {
            ai = i;
        }
    }
    const uint8_t zi = (zoom_idx < n_zoom) ? zoom_idx : static_cast<uint8_t>(n_zoom - 1);

    const size_t elem_idx = (static_cast<size_t>(ai) * n_focus + fi) * n_zoom + zi;
    const size_t elem_off = grid_off + elem_idx * 2u;
    if (elem_off + 2u > buf_len) return geom::DEFAULT_LENS_CIRCLE_UM;
    return read_u16_le(&circle_buf[elem_off]);
}

// ============================================================================
// Asynchronous SSC Submission & Callback Trampoline
// ============================================================================

#ifdef __MN10300__
extern "C" void oly_target_ssc_callback_entry(mft::OlyMftPkt* pkt, uint16_t status);
#endif

void DualIsShim::ssc_callback_trampoline(OlyMftPkt* pkt, uint16_t status) {
    DualIsShim* self = (pkt && pkt->user_ctx_0)
                           ? static_cast<DualIsShim*>(pkt->user_ctx_0)
                           : &g_shim;
    self->on_mft_pkt_complete(pkt, status);
}

bool DualIsShim::submit_async_mft(uint8_t cmd_type, uint8_t cmd_code,
                                  uint16_t arg, void* rx_dma_buf, uint16_t host_rx_cap) {
    if (!hooks_.mft_submit || (st_->flags & FLAG_XFER_IN_FLIGHT) != 0) {
        return false;
    }

    OlyMftPkt& pkt = st_->active_pkt;
    zero_bytes(&pkt, sizeof(pkt));
    pkt.user_ctx_0     = this;
    pkt.user_ctx_1     = reinterpret_cast<void*>(static_cast<uintptr_t>(host_rx_cap));
#ifdef __MN10300__
    pkt.callback       = &oly_target_ssc_callback_entry;
#else
    pkt.callback       = &DualIsShim::ssc_callback_trampoline;
#endif
    pkt.lens_slot_idx  = 0;
    pkt.xfer_kind      = 0;
    pkt.mft_cmd_type   = cmd_type;
    pkt.mft_cmd_code   = cmd_code;
    pkt.mft_arg_lo     = static_cast<uint8_t>(arg & 0xFFu);
    pkt.mft_arg_hi     = static_cast<uint8_t>((arg >> 8) & 0xFFu);
    pkt.rx_dma_buf     = rx_dma_buf;
    pkt.tx_payload_len = 0;
    pkt.tx_payload_buf = nullptr;

    st_->flags |= FLAG_XFER_IN_FLIGHT;
    if (!hooks_.mft_submit(&pkt, hooks_.user_ctx)) {
        st_->flags &= static_cast<uint8_t>(~FLAG_XFER_IN_FLIGHT);
        return false;
    }
    return true;
}

bool DualIsShim::submit_runtime_81ee(PanaDualIsCtrlWord ctrl) {
    st_->last_ctrl = ctrl;
    st_->flags |= FLAG_CTRL_INIT;
    uint16_t arg_81ee = 0u;
    if ((st_->pana_caps & pana_cap::DUAL_IS_CTRL_MASK) != 0u) {
        // Dual I.S. 2 lens: arg_lo = 0x40 (mode active), arg_hi = lens_share_200 (0..200)
        arg_81ee = static_cast<uint16_t>(0x0040u |
                                         (static_cast<uint16_t>(ctrl.lens_share_200) << 8));
    } else {
        // Dual I.S. 1 lens: arg_lo = 0x02 (center-sync active) / 0x00 (standby)
        arg_81ee = ((ctrl.flags & 0x80u) != 0u) ? 0x0002u : 0x0000u;
    }
    return submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_RUNTIME_CTRL,
                            arg_81ee, st_->rx_81ee_buf, sizeof(st_->rx_81ee_buf));
}

// ============================================================================
// Async Mount-Time Handshake State Machine (Chained via pkt->callback)
// ============================================================================

void DualIsShim::populate_olympus_blc_table(uint16_t stroke_budget_um) {
    if (!hooks_.oly_blc_info || !hooks_.oly_blc_valid_flag) {
        return;
    }
    OlyLensInfoBlcIs* dst = hooks_.oly_blc_info;

    // Zero only header + l_stroke[32] (+0x000..+0x04b) so shim RAM in unused l_is_sense is preserved.
    zero_bytes(dst, offsetof(OlyLensInfoBlcIs, l_is_sense_s0));

    dst->l_is_attribute[1] = 1;
    dst->l_is_attribute[2] = 1;
    dst->l_is_attribute[4] = 1;
    dst->l_is_attribute[5] = 1;
    dst->l_is_attribute[8] = 0;
    dst->l_is_attribute[9] = 1;
    dst->l_is_func_flag    = 0x0002u;

    const uint8_t* circle_buf = st_->mount_scratch;
    const size_t   circle_len = st_->mount_scratch_cap;
    const bool has_circle = (st_->flags & FLAG_HAS_CIRCLE_81EC) != 0 &&
                            circle_buf != nullptr && circle_len >= 8u;
    const uint8_t n_zoom = has_circle ? circle_buf[0] : 0;

    for (uint8_t z = 0; z < 32; ++z) {
        if (has_circle && n_zoom > 0) {
            const uint8_t mapped_z = static_cast<uint8_t>((static_cast<uint16_t>(z) * n_zoom) / 32u);
            const uint16_t circle_um = lookup_lens_circle_um(circle_buf, circle_len, mapped_z, 0, 0);
            const uint16_t margin_um = (circle_um > geom::FT_SENSOR_HALF_DIAG_UM)
                                           ? static_cast<uint16_t>(circle_um - geom::FT_SENSOR_HALF_DIAG_UM)
                                           : stroke_budget_um;
            dst->l_stroke[z] = margin_um;
        } else {
            dst->l_stroke[z] = stroke_budget_um;
        }
    }

    *hooks_.oly_blc_valid_flag = is_enabled_by_menu() ? 1u : 0u;
}

void DualIsShim::release_bus_lock_if_held() {
    if ((st_->flags & FLAG_BUS_LOCK_HELD) != 0u) {
        st_->flags &= static_cast<uint8_t>(~FLAG_BUS_LOCK_HELD);
        if (hooks_.release_mft_bus_lock) {
            hooks_.release_mft_bus_lock(hooks_.user_ctx);
        }
    }
}

void DualIsShim::fail_mount(uint16_t ssc_status) {
    const uint8_t failed_stage = static_cast<uint8_t>(st_->stage);
    zero_bytes(st_->rx_81ee_buf, 9u);
    st_->rx_81ee_buf[0] = failed_stage;
    write_u16_le(&st_->rx_81ee_buf[1], ssc_status);

    release_mount_scratch();
    st_->stage = MountStage::Error;
#if defined(__MN10300__) && defined(STAGE3_LIVE_BLC_IS)
    // Non-Dual-I.S. lens fallback: disarm shim and revert to stock Lens OIS only.
    *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 344u) = 0u;
    oly_target_notify_stage3_ready();
#endif
    if (hooks_.oly_blc_valid_flag) {
        *hooks_.oly_blc_valid_flag = 0u;
    }
    write_probe_to_exif();
    release_bus_lock_if_held();
}

bool DualIsShim::on_pana_lens_mount_start(uint16_t pana_cap_flags,
                                          uint16_t lens_fw_ver,
                                          uint16_t lens_id) {
    reset();
    st_->pana_caps   = pana_cap_flags;
    st_->lens_fw_ver = lens_fw_ver;
    st_->lens_id     = lens_id;

    // When pana_cap_flags == 0 (camera target), query the 16-bit Dual I.S. capability
    // bitfield via MFT command 0x81ed into E-M1's 64-byte-aligned RX DMA scratch buffer.
    if (pana_cap_flags == 0u) {
        if (hooks_.acquire_mount_scratch) {
            size_t cap = 0;
            uint8_t* buf = hooks_.acquire_mount_scratch(&cap, hooks_.user_ctx);
            st_->mount_scratch = buf;
            st_->mount_scratch_cap = (cap > 0xFFFFu) ? 0xFFFFu : static_cast<uint16_t>(cap);
        }
        uint8_t* dma_dst = st_->mount_scratch ? st_->mount_scratch : st_->rx_81ee_buf;
        st_->stage = MountStage::ReadCaps_81ED;
        if (!submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_READ_CAPS, 0,
                              dma_dst, 2u)) {
            fail_mount(0xFF01u);
            return false;
        }
        return true;
    }

    if ((pana_cap_flags & (pana_cap::STROKE_BUDGET_MASK | pana_cap::DUAL_IS_CTRL_MASK)) == 0u) {
        st_->stage = MountStage::Idle;
        write_probe_to_exif();
        return false;
    }

    // Dual I.S. 1 lens (caps & 0x000C == 0): skip Dual I.S. 2 tables and send stroke budget directly.
    if ((pana_cap_flags & pana_cap::DUAL_IS_CTRL_MASK) == 0u) {
        advance_mount_from(MountStage::ReadShareLut_81EA);
        return st_->stage != MountStage::Error;
    }

    // Dual I.S. 2 lens: borrow temporary mount-time scratch for 0x81eb / 0x81ea / 0x81ec tables.
    if (hooks_.acquire_mount_scratch) {
        size_t cap = 0;
        uint8_t* buf = hooks_.acquire_mount_scratch(&cap, hooks_.user_ctx);
        st_->mount_scratch = buf;
        st_->mount_scratch_cap = (cap > 0xFFFFu) ? 0xFFFFu : static_cast<uint16_t>(cap);
    }

    st_->stage = MountStage::SendBodyCaps_E0FD;
    uint16_t body_caps = pana_body_cap::DUAL_IS_1_ENABLE;
    if (lens_fw_ver >= 0x2200u) {
        body_caps |= pana_body_cap::DUAL_IS_2_ENABLE;
    }
    if (!submit_async_mft(pana_cmd::TYPE_BODY_CFG, pana_cmd::CODE_BODY_CAPS, body_caps, nullptr, 0)) {
        fail_mount(0xFF02u);
        return false;
    }
    return true;
}

void DualIsShim::advance_mount_from(MountStage completed) {
    uint16_t caps    = st_->pana_caps;
    uint8_t* scratch = st_->mount_scratch;
    uint16_t cap     = st_->mount_scratch_cap;

    switch (completed) {
        case MountStage::ReadCaps_81ED: {
            const uint8_t* src_81ed = scratch ? scratch : st_->rx_81ee_buf;
            caps = read_u16_le(&src_81ed[0]);
            st_->pana_caps = caps;
            zero_bytes(st_->rx_81ee_buf, 9u);

            if ((caps & (pana_cap::STROKE_BUDGET_MASK | pana_cap::DUAL_IS_CTRL_MASK)) == 0u) {
                release_mount_scratch();
                st_->stage = MountStage::Idle;
                write_probe_to_exif();
                release_bus_lock_if_held();
                return;
            }

            // Dual I.S. 1 lens (caps & 0x000C == 0): proceed straight to stroke budget (0xe0ff / 0xe0fe).
            if ((caps & pana_cap::DUAL_IS_CTRL_MASK) == 0u) {
                release_mount_scratch();
                write_probe_to_exif();
                advance_mount_from(MountStage::ReadShareLut_81EA);
                return;
            }

            if (hooks_.acquire_mount_scratch && !st_->mount_scratch) {
                size_t got_cap = 0;
                uint8_t* buf = hooks_.acquire_mount_scratch(&got_cap, hooks_.user_ctx);
                st_->mount_scratch = buf;
                st_->mount_scratch_cap = (got_cap > 0xFFFFu) ? 0xFFFFu : static_cast<uint16_t>(got_cap);
            }

            st_->stage = MountStage::SendBodyCaps_E0FD;
            write_probe_to_exif();
            uint16_t body_caps = pana_body_cap::DUAL_IS_1_ENABLE;
            if (st_->lens_fw_ver >= 0x2200u) {
                body_caps |= pana_body_cap::DUAL_IS_2_ENABLE;
            }
            if (!submit_async_mft(pana_cmd::TYPE_BODY_CFG, pana_cmd::CODE_BODY_CAPS, body_caps, nullptr, 0)) {
                fail_mount(0xFF02u);
            }
            return;
        }

        case MountStage::SendBodyCaps_E0FD: {
            st_->stage = MountStage::ReadHeader_81E8;
            uint8_t* dma_81e8 = scratch ? scratch : st_->rx_81ee_buf;
            if (!submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_READ_HEADER, 0,
                                  dma_81e8, static_cast<uint16_t>(sizeof(st_->hdr_81e8)))) {
                fail_mount(0xFF03u);
            }
            return;
        }

        case MountStage::ReadHeader_81E8: {
            const uint8_t* src_81e8 = scratch ? scratch : st_->rx_81ee_buf;
            st_->hdr_81e8.tuning[0] = read_u16_le(&src_81e8[0]);
            st_->hdr_81e8.tuning[1] = read_u16_le(&src_81e8[2]);
            st_->hdr_81e8.tuning[2] = read_u16_le(&src_81e8[4]);
            st_->hdr_81e8.gain_q10  = read_u16_le(&src_81e8[6]);
            zero_bytes(st_->rx_81ee_buf, 9u);
            if ((caps & pana_cap::EXT_META_BLOCK) && scratch && cap >= 256u) {
                st_->stage = MountStage::ReadMeta_81EB;
                if (!submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_READ_META, 0, scratch, 256u)) {
                    fail_mount(0xFF04u);
                }
                return;
            }
            [[fallthrough]];
        }

        case MountStage::ReadMeta_81EB:
            if ((caps & pana_cap::SHARE_2D_LUT) && scratch && cap >= 2048u) {
                st_->stage = MountStage::ReadShareLut_81EA;
                if (!submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_READ_SHARE, 0, scratch, 2048u)) {
                    fail_mount(0xFF05u);
                }
                return;
            }
            [[fallthrough]];

        case MountStage::ReadShareLut_81EA:
            if (completed == MountStage::ReadShareLut_81EA && scratch && cap >= 4u) {
                cache_81ea_table(scratch, cap, lut_cache_);
            }
            if ((caps & pana_cap::CIRCLE_3D_GRID_1) && scratch && cap >= 256u) {
                st_->stage = MountStage::ReadCircleTable_81EC;
                const uint16_t arg_81ec = static_cast<uint16_t>(((caps >> 5) & 1u) |
                                                                (((caps >> 6) & 1u) << 1));
                const uint16_t rx_max = (cap > 4096u) ? 4096u : cap;
                if (!submit_async_mft(pana_cmd::TYPE_DUAL_IS, pana_cmd::CODE_READ_CIRCLE, arg_81ec, scratch, rx_max)) {
                    fail_mount(0xFF06u);
                }
                return;
            }
            [[fallthrough]];

        case MountStage::ReadCircleTable_81EC: {
            if (completed == MountStage::ReadCircleTable_81EC) {
                st_->flags |= FLAG_HAS_CIRCLE_81EC;
                st_->circle_n_zoom = (scratch && cap >= 1u) ? scratch[0] : 0u;
                cache_81ec_table(scratch, cap, lut_cache_);
            }
            const uint16_t base_circle = (st_->flags & FLAG_HAS_CIRCLE_81EC)
                                             ? lookup_lens_circle_um(scratch, cap, 0, 0, 0)
                                             : geom::DEFAULT_LENS_CIRCLE_UM;
            st_->base_circle_um = base_circle;
            uint16_t budget = calc_stroke_budget_um(base_circle, geom::BODY_STROKE_LIMIT_UM);
            if (st_->lens_id == 0x1027u && st_->lens_fw_ver <= 0x1000u) {
                budget = 400u;
            }
            st_->last_stroke_budget_um = budget;

            if ((caps & pana_cap::STROKE_BUDGET_MASK) != 0u) {
                st_->stage = MountStage::SendStrokeBudget_E0FF;
                if (!submit_async_mft(pana_cmd::TYPE_BODY_CFG, pana_cmd::CODE_STROKE_BUD_2, budget, nullptr, 0)) {
                    fail_mount(0xFF07u);
                }
                return;
            }
            [[fallthrough]];
        }

        case MountStage::SendStrokeBudget_E0FF:
            if (completed == MountStage::SendStrokeBudget_E0FF) {
                st_->stage = MountStage::SendStrokeBudget_E0FE;
                if (!submit_async_mft(pana_cmd::TYPE_BODY_CFG, pana_cmd::CODE_STROKE_BUD_1,
                                      st_->last_stroke_budget_um, nullptr, 0)) {
                    fail_mount(0xFF08u);
                }
                return;
            }
            [[fallthrough]];

        case MountStage::SendStrokeBudget_E0FE: {
            populate_olympus_blc_table(st_->last_stroke_budget_um);
            release_mount_scratch();
            st_->stage = MountStage::Ready;
#if defined(__MN10300__) && defined(STAGE3_LIVE_BLC_IS)
            // Dynamic Dual I.S. 2 weighting from cached 0x81ea / 0x81ec optical tables
            // + live SetActLv (0x6010) 2-byte control-word extension:
            //   - Dual I.S. 1 (caps & 0x000C == 0): 100% Lens P/Y + 0% Body P/Y + 100% Body Roll/X/Y.
            //   - Dual I.S. 2 (caps & 0x000C != 0): dynamic image-plane stroke ratio with 31%/80% snap.
            const bool is_dual_is_2 = (st_->pana_caps & pana_cap::DUAL_IS_CTRL_MASK) != 0u;
            uint8_t* const lens_info_ptr =
                *reinterpret_cast<uint8_t* volatile*>(oly_addr::LENS_INFO_PTR_ADDR);
            const uint8_t pana_flag =
                lens_info_ptr ? lens_info_ptr[oly_addr::LENS_INFO_PANA_FLAG_OFF] : 0u;
            const bool dual_on = is_dual_is_enabled_for_lens(pana_flag, is_enabled_by_menu());
            *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 348u) =
                is_dual_is_2 ? 1u : 0u;
            *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 344u) =
                dual_on ? 1u : 0u;
            shim_refresh_dynamic_split();
            if (dual_on) {
                *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 346u) = 0xFEu;
            }
            // Reset E-M1's oly_bc_lens_params_sent flag (0x606B1CF0) so Hook 4b refreshes IBIS MCU params.
            *reinterpret_cast<volatile uint32_t*>(0x606B1CF0u) = 0u;
            oly_target_notify_stage3_ready();
            write_probe_to_exif();
            const uint8_t live_lens_share =
                *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 347u);
            const uint8_t init_ctrl_share = (live_lens_share > 0u) ? live_lens_share : 200u;
            const uint8_t init_ctrl_flags = (dual_on && live_lens_share > 0u) ? 0x80u : 0x00u;
            if (!submit_runtime_81ee(PanaDualIsCtrlWord{init_ctrl_share, init_ctrl_flags})) {
                release_bus_lock_if_held();
            }
#else
            write_probe_to_exif();
            if (hooks_.exif_lens_name_32 != nullptr) {
                if (!submit_runtime_81ee(PanaDualIsCtrlWord{200u, 0x00u})) {
                    release_bus_lock_if_held();
                }
            } else {
                release_bus_lock_if_held();
            }
#endif
            return;
        }

        default:
            return;
    }
}

void DualIsShim::on_mft_pkt_complete(OlyMftPkt* pkt, uint16_t status) {
    st_->flags &= static_cast<uint8_t>(~FLAG_XFER_IN_FLIGHT);

    const bool ssc_ok = (pkt != nullptr) &&
                        (status == SSC_STATUS_OK_ZERO || status == SSC_STATUS_OK_6CF0);

    // Mount-time chaining
    if (st_->stage != MountStage::Ready) {
        if (!ssc_ok) {
            fail_mount(status);
            return;
        }
        advance_mount_from(st_->stage);
        return;
    }

    // Runtime 0x81ee completion
    if (ssc_ok && pkt->mft_cmd_type == pana_cmd::TYPE_DUAL_IS &&
        pkt->mft_cmd_code == pana_cmd::CODE_RUNTIME_CTRL) {
        on_pana_81ee_reply(st_->rx_81ee_buf);
    }

    // Flush any coalesced runtime update that arrived while in flight.
    if ((st_->flags & FLAG_CTRL_PENDING) != 0) {
        st_->flags &= static_cast<uint8_t>(~FLAG_CTRL_PENDING);
        const PanaDualIsCtrlWord next = st_->pending_ctrl;
        if (next.lens_share_200 != st_->last_ctrl.lens_share_200 ||
            next.flags != st_->last_ctrl.flags) {
            if (submit_runtime_81ee(next)) {
                return;
            }
        }
    }

    release_bus_lock_if_held();
}

// ============================================================================
// Runtime TX & RX Hooks (Gated by `Lens I.S. Priority`)
// ============================================================================

bool DualIsShim::on_blc_is_send_ctrl(bool still_flag,
                                     bool yaw_panning,
                                     bool pitch_panning,
                                     bool force_send) {
    if (!is_ready() || !hooks_.read_oly_blc_state) {
        return false;
    }

    const bool menu_on = is_enabled_by_menu();
    if (hooks_.oly_blc_valid_flag) {
        *hooks_.oly_blc_valid_flag = menu_on ? 1u : 0u;
    }

    uint8_t oly_lens_128 = 0;
    bool blc_active = false;
    if (menu_on) {
        hooks_.read_oly_blc_state(&oly_lens_128, &blc_active, hooks_.user_ctx);
    }

    const PanaDualIsCtrlWord next = translate_oly_share_to_pana(
        oly_lens_128, blc_active, still_flag, yaw_panning, pitch_panning);

    const bool initialized = (st_->flags & FLAG_CTRL_INIT) != 0;
    if (!force_send && initialized &&
        next.lens_share_200 == st_->last_ctrl.lens_share_200 &&
        next.flags == st_->last_ctrl.flags &&
        (st_->flags & FLAG_CTRL_PENDING) == 0) {
        return true;
    }

    if ((st_->flags & FLAG_XFER_IN_FLIGHT) != 0) {
        st_->pending_ctrl = next;
        st_->flags |= FLAG_CTRL_PENDING;
        return true;
    }

    return submit_runtime_81ee(next);
}

bool DualIsShim::on_blc_is_sync_tick(bool (*try_acquire_bus_lock)(),
                                     bool still_flag,
                                     bool yaw_panning,
                                     bool pitch_panning) {
    if (!is_ready() || !hooks_.read_oly_blc_state) {
        return false;
    }

    const bool menu_on = is_enabled_by_menu();
    if (hooks_.oly_blc_valid_flag) {
        *hooks_.oly_blc_valid_flag = menu_on ? 1u : 0u;
    }

    uint8_t oly_lens_128 = 0;
    bool blc_active = false;
    if (menu_on) {
        hooks_.read_oly_blc_state(&oly_lens_128, &blc_active, hooks_.user_ctx);
    }

    const PanaDualIsCtrlWord next = translate_oly_share_to_pana(
        oly_lens_128, blc_active, still_flag, yaw_panning, pitch_panning);

    const bool initialized = (st_->flags & FLAG_CTRL_INIT) != 0;
    if (initialized &&
        next.lens_share_200 == st_->last_ctrl.lens_share_200 &&
        next.flags == st_->last_ctrl.flags) {
        return true;
    }

    if ((st_->flags & FLAG_XFER_IN_FLIGHT) != 0) {
        st_->pending_ctrl = next;
        st_->flags |= FLAG_CTRL_PENDING;
        return true;
    }

    if (try_acquire_bus_lock) {
        if (!try_acquire_bus_lock()) {
            return false;
        }
        acquire_bus_lock_ownership();
    }

    if (!submit_runtime_81ee(next)) {
        release_bus_lock_if_held();
        return false;
    }
    return true;
}

bool DualIsShim::patch_set_act_lv_packet(uint8_t* tx_buf, size_t buf_cap,
                                         bool is_ez_lens) const {
    if (!is_ready() || !tx_buf || !is_enabled_by_menu()) {
        return false;
    }
    const size_t offset = is_ez_lens ? 0x10u : 0x0Cu;
    if (offset + 2u > buf_cap) {
        return false;
    }
    tx_buf[offset]     = st_->last_ctrl.lens_share_200;
    tx_buf[offset + 1] = st_->last_ctrl.flags;
    return true;
}

void DualIsShim::on_pana_81ee_reply(const uint8_t raw_reply[9]) {
    if (!raw_reply) {
        return;
    }
#if defined(__MN10300__) && defined(STAGE3_LIVE_BLC_IS)
    auto* rx_cnt = reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 343u);
    *rx_cnt = static_cast<uint8_t>(*rx_cnt + 1u);
#endif
    if (!hooks_.oly_blc_state) {
        write_probe_to_exif();
        return;
    }
    const Pana81eeReply rep = unpack_81ee_reply(raw_reply);

    const int16_t limit = static_cast<int16_t>(st_->ois_clamp_param * 10u);
    const int16_t ax0 = clamp_s16(rep.axis_0, static_cast<int16_t>(-limit), limit);
    const int16_t ax1 = clamp_s16(rep.axis_1, static_cast<int16_t>(-limit), limit);

    if ((st_->flags & FLAG_OIS_BASE_VALID) == 0 || rep.status == 1u) {
        st_->ois_base_0 = ax0;
        st_->ois_base_1 = ax1;
        st_->flags |= FLAG_OIS_BASE_VALID;
    }

    const int16_t dx = static_cast<int16_t>(ax0 - st_->ois_base_0);
    const int16_t dy = static_cast<int16_t>(ax1 - st_->ois_base_1);

    hooks_.oly_blc_state->l_is_status =
        (st_->last_ctrl.flags & 0x80u) ? 0x00000080u : 0x00000000u;
    hooks_.oly_blc_state->l_is_movestep[0] = static_cast<uint16_t>(dx);
    hooks_.oly_blc_state->l_is_movestep[1] = static_cast<uint16_t>(dy);
    hooks_.oly_blc_state->l_is_gave[0]     = static_cast<uint16_t>(dx);
    hooks_.oly_blc_state->l_is_gave[1]     = static_cast<uint16_t>(dy);

    write_probe_to_exif();
}

void DualIsShim::write_probe_to_exif() const {
    if (!is_enabled_by_menu()) {
        return;
    }
#if defined(__MN10300__) && defined(STAGE3_LIVE_BLC_IS)
    if (hooks_.exif_lens_serial_12) {
        uint8_t b0[5]{};
        b0[0] = static_cast<uint8_t>(st_->stage);
        write_u16_le(&b0[1], st_->pana_caps);
        b0[3] = *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 345u);
        b0[4] = st_->last_ctrl.lens_share_200;
        encode_hex_upper(b0, sizeof(b0), hooks_.exif_lens_serial_12);
    }
    if (hooks_.exif_lens_name_32) {
        uint8_t b1[15]{};
        b1[0] = st_->flags;
        b1[1] = st_->last_ctrl.flags;
        const uint8_t is_type = static_cast<uint8_t>(*reinterpret_cast<volatile uint16_t*>(oly_addr::IS_MODE_SELECT_2E32) & 0x0Fu);
        const uint8_t lens_act = static_cast<uint8_t>(*reinterpret_cast<volatile uint8_t*>(0x606B2E35u) & 0x0Fu);
        b1[2] = static_cast<uint8_t>((lens_act << 4) | is_type);
        b1[3] = *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 344u);
        b1[4] = *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 342u);
        b1[5] = *reinterpret_cast<volatile uint8_t*>(oly_addr::SHIM_RAM_BASE_64B + 343u);
        for (size_t i = 0; i < 9u; ++i) {
            b1[6u + i] = st_->rx_81ee_buf[i];
        }
        encode_hex_upper(b1, sizeof(b1), hooks_.exif_lens_name_32);
    }
#else
    if (hooks_.exif_lens_serial_12) {
        uint8_t b0[5]{};
        b0[0] = static_cast<uint8_t>(st_->stage);
        write_u16_le(&b0[1], st_->pana_caps);
        write_u16_le(&b0[3], st_->lens_fw_ver);
        encode_hex_upper(b0, sizeof(b0), hooks_.exif_lens_serial_12);
    }
    if (hooks_.exif_lens_name_32) {
        uint8_t b1[15]{};
        b1[0] = st_->flags;
        write_u16_le(&b1[1], st_->last_stroke_budget_um);
        write_u16_le(&b1[3], st_->base_circle_um);
        b1[5] = st_->circle_n_zoom;
        for (size_t i = 0; i < 9u; ++i) {
            b1[6u + i] = st_->rx_81ee_buf[i];
        }
        encode_hex_upper(b1, sizeof(b1), hooks_.exif_lens_name_32);
    }
#endif
}

} // namespace mft

// ============================================================================
// C-Linkage Singleton & MN10300 Code-Cave Hook Wrappers
// ============================================================================

extern "C" {

mft::DualIsShim* shim_get_instance() {
    return &mft::g_shim;
}

int shim_hook_mount_pana_start(uint16_t pana_cap_flags, uint16_t lens_fw_ver, uint16_t lens_id) {
    return mft::g_shim.on_pana_lens_mount_start(pana_cap_flags, lens_fw_ver, lens_id) ? 1 : 0;
}

int shim_hook_blc_send_ctrl(uint8_t still_flag, uint8_t yaw_pan, uint8_t pitch_pan, uint8_t force) {
    return mft::g_shim.on_blc_is_send_ctrl(still_flag != 0, yaw_pan != 0, pitch_pan != 0, force != 0) ? 1 : 0;
}

int shim_hook_patch_set_act_lv(uint8_t* tx_buf, uint32_t buf_cap, uint8_t is_ez_lens) {
    return mft::g_shim.patch_set_act_lv_packet(tx_buf, static_cast<size_t>(buf_cap), is_ez_lens != 0) ? 1 : 0;
}

void shim_hook_on_81ee_reply(const uint8_t raw_reply[9]) {
    mft::g_shim.on_pana_81ee_reply(raw_reply);
}

void shim_ssc_callback_trampoline(mft::OlyMftPkt* pkt, uint16_t status) {
    mft::DualIsShim* self = (pkt && pkt->user_ctx_0)
                                ? static_cast<mft::DualIsShim*>(pkt->user_ctx_0)
                                : &mft::g_shim;
    self->on_mft_pkt_complete(pkt, status);
}

#ifdef __MN10300__
extern bool     oly_target_mft_submit(mft::OlyMftPkt* pkt, void* unused);
extern void     oly_target_read_blc_state(uint8_t* out_share, bool* out_active, void* unused);
extern bool     oly_target_is_lens_is_priority_on(void* unused);
extern uint8_t  oly_target_get_deb1_raw(void);
extern uint8_t* oly_target_acquire_scratch(size_t* out_cap, void* unused);
extern void     oly_target_release_scratch(uint8_t* buf, void* unused);
extern void     oly_target_release_mft_bus_lock(void* unused);
extern bool     oly_target_try_acquire_mft_bus_lock(void);

int shim_on_mount_complete() {
    auto* fast_active = reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 344u);
    auto* done_magic  = reinterpret_cast<volatile uint32_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 336u);
    auto* done_lens   = reinterpret_cast<volatile uint16_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 340u);

    uint8_t* lens_info = *reinterpret_cast<uint8_t* volatile*>(mft::oly_addr::LENS_INFO_PTR_ADDR);
    if (!lens_info) {
        *fast_active = 0u;
        return 0;
    }
    // Gate 1: Panasonic MFT private protocol lenses only.
    const uint8_t pana_flag = lens_info[mft::oly_addr::LENS_INFO_PANA_FLAG_OFF];
    if ((pana_flag & 0x01u) == 0u) {
        *fast_active = 0u;
        *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 348u) = 0u;
        *done_magic  = 0u;
        return 0;
    }

    const uint16_t lens_fw_ver = static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_FW_VER_OFF]) |
                                 (static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_FW_VER_OFF + 1u]) << 8);
    const uint16_t lens_id     = static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_ID_OFF]) |
                                 (static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_ID_OFF + 1u]) << 8);

    // Magic-guarded run-once check per lens model ID.
    if (*done_magic == 0x50524F42u && *done_lens == lens_id) {
        return 0;
    }
    *fast_active = 0u;
    *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 348u) = 0u;
    *done_magic  = 0u;

    // Always run the ~15ms Dual I.S. handshake (0x81ed -> 0x81ee) on Panasonic mount so
    // toggling Lens I.S. Priority Off <-> On works live in the menu without power-cycling.
    // When Priority == Off, E-M1 keeps lens OIS parked via SetActLv and runs stock Body IBIS.
    const mft::PlatformHooks probe_hooks{
        &oly_target_mft_submit,
        &oly_target_read_blc_state,
        &oly_target_is_lens_is_priority_on,
        &oly_target_acquire_scratch,
        &oly_target_release_scratch,
        &oly_target_release_mft_bus_lock,
        nullptr, // Keep native Olympus BLC-IS tables untouched
        nullptr,
        nullptr,
#ifdef STAGE3_EXIF_DIAG
        reinterpret_cast<char*>(lens_info + mft::oly_addr::LENS_INFO_SERIAL_OFF),
        reinterpret_cast<char*>(lens_info + mft::oly_addr::LENS_INFO_NAME_OFF),
#else
        nullptr, // Preserve stock EXIF LensSerialNumber
        nullptr, // Preserve stock EXIF LensModel
#endif
        reinterpret_cast<mft::DynamicLutCache*>(mft::oly_addr::SHIM_LUT_CACHE_ADDR),
        nullptr,
    };
    mft::g_shim.init(probe_hooks, nullptr);

    if (mft::g_shim.on_pana_lens_mount_start(0u, lens_fw_ver, lens_id)) {
        *done_lens  = lens_id;
        *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 342u) = 0u;
        *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 343u) = 0u;
        *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 344u) = 0u;
        *done_magic = 0x50524F42u;
        mft::g_shim.acquire_bus_lock_ownership();
        return 1;
    }
    return 0;
}

int shim_is_stage3_active() {
#ifdef STAGE3_LIVE_BLC_IS
    auto* fast_active = reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 344u);
    uint8_t* lens_info = *reinterpret_cast<uint8_t* volatile*>(mft::oly_addr::LENS_INFO_PTR_ADDR);
    if (!lens_info) {
        *fast_active = 0u;
        return 0;
    }
    const uint8_t pana_flag = lens_info[mft::oly_addr::LENS_INFO_PANA_FLAG_OFF];
    // For switchless lenses, check Lens I.S. Priority menu; for barrel-switch lenses
    // (EXPERIMENTAL / UNTESTED ON HARDWARE), check physical barrel switch bit (bit 2).
    const bool menu_on = ((pana_flag & 0x02u) == 0u) ? oly_target_is_lens_is_priority_on(nullptr) : false;
    if (!mft::DualIsShim::is_dual_is_enabled_for_lens(pana_flag, menu_on)) {
        *fast_active = 0u;
        return 0;
    }
    auto* done_magic = reinterpret_cast<volatile uint32_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 336u);
    auto* done_lens  = reinterpret_cast<volatile uint16_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 340u);
    const uint16_t lens_id = static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_ID_OFF]) |
                             (static_cast<uint16_t>(lens_info[mft::oly_addr::LENS_INFO_ID_OFF + 1u]) << 8);
    // If handshake ran for this lens and failed (legacy non-Dual-I.S. lens), fall back to stock.
    if (*done_magic == 0x50524F42u && *done_lens == lens_id &&
        mft::g_shim.stage() == mft::MountStage::Error) {
        *fast_active = 0u;
        return 0;
    }
    // Return 1 immediately (even during the ~15ms boot handshake window) so E-M1 initializes
    // LiveView/S1 with Body IBIS enabled on boot; set fast_active = 1 once handshake is Ready.
    if (*done_magic == 0x50524F42u && *done_lens == lens_id && mft::g_shim.is_ready()) {
        *fast_active = 1u;
    }
    return 1;
#else
    return 0;
#endif
}

void shim_stage3_on_0x67_cmd(void* req_ptr) {
    (void)req_ptr;
}

void shim_refresh_dynamic_split() {
    auto* body_share_slot = reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 345u);
    auto* lens_share_slot = reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 347u);
    auto* ctrl_flags_slot = reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 349u);

    if (!mft::g_shim.is_ready()) {
        *body_share_slot = 128u;
        *lens_share_slot = 0u;
        *ctrl_flags_slot = 0u;
        return;
    }

    uint8_t* lens_info = *reinterpret_cast<uint8_t* volatile*>(mft::oly_addr::LENS_INFO_PTR_ADDR);
    if (!lens_info) {
        *body_share_slot = 128u;
        *lens_share_slot = 0u;
        *ctrl_flags_slot = 0u;
        return;
    }

    const uint8_t zoom_idx  = lens_info[mft::oly_addr::LENS_INFO_ZOOM_IDX_OFF];
    const uint8_t focus_enc = lens_info[mft::oly_addr::LENS_INFO_FOCUS_ENC_OFF];
    const uint8_t zoom_cnt  = lens_info[mft::oly_addr::LENS_INFO_ZOOM_CNT_OFF];

    uint16_t fl_mm = 0u;
    if (zoom_cnt > 0u && zoom_idx < zoom_cnt) {
        const size_t fl_off = mft::oly_addr::LENS_INFO_FL_TABLE_OFF + static_cast<size_t>(zoom_idx) * 16u;
        fl_mm = static_cast<uint16_t>(lens_info[fl_off]) |
                (static_cast<uint16_t>(lens_info[fl_off + 1u]) << 8);
    }
    if (fl_mm == 0u) {
        const size_t min_off = mft::oly_addr::LENS_INFO_MIN_FL_OFF;
        fl_mm = static_cast<uint16_t>(lens_info[min_off]) |
                (static_cast<uint16_t>(lens_info[min_off + 1u]) << 8);
    }

    const mft::DynamicSplitResult split =
        mft::g_shim.evaluate_live_split(fl_mm, zoom_idx, focus_enc, zoom_cnt, mft::geom::BODY_STROKE_LIMIT_UM);
    *body_share_slot = split.body_share_128;
    *lens_share_slot = split.lens_share_200;
    *ctrl_flags_slot = (split.lens_share_200 > 0u) ? 0x80u : 0x00u;
}

int shim_patch_set_act_lv_6010(uint8_t* ois_slot) {
    if (!ois_slot) {
        return 2;
    }
    const uint8_t is_d2 = *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 348u);
    if (is_d2 == 0u) {
        return 2; // Dual I.S. 1 or non-Dual-I.S. lens: strictly 2-byte stock 0x6010
    }

    shim_refresh_dynamic_split();

    const uint8_t active   = *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 344u);
    const uint8_t lens_act = *reinterpret_cast<volatile uint8_t*>(0x606B2E35u);
    if (active == 1u && lens_act == 1u) {
        const uint8_t lens_share = *reinterpret_cast<volatile uint8_t*>(mft::oly_addr::SHIM_RAM_BASE_64B + 347u);
        if (lens_share == 0u) {
            // Dynamic split snapped to 0% Lens / 100% Body: cleanly park lens OIS motor
            // so E-M1's 5-axis Body IBIS operates alone with zero optical interference.
            ois_slot[0] = 0x00u;
            ois_slot[1] = 0x00u;
            ois_slot[2] = 0x00u;
            ois_slot[3] = 0x00u;
        } else {
            // Active Dual I.S. 2 split (62..200 = 31%..100% Lens OIS): append [lens_share, 0x80].
            ois_slot[2] = lens_share;
            ois_slot[3] = 0x80u;
        }
    } else {
        ois_slot[2] = 200u;
        ois_slot[3] = 0x00u;
    }
    return 4;
}
#else
void shim_refresh_dynamic_split() {}
int  shim_patch_set_act_lv_6010(uint8_t* ois_slot) {
    (void)ois_slot;
    return 2;
}
#endif

} // extern "C"
