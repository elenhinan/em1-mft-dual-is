/**
 * @file test_shim_host.cpp
 * @brief Host-side C++20 unit tests using a deferred-IRQ asynchronous SSC bus mock.
 *
 * Verifies:
 *   1. Strict single-in-flight SSC serialization (zero bus collisions, 64-byte DMA alignment)
 *   2. Full async Dual I.S. 2 and Dual I.S. 1 mount-time MFT handshake chains
 *   3. Temporary mount scratch buffer allocation/release on both success and SSC error
 *   4. Overlapping runtime 0x81ee update coalescing and telemetry unpacking
 *   5. Live Custom Menu `Lens I.S. Priority` ON <-> OFF toggling without re-mounting
 *   6. Atomic cross-task MFT bus-lock acquisition and retry semantics
 *   7. Dynamic Dual I.S. 2 weighting (0x81ea/0x81ec LUT caching, stroke ratio, 31%/80% snap)
 */

#include "dual_is_shim.hpp"

#include <cstdio>
#include <cstring>

namespace {

struct AsyncMockBus {
    uint16_t mock_caps_81ed = 0x04E5u; // Example Dual I.S. 2 capability bitfield
    uint16_t circle_um[4] = {11505, 11680, 11920, 12100};
    uint16_t share_q10[4] = {374, 486, 660, 830};
    uint8_t  rx_81ee_reply[9] = {
        0x00,
        0xB0, 0xFF, 0xFF, 0xFF, // axis_1 = -80
        0x78, 0x00, 0x00, 0x00, // axis_0 = +120
    };

    mft::OlyMftPkt* in_flight_pkt = nullptr;
    bool            bus_collision_detected = false;
    bool            dma_misaligned_detected = false;
    bool            inject_next_ssc_error  = false;
    uint32_t        tx_count = 0;
    uint16_t        captured_e0fd = 0;
    uint16_t        captured_e0fe = 0;
    uint16_t        captured_e0ff = 0;
    uint16_t        captured_81ee = 0;

    alignas(64) uint8_t mount_scratch[4096]{};
    int                 scratch_outstanding = 0;
    int                 bus_lock_releases   = 0;

    alignas(4) mft::OlyLensInfoBlcIs  oly_info{};
    uint8_t                           oly_valid = 0;
    mft::OlyLensStateBlcIs            oly_state{};
    char                              exif_lens_serial[12]{};
    char                              exif_lens_name[32]{};
    uint8_t                           oly_lens_share_128 = 64;
    bool                              oly_blc_active = true;
    uint8_t                           g_lens_is_mode = 1; // != 4 => Lens I.S. Priority ON

