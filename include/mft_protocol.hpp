#pragma once
/**
 * @file mft_protocol.hpp
 * @brief Micro Four Thirds (MFT) Dual I.S. interoperability protocol definitions
 *        and Olympus OM-D E-M1 (Mark I, firmware v4.6) patch interface layouts.
 *
 * Designed for freestanding C++20 (-fno-exceptions -fno-rtti, zero heap allocation)
 * so the identical source compiles both for host unit testing (x86_64 g++) and
 * for the Olympus E-M1 v4.6 MN10300 code cave (mn10300-elf-g++).
 */

#include <stddef.h>
#include <stdint.h>

namespace mft {

// ============================================================================
// 1. MFT Dual I.S. Serial Wire Opcodes & Capability Flags
// ============================================================================
// MFT serial wire commands begin with a 4-byte header:
//   [cmd_type (u8), cmd_code (u8), arg_lo (u8), arg_hi (u8)]

namespace pana_cmd {
    // Mount-time Dual I.S. handshake commands:
    constexpr uint8_t TYPE_BODY_CFG     = 0xE0;
    constexpr uint8_t CODE_BODY_CAPS    = 0xFD; // 0xe0fd: body Dual I.S. capability flags
    constexpr uint8_t CODE_STROKE_BUD_1 = 0xFE; // 0xe0fe: body stroke budget (axis 1, um)
    constexpr uint8_t CODE_STROKE_BUD_2 = 0xFF; // 0xe0ff: body stroke budget (axis 2, um)

    constexpr uint8_t TYPE_DUAL_IS      = 0x81;
    constexpr uint8_t CODE_READ_HEADER  = 0xE8; // 0x81e8: read 8-byte lens IS tuning/gain header
    constexpr uint8_t CODE_READ_SHARE   = 0xEA; // 0x81ea: read 2D zoom x focus Q10 share LUT
    constexpr uint8_t CODE_READ_META    = 0xEB; // 0x81eb: read extended IS metadata block
    constexpr uint8_t CODE_READ_CIRCLE  = 0xEC; // 0x81ec: read 3D aperture x focus x zoom circle table (um)
    constexpr uint8_t CODE_READ_CAPS    = 0xED; // 0x81ed: read 16-bit Dual I.S. capability bitfield
    constexpr uint8_t CODE_READ_CAPS_EX = 0xE9; // 0x81e9: read extended Dual I.S. caps (lens fw >= 0x2200)

    // Runtime Dual I.S. control & telemetry commands:
    constexpr uint8_t CODE_RUNTIME_CTRL = 0xEE; // 0x81ee: TX 16-bit ctrl, RX 9-byte OIS status/offset
    constexpr uint8_t CODE_SYNC_POLL    = 0xEF; // 0x81ef: RX OIS feedback sync poll

    // Type 6 per-frame LiveView actuator command (SetActLv):
    constexpr uint8_t TYPE_SET_ACT_LV   = 0x60;
    constexpr uint8_t CODE_SET_ACT_LV   = 0x80; // 0x6080 (+2B Dual I.S. ctrl word at +0x0c)
    constexpr uint8_t CODE_SET_ACT_EZ   = 0x81; // 0x6081 (+2B Dual I.S. ctrl word at +0x10)
} // namespace pana_cmd

// 16-bit Dual I.S. lens capability bitfield returned by 0x81ed:
namespace pana_cap {
    constexpr uint16_t STROKE_BUDGET_MASK = 0x0003; // bits 0..1: 0xe0ff / 0xe0fe stroke budget supported
    constexpr uint16_t DUAL_IS_CTRL_MASK  = 0x000C; // bits 2..3: Dual I.S. 2 gain-split control (0x81e8 / 0x81ee)
    constexpr uint16_t CIRCLE_3D_GRID_1   = 0x0020; // bit 5:     3D optical circle table (0x81ec)
    constexpr uint16_t CIRCLE_3D_GRID_2   = 0x0040; // bit 6:     optional second 3D circle grid
    constexpr uint16_t SHARE_2D_LUT       = 0x0080; // bit 7:     2D zoom x focus gain-share LUT (0x81ea)
    constexpr uint16_t EXT_META_BLOCK     = 0x0800; // bit 11:    extended IS metadata block (0x81eb)
} // namespace pana_cap

// Body capability flags transmitted in 0xe0fd:
namespace pana_body_cap {
    constexpr uint16_t DUAL_IS_1_ENABLE  = 0x0001; // bit 0: body supports Dual I.S.
    constexpr uint16_t DUAL_IS_2_ENABLE  = 0x0004; // bit 2: body supports Dual I.S. 2 extended sync
} // namespace pana_body_cap

// Four Thirds sensor & IBIS optical geometry constants:
namespace geom {
    /// Four Thirds sensor half-diagonal in micrometers: sqrt(119023777.0) = 10909.801877... um
    constexpr uint32_t FT_SENSOR_HALF_DIAG_UM = 10910u;

