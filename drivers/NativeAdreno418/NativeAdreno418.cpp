// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// NativeAdreno418: the Lumia 950 (MSM8992) GPU driver, bring-up rung 1.
//
// The SoC's GPU is an Adreno 418, an a4xx part: no GMU, a 4 KiB IOMMU, the
// a4xx command processor and IR3 shaders. This driver does the one thing that
// can be done honestly before any of that: it maps the register window, asks
// the clock controller whether the firmware left the graphics power domains on,
// and only then reads the revision registers. A collapsed domain is not read at
// all, because an AHB access to a powered-down block is how a bring-up hangs the
// interconnect instead of reporting a failure.
//
// It publishes no GPU service. Nothing that looks for a Metal device may find
// this one: a client that binds a half driver is worse than a client that finds
// none and renders on the CPU.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/libkern.h>
#include <kern/thread.h>

#include "NativeAdreno418.h"
#include "AdrenoCore.h"
#include "BoardConstants.h"
#include "A420Firmware.h"

using namespace adreno;

OSDefineMetaClassAndStructors(NativeAdreno418, IOService)

// Published for the bring-up log and the kernel symbol table, as NativeSdhci
// does: a boot with no serial console still shows how far the GPU got.
extern "C" {
volatile uint32_t native_adreno418_stage        = 0;   // last completed rung
volatile uint32_t native_adreno418_chipid       = 0;   // as the device tree states it
volatile uint32_t native_adreno418_gdscr_gx     = 0;
volatile uint32_t native_adreno418_gdscr_cx     = 0;
volatile uint32_t native_adreno418_hw_version   = 0;
volatile uint32_t native_adreno418_window_alive = 0;   // the window answered a read
volatile uint32_t native_adreno418_power_polls   = 0;   // reads spent waiting on a GDSC
volatile uint32_t native_adreno418_rail_vset    = 0;   // the graphics rail's set point, 5 mV units
volatile uint32_t native_adreno418_rb_base      = 0;   // the ring's physical address
volatile uint32_t native_adreno418_selftest     = 0;   // 1: the CP wrote both marker words
volatile uint32_t native_adreno418_rpm          = 0;   // 1: rpm_requests open and the votes held
}

namespace {

// NativeTouch's SPMI channel serves the PMIC slaves (NativeBattery uses it for
// the PMI8994 charger, NativeCpuClock for the cluster rails). Both entry points
// are weak: when NativeTouch is not linked the rung reports what is missing
// instead of calling through a null pointer.
extern "C" bool native_spmi_read(uint8_t slave, uint16_t address, uint8_t *value) __attribute__((weak));
extern "C" bool native_spmi_write(uint8_t slave, uint16_t address, uint8_t value) __attribute__((weak));

static const char *gLastCheckpoint = "none";
static uint32_t gCheckpointCount = 0;

void checkpoint(const char *what)
{
 IOLog("NativeAdreno418: %s\n", what);
 gLastCheckpoint = what;
 if (gCheckpointCount < 8) { ++gCheckpointCount; }
 IOSleep(2500); // the console ring reaches the eMMC about once a second; a bus hang would hide this line
}

// The console drain wedged around 46 s on every recent boot, so everything the
// bring-up logs after that never reaches the medium. The panic path writes
// straight through (bypassing the wedged drain) and its text is the verdict
// this port needs: how far the bring-up got and what the power state says.
// Disabled explicitly with gpupanic=0 once the console log is fixed.
static void gpuVerdictPanic(const char *outcome)
{
 uint32_t gpupanic = 1;
 PE_parse_boot_argn("gpupanic", &gpupanic, sizeof gpupanic);
 if (!gpupanic) { return; }
 panic("NativeAdreno418 verdict: %s | last checkpoint: %s | rpm=%u gx=%08x cx=%08x "
       "polls=%u checkpoints=%u", outcome, gLastCheckpoint, native_adreno418_rpm,
       native_adreno418_gdscr_gx, native_adreno418_gdscr_cx,
       native_adreno418_power_polls, gCheckpointCount);
}

const char *hardwareResultName(HardwareResult result)
{
    switch (result) {
    case HardwareResult::Ok: return "Ok";
    case HardwareResult::Invalid: return "Invalid";
    case HardwareResult::Unqualified: return "Unqualified";
    case HardwareResult::NotReady: return "NotReady";
    case HardwareResult::IoError: return "IoError";
    case HardwareResult::TimedOut: return "TimedOut";
    case HardwareResult::Mismatch: return "Mismatch";
    }
    return "?";
}

} // namespace

