/*
 * mn103_cave.ld — Linker script for Olympus OM-D E-M1 (Mark I, firmware v4.6) section_0 code cave
 *
 * Placement:
 *   - ROM cave: section_0 file offset 0x0DEFF0..0x0E6FE0 (32,752 bytes of unused 0xFF)
 *               runtime VA = 0x6DAF1020 + 0x0DEFF0 = 0x6DBD0010
 *   - RAM state: 64-byte aligned uncached RAM at 0xA0A7E800 (360 B inside unused
 *                OlyLensInfoBlcIs::l_is_sense_s0..s2 slot).
 */

OUTPUT_FORMAT("elf32-mn10300", "elf32-mn10300", "elf32-mn10300")
OUTPUT_ARCH(mn10300)

/* Olympus E-M1 Mark I (v4.6) section_0 entry points (VA = 0x6DAF1020 + section_0 offset). */
PROVIDE(OLY_IRQ_LOCK            = 0x6DB2581C); /* off 0x0347FC: ret [d2],8 */
PROVIDE(OLY_IRQ_UNLOCK          = 0x6DB25861); /* off 0x034841: ret [d2],8 */
PROVIDE(OLY_GET_MENU_SETTING    = 0x6DB33907); /* off 0x0428E7: ret [d2,d3],12 */
PROVIDE(OLY_RTOS_WORK_POST      = 0x6DB3BEAA); /* off 0x04AE8A: ret [d2,a2,a3],24 */
PROVIDE(OLY_MFT_RX_BUF_ALLOC    = 0x6DC10321); /* off 0x11F301: ret [],16 */
PROVIDE(OLY_MFT_RX_BUF_FREE     = 0x6DC10356); /* off 0x11F336: ret [],16 */
PROVIDE(OLY_MFT_CMD_QUEUE_DRAIN = 0x6DC2909D); /* off 0x13807D: ret [],4 */
PROVIDE(OLY_MFT_SSC_SUBMIT      = 0x6DC333CC); /* off 0x1423AC: ret [d2,a2],16 */
PROVIDE(OLY_BC_STORE_SYNC_FLAGS = 0x6DC41F77); /* off 0x150F57: retf [],0 */
PROVIDE(OLY_BC_PARAM_ALLOC      = 0x6DC46A3F); /* off 0x155A1F: ret [],4 */
PROVIDE(OLY_BC_PARAM_FREE       = 0x6DC46A51); /* off 0x155A31: ret [],4 */
PROVIDE(OLY_BC_SIO_ADD_PARAM    = 0x6DC46A5B); /* off 0x155A3B: ret [d2],24 */
PROVIDE(OLY_BC_SEND_PARAM_PKT   = 0x6DC4695E); /* off 0x15593E: ret [a2],8 */
PROVIDE(OLY_BC_SIO_TX_ENQUEUE   = 0x6DC46BB0); /* off 0x155B90: ret [d2,a2],12 */
PROVIDE(OLY_BC_SET_BLCIS_LENS   = 0x6DC4A5E9); /* off 0x1595C9: ret [d2,d3,a2,a3],20 */
PROVIDE(OLY_IS_START_LV_TIMER   = 0x6DC5EA77); /* off 0x16DA57: ret [],8 */
PROVIDE(OLY_IS_SELECT_MODE      = 0x6DC5EC51); /* off 0x16DC31: ret [d2,d3,a2],20 */
PROVIDE(OLY_RET_IS_SELECT_STOCK = 0x6DC5ECA5);
PROVIDE(OLY_RET_IS_SELECT_STORE = 0x6DC5ECBE);
PROVIDE(OLY_RET_IBIS_GAIN_3A    = 0x6DC48E2C);
PROVIDE(OLY_RET_IBIS_GAIN_3A2   = 0x6DC48E3F);
PROVIDE(OLY_RET_IBIS_GAIN_3B    = 0x6DC48EE6);
PROVIDE(OLY_RET_IBIS_GAIN_3C    = 0x6DC496C5);
PROVIDE(OLY_RET_IBIS_GAIN_3D    = 0x6DC48C62);
PROVIDE(OLY_RET_BC_PARAM_4A     = 0x6DC48D56);
PROVIDE(OLY_RET_BC_PARAM_4B     = 0x6DC427B4);
PROVIDE(OLY_RET_BC_PARAM_4C     = 0x6DC43619);

MEMORY
{
    CODE_CAVE (rx)  : ORIGIN = 0x6DBD0010, LENGTH = 32752
    SHIM_RAM  (rw)  : ORIGIN = 0xA0A7E800, LENGTH = 360
}

SECTIONS
{
    .text : {
        *(.text.shim_trampolines)
        *(.text*)
        *(.rodata*)
    } > CODE_CAVE

    .data : {
        *(.data*)
    } > SHIM_RAM AT > CODE_CAVE

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    } > SHIM_RAM

    /DISCARD/ : {
        *(.comment)
        *(.eh_frame*)
        *(.note*)
    }
}
