// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_ADRENO418_RPM_WIRE_H
#define NATIVE_ADRENO418_RPM_WIRE_H

#include "RpmVotes.h"
#include "SmdMemory.h"

namespace adreno {
namespace wire {

// The phone's rpm_requests channel and everything bound to it. The channel is
// a v1 word-access SMD channel in the DDR SMEM: its control block and FIFO are
// items of the SMEM allocation table, its doorbell is the RPM's GIC doorbell
// register. Measured on the handset (boot 7 session, docs/talkman-port.md):
//
//   SMEM        0x6a00000, 2 MiB, heap info at +0xc0, TOC (512 x 16 B) at +0xd0;
//   alloc table TOC item 13 at +0x63e0, 64 entries x 32 B, named;
//   channel cid (msm-3.10 smd.c: ch->n = alloc_elm->cid):
//               control = TOC item 14 + cid (88 B word-access struct),
//               fifo    = TOC item 338 + cid (2 KiB, TX = first half),
//   doorbell    0xf900d008, write 1.
//
// The GX power domain's parents are RPM resources, which is why the votes are
// here and not in the MMSS register code:
//
//   smpb id 2 ("smpb2" regulator-s2-corner): the supply the GX GDSC's
//             parent-supply phandle names; key "corn", value = the corner.
//   pmco id 0..3: the OCMEM macros, four per region, value 2 = on. The GX
//             domain covers the GPU's GMEM (the OCMEM graphics partition) and
//             its PWR_ON never sets while the macros sit unvoted — boots 5-7.
//   clk2 id 1: the gfx3d RPM clock, key "KHz", value = rate in KHz.
struct RpmLink {
    rpm::MemoryBinding memory = {};
    rpm::SmdPipe pipe = {};
    rpm::Session session = {};
    rpm::VoteBank bank = {};
    u32 allocIndex = 0;      // the channel's index in the allocation table
    u32 channelCid = 0;      // the channel's cid: the smem item index base
    u32 controlOffset = 0;   // SMEM offset of the 88-byte control block
    u32 fifoOffset = 0;      // SMEM offset of the fifo item
    u32 fifoBytes = 0;       // per direction, half the fifo item
    u32 corner = 0;          // the corner the supply vote asked for
    u32 clockKHz = 0;        // the rate the gfx3d clock vote asked for
    u32 macros = 0;          // how many OCMEM macros the votes cover
    bool pipeOpen = false;
    bool sessionReady = false;
    bool votesHeld = false;
};

// Maps the SMEM and the doorbell, finds rpm_requests in the allocation table,
// claims the channel and opens the pipe, binds the session. Every step logs;
// false means the link is poisoned and the votes cannot be cast on it.
bool bind(RpmLink &link);

// Binds the vote bank and casts the bring-up votes above. owner 1 is this
// driver's lease. Each acquire logs its result; false means at least one vote
// was refused and the caller decides what to continue with.
bool powerVotes(RpmLink &link);

// The boot-log summary, in case a later rung wants the numbers back.
const char *state(RpmLink &link);

}
}

#endif // NATIVE_ADRENO418_RPM_WIRE_H
