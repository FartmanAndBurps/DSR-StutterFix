#pragma once

#include <windows.h>
#include <cstdint>

inline void* allocate_near_image(const uint8_t* image, uint32_t image_size, const uint8_t* site) {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const uintptr_t granularity = info.dwAllocationGranularity;
    const uintptr_t first = (reinterpret_cast<uintptr_t>(image) + image_size + granularity - 1) & ~(granularity - 1);
    const uintptr_t limit = reinterpret_cast<uintptr_t>(site) + 0x70000000ull;
    for (uintptr_t cursor = first; cursor < limit; cursor += granularity) {
        if (void* page = VirtualAlloc(reinterpret_cast<void*>(cursor), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
            return page;
        }
    }
    return nullptr;
}
