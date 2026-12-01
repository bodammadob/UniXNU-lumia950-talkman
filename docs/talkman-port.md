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

## Measured on the phone (2026-11-30, read-only adb probes)

The reference phone (RM-1104-family 950, serial 266b1a70) runs a LineageOS *bullhead* build
(Nexus 5X — the same SoC) with root adb; the Windows GPT partitions were left intact and the
Android partitions were rebuilt around them (aboot/boot/recovery/system/vendor/userdata).
Everything below was read from the running system; nothing was written.

| What | Value | How it was read |
| --- | --- | --- |
| eMMC | 61,071,360 × 512 B = 29.1 GiB | `sgdisk --print /dev/block/mmcblk0` |
| EFIESP (p35) | sectors 253952–319487, FAT, 20.8 MiB free, no `BOOTAA64.EFI` anywhere | same; mounted read-only |
| `userdata` (p54) | sectors 8069120–61069311 (25.3 GiB) — the pool the `ios` partition is carved from | same |
| DRAM | two 1.5 GiB banks at 0x0 and 0x80000000; 512 MiB modem/TZ carveout at 0x60000000–0x7fffffff; MemTotal 2.76 GiB | `/proc/device-tree/memory/reg`, `/proc/iomem`, `/proc/meminfo` |
| Touchscreen | Synaptics RMI4 at **0x4b** on BLSP1 QUP3 (**0xf9923000**), SDA/SCL GPIO **2/3** (pinctrl group pins), reset GPIO **38** active low, IRQ **SPI 77** level-low | live driver `/proc/device-tree/soc/i2c@f9923000/synaptics@4b` + dmesg (`synaptics_rmi4_i2c 1-004b`) |
| Panel | "Duke 1440p DSI0 cmd mode" — the 1440×2560 AMOLED, command mode | dmesg `mdss_dsi_panel_init` |
| CPU clocks | `qcom,cpu-clock-8992` at the same addresses the Lumia branch reads (0xf9015000, 0xf9016000, 0xf9011000, 0xf900d000) | msm8992.dtsi (android-7.1.2) checked against the driver constants |
| Boot chain | `{bootmgr}` (`\efi\boot\bootarm.efi`) → default **Boot Shim** (`\Windows\System32\BOOT\bootshim.efi`); `bootsequence` = Mobile Startup (persist Yes — the revert state); `Stage2.efi` = BootShimPkg ShimStage2; `lk` = `lk1st-msm8992-lumia950-v1` with fastboot | BCD decoded with `installer/bcd.py`, strings of the pulled files |

Consequences for the steps below:

- **Touch is answered** (step 5): the 950's controller is configured identically to the XL's
  on this fork's Lumia branch — QUP3, address 0x4b, SDA 2, SCL 3, reset 38 active low, IRQ 77.
  The branch's `NativeTouch` and `NativeCpuClock` now build the Lumia values by default
  (`NATIVE_TARGET_SUZURAN=0`); the remaining verification is only that the driver binds under
  iOS, not what the constants are.
- **GPT is answered** (step 4): the geometry above goes into `[userdata]` when the `ios`
  partition is carved; until then the section stays absent, since its first_lba/last_lba
  describe the carved partition, not `userdata` itself.
- **Memory is half answered** (step 3): the DRAM shape is known (two 1.5 GiB banks), but what
  the UEFI map leaves free — `owned_memory_size` — still needs the first payload boot.
- The `bootsequence` pointing at Mobile Startup with persist Yes is the documented revert
  state; the installer's `esp` stage replaces it the same way it does on the XL.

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
3. **The memory map.** Half answered 2026-11-30 (see the measured table): the DRAM is two
   1.5 GiB banks at 0x0 and 0x80000000 with a 512 MiB modem carveout between them, so
   `dram_size` 0xC0000000 is this phone's shape, and the largest run is at most 1536 MiB.
   What the UEFI's own map leaves of it — the real `owned_memory_size` — still needs the
   first payload boot; the 0x58000000 stand-in stays until then.