    /// 1 / sqrt(2) in Q16 fixed-point: round(0.707106782373095 * 65536) = 46341
    /// Avoids floating-point / libm dependency on bare-metal MN10300.
    constexpr uint32_t INV_SQRT2_Q16 = 46341u;

    /// Body IBIS reference stroke limit in micrometers (0x0258 = 600 um).
    constexpr uint16_t BODY_STROKE_LIMIT_UM = 600u;

    /// Fallback image-circle radius in micrometers if lens does not expose 0x81ec (0x2cf1 = 11505 um).
    constexpr uint16_t DEFAULT_LENS_CIRCLE_UM = 11505u;

    /// Fallback optical OIS angular stroke in Q10 degrees if lens does not expose 0x81ea (307 / 1024 = 0.300 deg).
    constexpr uint16_t DEFAULT_OIS_DEG_Q10 = 307u;

    /// Fixed-point Q16 factor converting (ois_deg_q10 * focal_len_mm) into image-plane micrometers:
    ///   (1000 * pi / 180 / 1024) * 65536 = 1117.01... -> 1117 (error < 0.0012%).
    constexpr uint32_t OIS_DEG_Q10_TO_UM_Q16 = 1117u;

    /// Dual I.S. 2 optical-authority snap thresholds (on the 0..200 = 0%..100% scale):
    ///   raw_lens_200 < 62 (31%)  -> snap to 0% Lens / 100% Body (body IBIS dominates)
    ///   raw_lens_200 > 160 (80%) -> snap to 100% Lens / 0% Body (lens OIS dominates)
    constexpr uint8_t DUAL_IS_MIN_LENS_200 = 62u;
    constexpr uint8_t DUAL_IS_MAX_LENS_200 = 160u;
} // namespace geom

// ============================================================================
// 2. MFT Dual I.S. Wire Packet Payloads
// ============================================================================

/**
 * @brief 2-byte Dual I.S. runtime control word.
 *
 * Transmitted in MFT command 0x81ee (Dual I.S. 2: arg = 0x0040 | (lens_share_200 << 8);
 * Dual I.S. 1: arg = 0x0002 active / 0x0000 standby) and optionally appended to
 * per-frame SetActLv packets at +0x0c (standard) or +0x10 (power-zoom).
 */
struct PanaDualIsCtrlWord {
    /// Lens OIS Pitch/Yaw share on a 0..200 (0x00..0xc8) scale = 0.0%..100.0% in 0.5% steps.
    ///   200 (0xc8) = 100.0% Lens OIS (also used in standby when active == 0)
    ///   100 (0x64) =  50.0% Lens OIS + 50.0% Body IBIS
    ///     0 (0x00) =   0.0% Lens OIS + 100.0% Body IBIS
    uint8_t lens_share_200;

