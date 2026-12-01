// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host test of the whole RPM wire against a live peer: a thread that plays
// the RPM's role on the synthetic SMEM — answers the SMD word-access open
// handshake, consumes the six bring-up votes off the transmit fifo and
// replies with well-formed acks. bind() + powerVotes() must come out "votes
// held" without any handset involvement.
#include "rpmwire-fixture.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <thread>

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

// Control-half field offsets, mirroring SmdPipe.cpp.
constexpr u32 kStreamState = 0;
constexpr u32 kDtr = 4;
constexpr u32 kCts = 8;
constexpr u32 kCarrierDetect = 12;
constexpr u32 kDataWritten = 20;
constexpr u32 kDataRead = 24;
constexpr u32 kStateUpdated = 28;
constexpr u32 kMaskReceive = 32;
constexpr u32 kReadIndex = 36;
constexpr u32 kWriteIndex = 40;
constexpr u32 kHalf = 44;
constexpr u32 kPacketHeaderBytes = 20;

struct PeerStats {
    std::atomic<unsigned> requests;
    std::atomic<unsigned> acks;
    std::atomic<unsigned> badRequests;
};

u32 read(const volatile u32 *base, u32 offset) { return base[offset / 4]; }

void write(volatile u32 *base, u32 offset, u32 value) { base[offset / 4] = value; }

