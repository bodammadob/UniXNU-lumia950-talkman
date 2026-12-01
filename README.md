# UniXNU — Lumia 950 (talkman)

iOS 16.7.16 on the **Microsoft Lumia 950** (MSM8992 / Snapdragon 808, codename *talkman*), running on
[UniXNU](https://github.com/UniXNU/UniXNU): Apple's open-source XNU kernel built for this phone, an
unmodified iPhone 8 userland, and drivers for the phone's hardware.

**This repository's work is the Lumia 950 (talkman) port.** The work happens on the **`talkman` branch**;
`board.toml` is the talkman board description, `docs/talkman-port.md` is the boot-by-boot port journal,
and the releases (`2026.11.30-talkman.N`) are built from this branch.

## State

- ✅ **Boots iOS 16.7.16**: Windows Boot Manager → BootShim → UEFI → the UniXNU menu → XNU → lock screen.
- ✅ Storage (`NativeSdhci`), touch, battery, CPU clocks (`NativeCpuClock`, the A57 raised to 960 MHz) —
  the LineageOS install stays on the phone as the recovery and staging system (`installer/install.py`
  stages and re-arms boots from Android).
- 🟡 **GPU bring-up (`NativeAdreno418`, Adreno 418)**: the graphics rail is raised and ready over SPMI,
  the CX power domain is un-collapsed, and the driver now casts the GX domain's parent votes through the
  RPM (the `rpm_requests` SMD channel: the supply corner, the OCMEM macros, the gfx3d clock). The boot
  journal in `docs/talkman-port.md` is the record of every boot and every measurement.
- ❌ Not yet: the GPU executing commands, the compositor, radios, audio, camera.

## How to boot it

The phone keeps LineageOS (`adb root`) as the lifeline; the installer stages everything from Android:

```sh
python3 installer/install.py update --release-zip unixnu-lumia950-2026.11.30-talkman.N.zip
python3 installer/install.py boot     # one-shot: boots iOS once, Android stays the default after
```

To leave iOS, hold **power + volume-down** and pick the Android entry in the boot menu (the iOS entry
re-arms after every exit). The console log of a boot is read back from the phone's `ios` partition once
Android is up — `docs/talkman-port.md` shows the exact `dd` line.

> **What comes from Apple.** The source tree contains no Apple binaries. The kernel CI builds is made from
> Apple's open-source XNU, but it is prelinked with Apple's kernel extensions from the iOS 16.7.16
> kernelcache, so it is only kept as a short-lived Actions artifact and is not published as a release.
> The iOS userland is never distributed: it is built from Apple's IPSW on your own machine. Use this only
> on hardware you own, at your own risk: the iOS root replaces the phone's `userdata` partition.

## The port journal

`docs/talkman-port.md` is the bring-up journal: one entry per boot, with the measurements behind every
driver change — the graphics rail (FTS2.5 on SPMI USID 3), the GDSCs (`gdsc_oxili_cx` / `gdsc_oxili_gx`),
the OCMEM macros, the `rpm_requests` SMD channel (v1 word-access, cid 4, items 18/342), the RPM resources
(`smpb` s2 corner, `pmco`, `clk2`), and the SMEM/doorbell layout.

## The suzuran heritage

This repository began as [DankPeng420's](https://github.com/DankPeng420) port of the same OS to the
**Sony Xperia Z5 Compact** (*suzuran*, MSM8994), which boots to the home screen on all 8 cores with an
Adreno 430 running Mesa freedreno. That work lives on the **`suzuran` branch**; its README is kept at
`suzuran/README.md` on that branch and the Lumia 950 XL sibling board's README at
[docs/lumia950xl/README-lumia950xl.md](docs/lumia950xl/README-lumia950xl.md).

## Building

Everything builds on GitHub Actions ([.github/workflows/build.yml](.github/workflows/build.yml)); no Mac
is needed. `workflow_dispatch` with `target=kernel` (or a push to `talkman`) runs:

- `validate`, `efi-preflight`, `gicv2-emulation` (Linux): the board's checks;
- `kernel` (macOS): XNU + the board's drivers + the prelinked 16.7.16 kernelcache (`lumia950-kernel`
  artifact); the build log goes to a `ci-results-<run>` branch.

Board values for the phone live in `board.toml` and `drivers/NativeAdreno418/`; everything the phone must
answer for is measured and written down rather than guessed.

## Credits

- **[UniXNU](https://github.com/UniXNU/UniXNU)**: XNU for non-Apple ARM64 boards and most of the build machinery.
- **[shrimpapplepro/UniXNU-lumia950xl](https://github.com/shrimpapplepro/UniXNU-lumia950xl)** and the
  boards before it ([TwisstedToast](https://github.com/TwisstedToast/UniXNU-lumia950),
  [ManGuy-Legend](https://github.com/ManGuy-Legend/UniXNU-lumia950)): the MSM8994 drivers this port runs
  on, and their credits (ios-sweet, HackiOS, LineageOS, …).
- **[LineageOS](https://lineageos.org)**'s msm8992 kernel sources: the kgsl/gdsc/RPM/OCMEM reference code
  the bring-up is cross-checked against.
- **[HackiOS](https://github.com/oosexgang/hackios-xnu-kernel)**: the kernel patches, and the Mesa-on-Darwin
  route (hakios-drm, freedreno patches) used for the GPU on the Z5 Compact.
- **[Mesa](https://mesa3d.org)** (freedreno, ir3, OSMesa) and **Linux**'s msm/kgsl drivers: how the
  Adreno 4xx works. **linux-firmware**: the a420 microcode.
- **Sony's** open-source kitakami kernel and device trees: the Z5 Compact's register values.
- **Apple**: [XNU](https://github.com/apple-oss-distributions/xnu) (APSL 2.0).

Port work on the Z5 Compact by [@DankPeng420](https://github.com/DankPeng420); the Lumia 950 (talkman)
port builds on it here.

## Licence

New code follows UniXNU's licence (BSD-2-Clause-Patent, see the SPDX headers). Files from HakiOS keep
their MIT licence, the a420 microcode its Qualcomm licence
([drivers/NativeAdreno418/LICENSE.qcom](drivers/NativeAdreno418/LICENSE.qcom)), Apple sources the
APSL 2.0, and everything inherited from the Lumia board its own terms.