    /// Upper-nibble control flags:
    ///   bit 7 (0x80): dual_is_split_active  (1 = Dual I.S. active, 0 = standby/standalone)
    ///   bit 6 (0x40): still_or_mode_flag
    ///   bit 5 (0x20): yaw_panning_active
    ///   bit 4 (0x10): pitch_panning_active
    ///   bits 0..3:    0
    uint8_t flags;

    constexpr uint16_t to_u16_le() const {
        return static_cast<uint16_t>(lens_share_200) |
               (static_cast<uint16_t>(flags) << 8);
    }
};
static_assert(sizeof(PanaDualIsCtrlWord) == 2, "PanaDualIsCtrlWord must be 2 bytes");

/**
 * @brief Parsed 9-byte telemetry reply from a Dual I.S. lens to command 0x81ee.
 */
struct Pana81eeReply {
    uint8_t status;   ///< byte[0]: lens OIS status (1 = centered/reset, 0x02/0x40 = active)
    int32_t axis_1;   ///< bytes[1..4] LE: lens OIS displacement axis 1
    int32_t axis_0;   ///< bytes[5..8] LE: lens OIS displacement axis 0
};

/**
 * @brief 8-byte IS header returned by MFT command 0x81e8.
 */
struct Pana81e8Header {
    uint16_t tuning[3];   ///< u16[0..2]: phase/filter tuning words
    uint16_t gain_q10;    ///< u16[3]: Q10 gain (< 0x1000; default 0x0400 = 1.0)
};
static_assert(sizeof(Pana81e8Header) == 8, "Pana81e8Header must be 8 bytes");

// ============================================================================
// 3. Olympus OM-D E-M1 (Mark I, Firmware v4.6) Patch Addresses & Structs
// ============================================================================
// Section 0 virtual load base = 0x6DAF1020.

namespace oly_addr {
    // Global lens_info pointer & aligned base in uncached RAM:
    //   *(uint8_t**)0xA0A67C08 == 0xA0A67C40 (64-byte aligned, size 96,256 B = 0x17800).
    constexpr uintptr_t LENS_INFO_PTR_ADDR      = 0xA0A67C08u; // uint8_t** holding LENS_INFO_BASE
    constexpr uintptr_t LENS_INFO_BASE          = 0xA0A67C40u; // Base of global lens_info struct
    constexpr uintptr_t LENS_INFO_ZOOM_IDX_OFF  = 0x00000008u; // u8: live MFT zoom index
    constexpr uintptr_t LENS_INFO_FOCUS_ENC_OFF = 0x00000009u; // u8: live MFT focus zone byte
    constexpr uintptr_t LENS_INFO_CHAR_OFF      = 0x0000023Cu; // LENS_INFO_CHARACTER base (+572)
    constexpr uintptr_t LENS_INFO_ID_OFF        = LENS_INFO_CHAR_OFF + 0x06u; // 0x0242: 16-bit MFT model ID
    constexpr uintptr_t LENS_INFO_NAME_OFF      = LENS_INFO_CHAR_OFF + 0x0Au; // 0x0246: char[32] LensName (EXIF)
    constexpr uintptr_t LENS_INFO_ZOOM_CNT_OFF  = LENS_INFO_CHAR_OFF + 0x2Au; // 0x0266: u8 zoom position count
    constexpr uintptr_t LENS_INFO_MIN_FL_OFF    = LENS_INFO_CHAR_OFF + 0x30u; // 0x026C: u16 min focal length (mm)
    constexpr uintptr_t LENS_INFO_MAX_FL_OFF    = LENS_INFO_CHAR_OFF + 0x32u; // 0x026E: u16 max focal length (mm)
    constexpr uintptr_t LENS_INFO_SERIAL_OFF    = LENS_INFO_CHAR_OFF + 0x34u; // 0x0270: char[12] LensSerialNumber (EXIF)
    constexpr uintptr_t LENS_INFO_FW_VER_OFF    = LENS_INFO_CHAR_OFF + 0x40u; // 0x027C: u16 firm_version
    constexpr uintptr_t LENS_INFO_FL_TABLE_OFF  = 0x00000280u; // u16[zoom_idx] at stride 16 B
    constexpr uintptr_t LENS_INFO_NAME_32       = LENS_INFO_BASE + LENS_INFO_NAME_OFF;   // 0xA0A67E86
    constexpr uintptr_t LENS_INFO_SERIAL_12     = LENS_INFO_BASE + LENS_INFO_SERIAL_OFF; // 0xA0A67EB0
    constexpr uintptr_t LENS_INFO_PANA_FLAG_OFF = 0x00002114u; // u8: bit 0 = Panasonic MFT private protocol flag
    constexpr uintptr_t LENS_INFO_BLC_IS_OFF    = 0x00016B5Cu; // Normal LENS_INFO_BLC-IS (460 B @ 0xA0A7E79C)
    constexpr uintptr_t LENS_INFO_BLC_MACRO_OFF = 0x00016D28u; // Macro  LENS_INFO_BLC-IS (460 B @ 0xA0A7E968)
    constexpr uintptr_t LENS_INFO_BLC_VALID_OFF = 0x00016F03u; // u8: 1 = BLC-IS table valid (@ 0xA0A7EB43)
    constexpr uintptr_t LENS_INFO_PANA_CAPS_OFF = 0x00016F50u; // u16 l_func_flag_pana
    constexpr uintptr_t LENS_INFO_MACRO_FLG_OFF = 0x00016F58u; // u32: bit 0x4000 = super-macro
    constexpr uintptr_t LENS_INFO_STATE_STS_OFF = 0x00000230u; // u32 l_is_status
    constexpr uintptr_t LENS_INFO_MOVESTEP_OFF  = 0x00000234u; // u16 l_is_movestep[2]
    constexpr uintptr_t LENS_INFO_GAVE_OFF      = 0x00000238u; // u16 l_is_gave[2]

