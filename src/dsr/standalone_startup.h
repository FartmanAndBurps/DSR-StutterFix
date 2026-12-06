#pragma once

#include "relationship_steam.h"
#include <cstring>

namespace standalone {

constexpr unsigned kMenuOwner = 0x1C88D98;
constexpr unsigned kLogoSlot = 0x1C8B098;
constexpr unsigned kLogoStep = 0x803330;
constexpr unsigned kLogoWaitStep = 0x803370;
constexpr unsigned kMenuFlagRead = 0x71ABD0;
constexpr unsigned kLogoFlag = 0x120;  // MenuMan+0x30+0x3C*4

inline bool stock_logo_path(const uint8_t* image) {
    constexpr uint8_t open[] = {0xBA,0x01,0,0,0,0x8D,0x4A,0x3B,0xE8,0xA1,0x78,0xF1,0xFF};
    constexpr uint8_t wait[] = {0xB9,0x3C,0,0,0,0xE8,0x4D,0x78,0xF1,0xFF,0x85,0xC0,0x75,0x07};
    constexpr uint8_t read[] = {0x48,0x8B,0x05,0xC1,0xE1,0x56,0x01,0x48,0x63,0xD1,0x8B,0x44,0x90,0x30,0xC3};
    return *reinterpret_cast<const void* const*>(image + kLogoSlot) == image + kLogoStep &&
           std::memcmp(image + kLogoStep + 0x12, open, sizeof(open)) == 0 &&
           std::memcmp(image + kLogoWaitStep + 9, wait, sizeof(wait)) == 0 &&
           std::memcmp(image + kMenuFlagRead, read, sizeof(read)) == 0;
}

inline uintptr_t active_logo_menu(const uint8_t* image) {
    const auto menu = *reinterpret_cast<const volatile uintptr_t*>(image + kMenuOwner);
    if (!menu || menu > UINTPTR_MAX - kLogoFlag) return 0;
    const auto* flag = reinterpret_cast<const volatile uint32_t*>(menu + kLogoFlag);
    return relationship::steam_detail::readable_range(const_cast<const uint32_t*>(flag), sizeof(*flag)) &&
           *flag == 1 ? menu : 0;
}

inline const char* install_rejection(const uint8_t* image, uintptr_t menu) {
    if (!stock_logo_path(image)) return "stock startup logo path unavailable; offline decision cannot be verified";
    // The worker has validated readability on this exact live startup menu.
    // With peers stopped, confirm only its identity and the stock flag.
    if (!menu || *reinterpret_cast<const volatile uintptr_t*>(image + kMenuOwner) != menu ||
        *reinterpret_cast<const volatile uint32_t*>(menu + kLogoFlag) != 1) {
        return "stock startup logos no longer active; offline decision may have passed";
    }
    return nullptr;
}

} // namespace standalone
