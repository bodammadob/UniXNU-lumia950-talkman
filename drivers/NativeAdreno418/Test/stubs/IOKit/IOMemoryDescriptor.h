// Host-test stub for IOMemoryDescriptor: every mapping backs onto a fixture
// buffer keyed by physical address, so a test can place a synthetic SMEM at
// 0x6a00000, an aux region at 0xfc428000 and a doorbell at 0xf900d008 and let
// the real code map and touch them.
#pragma once
#include "IOLib.h"
#include <cstdlib>
#include <map>
#include <vector>
#include <cstdlib>
#include <cstddef>



inline std::map<unsigned long long, void *> &g_fixtures()
{
    static std::map<unsigned long long, void *> fixtures;
    return fixtures;
}

inline void g_placeFixture(unsigned long long physical, unsigned bytes)
{
    void *&slot = g_fixtures()[physical];
    if (!slot) { posix_memalign(&slot, 4096, bytes + 4096 + (physical & 0xfff)); }
}

// The virtual base the stub mapping hands out: it must preserve the page
// offset of the physical address, exactly like a real device mapping, or
// layout checks that compare virtual and physical page offsets diverge.
inline void *g_virtual(unsigned long long physical)
{
    return static_cast<unsigned char *>(g_fixtures()[physical]) + (physical & 0xfff);
}

class IOMemoryMap;

// Maps that a window never released (a bind that refused early) would be
// unreachable at exit and LeakSanitizer would report them; the arena keeps
// every map reachable, which is enough.
inline std::vector<IOMemoryMap *> &g_mapArena()
{
    // Heap-allocated and deliberately never destroyed: a function-local
    // static vector would run its destructor before LeakSanitizer scans,
    // freeing the very pointers that keep the maps reachable.
    static std::vector<IOMemoryMap *> *arena = new std::vector<IOMemoryMap *>();
    return *arena;
}

class IOMemoryMap {
public:
    IOMemoryMap(unsigned long long physical, unsigned long bytes) :
        physical(physical), bytes(bytes) { g_mapArena().push_back(this); }
    void *getVirtualAddress()
    {
        void *&slot = g_fixtures()[physical];
        if (!slot) { posix_memalign(&slot, 4096, bytes + 4096 + (physical & 0xfff)); }
        return static_cast<char *>(slot) + (physical & 0xfff);
    }
    unsigned long getLength() { return bytes; }
    void release() {}

private:
    unsigned long long physical;
    unsigned long bytes;
};

class IOMemoryDescriptor {
public:
    static IOMemoryDescriptor *withPhysicalAddress(unsigned long long physical,
                                                   unsigned long bytes, unsigned)
    {
        return new IOMemoryDescriptor(physical, bytes);
    }
    IOMemoryMap *map(unsigned) { return new IOMemoryMap(physical, bytes); }
    void release() { delete this; }

private:
    IOMemoryDescriptor(unsigned long long physical, unsigned long bytes) :
        physical(physical), bytes(bytes) {}
    unsigned long long physical;
    unsigned long bytes;
};