// The peer: answer the open handshake, then service packets forever. Runs
// until stopped; the test reads the counters afterwards.
void peerLoop(std::atomic<bool> &stop, PeerStats &stats)
{
    const ChannelFixture channel = channelFixture();
    volatile u32 *control = channel.control;
    // The fifo indices are byte offsets: the wrap mask is in bytes.
    const u32 mask = channel.fifoWords * 4 - 1;

    // Handshake: when the apps half moves to OPENING (1), open our half. If
    // the channel is already open (the warm-reset path), go straight to the
    // vote loop.
    while (!stop.load()) {
        const u32 state = read(control, kStreamState);
        if (state == 1) {
            write(control, kHalf + kStateUpdated, 0);
            write(control, kHalf + kDtr, 1);
            write(control, kHalf + kCts, 1);
            write(control, kHalf + kCarrierDetect, 1);
            write(control, kHalf + kStreamState, 2);
            write(control, kHalf + kStateUpdated, 1);
            break;
        }
        if (state == 2 && read(control, kDtr) == 1) { break; }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

    // Votes: consume every packet off the transmit fifo, reply with an ack.
    while (!stop.load()) {
        const u32 reader = read(control, kReadIndex);
        const u32 writer = read(control, kWriteIndex);
        if (reader == writer) {
            std::this_thread::sleep_for(std::chrono::microseconds(50));
            continue;
        }
        // The fifo indices are byte offsets; the fifos are u32 arrays.
        const u32 size = channel.transmit[reader / 4];
        stats.requests.fetch_add(1, std::memory_order_relaxed);
        // Validate the shape before reading the payload, so a garbage size
        // can never overflow the buffer.
        const bool shapeRaw = size >= 28 && size <= 252 && !(size & 3);
        u32 payload[64] = {};
        u32 cursor = (reader + kPacketHeaderBytes) & mask;
        if (shapeRaw) {
            // The payload: {service, 20+dataBytes, msgId, set, type, id,
            //               dataBytes, then 12 bytes per {key, 4, value}}.
            for (u32 index = 0; index < size / 4; ++index) {
                payload[index] = channel.transmit[cursor / 4];
                cursor = (cursor + 4) & mask;
            }
        } else {
            cursor = (reader + kPacketHeaderBytes + size) & mask;
        }
        const bool shapeOk = shapeRaw && payload[0] == 0x00716572 &&
            payload[6] == size - 28 && payload[3] == 0 /* Set::Active */;
        if (!shapeOk || getenv("DUMPLOG")) {
            std::printf("peer request %u bytes: %08x %08x %08x %08x %08x %08x %08x%s\n",
                size, payload[0], payload[1], payload[2], payload[3], payload[4],
                payload[5], payload[6], shapeOk ? "" : "  BAD");
        }
        if (!shapeOk) { stats.badRequests.fetch_add(1, std::memory_order_relaxed); }
        const u32 messageId = payload[2];

        // The ack: header {size, 0, 0, 0, 0} then the 20-byte TLV payload
        // {kRequestService, 12, kMessageIdKey, 4, msgId} — no error key means
        // accepted.
        const u32 ackWriter = read(control, kHalf + kWriteIndex);
        volatile u32 *rx = channel.receive;
        rx[(ackWriter / 4)] = 20;
        rx[((ackWriter + 4) & mask) / 4] = 0;
        rx[((ackWriter + 8) & mask) / 4] = 0;
        rx[((ackWriter + 12) & mask) / 4] = 0;
        rx[((ackWriter + 16) & mask) / 4] = 0;
        const u32 ackPayload[5] = {0x00716572, 12, 0x2367736d, 4, messageId};
        for (u32 index = 0; index < 5; ++index) {
            rx[((ackWriter + kPacketHeaderBytes + 4 * index) & mask) / 4] = ackPayload[index];
        }
        const u32 ackEnd = (ackWriter + kPacketHeaderBytes + 20) & mask;
        write(control, kHalf + kWriteIndex, ackEnd);
        write(control, kHalf + kDataWritten, 1);
        write(control, kHalf + kMaskReceive, 0);
        // Done with the request: advance the transmit reader, drop written.
        write(control, kReadIndex, cursor);
        write(control, kDataWritten, 0);
        write(control, kDataRead, 1);
        stats.acks.fetch_add(1, std::memory_order_relaxed);
    }
}

bool runBindAndVotes(const char *what, bool presetOpen, unsigned *requests)
{
    resetFixture();
    const ChannelFixture channel = channelFixture();
    if (presetOpen) {
        // A channel the RPM left open (a warm reset): both halves READY with
        // empty fifos. bind() must adopt it instead of handshaking.
        write(channel.control, kStreamState, 2);
        write(channel.control, kDtr, 1);
        write(channel.control, kHalf + kStreamState, 2);
        write(channel.control, kHalf + kDtr, 1);
    }

    PeerStats stats = {};
    std::atomic<bool> stop(false);
    std::thread peer([&]() { peerLoop(stop, stats); });

    wire::RpmLink link;
    const bool bound = wire::bind(link);
    const bool voted = bound && wire::powerVotes(link);
    const std::string log = g_testLog();
    if (getenv("DUMPLOG")) { std::printf("LOG(%s):\n%s\n", what, log.c_str()); }

    stop.store(true);
    peer.join();

    expect(bound, what);
    if (!bound) { return false; }
    *requests = stats.requests.load();
    expect(stats.badRequests.load() == 0, "the peer saw no malformed requests");
    expect(stats.acks.load() >= *requests, "every request got an ack");
    expect(voted, "powerVotes ends with every vote acknowledged");
    expect(!logContainsIn(log, "votes held").empty(),
           "the boot-log verdict is votes held");
    return true;
}

}

int main()
{
    // A cold fixture: full discovery, full handshake, six votes, six acks.
    unsigned requests = 0;
    if (runBindAndVotes("bind opens the pipe against the simulated RPM", false,
                        &requests)) {
        expect(requests == 6,
               "the wire cast exactly the six bring-up votes (corner, 4 x pmco, clk2)");
    }
    {
        const u32 *doorbell = static_cast<const u32 *>(g_virtual(0xf900d008));
        expect(doorbell[0] >= 1, "the handshake and the votes rang the doorbell");
    }

    // A warm-reset fixture: the RPM left the channel open; the wire must
    // adopt the pipe (no handshake) and still cast the votes.
    unsigned adopted = 0;
    runBindAndVotes("bind adopts an RPM-open channel and still votes", true,
                    &adopted);
    expect(adopted == 6, "the adopted channel cast the same six votes");

    std::printf("Native RPM wire live peer: %u checks, %u failures "
                "(simulated RPM answers handshake + votes)\n", checks, failures);
    return failures != 0;
}
