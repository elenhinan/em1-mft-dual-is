# Step-by-Step Build & Patch Guide (Windows WSL 2 + Ubuntu)

This guide walks through building the `mn10300-elf` cross-compiler, compiling the Dual I.S. shim, verifying your Olympus OM-D E-M1 (Mark I) v4.6 firmware file, and producing a patched `E1099999.BIN` ready to flash from an SD card.

> **Warning:** Flashing custom camera firmware carries a real risk of permanently bricking your camera. This patch is **only** for the **Olympus OM-D E-M1 (Mark I)** running **firmware Version 4.6**. Read the [Disclaimers](../README.md#disclaimers--support-policy) before proceeding.

---

## 1. Install Ubuntu on Windows (WSL 2)

If you already run Linux (Ubuntu/Debian), skip straight to **Step 2**.

1. Open **PowerShell** or **Windows Terminal** as **Administrator** and run:
   ```powershell
   wsl --install -d Ubuntu
   ```
2. Restart Windows if prompted.
3. Launch **Ubuntu** from the Start Menu and follow the prompt to create a Linux username and password.

---

## 2. Install Build Tools Inside Ubuntu

Open your Ubuntu terminal and install the required compiler, toolchain prerequisites, Git, and Python 3:

```bash
sudo apt update
sudo apt install -y \
    build-essential git python3 wget \
    bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev
```

---

## 3. Clone the Repository

Clone into your Linux home directory (compiling on `/home/...` is much faster than `/mnt/c/...`):

```bash
cd ~
git clone https://github.com/elenhinan/em1-mft-dual-is.git
cd em1-mft-dual-is
```

---

## 4. Build the Freestanding `mn10300-elf` Cross-Compiler (One-Time Setup)

Run the toolchain build script (~5 minutes on a multi-core CPU; downloads GNU Binutils 2.42 + GCC 13.3.0 and installs into `~/opt/mn10300-elf`):

```bash
./scripts/build_mn103_toolchain.sh
```

Verify the compiler works:

```bash
~/opt/mn10300-elf/bin/mn10300-elf-g++ --version
```

---

## 5. Run Host Unit Tests & Compile the MN10300 Payload

1. **Run the host C++20 unit test suite** (80 assertions verifying async SSC serialization, mount handshakes, dynamic Dual I.S. 2 weighting, and bus-lock arbitration):
   ```bash
   mkdir -p build
   g++ -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude \
       src/dual_is_shim.cpp tests/test_shim_host.cpp -o build/test_shim_host
   ./build/test_shim_host
   ```
   Confirm you see:
   ```text
   [PASS] Async C++20 shim host self-test (80/80 assertions)
   ```

2. **Compile and link the MN10300 code-cave binary:**
   ```bash
   ./scripts/build_target_mn103.sh
   ```
   Confirm `.data` is `0` and `.bss` is `320` bytes (well inside the reserved uncached RAM window), and `build/mn103/dual_is_shim.bin` (~8 KB) is produced.

---

## 6. Place & Verify Your Base E-M1 v4.6 Firmware (`E1099999.BIN`)

No Olympus firmware binaries are distributed in this repository. Copy your own **Olympus OM-D E-M1 (Mark I) v4.6** firmware image (`E1099999.BIN`, `69,206,016` bytes) into a local working directory (outside git, or anywhere under `build/` which is gitignored).

For example, if your file is in Windows Downloads (`C:\Users\<YourName>\Downloads\E1099999.BIN`):

```bash
mkdir -p ~/em1-fw
cp /mnt/c/Users/<YourName>/Downloads/E1099999.BIN ~/em1-fw/E1099999.BIN.orig
```

### Check the Base Firmware Checksum Before Patching

Run the patcher in `--check-only` mode to verify the 4-section container integrity (`sum32 == 0`) and confirm whether your base image is **stock v4.6** or the **community Focus Stacking / AF-MF modded v4.6**:

```bash
python3 ./scripts/patch_em1_dual_is.py --check-only ~/em1-fw/E1099999.BIN.orig
```

#### Known Base E-M1 (Mark I) v4.6 SHA-256 Checksums

| Base Image | Size | SHA-256 |
|---|---:|---|
| **Stock Olympus OM-D E-M1 (Mark I) v4.6** | `69,206,016` B | `0fa4b14cb6361eddfbe6f9e94b4f5e3ded428a522fda79d2ce747bab34b21339` |
| **Community-modded E-M1 v4.6** *(Focus Stacking / Panasonic AF-MF)* | `69,206,016` B | `e2cca220a9f493468c8b8c813c8e1a43e2242549a8616e134dc3e66d22193719` |

Both base images are supported cleanly — this patch uses an independent code cave (`0x0DEFF0`) that does not overlap the community Focus Stacking / AF-MF patch region (`0x026FF0..0x027C28`).

---

## 7. Build the Patched Firmware

Run the patcher to inject the MN10300 payload + 12 hooks, recalculate Section 0's 32-bit additive checksum, and run all automated integrity checks:

```bash
python3 ./scripts/patch_em1_dual_is.py \
    ~/em1-fw/E1099999.BIN.orig \
    ~/em1-fw/E1099999.BIN.patched
```

**Verify every single line prints `[PASS]`:**
- `[PASS] Input SHA-256` & `Identified base image`
- `[PASS] Verified all 4 sections ... (all sum32 == 0x00000000)`
- `[PASS] ELF .bss [0xa0a7e800..0xa0a7e940) (320 B)`
- `[PASS] Bit-exact section_0 encode/decode round-trip verified`
- `[PASS] Code cave ... is 100% untouched 0xFF`
- `[PASS] Patched Hook 1a` through `[PASS] Patched Hook 5` (all 12 hooks)
- `[PASS] Sections 1, 2, 3 are 100% byte-for-byte identical to base image`
- `[PASS] Every modified byte ... lies strictly inside cave + 12 hooks (0 stray bytes)`

If **any** check fails, the script aborts — **do not** flash a file if any error occurred.

---

## 8. Copy to SD Card & Flash on Camera

1. Copy the patched file back to Windows (or directly to your mounted SD card) and rename it to `E1099999.BIN`:
   ```bash
   cp ~/em1-fw/E1099999.BIN.patched /mnt/c/Users/<YourName>/Downloads/E1099999.BIN
   ```
2. On a FAT32/exFAT-formatted SD card, create a folder named **`DCOLYMP`** in the root directory and copy `E1099999.BIN` inside it:
   ```text
   <SD_CARD>:\DCOLYMP\E1099999.BIN
   ```
   *(Double-check the file size on the SD card is still exactly `69,206,016` bytes and safely eject the SD card.)*
3. Ensure the E-M1 has a **fully charged battery** and **no lens** (or a stock lens) attached, insert the SD card, and power on while holding **OK** (standard Olympus SD firmware update procedure):
   - **There is no output on the LCD** during the update (the screen stays blank).
   - The orange **AF assist / focus helper lamp** on the front of the camera turns **solid orange** while the firmware is flashing. **Do not power off or remove the battery while it is solid orange.**
   - When flashing finishes, the orange lamp starts **blinking** — it is now safe to switch the camera **off**.
4. Power the camera back **on** (it will boot directly into the new firmware), remove `DCOLYMP/E1099999.BIN` from the SD card so it does not re-trigger on future boots, and toggle **Custom Menu C → `Lens I.S. Priority`**:
   - **`On`**: Dual I.S. 1 / 2 active on compatible switchless Panasonic OIS lenses.
   - **`Off`**: Stock 5-axis Body IBIS only (toggles live without power-cycling).