4. **GPT geometry.** Answered 2026-11-30 (see the measured table): EFIESP p35 at
   253952–319487, `userdata` p54 at 8069120–61069311. The `[userdata]` section returns to
   board.toml with the `ios` partition's own first_lba/last_lba once the split is planned —
   it describes the carved partition, not `userdata` itself.
5. **Touch.** Answered 2026-11-30 (see the measured table): the running Android's
   configuration matches this fork's Lumia branch value for value — QUP3 at 0xf9923000,
   controller 0x4b, SDA 2, SCL 3, reset 38 active low, IRQ 77. `NativeTouch` now builds the
   Lumia values by default on this branch (`NATIVE_TARGET_SUZURAN=0`). What remains is only
   that the driver binds and delivers under iOS on the first boots.
6. **Battery and keys.** Both Lumias carry PM8994 + PMI8994; `NativeBattery` and the PON-key
   path are expected to carry over, but the camera key's PMIC GPIO and the fuel-gauge's
   answer on this phone are unverified. Confirm the status bar shows a level and a bolt
   before claiming it.
7. **CPU clocks.** Talkman has two A57s, not four, but `qcom,cpu-clock-8992` sits at the
   same register addresses the Lumia branch reads (checked 2026-11-30); `NativeCpuClock`'s
   Lumia branch is the build default here. Log-only is the first goal; steps are a later,
   separately measured change.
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

## Journal

### 2026-11-30 — first iOS boot, console log read, GPU rungs 2 and 4 wired

- iOS 16.7.16 booted to the lock screen and home screen on the 950 (one-shot
  `installer/install.py boot`; boot args include `nativea57=960` from this
  release onward).
- The kernel console ring at the end of the `ios` partition reads cleanly from
  Android: `dd` the 64 KiB block at LBA 61003775 (ring header) plus the ring
  from 61003776 up (ring = partition last LBA 61069311 minus 65536 data blocks).
- Boot facts the log gives (3408 lines, no panic, no crash loop):
  - GDSCR_CX = GDSCR_GX = 0x00282001: both OxiLi domains collapsed at boot; the
    gfx3d/ahb/rbbmtimer CBCRs all halted (bit 31). The GPU's cold power is this
    kernel's job, as the rung-2 code below assumes.
  - The kernel published NativeAdreno430's personality (the Z5C blueprint
    carried in board.toml); its bring-up refused at the power check, as written.
    The 418 driver's Info.plist personality was never consulted — the zzv
    overlay's runtime publishes are what match, so the patch now publishes
    NativeAdreno418 against `qcom,kgsl-3d0` and no longer publishes the 430.
  - CPU clocks: A53 PLLs 1574 MHz, A57 brought to 633.6 MHz (L 66, /2). Raising
    the A57 to 960 MHz is behind `nativea57=960`: it raises the S11 rail over
    SPMI, writes mem-acc1 through the secure monitor (fast SIP 0x82000501/502),
    then moves the mux. Without the mem-acc step an earlier test reset after
    ~6 minutes; the full sequence is implemented and checked step by step.
  - Touch, battery, display, storage all ran; the phone rendered the iOS UI on
    the CPU (unaccelerated) and the display path copies the panel every 3
    vsyncs at 30 Hz.
