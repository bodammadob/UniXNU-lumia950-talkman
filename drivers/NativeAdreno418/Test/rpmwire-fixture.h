// Shared fixture for the RpmWire host tests: a synthetic SMEM shaped like the
// Lumia 950's measured layout (boots 8-10 + the Android-side debugfs dumps),
// mapped through the IOKit stubs in Test/stubs.
#pragma once
#include "../RpmWire.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace adreno;

// The fixture layout mirrors the handset: item 13 (the alloc table, 64 x 32)
// sits in the DDR SMEM's dynamic area; the channel items sit in the aux
// region, so their TOC entries carry the aux base shifted right by two in the
// reserved field.
constexpr unsigned long long kAuxBase = 0xfc428000ull;
constexpr u32 kAuxReserved = static_cast<u32>(kAuxBase >> 2);
constexpr unsigned kChannelControlItem = 18;
constexpr unsigned kChannelFifoItem = 342;

struct TocEntry { u32 allocated, offset, size, reserved; };
struct AllocEntry { char name[20]; u32 cid, type, refCount; };

inline void writeHeader(u8 *smem)
{
    // heap_info at 0xc0: initialized = 1, free offset, remaining.
    u32 *heap = reinterpret_cast<u32 *>(smem + 0xc0);
    heap[0] = 1;
    heap[1] = 0x6c60;
    heap[2] = 1131424;
    TocEntry *toc = reinterpret_cast<TocEntry *>(smem + 0xd0);
    toc[13] = {1, 0x63e0, 64 * 32, 0};               // the alloc table, DDR
    toc[18] = {1, 0x0000, 88, kAuxReserved};        // cid 4's control, aux
    toc[19] = {1, 0x0a00, 88, kAuxReserved};
    toc[20] = {1, 0x1400, 88, kAuxReserved};
    toc[21] = {1, 0x2800, 88, kAuxReserved};
    toc[338] = {1, 0x18c5d0, 0x4000, 0};            // streaming fifos, DDR
    toc[339] = {1, 0x13bb48, 0x4000, 0};
    toc[342] = {1, 0x0200, 2048, kAuxReserved};     // cid 4's fifo, aux
    toc[343] = {1, 0x0c00, 2048, kAuxReserved};
    toc[344] = {1, 0x1600, 2048, kAuxReserved};
    toc[345] = {1, 0x2a00, 2048, kAuxReserved};
}

inline void writeAllocTable(u8 *smem)
{
    AllocEntry *entries = reinterpret_cast<AllocEntry *>(smem + 0x63e0);
    auto put = [&](u32 index, const char *name, u32 cid, u32 type, u32 ref) {
        std::memset(&entries[index], 0, sizeof(AllocEntry));
        std::strncpy(entries[index].name, name, 19);
        entries[index].cid = cid;
        entries[index].type = type;
        entries[index].refCount = ref;
    };
    put(4, "rpm_requests", 4, 0x20f, 2);
    put(5, "rpm_requests", 5, 0x210, 1);
    put(6, "rpm_requests", 6, 0x211, 1);
    put(7, "rpm_requests", 7, 0x213, 1);
}

inline void resetFixture()
{
    for (auto &fixture : g_fixtures()) { std::free(fixture.second); }
    g_fixtures().clear();
    g_placeFixture(0x6a00000, 0x200000);
    g_placeFixture(kAuxBase, 0x40000);
    g_placeFixture(0xf900d008, 4);
    u8 *smem = static_cast<u8 *>(g_fixtures()[0x6a00000]);
    u8 *aux = static_cast<u8 *>(g_fixtures()[kAuxBase]);
    std::memset(smem, 0, 0x200000);
    std::memset(aux, 0, 0x40000);
    writeHeader(smem);
    writeAllocTable(smem);
    // version[apps] starts at zero; the bind writes 0xb0000 there.
    *reinterpret_cast<volatile u32 *>(smem + 0x40) = 0;
    g_testLog().clear();
}

// The channel control block and the two fifo directions, as the peer and the
// tests address them. The wire maps Transmit at fifo+0 and Receive at
// fifo+fifoBytes/2 (SmdMemory's memoryIo); the control halves are 44 bytes.
struct ChannelFixture {
    volatile u32 *control;   // 22 words: half 0 = apps, half 1 = rpm
    volatile u32 *transmit;  // apps -> rpm fifo, words
    volatile u32 *receive;   // rpm -> apps fifo, words
    u32 fifoWords;
};

inline ChannelFixture channelFixture()
{
    auto *aux = static_cast<volatile u32 *>(g_fixtures()[kAuxBase]);
    ChannelFixture channel = {};
    channel.control = aux + (0 / 4);                          // item 18, aux+0
    channel.transmit = aux + (0x200 / 4);                     // item 342, TX half
    channel.receive = aux + ((0x200 + 1024) / 4);             // RX half
    channel.fifoWords = 1024 / 4;
    return channel;
}
