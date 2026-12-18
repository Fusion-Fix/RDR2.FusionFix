module;

#include <common.hxx>
#include "FixSettings.hpp"

export module memory;

import common;

// MEMORY.HeapSize: the size of the game's main heap in MB, 0 keeps the game's own 692 MB. Heavily modded games run out
// of it. The size is set before the game creates the heap, as the plugin loads.
class Memory
{
public:
    Memory()
    {
        const int heapSize = FixSettings().Int("MEMORY.HeapSize");
        if (heapSize <= 0)
            return;

        // The main heap's creation: mov edx, size
        auto pattern = hook::pattern("75 ? 41 B1 01 45 33 C0 BA ? ? ? ? 49 8B CE");
        const uint32_t size = uint32_t(std::clamp(heapSize, 692, 4092)) * 1024u * 1024u;
        injector::WriteMemory<uint32_t>(pattern.get_first(9), size, true);
    }
} Memory;