- GPU bring-up, this commit:
  - NativeAdreno418 grows a bring-up thread (10 s after start, like the Z5C
    driver) that runs rung 2 and, if it passes, rung 4:
    - rung 2 (cold power): the graphics rail pmi8994_s2_floor_corner over SPMI
      (PMI8994 = SID 2, FTS block 0x1700, same layout NativeCpuClock logs for
      the PM8994 cluster rails; the FTS type must read 0x1c/0x09 or the rail is
      refused), then gdsc_oxili_cx, then gdsc_oxili_gx (gdsc.c: clear
      SW_COLLAPSE, poll PWR_ON), then the three branch clocks, then rung 1's
      revision read again as the pass mark.
    - rung 4 (command processor): A418Init's initializeCommandHardware register
      program, then the ring (contiguous write-combined below 4 GiB), the a420
      PM4/PFP microcode (the verified selection for the 418, embedded as
      A420Firmware.h from the Z5C driver's copy), CP_ME_CNTL cleared, and the
      CP_ME_INIT + CP_MEM_WRITE self-test whose store-page markers are the
      "the GPU executes commands" proof.
  - What this build does not do: the gfx3d clock's frequency is whatever the
    RPM left (RPM votes are the proper way to set it and stay unwritten); no
    GPU service is published; nothing draws.

### 2026-11-30 — boot 4: the 418 driver ran; the graphics rail identified on the handset

- Boot 4 (release 2026.11.30-talkman.3, kernel adb5d331…) published the
  NativeAdreno418 personality, mapped the windows, started the bring-up thread
  and stopped at rung 2's first step: the rail read at USID 2 / 0x1700 failed.
- Rail identification on the handset (Android, SPMI debugfs, read-only except
  the screen-on experiment the phone's own UI does anyway):
  - the phone's own device tree (/proc/device-tree): the GX GDSC
    (qcom,gdsc@fd8c4024) carries parent-supply = the rpm-smd resource
    smpb2/regulator-s2-corner, stock name pmi8994_s2_floor_corner; the
    kgsl node and both GDSCs match the fork's constants.
  - a full USID scan of the SPMI bus: USID 2 = charger/fuel-gauge/LED PMIC with
    one SMPS-family block of a different FTS generation at 0x1c00 (type 0x1e,
    never moves); USID 3 carries two FTS2.5 blocks (0x1c/0x09) at 0x1700 and
    0x1a00 and a 0x03 buck at 0x1400 — no SMPS at the 0x1700 upstream maps for
    the USID 2 PMIC.
  - screen-on experiment: the USID 3 FTS blocks went status 0x00 -> 0x81,
    enable 0x00 -> 0x80, vset 0x7c (700 mV) -> 0xac (940 mV); the USID 2 block
    did not move. The graphics rail is the PMIC at USID 3, block 0x1700.
- kGfxRailSid is 3 now. Everything else in the rail path (FTS2.5 layout, vset
  mapping, the 0x1c/0x09 identity check) was already right.

### 2026-11-30 — boot 6: both USID 3 rails raised, CX powered, GX still refuses; the enable bit is the miss

- Boot 6 raised both FTS2.5 blocks (0x1700 was off at 700 mV -> 980 mV;
  0x1a00 read 980 mV already — the PMIC registers persist across the iOS
  reboots). CX powered again; GX still refused (0x00282001 -> 0x08282000,
  PWR_ON never set). So the rail was not the wrong block.
- The phone's own device tree: the PMI8994 is TWO SPMI slaves (USID 2 and 3:
  charger/fuel-gauge/LEDs on 2, haptic/LEDs/LABIBB on 3), and the FTS2.5
  regulator blocks (0x03 buck at 0x1400, 0x1c/0x09 at 0x1700 and 0x1a00) sit
  on USID 3. The 0x1d-type blocks on USID 3 are the LABIBB peripherals, not
  regulators to vote on.
- The miss: railUp changed the set point and never wrote the FTS enable
  register (+0x46, bit 7). Boot 5 and 6 both read enable 0x00 after the vset
  raise — a switched-off rail at 980 mV. The handset probe had already seen
  this bit flip to 0x80 when Android powered the rail.
- railUp now: raise vset if low, then enable (bit 7), then poll the status
  register's ready bit (bit 0), exactly as the powered cluster rails read.

### 2026-11-30 — boot 7: the rail is fully on; the GX blocker is the GMEM (OCMEM-GFX), voted over RPM

- Boot 7 (release 2026.11.30-talkman.6): rail raised AND enabled AND ready
  (SID 3, 0x1700: vset 980 mV, enable 0x80, status 0x81; the 0x1a00 block
  already read enabled-ready 0x81 at 980 mV). CX powered again (1 poll).
  GX still refused: 0x00282001 -> 0x08282000, PWR_ON never sets. With the
  rail proven good, the blocker is not power.
- The downstream dependency chain (LGE msm-3.10, ocmem_core.c): on this SoC
  the OCMEM macros are RPM-powered ("qcom,resource-type" present in the DT ->
  rpm_pwr_ctrl = true; resource type read from the phone's DT = 4 bytes
  70 6d 63 6f). The kgsl GPU claims a GMEM partition of the OCMEM at 0xfdd00000
  (16 macros, 64 KB each, graphics partition 0) and the GX domain's power
  sequence covers that memory. Neither of the two FTS2.5 rails on USID 3 nor
  the GDSC writes can substitute for the RPM vote.
- What the RPM path needs, measured on the handset (device tree + smem debugfs):
  - the SMEM region: 0x6a00000, 2 MiB (qcom,smem@6a00000 reg "smem");
  - the doorbell: 0xf900d008, 4 B ("irq-reg-base" — matches the fork's
    kRpmDoorbellPhysical);
  - the aux region: 0xfc428000, 256 KiB ("aux-mem1" — the fork's
    kMessageRamPhysical; the DT says 0x40000, the fork's constant says 0x8000);
  - the SMEM table of contents: item 2, offset 0xd0, 0x2000 B (512 entries of
    16 B: canary/id/offset/size);
  - the SMD channel allocation table: item 79, offset 0x6d20, 0x9c40 B
    (1000 entries of 40 B — struct smd_alloc_elm, named, so "rpm_requests"
    can be found by name at runtime);
  - the v1 SMD channels present: four channels — structs (0x58 B) at items
    18-21 (offsets 0x0, 0xa00, 0x1400, 0x2800), FIFOs (2 KiB) at items 342-345
    (offsets 0x200, 0xc00, 0x1600, 0x2a00). Which of the four is
    rpm_requests is read from the named alloc table at runtime.
- The OCMEM vote itself (ocmem_core.c rpm_write): resource "pmco", id =
  region, key = macro index, value = u32 macro state (0 off, 1 retain, 2 on);
  then the GX GDSC enable as before. kgsl also programs the GMEM MPU bounds
  (0xfdd00000 + 0x1004/0x1008) when it claims the partition; the bring-up
  should set them for the whole graphics partition.

### 2026-11-30 — the RPM channel is fully specified; RpmWire binds it

- The smd debugfs `ch` dump on the handset settles the channel layout: the
  APPS<->RPM edge's `rpm_requests` is channel ID 4 (the debugfs prints the
  alloc table's cid), packet transfer type, FIFO 0x400 per direction, both
  sides OPENED with drained pointers (APPS rd=wr=0x3b4, RPM rd=wr=0x338).
- smd_alloc_channel() sets ch->n = alloc_elm->cid, so the SMEM items are
  base + cid: control = TOC item 14 + cid (the 0x58 word-access structs at
  items 18-21, cid 4-7), fifo = TOC item 338 + cid (the 2 KiB items 342-345).
  The four streaming channels' structs (items 14-17, cid 0-3) pair with the
  16 KiB fifos 338-341. Everything cross-checks with the SMEM table dump.
- The fork's SmdPipe matches this channel word for word: the 88-byte
  smd_shared_word_access (2 x 44-byte halves, SMD_SS_* states 0-6, fDSR/fCTS/
  fCD flags, fHEAD/fTAIL/fSTATE, 20-byte packet headers, TX = first fifo
  half), and SmdMemory's owned-control-word set is exactly the apps-owned
  subset of the v1 word layout. The GLINK-native-looking word indices
  coincide with the v1 word-access layout.
- Two arrivals are legal at iOS boot and both are handled: a fresh channel
  (claim + openPipe handshake) and a channel the previous boot left open —
  the RPM does not reboot with the applications processor, so a stale-open,
  drained channel is adopted (adoptPipe). The snapshot is logged either way.
- SmdMemory now accepts control/fifo regions in the DDR SMEM window
  (kSmemPhysical 0x6a00000, 2 MiB) as well as the message RAM; the host test
  covers the SMEM-window acceptance and the doorbell aliasing rule.
- New RpmWire.cpp: maps SMEM + doorbell uncached, parses the heap info and
  TOC, scans the allocation table for rpm_requests, binds memory, pipe and
  session, then casts six votes — the graphics supply corner (smpb id 2,
  key "corn" = 5), the sixteen OCMEM macros (pmco ids 0-3, keys 0-3 = 2/on)
  and the gfx3d RPM clock (clk2 id 1, key "KHz" = 300000). Every step and
  every ack is logged; failures are logged, not fatal — the GX GDSC poll
  below stays the verdict the boot log carries.
- powerCold() now runs: rail (SPMI) -> RPM bind + votes -> CX -> GX -> clocks.

### 2026-12-01 — boot 8: the RPM wire ran; two bugs found and fixed

- The bring-up reached the RPM step with the rail fully ready (both USID 3
  blocks 0x81 at 980 mV) and CX powered. The allocation-table scan found the
  channel family exactly as measured: [4] rpm_requests cid 4 type 0x20f ref 2
  (the apps<->RPM edge), [5] cid 5 type 0x210, [6] cid 6 type 0x211,
  [7] cid 7 type 0x213 (the restricted mdmsw/adsp/tz edges).
- Bug 1: the name search kept the LAST rpm_requests entry (cid 7, restricted),
  so the bind targeted the wrong channel. Fixed: the entry whose channel type
  (low byte) is SMD_APPS_RPM (15) — cid 4, type 0x20f.
- Bug 2: the Window offset arithmetic translated virtual addresses with the
  physical base (address - physical), so every PAR check failed and
  observeMemory refused the binding with NotReady — which is also proof the
  validation gates do their job. Fixed: the window now converts through its
  virtual base.
- GX refused again (0x08282000) as expected: no votes were cast. The next
  boot carries the actual snapshot, handshake and vote acks.

### 2026-12-01 — boots 9: the right channel binds; the RPM ignores the open handshake

- Boot 9 (talkman.8): discovery correct — channel 4 (type 0x20f), control
  SMEM+0x0 (88 B), fifo SMEM+0x200 (2048 B, 1024 per direction), memory
  binding accepted, and the channel snapshot is FRESH (local 0/0/0, remote
  0/0/0 — the RPM reset its side when the apps went away). openPipe wrote
  local OPENING + doorbell and timed out after 500 ms: the RPM never moved.
- The doorbell is right: the smem DT makes one IPC register 0xf900d008 with
  one bit per edge (modem 0x1000, adsp 0x100, rpm 0x1); qcom,smd-rpm says
  offset 0 bitmask 1 — the fork writes exactly that.
- The suspect: the RPM gates SMD service on the apps' presence markers,
  which Android writes and this driver did not. Measured live on the handset:
  smem version array entry 0 = 11 (0xb0000, the fixed item 3 at header
  offset 0x40) and the SMSM shared state (TOC item 85, 32 B = 8 entries)
  entry 0 = 0x1029 = SMSM_INIT|SMSM_SMDINIT|SMSM_RPCINIT|SMSM_PROC_AWAKE.
- Boot 10 changes: the driver writes version[0] = 0xb0000 and, if TOC item
  85 is allocated, SMSM entry 0 = 0x1029 before the handshake, and on an
  open failure it snapshots the channel again and logs every half-channel
  flag — state movement would mean the semantics need adjusting, silence
  means the presence markers or the doorbell are still the suspect.