    // Body IBIS / Sync-IS RAM state:
    constexpr uintptr_t BC_BLC_ENABLED          = 0x606B18B4u; // u16: 0 = BLC-IS enabled
    constexpr uintptr_t BC_BLC_STATE            = 0x606B18B8u; // u16: bc_blc.state
    constexpr uintptr_t BC_BLC_LENS_SHARE_128   = 0x606B18BAu; // u8:  oly_lens_share_128 (0..128 Q7)
    constexpr uintptr_t BC_BLC_BODY_SHARE_128   = 0x606B18BEu; // u8:  oly_body_share_128 (128 - lens)
    constexpr uintptr_t BC_BLC_EFF_RANGE_C0     = 0x606B18C0u; // u16: combined active range
    constexpr uintptr_t BC_BLC_MAX_STROKE_C2    = 0x606B18C2u; // u16: combined max stroke limit
    constexpr uintptr_t BC_BLC_MODE             = 0x606B191Fu; // u8:  bc_blc.blcis_mode (1 = active)
    constexpr uintptr_t BC_BLCIS_LENS_FLAG      = 0x606B2070u; // u8:  1 = Olympus Sync-IS lens attached
    constexpr uintptr_t IS_MODE_SELECT_2E32     = 0x606B2E32u; // u16: 0=IBIS, 1=Lens OIS only, 2=IS Off

    // MFT command queue & SSC active packet slots:
    constexpr uintptr_t MFT_QUEUE_COUNT         = 0x606B0854u; // u16: pending MFT commands (0 == empty)
    constexpr uintptr_t MFT_QUEUE_ACTIVE_CMD    = 0x606B0898u; // u32: active high-level MFT cmd (0 == idle)
    constexpr uintptr_t SSC_ACTIVE_PKT_PTR      = 0x606B0DC4u; // u32: active SSC hardware pkt (0 == idle)