// ---------------------------------------------------------------------------
// Windows
// ---------------------------------------------------------------------------

bool NativeAdreno418::mapWindows(IOService *provider)
{
    // IOPlatformDevice publishes the ADT node's reg entries as device memory in
    // order: 0 is the KGSL window, 1 the MMSS clock controller holding the GDSCs.
    gpuMap  = provider->mapDeviceMemoryWithIndex(0, 0);
    mmssMap = provider->mapDeviceMemoryWithIndex(1, 0);
    if (!gpuMap || !mmssMap) {
        IOLog("NativeAdreno418: provider has no reg windows (kgsl %p mmss %p); "
              "the ADT node needs both\n", gpuMap, mmssMap);
        return false;
    }
    if (gpuMap->getLength() < lumia950::kGpuSize) {
        IOLog("NativeAdreno418: KGSL window is %llu bytes, expected at least 0x%x\n",
              static_cast<unsigned long long>(gpuMap->getLength()), lumia950::kGpuSize);
        return false;
    }
    if (mmssMap->getLength() < lumia950::kMmssSize) {
        IOLog("NativeAdreno418: MMSS window is %llu bytes, expected at least 0x%x\n",
              static_cast<unsigned long long>(mmssMap->getLength()), lumia950::kMmssSize);
        return false;
    }

    gpu  = reinterpret_cast<volatile uint8_t *>(gpuMap->getVirtualAddress());
    mmss = reinterpret_cast<volatile uint8_t *>(mmssMap->getVirtualAddress());
    if (!gpu || !mmss) {
        IOLog("NativeAdreno418: window mapping returned no virtual address\n");
        return false;
    }
    return true;
}

uint32_t NativeAdreno418::readMmss(uint32_t offset) const
{
    if (!mmss) { return 0; }
    if ((offset & 3) || offset > lumia950::kMmssSize - 4) { return 0xffffffffu; }
    asm volatile("dsb sy" ::: "memory");
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(mmss + offset);
    asm volatile("dsb sy" ::: "memory");
    return value;
}

uint32_t NativeAdreno418::readGpu(uint32_t dwordIndex) const
{
    if (!gpu) { return 0xffffffffu; }
    if (dwordIndex >= lumia950::kGpuSize / 4) { return 0xffffffffu; }
    asm volatile("dsb sy" ::: "memory");
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(gpu + byteOffset(dwordIndex));
    asm volatile("dsb sy" ::: "memory");
    return value;
}

// ---------------------------------------------------------------------------
// Rung 1: identity
// ---------------------------------------------------------------------------

bool NativeAdreno418::snapshotRead(void *context, RegisterSpace space, u32 offset, u32 *value)
{
    if (!context || !value || (offset & 3)) { return false; }
    NativeAdreno418 *driver = static_cast<NativeAdreno418 *>(context);
    if (space == RegisterSpace::Mmss && offset <= lumia950::kMmssSize - 4) {
        *value = driver->readMmss(offset);
        return true;
    }
    if (space == RegisterSpace::Gpu && offset <= lumia950::kGpuSize - 4) {
        *value = driver->readGpu(offset / 4);
        return true;
    }
    return false;
}

