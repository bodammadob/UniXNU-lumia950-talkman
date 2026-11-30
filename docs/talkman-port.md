# The talkman line: iOS 16.7.16 on the Lumia 950 (MSM8992)

This branch retargets UniXNU-suzuran's Lumia board from the 950 XL (cityman, MSM8994) to the
**Lumia 950** (RM-1104 family, MSM8992, *talkman*). The fork inherited its board values from
the 950 XL route; this branch sets what is known for the 950, removes what was measured on a
different phone, and records what only the 950 can answer.

Relationship to the other lines:

| Line | Phone | SoC | State |
| --- | --- | --- | --- |
| `suzuran` | Xperia Z5 Compact | MSM8994 | boots to the home screen, touch + battery + GPU |
| `lumia950xl` | Lumia 950 XL | MSM8994 | boots to the home screen, touch + battery, CPU-rendered |
| `talkman` (this) | Lumia 950 | MSM8992 | board retargeted; nothing has run on the phone yet |

## What is already true for the 950, without touching it

- **The boot route was exercised on a real 950.** The phone's own Lumia950XLPkg-class UEFI
  started `\EFI\BOOT\BOOTAA64.EFI` (the UniXNU menu) from EFIESP through a BCD `bootsequence`
  entry; the menu drew on the 1440x2560 panel and the volume keys moved the selection
  (2026-10-23, TwisstedToast line). That is the same chainload route the 8994 branches boot
  DarwinBoot from; on the 950 it is proven up to the menu.
- **The firmware's framebuffer was measured on the 950**: active GOP mode 1080x1920, 1080-pixel
  stride, BGR, framebuffer at 0x00400000 (2026-10-26). `NativeDisplay` is written against the
  UEFI's GOP, not against a panel it brings up itself, so the display route of the 8994 boards
  starts from the same place. The loader must take the actual GOP mode (PE_current_console),
  never substitute the 1440x2560 panel size.
- **The eMMC clock path carries over.** GCC SDCC1 APPS_CBCR 0x4c4, AHB_CBCR 0x4c8 and
  CMD_RCGR 0x4d0, and the 25/50 MHz GPLL0-derived entries, are identical in msm-3.10's
  `clock-gcc-8992.c` and `clock-gcc-8994.c`; the SDHC1 controller sits at the same
  0xf9824900. `NativeSdhci` needs no board change here.
- **The interrupt controller is shared.** `GicV2Core` handles the MSM8992/8994 QGIC2 whose
  peripheral-ID registers read zero, and refuses an unmapped window.
- **The ADT generator defaults to the talkman shape.** Six CPUs (four A53s at MPIDR 0x0-0x3,
  two A57s at 0x100-0x101), PSCI over HVC without SYSTEM_OFF/SYSTEM_RESET, and the
  `kgsl@fdb00000` GPU node of msm8992-gpu.dtsi (Adreno 418). `board.toml` now carries those
  defaults instead of the 8-CPU cityman override, and the validate job has always built and
  accepted exactly this tree.
- **The firmware's 8992 ACPI tables are already a CI input.** The validate job checks the
  graphics, secure-SMMU and OEM-SCM profiles against WOA-Project Lumia950XLPkg's
  `AcpiTables/8992` DSDT — the talkman firmware description.

## What the phone has to answer (bring-up order)

Each step needs the phone in hand; none can be settled by reading. Keep the sequence: every
step's failure mode is visible on the screen or in the kernel log the previous step gave us.

1. **Unlock and firmware.** WPInternals unlock, then the 950's own UEFI 2.x (WOA-Project
   Lumia950Pkg — the 8992 build), LumiaWOA's BootShim, and the BCD `bootsequence` entry
   (pointing `{bootmgr}` bootsequence at the BootShim entry is what actually boots it; the
   revert points it back at the mobile-startup GUID `{01de5a27-8705-40db-bad6-96fa5187d4a6}`).
   This is the one step that can brick the phone. Back up EFIESP and the BCD first; the
   installer's `backup` stage is the model.
