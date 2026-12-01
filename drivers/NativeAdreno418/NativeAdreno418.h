// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_ADRENO418_H
#define NATIVE_ADRENO418_H

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include "GpuIo.h"
#include "BoardConstants.h"
#include "A418Init.h"
#include "CommandStream.h"
#include "RpmWire.h"

// The graphics rail as NativeCpuClock and NativeTouch see the PMIC rails: an FTS
// regulator reached over the SPMI channel. The 950's own device tree makes the
// OxiLi GX domain's parent the RPM resource smpb2/regulator-s2-corner (its
// stock name is pmi8994_s2_floor_corner), but on this phone that resource is
// served by the PMIC at SPMI USID 3, whose FTS2.5 blocks sit at 0x1700 and
// 0x1a00 — measured on the handset: with the screen on both read status 0x81,
// enable 0x80 at a 940 mV set point, while the USID 2 PMIC's only SMPS-family
// block (a different FTS generation at 0x1c00) never moves. USID 3 / 0x1700 is
// the graphics rail; the register block is the same FTS2.5 layout
// NativeCpuClock logs for the PM8994 cluster rails: status +0x08, range +0x40,
// vset +0x41, enable +0x46, one register each.
namespace lumia950 {
constexpr uint8_t kGfxRailSid = 3;
constexpr uint16_t kGfxRailBase = 0x1700;
// Boot 5 raised USID 3 / 0x1700 to 980 mV and CX powered but the GX domain's
// PWR_ON never set: the GX parent is the other FTS2.5 block on USID 3
// (0x1a00). In Android both blocks sit at 940 mV together when the screen is
// on, so the rail assignment between 0x1700 and 0x1a00 is not known yet; both
// are raised until the GX enable says which one is the graphics parent, then
// this bisects down to one.
constexpr uint16_t kGfxRailBases[] = {0x1700, 0x1a00};
constexpr uint32_t kGfxRailBaseCount = sizeof(kGfxRailBases) / sizeof(kGfxRailBases[0]);
// The FTS2.5 register block, one register each, as NativeCpuClock reads it on
// the PM8994 cluster rails (type 0x1c, subtype 0x09: 5 mV steps from 80 mV at
// range 0, 10 mV from 160 mV at range 1).
constexpr uint16_t kGfxRailType = 0x04, kGfxRailSubtype = 0x05;
constexpr uint16_t kGfxRailStatus = 0x08, kGfxRailRange = 0x40;
constexpr uint16_t kGfxRailVset = 0x41, kGfxRailEnable = 0x46;
// kFixedGpuMicrovolts as the rail register wants it: (mV - 80) / 5, the range-0
// mapping NativeCpuClock logs for the same FTS scheme.
constexpr uint8_t kGfxRailVsetValue = static_cast<uint8_t>((kFixedGpuMicrovolts / 1000 - 80) / 5);
} // namespace lumia950

// The Adreno 418 that MSM8992 carries is an a4xx part. Upstream's NativeAdreno
// drives a6xx/a7xx silicon through a GMU, a shared SMMU and a different command
// stream; none of that is a4xx, so this driver has its own class name instead of
// pretending to be a variant of the one it is not.
class NativeAdreno418 : public IOService {
    OSDeclareDefaultStructors(NativeAdreno418)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

private:
    // The ADT node's two windows: 0 is KGSL, 1 is the MMSS clock controller the
    // power domains report through.
    bool mapWindows(IOService *provider);

    uint32_t readMmss(uint32_t byteOffset) const;
    uint32_t readGpu(uint32_t dwordIndex) const;

    // Rung 1: prove the domains are on before touching the block, then read the
    // revision registers. Returns false when the driver must not go further.
    // After rung 2 the same read is the pass mark: it only succeeds once the
    // revision registers answer.
    bool identify();
    static bool snapshotRead(void *, adreno::RegisterSpace, adreno::u32, adreno::u32 *);

    IOMemoryMap        *gpuMap  = nullptr;
    IOMemoryMap        *mmssMap = nullptr;
    volatile uint8_t   *gpu    = nullptr;
    volatile uint8_t   *mmss   = nullptr;

    // The two GDSCR values as last read, kept for a later rung that has to wait
    // on them; rung 1 only logs them.
    uint32_t gdscrGx = 0;
    uint32_t gdscrCx = 0;

    // --- rungs 2-4: cold power, the command hardware, the ring ---

    void writeMmss(uint32_t byteOffset, uint32_t value);
    void writeGpu(uint32_t dwordIndex, uint32_t value);
    static bool snapshotWrite(void *context, adreno::RegisterSpace space, adreno::u32 offset,
                              adreno::u32 value);
    static void snapshotBarrier(void *context);
    static void snapshotDelayUs(void *context, adreno::u32 microseconds);
    adreno::RegisterIo io();

    // Rung 2: raise the graphics rail over SPMI, un-collapse CX then GX, and
    // un-halt the three branch clocks. Every step reads back what it wrote.
    bool powerCold();
    bool gdscOn(uint32_t byteOffset, const char *name);
    bool branchOn(uint32_t byteOffset, const char *name);
    bool railUp();
    bool raiseRail(uint8_t sid, uint16_t base);
    bool rpmPower();

    adreno::wire::RpmLink rpm_ = {};

    // Rung 4: the a418 register program, then the ring, microcode and the
    // CP_MEM_WRITE self-test the Z5C driver uses as its proof.
    bool commandHardware();
    bool ringAndMicrocode();
    void selfTest();

    static void bringUpThread(void *self, wait_result_t);

    adreno::CommandHardware hardware_ = {};
    IOBufferMemoryDescriptor *ringMemory_ = nullptr;
    volatile uint32_t *ring_ = nullptr;      // the CP ring, write combined
    volatile uint32_t *store_ = nullptr;     // the store page after it
    uint32_t ringPhys_ = 0, storePhys_ = 0;
    uint32_t writePointer_ = 0;
};

#endif // NATIVE_ADRENO418_H