bool NativeAdreno418::identify()
{
    const RegisterIo io = {this, snapshotRead, nullptr, nullptr, nullptr};
    GpuSnapshot snapshot = {};
    const ProbeResult result = readSnapshot(io, &snapshot);
    gdscrGx = snapshot.power.gx;
    gdscrCx = snapshot.power.cx;
    native_adreno418_gdscr_gx = gdscrGx;
    native_adreno418_gdscr_cx = gdscrCx;

    IOLog("NativeAdreno418: %s; GX 0x%08x CX 0x%08x clocks core/AHB/timer "
          "0x%08x/0x%08x/0x%08x\n", probeResultName(result),
          gdscrGx, gdscrCx, snapshot.power.coreClock, snapshot.power.ahbClock,
          snapshot.power.timerClock);
    if (result != ProbeResult::Ready) { return false; }
    const uint32_t hwVersion = snapshot.version;
    const uint32_t hwConfiguration = snapshot.configuration;
    const uint32_t status = snapshot.status;
    native_adreno418_hw_version = hwVersion;

    if (classifyWindowRead(hwVersion) == WindowAnswer::NoResponse) {
        IOLog("NativeAdreno418: KGSL window answered 0xffffffff, so nothing is backing "
              "the address the ADT gives; check it against the firmware before blaming "
              "the driver\n");
        return false;
    }
    native_adreno418_window_alive = 1;

    const ChipIdentity expected = decodeChipId(lumia950::kChipId);
    native_adreno418_chipid = lumia950::kChipId;
    IOLog("NativeAdreno418: device tree chipid 0x%08x is generation %u, %u.%u.%u; "
          "RBBM_HW_VERSION 0x%08x, RBBM_HW_CONFIGURATION 0x%08x, RBBM_STATUS 0x%08x\n",
          lumia950::kChipId, expected.generation, expected.major, expected.minor,
          expected.patch, hwVersion, hwConfiguration, status);

    if (!isA4xx(expected)) {
        IOLog("NativeAdreno418: generation %u is not a4xx; this driver's registers and "
              "command stream are a4xx only, so it stops here\n", expected.generation);
        return false;
    }
    if (!plausibleVersion(hwVersion)) {
        // Worth saying out loud: this read proves the window is backed, not which
        // revision answered. The revision table is a hardware-documentation
        // question, not something to infer from a value that looks wrong.
        IOLog("NativeAdreno418: the version read proves the window is backed; it is not "
              "the revision this driver expects, and no revision is claimed from it\n");
    }

    const uint32_t rbBase  = snapshot.ringBase;
    const uint32_t rbCntl  = snapshot.ringControl;
    const uint32_t rbRptr  = snapshot.readPointer;
    const uint32_t rbWptr  = snapshot.writePointer;
    const uint32_t meCntl  = snapshot.meControl;
    IOLog("NativeAdreno418: CP left by the firmware: RB_BASE 0x%08x RB_CNTL 0x%08x "
          "RB_RPTR 0x%08x RB_WPTR 0x%08x ME_CNTL 0x%08x\n",
          rbBase, rbCntl, rbRptr, rbWptr, meCntl);

    native_adreno418_stage = static_cast<uint32_t>(Rung::Identity);
    return true;
}

// ---------------------------------------------------------------------------
// Register writes (rungs 2-4). The reads keep the rung-1 checks; the writes
// are the first this driver makes, and each one is followed by a read-back in
// the code that uses it.
// ---------------------------------------------------------------------------

