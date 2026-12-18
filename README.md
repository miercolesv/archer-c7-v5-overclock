# Archer C7 v5 CPU overclock (OpenWrt)

Overclock the Qualcomm Atheros **QCA9563** in a **TP-Link Archer C7 v5** running OpenWrt from the stock **775 MHz** up to **1000 MHz** (DDR stays at 650 MHz; AHB stays at or below the stock 258.33 MHz).

Two tools are included:

1. **Bootloader patcher (`patch.py` + `router/flash-uboot.sh`)** — patches two instructions in **your own** `/dev/mtd0` (`factory-uboot`) dump and verifies the write byte-for-byte before reboot. Permanent across OpenWrt `sysupgrade`s; Linux calibrates natively at boot so NTP and system time run at exact 1.000× real time.
2. **Runtime test module (`runtime/qca9563_oc.c`)** — switches the CPU PLL in RAM without writing to flash so you can test higher steps (950 / 975 / 1000 MHz) before flashing. A prebuilt `qca9563_oc.ko` for OpenWrt 25.12.6 (`ath79/generic`, Linux `6.12.112`) is attached to the [`oc-25.12.6` release](https://github.com/miercolesv/archer-c7-v5-overclock/releases/tag/oc-25.12.6).

> [!WARNING]
> Patching `factory-uboot` rewrites the first code the router executes. The QCA9563 has no recovery mode below it: if a patched clock fails to boot, recovery requires an external SPI programmer (e.g. a CH341A with a SOIC-8 clip or a Raspberry Pi with `flashrom`). Read [Recovery](#recovery) before flashing.

## Frequencies & test results

`patch.py --mhz` accepts multiples of 25 MHz from **775 to 1000 MHz** and picks the smallest AHB post-divider that keeps AHB ≤ 258.33 MHz.

Tested on one Archer C7 v5 (EU) running **OpenWrt 25.12.6** (Linux `6.12.112`):

| CPU | NINT | AHB | DDR | Status |
|---|---|---|---|---|
| 775 MHz | 31 | 258.33 MHz (÷3) | 650 MHz | stock |
| 800–875 MHz | 32–35 | 200.00–218.75 MHz (÷4) | 650 MHz | untested |
| 900 MHz | 36 | 225.00 MHz (÷4) | 650 MHz | tested — boots, stability test passed |
| 925 MHz | 37 | 231.25 MHz (÷4) | 650 MHz | tested — boots, clocks confirmed |
| 950 MHz | 38 | 237.50 MHz (÷4) | 650 MHz | runtime-tested (`qca9563_oc.ko`) |
| 975 MHz | 39 | 243.75 MHz (÷4) | 650 MHz | runtime-tested (`qca9563_oc.ko`) |
| **1000 MHz** | **40** | **250.00 MHz (÷4)** | **650 MHz** | **tested — boots natively (`500 MHz` `sched_clock`, `498.89 BogoMIPS`), 5×500 MiB MD5 + 512 MiB SHA-256 + 1.000× clock rate verified** |

These results are from a single unit; long-term stability reports are welcome. If WAN/LAN routing throughput is your main goal, enable **Software Flow Offloading** (*Network → Firewall*) first — it is risk-free and often helps more than raw CPU clock.

## Requirements

- **TP-Link Archer C7 v5** running OpenWrt (`flash-uboot.sh` requires board `tplink,archer-c7-v5` and refuses other QCA956x boards, including the Archer A7 v5).
- SSH access to the router and `kmod-mtd-rw` (installed automatically via `apk`/`opkg` if the router has internet access, or installed offline from the matching OpenWrt `kmods` feed).
- Python 3.8+ on your computer (standard library only).

## Permanent overclock (bootloader patch)

Replace `<router-ip>` with your router's IP address (e.g. `192.168.1.1`).

### 1. Back up every flash partition

Keep this backup off the router. `art` stores your unit's unique Wi-Fi calibration data and cannot be recreated.

```sh
mkdir -p c7v5-backup && cd c7v5-backup
ssh root@<router-ip> 'cat /proc/mtd' | tee mtd.txt
for dev in $(awk -F: '/^mtd/ {print $1}' mtd.txt); do
  name=$(grep "^$dev:" mtd.txt | sed 's/.*"\(.*\)"/\1/')
  echo ">>> dumping $dev ($name)"
  ssh root@<router-ip> "cat /dev/$dev" > "$dev-$name.bin"
done
cp mtd0-factory-uboot.bin ../factory-uboot-backup.bin
cd ..
```

Use `cat` over SSH rather than LuCI's *"Save mtdblock contents"*: LuCI truncates partitions whose size is not a multiple of 512 bytes (such as `kernel`).

### 2. Patch your `factory-uboot` dump

Start with `--mhz 900` (or jump to `--mhz 925` / `--mhz 1000` after testing):

```sh
python3 patch.py factory-uboot-backup.bin --mhz 900
```

`patch.py` locates the PLL setup code by instruction pattern, prints the current and target clocks, and reports the exact bytes changed (2 bytes from stock 775 MHz; 1 byte when stepping between 900/925/1000 MHz). If the pattern is not found exactly once in the expected order, it refuses to patch.

### 3. Copy the image, backup, and scripts to the router

Always copy your backup alongside the patched image so you can restore without rebooting if verification fails:

```sh
scp -O factory-uboot-900mhz.bin factory-uboot-backup.bin \
  router/flash-uboot.sh router/check-clocks.sh root@<router-ip>:/tmp/
```

### 4. Flash and verify

```sh
ssh root@<router-ip>
sh /tmp/flash-uboot.sh /tmp/factory-uboot-900mhz.bin
```

`flash-uboot.sh` checks the board name, 128 KiB size, U-Boot banner, diff byte count (≤ 8 bytes), and [PLL override block](#pll-override-block); loads `kmod-mtd-rw`; writes `factory-uboot`; and compares flash back byte-for-byte.

- **`VERIFIED`** → run `reboot`.
- **`VERIFY FAILED`** → **do not reboot or power off.** Immediately restore your backup and wait for `VERIFIED`:
  ```sh
  sh /tmp/flash-uboot.sh /tmp/factory-uboot-backup.bin --restore
  ```

### 5. Verify clocks and stability after reboot

```sh
scp -O router/check-clocks.sh root@<router-ip>:/tmp/   # /tmp is cleared on reboot
ssh root@<router-ip> sh /tmp/check-clocks.sh
```

`check-clocks.sh` prints live CPU/DDR/AHB clocks, hashes 500 MiB of zeros five times (every run must equal `d8b61b2c0025919d5321461045c8226f`), and checks `dmesg` for kernel oopses. Use the router normally for a day or two before trusting a clock long-term.

### 6. Clean up

Remove `kmod-mtd-rw` so bootloader partitions return to read-only:

```sh
ssh root@<router-ip> 'apk del kmod-mtd-rw 2>/dev/null || opkg remove kmod-mtd-rw'
```

## Runtime testing before flashing (`qca9563_oc.ko`)

OpenWrt 25.12 disables `/dev/mem` (`CONFIG_DEVMEM` is not set), so `runtime/qca9563_oc.c` provides a small kernel module that reprograms the QCA9563 CPU PLL in RAM under `local_irq_save()` without touching flash.

Download the prebuilt module for **OpenWrt 25.12.6 (`ath79/generic`, Linux `6.12.112`)** from the [`oc-25.12.6` release](https://github.com/miercolesv/archer-c7-v5-overclock/releases/tag/oc-25.12.6):

```sh
# On your computer: download and verify
curl -fSLO https://github.com/miercolesv/archer-c7-v5-overclock/releases/download/oc-25.12.6/qca9563_oc.ko
curl -fSLO https://github.com/miercolesv/archer-c7-v5-overclock/releases/download/oc-25.12.6/SHA256SUMS
grep ' qca9563_oc.ko$' SHA256SUMS | sha256sum -c -
scp -O qca9563_oc.ko root@<router-ip>:/tmp/

# On the router: read-only status check (mhz=0 modifies nothing)
ssh root@<router-ip>
insmod /tmp/qca9563_oc.ko && dmesg | grep qca9563_oc | tail -n 4

# Step up in RAM (rebooting cleanly reverts to whatever is in mtd0)
rmmod qca9563_oc && insmod /tmp/qca9563_oc.ko mhz=950 && dmesg | grep qca9563_oc | tail -n 6
rmmod qca9563_oc && insmod /tmp/qca9563_oc.ko mhz=975 && dmesg | grep qca9563_oc | tail -n 6
rmmod qca9563_oc && insmod /tmp/qca9563_oc.ko mhz=1000 && dmesg | grep qca9563_oc | tail -n 6
```

> [!NOTE]
> - **Clock/NTP rate during runtime tests:** Linux keeps the `sched_clock` calibrated at boot until you reboot, so stepping 925 → 1000 MHz at runtime makes kernel timestamps, `sleep`, and NTP tick ~8.1% fast. Once flashed permanently into `mtd0`, Linux reads the PLL at boot and timekeeping runs at exact 1.000× real time.
> - **AHB divider:** `qca9563_oc.ko` preserves the existing AHB post-divider. If your router is still on stock 775 MHz (`AHB ÷3`), patch to `900` or `925` MHz (`AHB ÷4`) first before testing 950–1000 MHz at runtime.

## Reverting & recovery

### Reverting via software

Flash your saved backup with `flash-uboot.sh` and reboot after `VERIFIED`:

```sh
scp -O factory-uboot-backup.bin router/flash-uboot.sh root@<router-ip>:/tmp/
ssh root@<router-ip> 'sh /tmp/flash-uboot.sh /tmp/factory-uboot-backup.bin'
```

If you lost the original backup, `python3 patch.py <any dump> --mhz 775` restores the stock clock values (byte-identical to the original on the tested build).

### Recovery

Power-cycle once and wait up to 4 minutes. If the router still does not boot, rewrite `factory-uboot` (the first 128 KiB of the 16 MiB SPI NOR flash) with an external SPI programmer such as a CH341A + SOIC-8 clip or a Raspberry Pi:

```sh
flashrom -p ch341a_spi -r chip.bin                                   # read twice and compare first
dd if=factory-uboot-backup.bin of=chip.bin bs=64k conv=notrunc       # restore mtd0 at offset 0
flashrom -p ch341a_spi -w chip.bin
```

## How it works

The QCA9563 PLL controller is at `0x18050000` with a 25 MHz reference crystal:

| Register | Offset | Stock value | Meaning |
|---|---|---|---|
| `CPU_PLL_CONFIG` | `0x00` | `0x40001000` | ref divider 1, output divider 0 |
| `CPU_PLL_CONFIG1` | `0x04` | `0x007c0000` | `NINT` = bits 26:18 = 31 → 25 × 31 = **775 MHz** |
| `DDR_PLL_CONFIG1` | `0x0c` | `0x00680000` | `NINT` = 26 → **650 MHz** |
| `CPU_DDR_CLOCK_CONTROL` | `0x10` | `0x0001001c` | `AHB_POST_DIV` = bits 19:15 = 2 → 775 ÷ 3 = **258.33 MHz** |

The uncompressed stage-1 bootstrap in `factory-uboot` loads these with MIPS immediate instructions:

| Instruction | Stock (775 MHz) | 925 MHz | 1000 MHz |
|---|---|---|---|
| CPU multiplier (`lui t5, …`) | `lui t5, 0x7c` | `lui t5, 0x94` | `lui t5, 0xa0` |
| Clock control (`ori t8, t8, …`) | `ori t8, t8, 0x001c` | `ori t8, t8, 0x801c` | `ori t8, t8, 0x801c` |

**Why AHB changes from ÷3 to ÷4:** AHB is divided from the CPU PLL, and the SPI flash clock during early boot is derived from AHB. Keeping ÷3 at 1000 MHz would push AHB to 333 MHz; switching to ÷4 keeps AHB at 250.00 MHz (slightly below stock 258.33 MHz). Under Linux, the SPI flash driver caps flash speed at 25 MHz from the device tree regardless.

Verified properties on the tested build:
- Only `factory-uboot` (`mtd0`) programs the CPU PLL. Second-stage `u-boot` (`mtd1`) and both compressed U-Boot payloads only read the PLL registers.
- The patched bytes sit in the uncompressed bootstrap; the compressed U-Boot uImage CRC does not cover them, and the 16-byte trailer at `0x1fff0` is left untouched.
- DDR timing, UART (clocked from the 25 MHz crystal), and Ethernet/switch clocks are untouched.

### PLL override block

Before applying its built-in values, `factory-uboot` checks flash offset `0x4ffe0` (the last 32 bytes of `partition-table`) for magic `0xaabbccdd`. If present, it loads the PLL registers from `0x4ffe4` instead. On the tested unit this region is blank (`0xff`); `flash-uboot.sh` checks for this magic and stops if it is set.

### Known bootloader builds

| `factory-uboot` banner | Code offsets | Status |
|---|---|---|
| `U-Boot 1.1.4-g4480d5f9-dirty (May 20 2019 - 18:45:35)` | `0x32c0`, `0x33b8` | tested |

`patch.py` matches by instruction pattern rather than fixed offsets, so other builds may also work.

## Repository layout & tests

```text
patch.py               Patch a 128 KiB factory-uboot dump to 775–1000 MHz
router/
  flash-uboot.sh       Safely write and byte-verify factory-uboot on OpenWrt
  check-clocks.sh      Print live clocks and run 5× 500 MiB MD5 stability check
runtime/
  qca9563_oc.c         Runtime QCA9563 CPU PLL kernel module source
  Makefile             Out-of-tree Kbuild Makefile
tests/
  test_patch.py        Unit tests against a synthetic image
```

Run unit tests:

```sh
python3 -m unittest discover tests
```

No TP-Link proprietary binary is included in this repository or its releases.

## License

MIT — see [LICENSE](LICENSE). No warranty: flashing your bootloader is at your own risk.
