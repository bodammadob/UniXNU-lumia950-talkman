#ifndef NATIVE_ADRENO418_SMD_MEMORY_H
#define NATIVE_ADRENO418_SMD_MEMORY_H

#include "SmdPipe.h"

namespace adreno {
namespace rpm {

constexpr u64 kMessageRamPhysical = 0xfc428000;
constexpr u32 kMessageRamBytes = 0x8000;
// The DDR SMEM the v1 SMD channels live in (qcom,smem@6a00000, reg "smem",
// 2 MiB, measured on the handset). The rpm_requests channel's control block
// and FIFO are items of the SMEM allocation table, not of the message RAM.
constexpr u64 kSmemPhysical = 0x6a00000;
constexpr u32 kSmemBytes = 0x200000;
constexpr u64 kRpmDoorbellPhysical = 0xf900d008;

struct MemoryRegion { u64 physical; u64 address; u32 bytes; };
struct MemoryLayout { MemoryRegion control; MemoryRegion fifo; MemoryRegion doorbell; };
struct MemoryAccess {
    void *context;
    bool (*translate)(void *, u64 address, bool writing, u64 *par);
    bool (*read32)(void *, u64 address, u32 *value);
    bool (*write32)(void *, u64 address, u32 value);
    bool (*barrier)(void *);
    void (*delayUs)(void *, u32);
    bool nonSecureEl1;
};
enum class MemoryState : u32 { Empty, Observed, Owned, Retired, Poisoned };
struct MemoryBinding {
    MemoryLayout layout;
    MemoryAccess access;
    MemoryState state;
};
struct ChannelSnapshot { u32 words[22]; };

Result observeMemory(MemoryBinding &binding, const MemoryLayout &layout,
                     const MemoryAccess &access);
Result snapshotChannel(MemoryBinding &binding, ChannelSnapshot &snapshot);
bool idleAndEmpty(const ChannelSnapshot &snapshot, u32 fifoBytes);
bool closedAndEmpty(const ChannelSnapshot &snapshot, u32 fifoBytes);
Result claimMemory(MemoryBinding &binding, bool firmwareExited, bool exclusiveOwner);
Result adoptMemory(MemoryBinding &binding);
Result retireMemory(MemoryBinding &binding, const SmdPipe &pipe);
SmdIo memoryIo(MemoryBinding &binding);

}
}

#endif