void NativeAdreno418::writeMmss(uint32_t byteOffset, uint32_t value)
{
    if (!mmss) { return; }
    if ((byteOffset & 3) || byteOffset > lumia950::kMmssSize - 4) { return; }
    asm volatile("dsb sy" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(mmss + byteOffset) = value;
    asm volatile("dsb sy" ::: "memory");
}

void NativeAdreno418::writeGpu(uint32_t dwordIndex, uint32_t value)
{
    if (!gpu) { return; }
    if (dwordIndex >= lumia950::kGpuSize / 4) { return; }
    asm volatile("dsb sy" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(gpu + byteOffset(dwordIndex)) = value;
    asm volatile("dsb sy" ::: "memory");
}

bool NativeAdreno418::snapshotWrite(void *context, RegisterSpace space, u32 offset, u32 value)
{
    if (!context || (offset & 3)) { return false; }
    NativeAdreno418 *driver = static_cast<NativeAdreno418 *>(context);
    if (space == RegisterSpace::Mmss && offset <= lumia950::kMmssSize - 4) {
        driver->writeMmss(offset, value);
        return true;
    }
    if (space == RegisterSpace::Gpu && offset <= lumia950::kGpuSize - 4) {
        driver->writeGpu(offset / 4, value);
        return true;
    }
    return false;
}

void NativeAdreno418::snapshotBarrier(void *context)
{
    asm volatile("dsb sy" ::: "memory");
}

void NativeAdreno418::snapshotDelayUs(void *context, u32 microseconds)
{
    IODelay(microseconds);
}

RegisterIo NativeAdreno418::io()
{
    return RegisterIo{this, snapshotRead, snapshotWrite, snapshotBarrier, snapshotDelayUs};
}

// ---------------------------------------------------------------------------
// Rung 2: cold power.
//
// The boot log of the first iOS boots is the evidence this rung answers to:
// GDSCR_CX and GDSCR_GX read 0x00282001 (bit 31 clear: both OxiLi domains
// collapsed) and all three branch clocks are halted, while NativeAdreno430's
// boot on the Z5C found its GPU already powered. On the Lumia chain nothing
// powers the GPU, so this driver does what the SoC's own drivers do, in the
// SoC's own order (msm-3.10: the rail, then the GDSCs, then the clocks):
//
//   1. the graphics rail pmi8994_s2_floor_corner, over SPMI like the cluster
//      rails NativeCpuClock raises;
//   2. gdsc_oxili_cx then gdsc_oxili_gx (gdsc.c: clear SW_COLLAPSE, poll PWR_ON);
//   3. the gfx3d, oxilicx_ahb and rbbmtimer branch clocks (their CBCRs' enable
//      bit, then poll the CLK_OFF bit away).
// ---------------------------------------------------------------------------

bool NativeAdreno418::railUp()
{
    if (!native_spmi_read || !native_spmi_write) {
        IOLog("NativeAdreno418: no SPMI channel (NativeTouch not linked), the graphics "
              "rail is not touched\n");
        return false;
    }
    // Both FTS2.5 blocks on USID 3 (see kGfxRailBases in the header): the GX
    // parent is one of them and the assignment is not measured yet. Raising
    // the wrong one is what boot 5 proved: the CX domain powered and the GX
    // domain's PWR_ON never set.
    bool allRaised = true;
    for (uint32_t which = 0; which < lumia950::kGfxRailBaseCount; ++which) {
        if (!raiseRail(lumia950::kGfxRailSid, lumia950::kGfxRailBases[which])) { allRaised = false; }
    }
    return allRaised;
}

bool NativeAdreno418::raiseRail(uint8_t sid, uint16_t base)
{
    uint8_t type = 0, subtype = 0, status = 0, range = 0, vset = 0, enable = 0;
    if (!native_spmi_read(sid, base + lumia950::kGfxRailType, &type) ||
        !native_spmi_read(sid, base + lumia950::kGfxRailSubtype, &subtype) ||
        !native_spmi_read(sid, base + lumia950::kGfxRailStatus, &status) ||
        !native_spmi_read(sid, base + lumia950::kGfxRailRange, &range) ||
        !native_spmi_read(sid, base + lumia950::kGfxRailVset, &vset) ||
        !native_spmi_read(sid, base + lumia950::kGfxRailEnable, &enable)) {
        IOLog("NativeAdreno418: the graphics rail registers did not read (SID %u base 0x%04x)\n",
              sid, base);
        return false;
    }
    // NativeCpuClock's FTS mapping: steps of 5 mV (range 0) or 10 mV (range 1)
    // from 80 or 160 mV, subtype 0x09.
    const uint32_t step = (range & 1) ? 10 : 5;
    const uint32_t floorMv = subtype == 0x09 ? ((range & 1) ? 160 : 80) : 0;
    native_adreno418_rail_vset = vset;
    IOLog("NativeAdreno418: graphics rail (SID %u base 0x%04x): type 0x%02x/0x%02x status 0x%02x "
          "range %u vset %u (%u mV) enable 0x%02x\n", sid, base,
          type, subtype, status, range, vset, floorMv + step * vset, enable);
    // The rail identity is the phone's to prove: NativeCpuClock refuses an FTS
    // block whose type does not match the rail it expects, and so does this
    // driver. The type/subtype pair is what the same FTS2.5 scheme reads on the
    // cluster rails and on the two USID 3 blocks the handset probe measured; a
    // mismatch here means the base address or the slave id is wrong, and a
    // wrong rail writes are refused.
    if (type != 0x1c || subtype != 0x09) {
        IOLog("NativeAdreno418: not the FTS type the cluster rails read (0x1c/0x09); "
              "rail writes refused\n");
        return false;
    }
    if (floorMv + step * vset < 80u + 5u * lumia950::kGfxRailVsetValue) {
        uint8_t now = 0;
        if (!native_spmi_write(sid, base + lumia950::kGfxRailVset, lumia950::kGfxRailVsetValue) ||
            (IODelay(1000), !native_spmi_read(sid, base + lumia950::kGfxRailVset, &now)) ||
            now != lumia950::kGfxRailVsetValue) {
            IOLog("NativeAdreno418: the graphics rail did not take %u mV (reads 0x%02x)\n",
                  80u + 5u * lumia950::kGfxRailVsetValue, now);
            return false;
        }
        vset = now;
        native_adreno418_rail_vset = now;
        IOLog("NativeAdreno418: graphics rail raised to %u mV\n", 80u + 5u * now);
    } else {
        IOLog("NativeAdreno418: graphics rail already at %u mV or above\n", floorMv + step * vset);
    }
    // Boot 6 raised the set point and still saw the GX domain refuse: the rail
    // was never switched on. The FTS enable register is +0x46, bit 7 — the
    // handset probe watched the same bit go 0 -> 0x80 when Android powered the
    // rail, and the status register's ready bit (bit 0) follows it.
    if (!(enable & 0x80)) {
        uint8_t enabled = 0;
        if (!native_spmi_write(sid, base + lumia950::kGfxRailEnable, uint8_t(enable | 0x80)) ||
            (IODelay(1000), !native_spmi_read(sid, base + lumia950::kGfxRailEnable, &enabled)) ||
            !(enabled & 0x80)) {
            IOLog("NativeAdreno418: the graphics rail did not enable (reads 0x%02x)\n", enabled);
            return false;
        }
        IOLog("NativeAdreno418: graphics rail enabled\n");
    }
    status = 0;
    for (uint32_t polls = 0; polls < 2000; ++polls) {
        if (!native_spmi_read(sid, base + lumia950::kGfxRailStatus, &status)) { return false; }
        if (status & 1) {
            IOLog("NativeAdreno418: graphics rail ready (status 0x%02x)\n", status);
            return true;
        }
        IODelay(100);
    }
    IOLog("NativeAdreno418: graphics rail never became ready (status reads 0x%02x)\n", status);
    return false;
}

// The GX domain's parents are RPM resources the rail alone cannot cover: the
// supply corner (smpb2 s2), the OCMEM-GFX macros (pmco) and the gfx3d RPM
// clock (clk2). Boots 5-7 proved the rail-ready state is not enough for the GX
// domain's PWR_ON. A failed link or vote is logged, not fatal: the GDSC poll
// below is the verdict the boot log will carry either way.
bool NativeAdreno418::rpmPower()
{
    if (rpm_.memory.state != rpm::MemoryState::Empty) {
        IOLog("NativeAdreno418: the RPM link is already bound (%s)\n",
              wire::state(rpm_));
    }
    if (!wire::bind(rpm_)) {
        IOLog("NativeAdreno418: the RPM link failed; GX will answer for itself\n");
        return false;
    }
    const bool held = wire::powerVotes(rpm_);
    native_adreno418_rpm = held ? 1 : 0;
    return held;
}

bool NativeAdreno418::gdscOn(uint32_t byteOffset, const char *name)
{
    const uint32_t before = readMmss(byteOffset);
    if ((before & 3) == 3) {
        IOLog("NativeAdreno418: %s under hardware control (0x%08x), refused\n", name, before);
        return false;
    }
    if (before & (1u << 31)) {
        IOLog("NativeAdreno418: %s already powered (0x%08x)\n", name, before);
        return true;
    }
    writeMmss(byteOffset, gdscrEnableValue(before));
    for (uint32_t polls = 0; polls < 100000; ++polls) {
        const uint32_t now = readMmss(byteOffset);
        ++native_adreno418_power_polls;
        if (now & (1u << 31)) {
            IOLog("NativeAdreno418: %s powered (0x%08x -> 0x%08x, %u polls)\n", name, before, now, polls);
            return true;
        }
        IODelay(5);
    }
    IOLog("NativeAdreno418: %s did not power (0x%08x -> 0x%08x); its parent rail may be "
          "off or collapsed\n", name, before, readMmss(byteOffset));
    return false;
}

bool NativeAdreno418::branchOn(uint32_t byteOffset, const char *name)
{
    const uint32_t before = readMmss(byteOffset);
    if (before == 0xffffffffu) {
        IOLog("NativeAdreno418: %s CBCR did not read\n", name);
        return false;
    }
    if (!(before & (1u << 31))) {
        IOLog("NativeAdreno418: %s already running (0x%08x)\n", name, before);
        return true;
    }
    writeMmss(byteOffset, before | kBranchEnable);
    for (uint32_t polls = 0; polls < 100000; ++polls) {
        const uint32_t now = readMmss(byteOffset);
        if (!(now & (1u << 31))) {
            IOLog("NativeAdreno418: %s running (0x%08x -> 0x%08x, %u polls)\n", name, before, now, polls);
            return true;
        }
        IODelay(5);
    }
    IOLog("NativeAdreno418: %s stayed halted (0x%08x); its parent clock may be off\n", name, readMmss(byteOffset));
    return false;
}

bool NativeAdreno418::powerCold()
{
    checkpoint("rung 2: reading the OxiLi power domains before touching them");
    PowerSnapshot power = {};
    const ProbeResult result = readPower(io(), &power);
    IOLog("NativeAdreno418: %s; GX 0x%08x CX 0x%08x clocks core/AHB/timer "
          "0x%08x/0x%08x/0x%08x\n", probeResultName(result), power.gx, power.cx,
          power.coreClock, power.ahbClock, power.timerClock);
    if (result == ProbeResult::Ready) {
        IOLog("NativeAdreno418: the domains are already on; nothing to vote\n");
        return true;
    }
    if (result == ProbeResult::IoError || result == ProbeResult::NoResponse) {
        IOLog("NativeAdreno418: the MMSS window does not answer; no power rung can run\n");
        return false;
    }
    if (!railUp()) { return false; }
    checkpoint("rung 2: binding the RPM channel and casting the graphics votes");
    rpmPower();
    checkpoint("rung 2: un-collapsing the CX domain");
    if (!gdscOn(lumia950::kGdscrCxOffset, "gdsc_oxili_cx")) { return false; }
    checkpoint("rung 2: un-collapsing the GX domain");
    if (!gdscOn(lumia950::kGdscrGxOffset, "gdsc_oxili_gx")) { return false; }
    checkpoint("rung 2: enabling the branch clocks");
    if (!branchOn(kAhbClockOffset, "oxilicx_ahb")) { return false; }
    if (!branchOn(kCoreClockOffset, "oxili_gfx3d")) { return false; }
    if (!branchOn(kTimerClockOffset, "rbbmtimer")) { return false; }
    checkpoint("rung 2: reading the revision registers again");
    return identify();
}

// ---------------------------------------------------------------------------
// Rung 4: the command hardware, the ring, the microcode and the self-test.
// A418Init's initializeCommandHardware does the register program (halt ME,
// SP/TP power, VBIF/RBBM/UCHE/protection settings, each verified); the ring is
// the Z5C driver's: a contiguous write-combined buffer below 4 GiB, the a420
// PM4/PFP microcode (the verified selection for the 418), CP_ME_CNTL cleared,
// then CP_ME_INIT and two CP_MEM_WRITE markers into a store page. The store
// words are the proof the CP executes commands.
// ---------------------------------------------------------------------------

bool NativeAdreno418::commandHardware()
{
    hardware_ = {};
    const HardwareContract contract = {lumia950::kChipId, true, true};
    const HardwareResult result = initializeCommandHardware(hardware_, io(), contract, 20000);
    IOLog("NativeAdreno418: initializeCommandHardware: %s (index 0x%x value 0x%08x polls %u "
          "version 0x%08x)\n", hardwareResultName(result), hardware_.lastIndex,
          hardware_.lastValue, hardware_.polls, hardware_.version);
    return result == HardwareResult::Ok;
}

bool NativeAdreno418::ringAndMicrocode()
{
    ringMemory_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache,
        lumia950::kCpRingBytes + 0x1000, 0xfffff000ULL);
    if (!ringMemory_) {
        IOLog("NativeAdreno418: no memory for the ring\n");
        return false;
    }
    IOByteCount length = 0;
    const uint64_t phys = ringMemory_->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    ring_ = static_cast<volatile uint32_t *>(ringMemory_->getBytesNoCopy());
    if (!ring_ || !phys || length < lumia950::kCpRingBytes + 0x1000 || (phys >> 32)) {
        IOLog("NativeAdreno418: ring memory unusable (phys 0x%llx, %llu contiguous bytes)\n",
              static_cast<unsigned long long>(phys), static_cast<unsigned long long>(length));
        ringMemory_->release();
        ringMemory_ = nullptr;
        return false;
    }
    store_ = ring_ + lumia950::kCpRingDwords;
    ringPhys_ = static_cast<uint32_t>(phys);
    storePhys_ = ringPhys_ + lumia950::kCpRingBytes;
    for (uint32_t i = 0; i < lumia950::kCpRingDwords + 1024; ++i) { ring_[i] = 0; }
    native_adreno418_rb_base = ringPhys_;

    const u32 rbCntl = pm4::ringControl(lumia950::kCpRingBytes);
    if (!rbCntl || !pm4::ringBaseUsable(ringPhys_, lumia950::kCpRingBytes)) {
        IOLog("NativeAdreno418: ring plan refused (cntl 0x%08x phys 0x%08x)\n", rbCntl, ringPhys_);
        return false;
    }
    writeGpu(lumia950::kRegCpRbCntl, rbCntl);
    writeGpu(lumia950::kRegCpRbBase, ringPhys_);

    // Microcode, exactly as a4xx_gpu.c: PM4 into CP_ME_RAM, PFP into
    // CP_PFP_UCODE, then CP_ME_CNTL = 0 starts both.
    pm4::UcodePlan pm4Plan = {}, pfpPlan = {};
    if (!pm4::planUcodeLoad(kA420Pm4, sizeof kA420Pm4 / 4, pm4::CpUcode::Pm4, &pm4Plan) ||
        !pm4::planUcodeLoad(kA420Pfp, sizeof kA420Pfp / 4, pm4::CpUcode::Pfp, &pfpPlan)) {
        IOLog("NativeAdreno418: the microcode plan was refused\n");
        return false;
    }
    writeGpu(pm4Plan.addressIndex, 0);
    for (u32 i = 0; i < pm4Plan.dataWords; ++i) { writeGpu(pm4Plan.dataIndex, pm4Plan.data[i]); }
    writeGpu(pfpPlan.addressIndex, 0);
    for (u32 i = 0; i < pfpPlan.dataWords; ++i) { writeGpu(pfpPlan.dataIndex, pfpPlan.data[i]); }
    writeGpu(lumia950::kRegCpMeCntl, 0);
    IOLog("NativeAdreno418: microcode pm4 %u words pfp %u words loaded, CP running, ring at "
          "0x%08x\n", pm4Plan.dataWords, pfpPlan.dataWords, ringPhys_);
    return true;
}

void NativeAdreno418::selfTest()
{
    u32 packet[64] = {};
    u32 words = pm4::writeMeInit(packet, sizeof packet / 4);
    words += pm4::writeMemoryFill(packet + words, sizeof packet / 4 - words, storePhys_ + 8, 0xcafe418a, 1);
    words += pm4::writeMemoryFill(packet + words, sizeof packet / 4 - words, storePhys_ + 12, 0x12345678, 1);
    if (!words || !pm4::ringHasRoom(writePointer_, readGpu(lumia950::kRegCpRbRptr),
                                    lumia950::kCpRingDwords, words)) {
        IOLog("NativeAdreno418: the self-test packet did not fit (words %u)\n", words);
        return;
    }
    for (u32 i = 0; i < words; ++i) {
        ring_[writePointer_ & (lumia950::kCpRingDwords - 1)] = packet[i];
        writePointer_ = pm4::ringWritePointerAfter(writePointer_, 1, lumia950::kCpRingDwords);
    }
    checkpoint("CP_ME_INIT and the CP_MEM_WRITE self-test");
    writeGpu(lumia950::kRegCpRbWptr, writePointer_);

    bool drained = false;
    for (int i = 0; i < 2000 && !drained; ++i) {
        drained = readGpu(lumia950::kRegCpRbRptr) == writePointer_ && store_[3] == 0x12345678;
        if (!drained) { IOSleep(1); }
    }
    const bool pass = drained && store_[2] == 0xcafe418a;
    native_adreno418_selftest = pass ? 1 : 0;
    if (pass) { native_adreno418_stage = static_cast<uint32_t>(Rung::Ring); }
    IOLog("NativeAdreno418: ring at 0x%08x: rptr 0x%x wptr 0x%x self-test 0x%08x 0x%08x "
          "status 0x%08x: %s\n", ringPhys_, readGpu(lumia950::kRegCpRbRptr), writePointer_,
          store_[2], store_[3], readGpu(lumia950::kRegRbbmStatus),
          pass ? "PASS, the GPU executes commands" : "FAIL");
}

// ---------------------------------------------------------------------------
// The bring-up thread: each rung logs where it stands, because the console
// ring on the ios partition is the only way to read this boot.
// ---------------------------------------------------------------------------

void NativeAdreno418::bringUpThread(void *self, wait_result_t)
{
 NativeAdreno418 *driver = static_cast<NativeAdreno418 *>(self);
 IOSleep(10000); // NativeTouch and NativeSdhci probe first; their logs settle the console ring

 // Rung 2 already ran synchronously in start() (its result reached the log
 // window); this thread continues from rung 4.
 checkpoint("rung 4: the a418 register program");
    if (!driver->commandHardware()) {
        IOLog("NativeAdreno418: the register program failed; the ring is not set up\n");
        gpuVerdictPanic("the register program failed");
        driver->release();
        return;
    }
    checkpoint("rung 4: ring, microcode and CP start");
    if (!driver->ringAndMicrocode()) {
        gpuVerdictPanic("ring and microcode failed");
        driver->release();
        return;
    }
    driver->selfTest();
    gpuVerdictPanic("bring-up finished");
    driver->release();
}

// ---------------------------------------------------------------------------
// IOService
// ---------------------------------------------------------------------------

bool NativeAdreno418::start(IOService *provider)
{
    if (!IOService::start(provider)) { return false; }
    if (!mapWindows(provider)) { return false; }

    IOLog("NativeAdreno418: kgsl at %p (virtual), mmss at %p\n",
          reinterpret_cast<void *>(const_cast<uint8_t *>(gpu)),
          reinterpret_cast<void *>(const_cast<uint8_t *>(mmss)));

    uint32_t enabled = 1;
    PE_parse_boot_argn("nativegpu", &enabled, sizeof enabled);
    if (!enabled) {
        IOLog("NativeAdreno418: bring-up skipped (nativegpu=0)\n");
        return true;
    }
    // The console log dies at ~46 s (see NativeSdhci's ring note); the bring-up
    // thread's 10 s delay put every GPU line after the death window, where no
    // boot has been able to record it. Rung 2's first probe is synchronous here,
    // inside the recorded window, so its result reaches the log on every boot;
    // the rest stays on the thread.
    IOLog("NativeAdreno418: rung 2 probe, synchronous\n");
    const bool cold = powerCold();
    IOLog("NativeAdreno418: rung 2 synchronous result: %s\n", cold ? "cold power complete" : "COLD POWER FAILED");
    if (!cold) { gpuVerdictPanic("rung 2 synchronous failed"); }
    retain();
    thread_t thread = nullptr;
    if (kernel_thread_start(bringUpThread, this, &thread) != KERN_SUCCESS) {
        release();
        IOLog("NativeAdreno418: no bring-up thread\n");
        return true;
    }
    thread_deallocate(thread);
    IOLog("NativeAdreno418: bring-up thread running\n");
    return true;
}

void NativeAdreno418::stop(IOService *provider)
{
    IOService::stop(provider);
}

void NativeAdreno418::free()
{
    if (gpuMap)  { gpuMap->release();  gpuMap = nullptr;  gpu = nullptr; }
    if (mmssMap) { mmssMap->release(); mmssMap = nullptr; mmss = nullptr; }
    IOService::free();
}
