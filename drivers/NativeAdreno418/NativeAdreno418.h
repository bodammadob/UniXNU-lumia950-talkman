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

// The graphics rail as NativeCpuClock and NativeTouch see the PMIC rails: an FTS
// regulator reached over the SPMI channel. The 950's graphics supply is
// pmi8994_s2_floor_corner (msm8992.dtsi: vdd-gfx-supply), and PMI8994 is SPMI
// slave 2 (NativeBattery reads the charger from it). The FTS register block
// follows the same rail-ladder layout NativeCpuClock uses on PM8994: S2 at
// 0x1700, status +0x08, range +0x40, vset +0x41, enable +0x46, one register
// each.
namespace lumia950 {
constexpr uint8_t kGfxRailSid = 2;
constexpr uint16_t kGfxRailBase = 0x1700;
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
