# GPU: adopting the sheng stack for the Lumia 950 (Adreno 418)

Decision (2026-12-01, revised): the Lumia 950's GPU work has two bases.
The near-term template is `drivers/NativeAdreno430` — the Xperia Z5 Compact's
(Adreno 430, the 418's a4xx sibling) driver vendored from
DankPeng420/UniXNU-suzuran, the only a4xx driver in the UniXNU family proven
on hardware (CP execution proven, freedreno renders through its msm DRM user
client). The long-term architecture reference is the sheng port's GPU stack —
`drivers/Adreno740`, `drivers/AdrenoMetal` (submodules) and
`kits/Sm8550Platform` — for the matured VM/rings/diagnostics patterns once the
418 executes commands.

The fork's own `NativeAdreno418` already descends from the TwisstedToast P1
research tree for this phone (18 of 20 files byte-identical with
TwisstedToast/UniXNU-lumia950), extended with the in-kernel power provider
(RPM wire: graphics rail, CX/GX GDSC parents, OCMEM macros, gfx3d clock) that
both community preflights identified as the missing dependency. The 430
template supplies what the P1 tree never executed: the a4xx_hw_init register
branch, the ring/CP_ME_INIT bring-up with a420 PM4/PFP microcode, the
CP_MEM_WRITE execution proof, and the userspace path (hakios-drm shim →
freedreno) that renders without Turnip.

Port deltas from the 430 template to this phone: chip id 0x04030000 → the
device tree's A418 id; gfx3d and branch clocks come from our RPM wire rather
than the suzuran loader's pre-XNU TrustZone path; OCMEM at 0xfdd00000 with the
pmco macro votes already measured; MMIO windows per this board's device tree. The sheng port (Xiaomi Pad 6S Pro, SM8550) has a
hardware-proven runtime path — Metal → AdrenoMetal → metal2vulkan → Turnip →
Darwin KMD → Adreno740 → A740 — that reached the desktop with composited
WindowServer, GPU power management, preemption, recovery and diagnostics.
`docs/porting/gpu.md` in UniXNU/UniXNU documents the adaptation procedure this
follows.

## What was vendored

| Submodule | Source | Role |
| --- | --- | --- |
| `drivers/Adreno740` | UniXNU/Adreno740 @ 18384cb4 | The kernel GPU driver: VM/BO lifetime, handle-indexed clients, ring scheduling, submission, SMMU context services, power-up sequence, IRQ/recovery, trace/latency, user client. 13.7k lines + 6k host tests. |
| `drivers/AdrenoMetal` | UniXNU/AdrenoMetal @ bfb49d4e | The Metal bridge: offline accelerator publication, `OfflineMetalWire`, Metal plugin staging, scanout presenter. |
| `kits/Sm8550Platform` | UniXNU/UniXNU-sm8550-common @ 2dc650ca | Reference for the SoC kit pattern: `ShengGmu`/`ShengGmuCommandDb`/`ShengGmuVotes`, `ShengGpuSmmu`, clocks. Our board supplies the MSM8992 equivalent. |

## The A418 maps onto the sheng interfaces like this (architecture reference)

| sheng piece (A740/SM8550) | Lumia 950 equivalent (A418/MSM8992) | Status in this repo |
| --- | --- | --- |
| `NativeAdrenoGmuPlatform` + `ShengGmu` (GMU microcontroller, HFI, 5 MMIO windows: GMU core, RSCC, PDC, GPU regs, CX misc) | **No GMU on A4xx.** The board power path replaces it: CX/GX GDSC through the RPM SMD channel (`NativeAdreno418`'s RpmWire: supply corner, OCMEM macro votes, gfx3d clock), rail via SPMI | The power layer exists (rungs 1–2, host-tested); the Adreno740 power-up sequence (`NativeAdrenoPwrup`) is re-pointed at it instead of GMU keepalive |
| GMU firmware `gmu_gen70200.bin`, SQE `a740_sqe.fw`, ZAP `a740_zap.mbn` | A420 microcode (PM4/ME) already measured on the handset (rung 4); no ZAP on A4xx — the CP microcode loads directly | Loader exists in `NativeAdreno418` |
| `ShengGpuSmmu` (Arm SMMU-500, 4 KiB, context banks) | MSM8992 GPU MMU: LPAE-style context banks, 40-bit IOVA — `NativeAdreno418`'s SmmuContext/LpaeCore/SmmuRoutes | Exists, host-tested; to be shaped into a board kit like `Sm8550Platform` |
| Two rings + preemption (mode 2, GMEM save, executed-table snapshot) | A4xx: single ring, no preemption — adopt `NativeAdrenoRing`/`NativeAdrenoSubmit` with `gpu-preempt=0` (one ring, the supported mode) | Adaptation, not port |
| GMEM = on-chip GMU-managed memory | GMEM = OCMEM 0xfdd00000, 16×64 KiB macros, graphics partition — power via pmco RPM votes (measured, boots 5–10) | Board kit work |
| Turnip (a6xx/a7xx Mesa) + metal2vulkan | **Turnip has no a4xx backend.** The Metal runtime path needs a Turnip/freedreno a4xx KMD — a separate, later project. Until then the kernel driver is exercised with bounded workloads (submit/fence/present), like the reference's own hardware checks | Open |
| `GpuPowerBoard`/`ShengGmuVotes` board policy | The measured MSM8992 rails: graphics rail = FTS2.5 USID 3 @ 0x1a00 (980 mV), CX/GX GDSC parents, clk2 gfx3d 300 MHz, OCMEM pmco 0–3 | Measured, in-tree |

## Order of work (per UniXNU `docs/porting/gpu.md`)

1. Platform DMA and display presentation — already working on this phone
   (display/MDSS, touch, storage are proven by earlier boots).
2. Board kit for MSM8992: the power layer (rail/GDSC/OCMEM/clock votes) behind
   the Adreno740 power-up interface, the SMMU context kit, firmware inputs with
   pinned SHA-256 provenance in `proprietary-files.txt`.
3. CP initialization, ring progress and fence completion with bounded work
   (the reference's own hardware checks), then a known image.
4. Metal staging only after Turnip gains an a4xx KMD — deferred.

## Why the repository is `UniXNU-suzuran` again

Every kernel build made after the repository rename to
`UniXNU-lumia950-talkman` hung at boot (IONVRAMCHRPHandler, ~46 s, reproducible
across four builds with three different source states — including one with the
GPU driver sources fully reverted). The one layout difference was the runner
checkout path baked into every `__FILE_NAME__` string (`+18` characters per
path, ~4 KB of shifted `__cstring`); builds made before the rename booted to
SpringBoard every time, including the identical-source re-run after the rename
back. Renaming restored the compiled path layout of the booting builds. The
talkman branding lives on in the workflow name, README and board docs; only the
slug is back to the booting form.