2. **Exception level.** DarwinBoot starts the kernel only at EL1. The 950's UEFI is the same
   codebase as the XL's, but whether this phone's firmware hands over at EL1 or EL2 is
   settled by the first kernel-stage boot, not by anything here. A refusal prints its reason
   and returns to the menu.
3. **The memory map.** `dram_size` 0xC0000000 (3 GiB) is the shape the ADT was exercised
   with, not a measurement. Read the firmware's memory map on the handset (reserved regions
   carve into the DRAM the OS may own) and record the largest free run for
   `owned_memory_size`; the XL's 1536 MiB figure is not this phone's.
4. **GPT geometry.** Read the 950's GPT read-only (`sgdisk -p`) and put the real
   first_lba/last_lba pair of the volume the iOS root will live on into `[userdata]`. The
   section is absent here on purpose; the 8994 branches' LBAs are another phone's GPT.
5. **Touch.** The 950's Synaptics controller identity, I2C bus/address, SDA/SCL/interrupt/
   reset GPIOs and reset polarity have never been measured. Until they are, the kernel builds
   with the Z5C's `NATIVE_TARGET_SUZURAN=1` constants (the build default) — touch will not
   work, and the I2C probe of a wrong address is expected to NACK and continue. Measure on
   the phone (the payload stage's probe pattern: read the QUP status, then the controller's
   ID registers), then add a `NATIVE_TARGET_TALKMAN` branch to `NativeTouch` with the values
   the phone gave — not the values a device tree suggests.
6. **Battery and keys.** Both Lumias carry PM8994 + PMI8994; `NativeBattery` and the PON-key
   path are expected to carry over, but the camera key's PMIC GPIO and the fuel-gauge's
   answer on this phone are unverified. Confirm the status bar shows a level and a bolt
   before claiming it.
7. **CPU clocks.** Talkman has two A57s, not four; `NativeCpuClock`'s Lumia branch logs what
   the firmware left the clusters at and takes optional clock steps. Log-only is the first
   goal; steps are a later, separately measured change.
8. **GPU (optional).** The 8994 boards prove CPU rendering is enough for the home screen.
   Talkman's Adreno 418 path (`NativeAdreno418` rungs) is a later line of work, not a
   prerequisite for a first boot.

## Building and testing

Everything builds on GitHub Actions; no Mac and no phone is needed for the CI itself
(README-BEFORESTARTING applies unchanged: a green `validate` is not a compiled driver —
dispatch `target=kernel` and read the log; the job compiles every driver in
`[kernel] archives` against the recorded XNU ABI).

```sh
gh workflow run build.yml -f target=kernel --repo <you>/UniXNU-suzuran --ref talkman
gh run watch <run-id> --repo <you>/UniXNU-suzuran
gh run download <run-id> -n lumia950-kernel --repo <you>/UniXNU-suzuran
```

The host checks this branch already passes:

- board.toml parse and defconfig acceptance;
- the ADT: six CPUs, `kgsl@fdb00000` present, checker and self-test green;
- the chainload payload configuration (`check-payload.py`);
- the storage, GICv2 and GPU core tests (simulated MMIO — not handset execution).

## Status

| Layer | State on this branch |
| --- | --- |
| board.toml | talkman values set where they can be checked offline; `[userdata]` absent until the GPT is read |
| UEFI firmware | not built here; the phone's own 8992 UEFI (Lumia950Pkg) chainloads the payload |
| Chainload payload | builds (`check-payload.py`); not yet loaded on this phone |
| ADT | talkman default tree, checker + self-test green |
| XNU kernel | same 16.7.16 merge as the 8994 lines; compiles in CI; not loaded on this phone |
| Display | route exists (GOP-based); the 950's GOP mode is measured; nothing drawn from the kernel yet |
| Touch / battery / clocks | values pending this phone; expected after steps 5-7 |
| Root volume and userland | same IPSW route as the 8994 lines; blocked behind the GPT read and a first kernel boot |