    // Lens OIS switch & Lens I.S. Priority RAM state:
    constexpr uintptr_t G_OIS_SW_INFO           = 0x606AFFE6u; // u8: physical OIS switch state
    constexpr uintptr_t G_LENS_IS_MODE          = 0x606AFFE7u; // u8: 4 == Lens I.S. OFF; != 4 == Priority ON
    constexpr uint8_t   G_LENS_IS_MODE_OFF      = 4u;

    // Guaranteed-allocated, uncached, 64-byte-aligned unused RAM inside OlyLensInfoBlcIs::l_is_sense_s0..s2
    // (0xA0A7E7E8..0xA0A7E967 = 384 B; unused when native Olympus BLC-IS is inactive).
    constexpr uintptr_t SHIM_RAM_BASE_64B       = 0xA0A7E800u; // 64-byte aligned, 360 B up to 0xA0A7E967
    constexpr size_t    SHIM_RAM_MAX_BYTES      = 360u;
    // Unused LENS_INFO_BLC_MACRO tail (0xA0A7E9C0..0xA0A7EB23) holds the 152 B DynamicLutCache
    constexpr uintptr_t SHIM_LUT_CACHE_ADDR     = 0xA0A7E9C0u;

    // E-M1 v4.6 section_0 patch target entry points (VA = 0x6DAF1020 + section_0_offset):
    constexpr uintptr_t SECTION_0_VA_BASE       = 0x6DAF1020u;
    constexpr uintptr_t FN_GET_MENU_SETTING     = SECTION_0_VA_BASE + 0x0428E7u; // 0x6DB33907
    constexpr uintptr_t FN_MFT_RX_BUF_ALLOC     = SECTION_0_VA_BASE + 0x11F301u; // 0x6DC10321
    constexpr uintptr_t FN_MFT_RX_BUF_FREE      = SECTION_0_VA_BASE + 0x11F336u; // 0x6DC10356
    constexpr uintptr_t FN_IS_PANA_PRIVATE      = SECTION_0_VA_BASE + 0x122E98u; // 0x6DC13EB8
    constexpr uintptr_t FN_IS_OLY_PRIVATE       = SECTION_0_VA_BASE + 0x12304Du; // 0x6DC1406D
    constexpr uintptr_t FN_MFT_CMD_QUEUE_DRAIN  = SECTION_0_VA_BASE + 0x13807Du; // 0x6DC2909D
    constexpr uintptr_t FN_LENS_MEM_ALLOC       = SECTION_0_VA_BASE + 0x13FA34u; // 0x6DC30A54
    constexpr uintptr_t FN_LENS_MEM_FREE        = SECTION_0_VA_BASE + 0x13FAF7u; // 0x6DC30B17
    constexpr uintptr_t FN_MFT_SSC_SUBMIT       = SECTION_0_VA_BASE + 0x1423ACu; // 0x6DC333CC
    constexpr uintptr_t FN_BC_BLC_CALC_RATIO    = SECTION_0_VA_BASE + 0x14F159u;

    // Custom Menu setting ID for FN_GET_MENU_SETTING:
    constexpr uint16_t  MENU_ID_LENS_IS_PRIO    = 0xDEB1u; // 57009: 0 == OFF, 1 == ON