    bool pump_ssc_irq() {
        mft::OlyMftPkt* pkt = in_flight_pkt;
        if (!pkt) return false;
        in_flight_pkt = nullptr;

        if (inject_next_ssc_error) {
            inject_next_ssc_error = false;
            if (pkt->callback) pkt->callback(pkt, 0x6C21u);
            return true;
        }

        const uint16_t op  = (static_cast<uint16_t>(pkt->mft_cmd_type) << 8) | pkt->mft_cmd_code;
        const uint16_t arg = (static_cast<uint16_t>(pkt->mft_arg_hi) << 8)   | pkt->mft_arg_lo;
        const size_t   cap = reinterpret_cast<uintptr_t>(pkt->user_ctx_1);

        switch (op) {
            case 0xE0FD: captured_e0fd = arg; break;
            case 0xE0FE: captured_e0fe = arg; break;
            case 0xE0FF: captured_e0ff = arg; break;
            case 0x81ED: {
                auto* buf = static_cast<uint8_t*>(pkt->rx_dma_buf);
                buf[0] = static_cast<uint8_t>(mock_caps_81ed & 0xFFu);
                buf[1] = static_cast<uint8_t>(mock_caps_81ed >> 8);
                break;
            }
            case 0x81E8: {
                auto* hdr = static_cast<mft::Pana81e8Header*>(pkt->rx_dma_buf);
                hdr->tuning[0] = 0x0102;
                hdr->tuning[1] = 0x0304;
                hdr->tuning[2] = 0x0506;
                hdr->gain_q10  = 0x0400;
                break;
            }
            case 0x81EB:
                std::memset(pkt->rx_dma_buf, 0xAA, cap);
                break;
            case 0x81EA: {
                auto* buf = static_cast<uint8_t*>(pkt->rx_dma_buf);
                buf[0] = 4; buf[1] = 1;
                for (int i = 0; i < 4; ++i) {
                    buf[2 + i * 2]     = static_cast<uint8_t>(share_q10[i] & 0xFF);
                    buf[2 + i * 2 + 1] = static_cast<uint8_t>(share_q10[i] >> 8);
                }
                break;
            }
            case 0x81EC: {
                auto* buf = static_cast<uint8_t*>(pkt->rx_dma_buf);
                buf[0] = 4; buf[1] = 1; buf[2] = 0; buf[3] = 1; buf[4] = 0; buf[5] = 0;
                for (int i = 0; i < 4; ++i) {
                    buf[6 + i * 2]     = static_cast<uint8_t>(circle_um[i] & 0xFF);
                    buf[6 + i * 2 + 1] = static_cast<uint8_t>(circle_um[i] >> 8);
                }
                break;
            }
            case 0x81EE:
                captured_81ee = arg;
                std::memcpy(pkt->rx_dma_buf, rx_81ee_reply, 9);
                break;
            default:
                if (pkt->callback) pkt->callback(pkt, 0x6C22u);
                return true;
        }
        const uint16_t ok_status = (tx_count & 1u) ? mft::DualIsShim::SSC_STATUS_OK_ZERO
                                                   : mft::DualIsShim::SSC_STATUS_OK_6CF0;
        if (pkt->callback) pkt->callback(pkt, ok_status);
        return true;
    }
};

bool mock_async_submit(mft::OlyMftPkt* pkt, void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    if (bus->in_flight_pkt != nullptr) {
        bus->bus_collision_detected = true;
        return false;
    }
    if ((reinterpret_cast<uintptr_t>(pkt->rx_dma_buf) & 0x3Fu) != 0u) {
        bus->dma_misaligned_detected = true;
        return false;
    }
    bus->in_flight_pkt = pkt;
    bus->tx_count++;
    return true;
}

void mock_read_oly_blc(uint8_t* out_share, bool* out_active, void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    *out_share  = bus->oly_lens_share_128;
    *out_active = bus->oly_blc_active;
}

bool mock_is_lens_is_priority_on(void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    return bus->g_lens_is_mode != mft::oly_addr::G_LENS_IS_MODE_OFF;
}

uint8_t* mock_acquire_scratch(size_t* out_cap, void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    bus->scratch_outstanding++;
    *out_cap = sizeof(bus->mount_scratch);
    return bus->mount_scratch;
}

void mock_release_scratch(uint8_t* buf, void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    if (buf == bus->mount_scratch) bus->scratch_outstanding--;
}

void mock_release_bus_lock(void* ctx) {
    auto* bus = static_cast<AsyncMockBus*>(ctx);
    bus->bus_lock_releases++;
}

} // namespace

