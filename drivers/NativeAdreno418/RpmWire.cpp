// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// RpmWire: binds the fork's RPM transport cores (SmdMemory -> SmdPipe ->
// Session -> VoteBank) to the Lumia 950's actual rpm_requests channel.
//
// Every address here was measured on the handset, not inferred: the SMEM
// window and the doorbell come from the device tree, the allocation-table and
// channel-item layout from the SMEM debugfs dump cross-checked against the
// msm-3.10 smd.c item arithmetic, and the resource/key names from the device
// tree's qcom,rpm-smd regulator nodes and the rpm-smd/ocmem drivers.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>

#include "RpmWire.h"
#include "BoardConstants.h"

using namespace adreno;

namespace adreno {
namespace wire {
namespace {

// ---------------------------------------------------------------------------
// Physical windows. The SMEM is DDR the RPM also writes, so both windows are
// mapped uncached; every access goes through these wrappers with barriers.
// ---------------------------------------------------------------------------
struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    u64 physical = 0;
    u32 bytes = 0;

    bool open(u64 phys, u32 size)
    {
        IOMemoryDescriptor *range =
            IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
        if (!range) { return false; }
        map = range->map(kIOMapInhibitCache);
        range->release();
        if (!map) { return false; }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        physical = phys;
        bytes = size;
        return base != nullptr;
    }
    void close()
    {
        if (map) { map->release(); }
        map = nullptr;
        base = nullptr;
    }
    // The window's virtual base: the MemoryLayout addresses are virtual, so
    // every physical translation and every dereference go virtual -> offset.
    u64 virtualBase() const { return reinterpret_cast<u64>(base); }
    bool covers(u64 address, u32 size) const
    {
        return base && address >= virtualBase() && size <= bytes &&
            address - virtualBase() <= bytes - size;
    }
};

Window smem;
// The aux SMEM region (qcom,smem@6a00000's "aux-mem1", 0xfc428000): the RPM
// allocates the SMD channel structs and fifos HERE, not in the DDR SMEM — the
// TOC entry's reserved field carries the item's region base in bits 31:2
// (smem_private.h: "bits 1:0 reserved, bits 31:2 aux smem base addr"). Boot
// 10 proved it the hard way: reading item 18 at DDR offset 0x0 read the SMEM
// header's version array (version[1] showed up as the remote half's fHEAD),
// and the handshake writes landed on proc_comm, so the RPM never saw them.
Window aux;
Window doorbell;

struct AccessContext {
    Window *smem;
    Window *aux;
    Window *doorbell;
};
AccessContext accessContext = {&smem, &aux, &doorbell};

// The barrier the windows use. The kernel build is arm64 (dsb); the host test
// build compiles the same file on x86, where a compiler fence is enough.
inline void hwBarrier()
{
#if defined(__aarch64__) || defined(__arm64__)
    asm volatile("dsb sy" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

// Which window holds an address, virtual side.
Window *windowFor(const AccessContext *windows, u64 address)
{
    if (windows->aux->covers(address, 4)) { return windows->aux; }
    if (windows->smem->covers(address, 4)) { return windows->smem; }
    if (windows->doorbell->covers(address, 4)) { return windows->doorbell; }
    return nullptr;
}

bool accessTranslate(void *context, u64 address, bool writing, u64 *par)
{
    if (!par) { return false; }
    AccessContext *windows = static_cast<AccessContext *>(context);
    Window *window = windowFor(windows, address);
    if (!window) { return false; }
    // The checks in SmdMemory want PAR bits 44:12 = the physical page, the
    // attribute byte 0 (device, uncached: all windows are inhibit-cache
    // mappings) and bit 0 clear.
    (void)writing;
    *par = (window->physical + (address - window->virtualBase())) & 0x0000fffffffff000ull;
    return true;
}

bool accessRead32(void *context, u64 address, u32 *value)
{
    if (!value) { return false; }
    AccessContext *windows = static_cast<AccessContext *>(context);
    Window *window = windowFor(windows, address);
    if (!window) { return false; }
    hwBarrier();
    *value = *reinterpret_cast<volatile uint32_t *>(
        window->base + (address - window->virtualBase()));
    hwBarrier();
    return true;
}

bool accessWrite32(void *context, u64 address, u32 value)
{
    AccessContext *windows = static_cast<AccessContext *>(context);
    Window *window = windowFor(windows, address);
    if (!window) { return false; }
    hwBarrier();
    *reinterpret_cast<volatile uint32_t *>(
        window->base + (address - window->virtualBase())) = value;
    hwBarrier();
    return true;
}

bool accessBarrier(void *context)
{
    (void)context;
    hwBarrier();
    return true;
}

void accessDelayUs(void *context, u32 microseconds)
{
    (void)context;
    IODelay(microseconds);
}

rpm::MemoryAccess memoryAccess()
{
    return {&accessContext, accessTranslate, accessRead32, accessWrite32,
            accessBarrier, accessDelayUs, true};
}

// ---------------------------------------------------------------------------
// The SMEM layout, exactly as the v1 driver builds it (smem_private.h).
// ---------------------------------------------------------------------------
struct HeapInfo { u32 initialized, freeOffset, heapRemaining, reserved; };
struct TocEntry { u32 allocated, offset, size, reserved; };
struct AllocEntry { char name[20]; u32 cid, type, refCount; };

// A TOC entry's physical base: the reserved field's bits 31:2 hold the aux
// region base shifted right by two (BASE_ADDR_MASK semantics); zero means the
// DDR SMEM itself.
u64 itemBase(const volatile TocEntry &entry)
{
    const u64 stored = entry.reserved;
    return stored ? (stored << 2) : rpm::kSmemPhysical;
}

// The virtual base for a physical one.
volatile uint8_t *virtualFor(u64 base)
{
    if (base == aux.physical) { return aux.base; }
    if (base == smem.physical) { return smem.base; }
    return nullptr;
}


constexpr u32 kHeapInfoOffset = 0xc0;
constexpr u32 kTocOffset = 0xd0;
constexpr u32 kTocEntries = 512;
constexpr u32 kAllocTableItem = 13;   // SMEM_CHANNEL_ALLOC_TBL
constexpr u32 kAllocEntries = 64;     // SMEM_NUM_SMD_STREAM_CHANNELS
constexpr u32 kControlBaseItem = 14;  // SMEM_SMD_BASE_ID
// The fifo items: the allocation table's channels pair with the fifo items
// that follow the message/log items, measured on the handset: the four
// streaming structs (items 14-17) pair with the four 16 KiB fifos (338-341)
// and the four word-access structs (18-21) with the four 2 KiB fifos
// (342-345). Both groups are consecutive, so fifo item = 338 + n.
constexpr u32 kFifoBaseItem = 338;
constexpr u32 kControlBytes = 88;
// SMD_APPS_RPM, the channel type's low byte: the word-access, packet RPM
// edge. In the handset's allocation table it reads 0x20f (15 | packet << 8)
// on the cid 4 entry.
constexpr u32 kRpmAppsType = 15;
// The presence markers the RPM reads before serving SMD traffic, measured on
// the handset while Android ran: the SMEM version array entry 0 = 11 (the
// fixed item 3 lives in the header at 0x40, 32 entries of 4 bytes), and the
// SMSM shared state (TOC item 85, 8 entries of 4 bytes) entry 0 = 0x1029
// (SMSM_INIT | SMSM_SMDINIT | SMSM_RPCINIT | SMSM_PROC_AWAKE).
constexpr u32 kVersionArrayOffset = 0x40;
constexpr u32 kSmemVersion = 0xb0000;   // SMEM_VERSION (11) << 16
constexpr u32 kSmsmStateItem = 85;
constexpr u32 kSmsmAppsEntry = 0;
constexpr u32 kSmsmAppsState = 0x1029;

rpm::Resource kSupply = {0x62706d73, 2};     // "smpb" / smpb2 regulator-s2-corner
rpm::Resource kOcmem = {0x6f636d70, 0};      // "pmco", id per region
rpm::Resource kGfxClock = {0x326b6c63, 1};   // "clk2"
constexpr u32 kCornerKey = 0x6e726f63;       // "corn"
constexpr u32 kMacroOn = 2;                  // rpm_macro_on (ocmem_core.c)
constexpr u32 kCornerVote = 5;               // NORMAL-band corner
constexpr u32 kOwner = 1;

const char *resultName(rpm::Result result)
{
    switch (result) {
    case rpm::Result::Ok: return "Ok";
    case rpm::Result::Invalid: return "Invalid";
    case rpm::Result::Unowned: return "Unowned";
    case rpm::Result::NotReady: return "NotReady";
    case rpm::Result::IoError: return "IoError";
    case rpm::Result::TimedOut: return "TimedOut";
    case rpm::Result::ProtocolError: return "ProtocolError";
    case rpm::Result::RemoteError: return "RemoteError";
    case rpm::Result::MessageIdExhausted: return "MessageIdExhausted";
    }
    return "?";
}

const char *voteResultName(rpm::VoteResult result)
{
    switch (result) {
    case rpm::VoteResult::Ok: return "Ok";
    case rpm::VoteResult::Invalid: return "Invalid";
    case rpm::VoteResult::Unqualified: return "Unqualified";
    case rpm::VoteResult::NotReady: return "NotReady";
    case rpm::VoteResult::NoRoom: return "NoRoom";
    case rpm::VoteResult::NotHeld: return "NotHeld";
    case rpm::VoteResult::RpmFailure: return "RpmFailure";
    }
    return "?";
}

bool same(const volatile char *name, const char *wanted)
{
    for (u32 index = 0; index < 20; ++index) {
        if (name[index] != wanted[index]) { return false; }
        if (!wanted[index]) { return true; }
    }
    return true;
}

}

bool bind(RpmLink &link)
{
    if (link.memory.state != rpm::MemoryState::Empty) { return false; }
    if (!smem.open(rpm::kSmemPhysical, rpm::kSmemBytes) ||
        !aux.open(rpm::kMessageRamPhysical, 0x40000) ||
        !doorbell.open(rpm::kRpmDoorbellPhysical, 4)) {
        IOLog("NativeAdreno418 rpm: the SMEM, aux or doorbell window would not map\n");
        smem.close();
        aux.close();
        doorbell.close();
        return false;
    }
    IOLog("NativeAdreno418 rpm: SMEM at %p (0x%llx, %u bytes), aux at %p (0x%llx, 0x40000), "
          "doorbell at %p — all uncached\n",
          reinterpret_cast<void *>(const_cast<uint8_t *>(smem.base)),
          static_cast<unsigned long long>(rpm::kSmemPhysical), rpm::kSmemBytes,
          reinterpret_cast<void *>(const_cast<uint8_t *>(aux.base)),
          static_cast<unsigned long long>(rpm::kMessageRamPhysical),
          reinterpret_cast<void *>(const_cast<uint8_t *>(doorbell.base)));

    const volatile HeapInfo *heap =
        reinterpret_cast<const volatile HeapInfo *>(smem.base + kHeapInfoOffset);
    if (heap->initialized != 1) {
        IOLog("NativeAdreno418 rpm: the SMEM heap is not initialized (%u)\n",
              heap->initialized);
        return false;
    }
    IOLog("NativeAdreno418 rpm: heap initialized, free 0x%x, remaining %u\n",
          heap->freeOffset, heap->heapRemaining);

    const volatile TocEntry *toc =
        reinterpret_cast<const volatile TocEntry *>(smem.base + kTocOffset);
    u32 allocatedCount = 0;
    for (u32 index = 0; index < kTocEntries; ++index) { allocatedCount += toc[index].allocated != 0; }
    IOLog("NativeAdreno418 rpm: TOC has %u allocated items\n", allocatedCount);

    // The presence markers the RPM's firmware reads before it serves SMD
    // traffic from the applications side (Android writes both, measured live:
    // version[0] = 0xb0000 and SMSM apps entry = 0x1029):
    //   - the SMEM version array, fixed item 3 at header offset 0x40;
    //   - the SMSM shared state, TOC item 85, entry 0 = the apps.
    volatile u32 *versionArray =
        reinterpret_cast<volatile u32 *>(smem.base + kVersionArrayOffset);
    IOLog("NativeAdreno418 rpm: version[apps] 0x%x -> 0x%x\n",
          versionArray[kSmsmAppsEntry], kSmemVersion);
    versionArray[kSmsmAppsEntry] = kSmemVersion;

    const volatile TocEntry &smsmItem = toc[kSmsmStateItem];
    if (smsmItem.allocated && smsmItem.size >= (kSmsmAppsEntry + 1) * 4) {
        volatile u32 *states =
            reinterpret_cast<volatile u32 *>(smem.base + smsmItem.offset);
        IOLog("NativeAdreno418 rpm: SMSM state (item %u at SMEM+0x%x): "
              "0x%08x 0x%08x 0x%08x\n", kSmsmStateItem, smsmItem.offset,
              states[0], states[1], states[2]);
        IOLog("NativeAdreno418 rpm: SMSM apps entry 0x%x -> 0x%x\n",
              states[kSmsmAppsEntry], kSmsmAppsState);
        states[kSmsmAppsEntry] = kSmsmAppsState;
        hwBarrier();
    } else {
        IOLog("NativeAdreno418 rpm: the SMSM state item is not allocated "
              "(item %u: allocated %u size %u); skipping the state write\n",
              kSmsmStateItem, smsmItem.allocated, smsmItem.size);
    }

    const volatile TocEntry &allocTable = toc[kAllocTableItem];
    if (!allocTable.allocated || allocTable.size != kAllocEntries * sizeof(AllocEntry)) {
        IOLog("NativeAdreno418 rpm: the allocation table is not where the layout says "
              "(item %u: allocated %u size %u, expected %u)\n", kAllocTableItem,
              allocTable.allocated, allocTable.size, kAllocEntries * 32);
        return false;
    }

    const volatile AllocEntry *entries =
        reinterpret_cast<const volatile AllocEntry *>(smem.base + allocTable.offset);
    IOLog("NativeAdreno418 rpm: allocation table at SMEM+0x%x (%u entries):\n",
          allocTable.offset, kAllocEntries);
    int found = -1;
    for (u32 index = 0; index < kAllocEntries; ++index) {
        const volatile AllocEntry &entry = entries[index];
        if (!entry.refCount || !entry.name[0]) { continue; }
        IOLog("NativeAdreno418 rpm:   [%2u] %-20.20s cid %2u type 0x%03x ref %u\n",
              index, entry.name, entry.cid, entry.type, entry.refCount);
        // msm-3.10 smd.c: ch->n = alloc_elm->cid, and the channel's smem items
        // are base + n — the cid field, not the table index. The apps<->RPM
        // channel is the rpm_requests entry whose channel type (low byte) is
        // SMD_APPS_RPM (15); cid 5-7 are the restricted mdmsw/adsp/tz edges
        // and must not be bound (boot 8: the last entry won without this).
        if (same(entry.name, "rpm_requests") && (entry.type & 0xff) == kRpmAppsType) {
            found = static_cast<int>(index);
        }
    }
    if (found < 0) {
        IOLog("NativeAdreno418 rpm: no rpm_requests channel in the table\n");
        return false;
    }
    const u32 channel = entries[found].cid;
    link.allocIndex = static_cast<u32>(found);
    link.channelCid = channel;

    const volatile TocEntry &controlItem = toc[kControlBaseItem + channel];
    if (!controlItem.allocated || controlItem.size != kControlBytes) {
        IOLog("NativeAdreno418 rpm: channel %u control block is item %u: allocated %u size %u, "
              "expected %u\n", channel, kControlBaseItem + channel,
              controlItem.allocated, controlItem.size, kControlBytes);
        return false;
    }
    const volatile TocEntry &fifoItem = toc[kFifoBaseItem + channel];
    if (!fifoItem.allocated || fifoItem.size < 1024 || fifoItem.size > 131072 ||
        (fifoItem.size & (fifoItem.size - 1))) {
        IOLog("NativeAdreno418 rpm: channel %u fifo is item %u: allocated %u size %u, "
              "expected a power of two 1024..131072\n", channel, kFifoBaseItem + channel,
              fifoItem.allocated, fifoItem.size);
        for (u32 probe = 0; probe < 8; ++probe) {
            const volatile TocEntry &entry = toc[kFifoBaseItem + probe];
            IOLog("NativeAdreno418 rpm:   item %u: allocated %u size %u\n",
                  kFifoBaseItem + probe, entry.allocated, entry.size);
        }
        return false;
    }
    link.controlOffset = controlItem.offset;
    link.fifoOffset = fifoItem.offset;
    link.fifoBytes = fifoItem.size / 2;

    // Where each item lives: the TOC entry's reserved field carries the item's
    // region base in bits 31:2; zero means the DDR SMEM itself. The channel
    // items are expected in the aux region — the fork's message RAM.
    const u64 controlBase = itemBase(controlItem);
    const u64 fifoBase = itemBase(fifoItem);
    IOLog("NativeAdreno418 rpm: rpm_requests: channel %u, control at 0x%llx+0x%x (%u bytes), "
          "fifo at 0x%llx+0x%x (%u bytes, %u per direction)\n", channel,
          static_cast<unsigned long long>(controlBase), controlItem.offset, controlItem.size,
          static_cast<unsigned long long>(fifoBase), fifoItem.offset, fifoItem.size,
          link.fifoBytes);

    volatile uint8_t *controlVirtual = virtualFor(controlBase);
    volatile uint8_t *fifoVirtual = virtualFor(fifoBase);
    if (!controlVirtual || !fifoVirtual) {
        IOLog("NativeAdreno418 rpm: the channel items live in an unknown region "
              "(control base 0x%llx, fifo base 0x%llx)\n",
              static_cast<unsigned long long>(controlBase),
              static_cast<unsigned long long>(fifoBase));
        return false;
    }

    rpm::MemoryLayout layout = {};
    layout.control = {controlBase + controlItem.offset,
        reinterpret_cast<u64>(const_cast<uint8_t *>(controlVirtual) + controlItem.offset),
        kControlBytes};
    layout.fifo = {fifoBase + fifoItem.offset,
        reinterpret_cast<u64>(const_cast<uint8_t *>(fifoVirtual) + fifoItem.offset),
        fifoItem.size};
    layout.doorbell = {rpm::kRpmDoorbellPhysical,
        reinterpret_cast<u64>(const_cast<uint8_t *>(doorbell.base)), 4};

    const rpm::Result observed = rpm::observeMemory(link.memory, layout, memoryAccess());
    if (observed != rpm::Result::Ok) {
        IOLog("NativeAdreno418 rpm: the memory binding was refused: %s\n", resultName(observed));
        return false;
    }
    rpm::ChannelSnapshot snapshot = {};
    if (rpm::snapshotChannel(link.memory, snapshot) != rpm::Result::Ok) {
        IOLog("NativeAdreno418 rpm: the channel snapshot did not read\n");
        return false;
    }
    IOLog("NativeAdreno418 rpm: channel before open: local state %u dtr %u rd/wr %u/%u, "
          "remote state %u dtr %u rd/wr %u/%u\n", snapshot.words[0], snapshot.words[1],
          snapshot.words[9], snapshot.words[10], snapshot.words[11], snapshot.words[12],
          snapshot.words[20], snapshot.words[21]);

    // Two legitimate arrivals: a fresh channel (both halves closed, pointers
    // zero) is opened with the handshake; a channel left open by the previous
    // boot (the RPM does not reboot with the applications processor and the
    // Android side keeps rpm_requests open) is adopted when both halves agree.
    const rpm::SmdIo io = rpm::memoryIo(link.memory);
    rpm::Result opened = rpm::Result::NotReady;
    if (snapshot.words[0] == 0 && snapshot.words[1] == 0 &&
        snapshot.words[9] == snapshot.words[10] &&
        (snapshot.words[11] == 0 || snapshot.words[11] == 4) && snapshot.words[12] <= 1 &&
        snapshot.words[20] == snapshot.words[21]) {
        const rpm::Result claimed = rpm::claimMemory(link.memory, true, true);
        if (claimed != rpm::Result::Ok) {
            IOLog("NativeAdreno418 rpm: the fresh channel is not idle and empty: %s\n",
                  resultName(claimed));
            return false;
        }
        opened = rpm::openPipe(link.pipe, io, kControlBytes, link.fifoBytes, true, true, 2000, 250);
    } else if (snapshot.words[0] == 2 && (snapshot.words[11] == 2 || snapshot.words[11] == 3) &&
               snapshot.words[1] == 1 && snapshot.words[12] == 1 &&
               snapshot.words[9] == snapshot.words[10] && snapshot.words[20] == snapshot.words[21]) {
        IOLog("NativeAdreno418 rpm: the channel is still open from the previous boot; adopting\n");
        const rpm::Result adopted = rpm::adoptMemory(link.memory);
        if (adopted != rpm::Result::Ok) {
            IOLog("NativeAdreno418 rpm: the open channel is not a stable adopt: %s\n",
                  resultName(adopted));
            return false;
        }
        opened = rpm::adoptPipe(link.pipe, io, kControlBytes, link.fifoBytes, true, true);
    }
    if (opened != rpm::Result::Ok) {
        IOLog("NativeAdreno418 rpm: the channel would not open: %s\n", resultName(opened));
        // What the remote did while we waited decides the next move: state
        // flags moving means the handshake semantics need adjusting; a silent
        // remote half means the notification or the presence markers are the
        // suspect.
        rpm::ChannelSnapshot after = {};
        if (rpm::snapshotChannel(link.memory, after) == rpm::Result::Ok) {
            IOLog("NativeAdreno418 rpm: channel after the failed open: "
                  "local state %u dtr %u cts %u fhead %u ftail %u fstate %u rd/wr %u/%u, "
                  "remote state %u dtr %u fhead %u ftail %u fstate %u rd/wr %u/%u\n",
                  after.words[0], after.words[1], after.words[2], after.words[5],
                  after.words[6], after.words[7], after.words[9], after.words[10],
                  after.words[11], after.words[12], after.words[16], after.words[17],
                  after.words[18], after.words[20], after.words[21]);
        }
        return false;
    }
    link.pipeOpen = true;
    IOLog("NativeAdreno418 rpm: channel open, fifo %u bytes per direction\n", link.fifoBytes);

    const rpm::Result bound = rpm::bindSession(link.session, rpm::pipeTransport(link.pipe),
                                               0x418, true);
    if (bound != rpm::Result::Ok) {
        IOLog("NativeAdreno418 rpm: the session would not bind: %s\n", resultName(bound));
        return false;
    }
    link.sessionReady = true;
    return true;
}

bool powerVotes(RpmLink &link)
{
    if (!link.sessionReady) { return false; }

    // Six votes, each with its own lease and each logged with its ack:
    //   0: the graphics supply corner (smpb2 s2, "corn")
    //   1-4: the OCMEM macros, four per region, four regions, all on
    //   5: the gfx3d RPM clock ("KHz", the boot rate)
    rpm::VoteSpec specs[6] = {};
    specs[0] = {kSupply, rpm::Set::Active, {{kCornerKey, 0}}, 1, true};
    for (u32 region = 0; region < 4; ++region) {
        rpm::Resource resource = kOcmem;
        resource.id = region;
        specs[1 + region] = {resource, rpm::Set::Active,
            {{0, 0}, {1, 0}, {2, 0}, {3, 0}}, 4, true};
    }
    specs[5] = {kGfxClock, rpm::Set::Active, {{rpm::kRateKey, 0}}, 1, true};

    const rpm::VoteResult bankBound = rpm::bindVotes(link.bank, link.session, specs, 6, true, true);
    if (bankBound != rpm::VoteResult::Ok) {
        IOLog("NativeAdreno418 rpm: the vote bank would not bind: %s\n", voteResultName(bankBound));
        return false;
    }

    link.corner = kCornerVote;
    link.clockKHz = lumia950::kBootGpuHz / 1000;
    link.macros = 16;

    bool allHeld = true;
    const rpm::Value cornerValues[1] = {{kCornerKey, kCornerVote}};
    const rpm::VoteResult corner = rpm::acquireVote(link.bank, 0, kOwner, cornerValues, 1, 2000, 250);
    IOLog("NativeAdreno418 rpm: supply corner %u (smpb id 2): %s\n", kCornerVote,
          voteResultName(corner));
    allHeld = allHeld && corner == rpm::VoteResult::Ok;

    for (u32 region = 0; region < 4; ++region) {
        const rpm::Value macroValues[4] = {{0, kMacroOn}, {1, kMacroOn}, {2, kMacroOn}, {3, kMacroOn}};
        const rpm::VoteResult macros =
            rpm::acquireVote(link.bank, 1 + region, kOwner, macroValues, 4, 2000, 250);
        IOLog("NativeAdreno418 rpm: OCMEM macros of region %u on (pmco id %u): %s\n",
              region, region, voteResultName(macros));
        allHeld = allHeld && macros == rpm::VoteResult::Ok;
    }

    const rpm::Value clockValues[1] = {{rpm::kRateKey, link.clockKHz}};
    const rpm::VoteResult clock = rpm::acquireVote(link.bank, 5, kOwner, clockValues, 1, 2000, 250);
    IOLog("NativeAdreno418 rpm: gfx3d rate %u KHz (clk2 id 1): %s\n", link.clockKHz,
          voteResultName(clock));
    allHeld = allHeld && clock == rpm::VoteResult::Ok;

    link.votesHeld = allHeld;
    IOLog("NativeAdreno418 rpm: votes %s; last ack kind %u message id %u\n",
          allHeld ? "held" : "partial", static_cast<u32>(link.session.lastAck.kind),
          link.session.lastAck.messageId);
    return allHeld;
}

const char *state(RpmLink &link)
{
    if (link.votesHeld) { return "votes held"; }
    if (link.sessionReady) { return "session ready"; }
    if (link.pipeOpen) { return "pipe open"; }
    if (link.memory.state != rpm::MemoryState::Empty) { return "memory bound"; }
    return "unbound";
}

}
}
