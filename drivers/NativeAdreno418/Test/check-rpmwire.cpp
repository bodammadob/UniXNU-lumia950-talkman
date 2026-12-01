// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host test of RpmWire::bind() against a synthetic SMEM shaped exactly like
// the Lumia 950's measured layout (boots 8-10 + the Android-side debugfs
// dumps). This is the fixture that would have caught the boot-8 and boot-9
// bugs (picking the restricted tz channel; reading item 18 from the DDR
// header) before they burned a boot each.
#include "rpmwire-fixture.h"
#include <cstdio>
#include <cstring>
#include <string>

namespace {

unsigned checks;
unsigned failures;

void expect(bool condition, const char *message)
{
    ++checks;
    if (!condition) { ++failures; std::printf("FAIL %s\n", message); }
}

std::string logContainsIn(const std::string &log, const char *needle)
{
    return log.find(needle) != std::string::npos ? "yes" : "";
}

}

int main()
{
    // The measured layout: discovery picks the SMD_APPS_RPM edge (cid 4,
    // type 0x20f), resolves both channel items to the AUX region through the
    // reserved-field base, accepts the memory layout and runs the handshake
    // (the fixture has no peer, so openPipe times out — but only AFTER every
    // earlier step, and after one doorbell write).
    resetFixture();
    wire::RpmLink link;
    const bool bound = wire::bind(link);
    const std::string log1 = g_testLog();
    expect(!bound, "bind without a peer ends at the handshake timeout, not before");
    expect(!logContainsIn(log1, "channel 4, control at 0xfc428000+0x0").empty(),
           "the SMD_APPS_RPM edge (cid 4) is chosen, not the restricted edges");
    expect(!logContainsIn(log1, "fifo at 0xfc428000+0x200").empty(),
           "the fifo resolves to the aux region through the reserved base");
    expect(logContainsIn(log1, "the memory binding was refused").empty(),
           "the layout (aux control + aux fifo + doorbell) passes validation");
    expect(!logContainsIn(log1, "SMSM state item is not allocated").empty(),
           "the missing SMSM state item is logged, not dereferenced");
    expect(!logContainsIn(log1, "channel after the failed open").empty(),
           "a failed handshake snapshots the channel again for the boot log");
    {
        const u32 *version = reinterpret_cast<const u32 *>(
            static_cast<const u8 *>(g_fixtures()[0x6a00000]) + 0x40);
        expect(version[0] == 0xb0000, "the apps' smem version marker is written");
    }
    {
        const u32 *doorbell = static_cast<const u32 *>(g_virtual(0xf900d008));
        expect(doorbell[0] == 1, "the open handshake rings the RPM doorbell once");
    }
    expect(logContainsIn(log1, "control SMEM+0x0").empty(),
           "the boot-9/10 bug (control read from the DDR header) is gone");

    // The restricted edges must never win, whatever their order in the table.
    resetFixture();
    {
        AllocEntry *entries =
            reinterpret_cast<AllocEntry *>(static_cast<u8 *>(g_fixtures()[0x6a00000]) + 0x63e0);
        std::memset(&entries[4], 0, sizeof(AllocEntry));   // the right one gone
        g_testLog().clear();
        wire::RpmLink link;
        wire::bind(link);
        const std::string log2 = g_testLog();
        expect(!logContainsIn(log2, "no rpm_requests channel in the table").empty(),
               "without the apps edge the bind refuses instead of taking cid 5-7");
    }

    // A misplaced allocation table must be refused with the item's facts.
    resetFixture();
    {
        TocEntry *toc = reinterpret_cast<TocEntry *>(
            static_cast<u8 *>(g_fixtures()[0x6a00000]) + 0xd0);
        toc[13] = {1, 0x63e0, 999, 0};
        g_testLog().clear();
        wire::RpmLink link;
        wire::bind(link);
        const std::string log3 = g_testLog();
        expect(!logContainsIn(log3, "expected 2048").empty(),
               "a wrong-sized allocation table is refused with the measured size");
    }

    std::printf("Native RPM wire discovery: %u checks, %u failures "
                "(synthetic handset SMEM fixture)\n", checks, failures);
    return failures != 0;
}