extern "C" {

int cpp_run_self_test() {
    AsyncMockBus bus{};
    mft::PlatformHooks hooks{
        &mock_async_submit,
        &mock_read_oly_blc,
        &mock_is_lens_is_priority_on,
        &mock_acquire_scratch,
        &mock_release_scratch,
        &mock_release_bus_lock,
        &bus.oly_info,
        &bus.oly_valid,
        &bus.oly_state,
        bus.exif_lens_serial,
        bus.exif_lens_name,
        nullptr,
        &bus,
    };

    mft::DualIsShim* shim = shim_get_instance();
    if constexpr (sizeof(void*) == 4) {
        auto* embedded = reinterpret_cast<mft::DualIsShimState*>(
            reinterpret_cast<uint8_t*>(&bus.oly_info) + offsetof(mft::OlyLensInfoBlcIs, l_is_sense_s2));
        shim->init(hooks, embedded);
    } else {
        shim->init(hooks, nullptr);
    }

    // 1. Async Dual I.S. 2 mount handshake (caps 0x08ED)
    if (shim_hook_mount_pana_start(0x08EDu, 0x1100u, 0x1050u) != 1) return 1;
    if (shim->stage() != mft::MountStage::SendBodyCaps_E0FD) return 2;
    if (!shim->is_xfer_in_flight() || bus.tx_count != 1) return 3;
    if (bus.scratch_outstanding != 1) return 4;

    int irqs = 0;
    while (bus.in_flight_pkt != nullptr && irqs < 16) {
        bus.pump_ssc_irq();
        irqs++;
    }
    if (irqs != 8 || !shim->is_ready()) return 5;
    if (bus.bus_collision_detected || bus.dma_misaligned_detected) return 6;
    if (bus.scratch_outstanding != 0) return 7;
    if (bus.captured_e0fd != 0x0001u) return 8;
    if (bus.captured_e0fe != 420u || bus.captured_e0ff != 420u) return 9;
    if (bus.oly_valid != 1u) return 10;
    if (bus.oly_info.l_stroke[0] != (11505u - 10910u)) return 11;
    if (bus.oly_info.l_stroke[31] != (12100u - 10910u)) return 12;

    // 2. Runtime async 0x81ee TX + overlapping update coalescing
    bus.oly_lens_share_128 = 64;
    if (shim_hook_blc_send_ctrl(0, 0, 0, 1) != 1) return 13;
    if (!shim->is_xfer_in_flight()) return 14;

    bus.oly_lens_share_128 = 80;
    if (shim_hook_blc_send_ctrl(0, 0, 0, 0) != 1) return 15;
    bus.oly_lens_share_128 = 96;
    if (shim_hook_blc_send_ctrl(0, 0, 0, 0) != 1) return 16;
    if (bus.bus_collision_detected || bus.dma_misaligned_detected) return 17;

    bus.pump_ssc_irq();
    if (bus.captured_81ee != 0x6440u) return 18;
    if (!shim->is_xfer_in_flight()) return 19;

    const uint8_t reply2[9] = {0x00, 0xA6, 0xFF, 0xFF, 0xFF, 0x8C, 0x00, 0x00, 0x00};
    std::memcpy(bus.rx_81ee_reply, reply2, 9);
    bus.pump_ssc_irq();
    if (bus.captured_81ee != 0x9640u) return 20;
    if (shim->is_xfer_in_flight()) return 21;
    if (static_cast<int16_t>(bus.oly_state.l_is_gave[0]) != 20) return 22;
    if (static_cast<int16_t>(bus.oly_state.l_is_gave[1]) != -10) return 23;

    // 3. SetActLv extension reflects latest control word
    uint8_t set_act_buf[20]{};
    if (shim_hook_patch_set_act_lv(set_act_buf, sizeof(set_act_buf), 0) != 1) return 24;
    if (set_act_buf[0x0C] != 0x96u || set_act_buf[0x0D] != 0x80u) return 25;

    // 3b. Optional diagnostic telemetry string bounds
    if (std::strlen(bus.exif_lens_serial) != 10u || std::strlen(bus.exif_lens_name) != 30u) return 35;
    if (std::strcmp(bus.exif_lens_serial, "09ED080011") != 0) return 36;
    if (std::strcmp(bus.exif_lens_name,   "07A401F12C0400A6FFFFFF8C000000") != 0) return 37;

    // 4. Live toggle `Lens I.S. Priority` -> OFF -> async standby (0xC8, 0x00)
    bus.g_lens_is_mode = mft::oly_addr::G_LENS_IS_MODE_OFF;
    if (shim_hook_blc_send_ctrl(0, 0, 0, 0) != 1) return 26;
    if (bus.oly_valid != 0u) return 27;
    if (shim_hook_patch_set_act_lv(set_act_buf, sizeof(set_act_buf), 0) != 0) return 28;
    bus.pump_ssc_irq();
    if (bus.captured_81ee != 0xC840u) return 29;
    if (shim->last_ctrl_word().lens_share_200 != 0xC8u ||
        shim->last_ctrl_word().flags != 0x00u) return 30;

    // 5. SSC error during mount cleanly releases scratch and enters Error state
    bus.g_lens_is_mode = 1;
    if (shim_hook_mount_pana_start(0x08ECu, 0x1100u, 0x1050u) != 1) return 31;
    bus.inject_next_ssc_error = true;
    bus.pump_ssc_irq();
    if (shim->stage() != mft::MountStage::Error) return 32;
    if (bus.scratch_outstanding != 0) return 33;
    if (bus.oly_valid != 0u) return 34;

    // 6. Auto-discovery mount (caps_81ed = 0x04E5, Dual I.S. 2 lens): 8 async IRQs
    AsyncMockBus bus2{};
    bus2.mock_caps_81ed = 0x04E5u;
    std::memcpy(bus2.rx_81ee_reply, reply2, 9);
    mft::PlatformHooks probe_hooks{
        &mock_async_submit,
        &mock_read_oly_blc,
        &mock_is_lens_is_priority_on,
        &mock_acquire_scratch,
        &mock_release_scratch,
        &mock_release_bus_lock,
        nullptr,
        nullptr,
        nullptr,
        bus2.exif_lens_serial,
        bus2.exif_lens_name,
        nullptr,
        &bus2,
    };
    shim->init(probe_hooks, nullptr);
    if (shim_hook_mount_pana_start(0u, 0x1300u, 0x1024u) != 1) return 38;
    shim->acquire_bus_lock_ownership();
    int s2_irqs = 0;
    while (bus2.in_flight_pkt != nullptr && s2_irqs < 16) {
        bus2.pump_ssc_irq();
        s2_irqs++;
    }
    if (s2_irqs != 8 || !shim->is_ready()) return 39;
    if (bus2.bus_collision_detected || bus2.dma_misaligned_detected) return 40;
    if (bus2.scratch_outstanding != 0 || bus2.bus_lock_releases != 1) return 41;
    if (bus2.captured_81ee != 0xC840u) return 42;
    if (std::strcmp(bus2.exif_lens_serial, "09E5040013") != 0) return 43;
    if (std::strcmp(bus2.exif_lens_name,   "25A401F12C0400A6FFFFFF8C000000") != 0) return 44;

    // 7. Auto-discovery mount (caps_81ed = 0x0002, Dual I.S. 1 lens): 4 async IRQs
    AsyncMockBus bus3{};
    bus3.mock_caps_81ed = 0x0002u;
    std::memcpy(bus3.rx_81ee_reply, reply2, 9);
    mft::PlatformHooks dis1_hooks = probe_hooks;
    dis1_hooks.exif_lens_serial_12 = bus3.exif_lens_serial;
    dis1_hooks.exif_lens_name_32   = bus3.exif_lens_name;
    dis1_hooks.user_ctx            = &bus3;
    shim->init(dis1_hooks, nullptr);
    if (shim_hook_mount_pana_start(0u, 0x1200u, 0x1016u) != 1) return 45;
    shim->acquire_bus_lock_ownership();
    int s3_irqs = 0;
    while (bus3.in_flight_pkt != nullptr && s3_irqs < 16) {
        bus3.pump_ssc_irq();
        s3_irqs++;
    }
    if (s3_irqs != 4 || !shim->is_ready()) return 46;
    if (bus3.bus_collision_detected || bus3.dma_misaligned_detected) return 47;
    if (bus3.scratch_outstanding != 0 || bus3.bus_lock_releases != 1) return 48;
    if (bus3.captured_e0fe != 420u || bus3.captured_e0ff != 420u) return 49;
    if (bus3.captured_81ee != 0x0000u) return 50;
    if (std::strcmp(bus3.exif_lens_serial, "0902000012") != 0) return 51;
    if (std::strcmp(bus3.exif_lens_name,   "21A401F12C0000A6FFFFFF8C000000") != 0) return 52;

    // 8. Atomic cross-task bus-lock acquisition & retry
    static int s_lock_attempts = 0;
    static bool s_allow_lock = false;
    auto mock_try_lock = []() -> bool {
        s_lock_attempts++;
        return s_allow_lock;
    };
    s_lock_attempts = 0;
    s_allow_lock = false;
    bus3.oly_lens_share_128 = 64;
    bus3.oly_blc_active = true;
    if (shim->on_blc_is_sync_tick(mock_try_lock)) return 53;
    if (s_lock_attempts != 1 || bus3.in_flight_pkt != nullptr || bus3.bus_lock_releases != 1) return 54;
    s_allow_lock = true;
    if (!shim->on_blc_is_sync_tick(mock_try_lock)) return 55;
    if (s_lock_attempts != 2 || bus3.in_flight_pkt == nullptr) return 56;
    bus3.pump_ssc_irq();
    if (bus3.bus_lock_releases != 2 || bus3.captured_81ee != 0x0002u) return 57;
    if (!shim->on_blc_is_sync_tick(mock_try_lock)) return 58;
    if (s_lock_attempts != 2 || bus3.in_flight_pkt != nullptr) return 59;

    // 9. Multi-lens dynamic Dual I.S. 2 weighting & 0x81ea/0x81ec LUT caching tests (synthetic optical curves)
    // 9a. Short macro prime (30mm, 42x1 0x81ea synthetic hyperbolic taper 307 [0.30 deg] -> 102 [0.10 deg])
    {
        uint8_t ea_macro[2 + 42 * 2]{};
        ea_macro[0] = 42; ea_macro[1] = 1;
        for (int i = 0; i < 42; ++i) {
            // Synthetic close-focus optical-throw taper from 307 (inf) down to 102 (1:1 macro)
            const uint16_t v = static_cast<uint16_t>(307u - (static_cast<uint32_t>(i) * 205u) / 41u);
            ea_macro[2 + i * 2]     = static_cast<uint8_t>(v & 0xFFu);
            ea_macro[2 + i * 2 + 1] = static_cast<uint8_t>(v >> 8);
        }
        mft::DynamicLutCache cache{};
        if (!mft::DualIsShim::cache_81ea_table(ea_macro, sizeof(ea_macro), &cache)) return 60;
        if (cache.stored_n_focus != 42u || cache.stored_n_zoom != 1u) return 61;
        if (mft::DualIsShim::lookup_cached_ois_deg_q10(&cache, 0, 0) != 307u) return 62;
        if (mft::DualIsShim::lookup_cached_ois_deg_q10(&cache, 0, 20) != 207u) return 63;
        if (mft::DualIsShim::lookup_cached_ois_deg_q10(&cache, 0, 41) != 102u) return 64;

        // Infinity (30mm, ois=307, circle=11900): lens_cap=156um vs body_cap=600um -> 20.5% < 31% -> 0% Lens / 100% Body
        const auto s_inf = mft::DualIsShim::compute_dynamic_split(0x04E5u, 30u, 307u, 11900u, 600u);
        if (s_inf.lens_cap_um != 156u || s_inf.body_cap_um != 600u) return 65;
        if (s_inf.lens_share_200 != 0u || s_inf.body_share_128 != 128u) return 66;

        // 1:1 Macro (30mm, ois=102, circle=12900): lens_cap=52um -> 0% Lens / 100% Body
        const auto s_mac = mft::DualIsShim::compute_dynamic_split(0x04E5u, 30u, 102u, 12900u, 600u);
        if (s_mac.lens_cap_um != 52u || s_mac.lens_share_200 != 0u || s_mac.body_share_128 != 128u) return 67;
    }

    // 9b. Synthetic standard zoom (12-60mm, 0.30 deg OIS throw)
    {
        const auto s_12 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 12u, 307u, 11450u, 600u);
        if (s_12.lens_cap_um != 62u || s_12.body_cap_um != 540u || s_12.lens_share_200 != 0u || s_12.body_share_128 != 128u) return 68;
        const auto s_60 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 60u, 307u, 13000u, 600u);
        if (s_60.lens_cap_um != 313u || s_60.lens_share_200 != 68u || s_60.body_share_128 != 84u) return 69;
    }

    // 9c. Synthetic medium-telephoto zoom (35-100mm, 0.40 deg OIS throw)
    {
        const auto s_35  = mft::DualIsShim::compute_dynamic_split(0x04E5u, 35u, 410u, 11850u, 600u);
        const auto s_50  = mft::DualIsShim::compute_dynamic_split(0x04E5u, 50u, 410u, 12200u, 600u);
        const auto s_100 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 100u, 410u, 12800u, 600u);
        if (s_35.lens_share_200 != 0u || s_35.body_share_128 != 128u) return 70;
        if (s_50.lens_share_200 != 73u || s_50.body_share_128 != 81u) return 71;
        if (s_100.lens_share_200 != 107u || s_100.body_share_128 != 60u) return 72;
    }

    // 9d. Synthetic telephoto zoom (100-300mm, 12x32 0x81ea downsampling + close-focus taper)
    {
        uint8_t ea_tele[2 + 12 * 32 * 2]{};
        ea_tele[0] = 12; ea_tele[1] = 32;
        for (int f = 0; f < 12; ++f) {
            for (int z = 0; z < 32; ++z) {
                uint16_t v = 307u;
                if (f == 11 && z >= 23) v = static_cast<uint16_t>(307u - (z - 22) * 24 / 10);
                if (f == 11 && z == 31) v = 285u;
                const size_t off = 2u + (static_cast<size_t>(f) * 32u + z) * 2u;
                ea_tele[off]     = static_cast<uint8_t>(v & 0xFFu);
                ea_tele[off + 1] = static_cast<uint8_t>(v >> 8);
            }
        }
        mft::DynamicLutCache cache{};
        if (!mft::DualIsShim::cache_81ea_table(ea_tele, sizeof(ea_tele), &cache)) return 73;
        if (cache.stored_n_focus != 8u || cache.stored_n_zoom != 8u) return 74;
        if (mft::DualIsShim::lookup_cached_ois_deg_q10(&cache, 0, 0, 32) != 307u) return 75;
        if (mft::DualIsShim::lookup_cached_ois_deg_q10(&cache, 31, 11, 32) != 285u) return 76;
        const auto s_100 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 100u, 307u, 11850u, 600u);
        const auto s_300 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 300u, 285u, 13000u, 600u);
        if (s_100.lens_share_200 != 93u || s_100.body_share_128 != 68u) return 77;
        if (s_300.lens_share_200 != 141u || s_300.body_share_128 != 38u) return 78;
    }

    // 9e. Synthetic telephoto prime (200mm, 0.40 deg) + Dual I.S. 1 telephoto zoom (caps=0x0002)
    {
        const auto s_200 = mft::DualIsShim::compute_dynamic_split(0x04E5u, 200u, 409u, 11505u, 600u);
        if (s_200.lens_cap_um != 1394u || s_200.lens_share_200 != 140u || s_200.body_share_128 != 38u) return 79;
        const auto s_dis1 = mft::DualIsShim::compute_dynamic_split(0x0002u, 150u, 307u, 11505u, 600u);
        if (s_dis1.lens_share_200 != 200u || s_dis1.body_share_128 != 0u) return 80;
    }

    // 10. Switchless vs. physical barrel-switch OIS gating (barrel-switch branch is UNTESTED ON HARDWARE)
    {
        // Olympus / non-Panasonic lens (bit 0 == 0): always disabled
        if (mft::DualIsShim::is_dual_is_enabled_for_lens(0x00u, true)) return 81;
        // Switchless Panasonic lens (bit 0 == 1, bit 1 == 0): follows Lens I.S. Priority menu
        if (mft::DualIsShim::is_dual_is_enabled_for_lens(0x01u, false)) return 82;
        if (!mft::DualIsShim::is_dual_is_enabled_for_lens(0x01u, true)) return 83;
        // Switched Panasonic lens (bit 0 == 1, bit 1 == 1): follows physical barrel switch (bit 2), ignoring menu
        if (mft::DualIsShim::is_dual_is_enabled_for_lens(0x03u, true))  return 84; // switch OFF -> Body IBIS only
        if (!mft::DualIsShim::is_dual_is_enabled_for_lens(0x07u, false)) return 85; // switch ON -> Dual I.S.
        if (!mft::DualIsShim::is_dual_is_enabled_for_lens(0x07u, true))  return 86;
    }

    return 0;
}

} // extern "C"

int main() {
    const int rc = cpp_run_self_test();
    if (rc == 0) {
        std::printf("[PASS] Async C++20 shim host self-test (86/86 assertions)\n");
    } else {
        std::printf("[FAIL] Async self-test failed at assertion #%d\n", rc);
    }
    return rc;
}