    // Unused 0xFF code cave in E-M1 v4.6 section_0 (32,752 bytes):
    constexpr uintptr_t CODE_CAVE_OFFSET        = 0x000DEFF0u;
    constexpr uintptr_t CODE_CAVE_VA            = SECTION_0_VA_BASE + CODE_CAVE_OFFSET; // 0x6DBD0010
    constexpr size_t    CODE_CAVE_SIZE          = 32752u;
} // namespace oly_addr

/**
 * @brief Olympus E-M1 v4.6 LENS_INFO_BLC-IS table (lens_info + 0x16b5c, 460 bytes).
 */
struct __attribute__((packed)) OlyLensInfoBlcIs {
    uint8_t  l_is_attribute[10]; ///< +0x000: capability/mode attribute flags
    uint16_t l_is_func_flag;     ///< +0x00a: Sync-IS function bitmask
    uint16_t l_stroke[32];       ///< +0x00c: optical stroke per zoom step (micrometers)
    uint32_t l_is_sense_s0[32];  ///< +0x04c: unused on E-M1 Mark I
    uint32_t l_is_sense_s1[32];  ///< +0x0cc: unused on E-M1 Mark I
    uint32_t l_is_sense_s2[32];  ///< +0x14c: unused on E-M1 Mark I
};
static_assert(sizeof(OlyLensInfoBlcIs) == 0x01CC, "OlyLensInfoBlcIs must be exactly 460 (0x1cc) bytes");

/**
 * @brief Runtime BLC-IS status fields inside E-M1 LENS_INFO_STATE (lens_info + 0x022c).
 */
struct __attribute__((packed)) OlyLensStateBlcIs {
    uint32_t l_is_status;       ///< +0x22c: bit 0x80 = active Sync-IS
    uint16_t l_is_movestep[2];  ///< +0x230: 2-axis (Pitch/Yaw) movement step
    uint16_t l_is_gave[2];      ///< +0x234: 2-axis (Pitch/Yaw) feedback
};
static_assert(sizeof(OlyLensStateBlcIs) == 12, "OlyLensStateBlcIs must be 12 bytes");

/**
 * @brief 32-bit MN10300 ABI layout of the E-M1 MFT SSC serial packet descriptor (44 bytes).
 */
struct __attribute__((packed)) OlyMftPkt32 {
    uint32_t user_ctx_0_va;    ///< +0x00: caller-private context 0
    uint32_t user_ctx_1_va;    ///< +0x04: caller-private context 1
    uint32_t callback_va;      ///< +0x08: completion callback invoked with (a0=pkt, d0=status)
    uint16_t lens_slot_idx;    ///< +0x0c: MFT lens slot index (0 = primary lens)
    uint16_t xfer_kind;        ///< +0x0e: 0 = normal MFT command, 1 = init, 2 = reset
    uint16_t reserved_10;      ///< +0x10
    uint8_t  mft_cmd_type;     ///< +0x12: wire header byte 0 (e.g. 0x81, 0xE0)
    uint8_t  mft_cmd_code;     ///< +0x13: wire header byte 1 (e.g. 0xE8..0xEF, 0xFD..0xFF)
    uint8_t  mft_arg_lo;       ///< +0x14: wire header byte 2 (arg low byte)
    uint8_t  mft_arg_hi;       ///< +0x15: wire header byte 3 (arg high byte)
    uint8_t  reserved_16[6];   ///< +0x16..+0x1b
    uint32_t rx_dma_buf_va;    ///< +0x1c: 64-byte-aligned RX DMA buffer VA (0 if no RX)
    uint16_t tx_payload_len;   ///< +0x20: extra TX payload length (0 if header-only)
    uint16_t reserved_22;      ///< +0x22
    uint32_t tx_payload_va;    ///< +0x24: extra TX payload buffer VA (0 if header-only)
    uint32_t hw_result_28;     ///< +0x28: hardware completion status word
};
static_assert(offsetof(OlyMftPkt32, callback_va)    == 0x08, "OlyMftPkt32 callback_va must be at +0x08");
static_assert(offsetof(OlyMftPkt32, lens_slot_idx)  == 0x0C, "OlyMftPkt32 lens_slot_idx must be at +0x0c");
static_assert(offsetof(OlyMftPkt32, xfer_kind)      == 0x0E, "OlyMftPkt32 xfer_kind must be at +0x0e");
static_assert(offsetof(OlyMftPkt32, mft_cmd_type)   == 0x12, "OlyMftPkt32 mft_cmd_type must be at +0x12");
static_assert(offsetof(OlyMftPkt32, mft_arg_hi)     == 0x15, "OlyMftPkt32 mft_arg_hi must be at +0x15");
static_assert(offsetof(OlyMftPkt32, rx_dma_buf_va)  == 0x1C, "OlyMftPkt32 rx_dma_buf_va must be at +0x1c");
static_assert(offsetof(OlyMftPkt32, tx_payload_len) == 0x20, "OlyMftPkt32 tx_payload_len must be at +0x20");
static_assert(offsetof(OlyMftPkt32, tx_payload_va)  == 0x24, "OlyMftPkt32 tx_payload_va must be at +0x24");
static_assert(offsetof(OlyMftPkt32, hw_result_28)   == 0x28, "OlyMftPkt32 hw_result_28 must be at +0x28");
static_assert(sizeof(OlyMftPkt32)                   == 0x2C, "OlyMftPkt32 must be 44 (0x2c) bytes");

/**
 * @brief Native-pointer view of the E-M1 MFT SSC serial packet descriptor.
 *        Compiles cleanly on 64-bit host tests while matching OlyMftPkt32 byte-for-byte
 *        on the 32-bit MN10300 target.
 */
struct __attribute__((packed)) OlyMftPkt {
    void*    user_ctx_0;       ///< +0x00 (MN103): caller context 0 (`DualIsShim* this`)
    void*    user_ctx_1;       ///< +0x04 (MN103): caller context 1 (host RX capacity)
    void   (*callback)(OlyMftPkt*, uint16_t status); ///< +0x08 (MN103): completion callback
    uint16_t lens_slot_idx;    ///< +0x0c (MN103): 0 = primary MFT lens
    uint16_t xfer_kind;        ///< +0x0e (MN103): 0 = normal MFT command, 1 = init, 2 = reset
    uint16_t reserved_10;      ///< +0x10 (MN103)
    uint8_t  mft_cmd_type;     ///< +0x12 (MN103): wire header byte 0 (e.g. 0x81, 0xE0)
    uint8_t  mft_cmd_code;     ///< +0x13 (MN103): wire header byte 1 (e.g. 0xE8..0xEF, 0xFD..0xFF)
    uint8_t  mft_arg_lo;       ///< +0x14 (MN103): wire header byte 2 (arg low byte)
    uint8_t  mft_arg_hi;       ///< +0x15 (MN103): wire header byte 3 (arg high byte)
    uint8_t  reserved_16[6];   ///< +0x16..+0x1b (MN103)
    void*    rx_dma_buf;       ///< +0x1c (MN103): 64-byte-aligned RX DMA buffer (0 if no RX)
    uint16_t tx_payload_len;   ///< +0x20 (MN103): extra TX payload length (0 if header-only)
    uint16_t reserved_22;      ///< +0x22 (MN103)
    void*    tx_payload_buf;   ///< +0x24 (MN103): extra TX payload buffer (0 if header-only)
    uint32_t hw_result_28;     ///< +0x28 (MN103): hardware completion status word
};
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, callback)       == 0x08, "MN103 callback must be at +0x08");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, mft_cmd_type)   == 0x12, "MN103 mft_cmd_type must be at +0x12");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, mft_arg_hi)     == 0x15, "MN103 mft_arg_hi must be at +0x15");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, rx_dma_buf)     == 0x1C, "MN103 rx_dma_buf must be at +0x1c");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, tx_payload_len) == 0x20, "MN103 tx_payload_len must be at +0x20");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, tx_payload_buf) == 0x24, "MN103 tx_payload_buf must be at +0x24");
static_assert(sizeof(void*) != 4 || offsetof(OlyMftPkt, hw_result_28)   == 0x28, "MN103 hw_result_28 must be at +0x28");
static_assert(sizeof(void*) != 4 || sizeof(OlyMftPkt)                   == 0x2C, "MN103 OlyMftPkt must be 44 bytes");

} // namespace mft
