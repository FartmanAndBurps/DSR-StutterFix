#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace relationship {

using ContextInit = void** (*)(void*);

struct SteamInterfaces {
    void** context = nullptr;
    void* user = nullptr;
    void* friends = nullptr;
    std::array<uintptr_t, 5> methods{};
    const char* rejection = nullptr;

    explicit operator bool() const { return context && !rejection; }
};

namespace steam_detail {

inline bool region(const void* address, size_t size, MEMORY_BASIC_INFORMATION& memory) {
    if (!address || !VirtualQuery(address, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
        (memory.Protect & PAGE_GUARD)) return false;
    const auto offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(memory.BaseAddress);
    return offset < memory.RegionSize && size <= memory.RegionSize - offset;
}

inline bool readable(DWORD protection) {
    switch (protection & 0xFF) {
    case PAGE_READONLY:
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY: return true;
    default: return false;
    }
}

inline bool executable_image(const MEMORY_BASIC_INFORMATION& memory) {
    return memory.Type == MEM_IMAGE && (memory.Protect &
           (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

inline bool readable_range(const void* address, size_t size) {
    MEMORY_BASIC_INFORMATION memory{};
    return region(address, size, memory) && readable(memory.Protect);
}

inline const uintptr_t* checked_table(const void* object, size_t slots) {
    if (!readable_range(object, sizeof(void*))) return nullptr;
    const auto* table = *static_cast<const uintptr_t* const*>(object);
    return readable_range(table, slots * sizeof(*table)) ? table : nullptr;
}

// Reuse a region within a single inspection only. The next inspection checks
// the current slot contents and mappings again.
inline bool checked_targets(const std::array<uintptr_t, 5>& methods) {
    MEMORY_BASIC_INFORMATION memory{};
    for (const auto method : methods) {
        if (!method) return false;
        const auto offset = method - reinterpret_cast<uintptr_t>(memory.BaseAddress);
        if (offset >= memory.RegionSize &&
            (!region(reinterpret_cast<const void*>(method), 1, memory) || !executable_image(memory))) return false;
    }
    return true;
}

template <typename Fn>
Fn checked_export(HMODULE module, const char* name, const uint8_t* expected = nullptr, size_t size = 0) {
    const auto address = reinterpret_cast<const void*>(GetProcAddress(module, name));
    MEMORY_BASIC_INFORMATION memory{};
    if (!region(address, size ? size : 1, memory) || memory.AllocationBase != module || !executable_image(memory)) {
        return nullptr;
    }
    if (expected && (!readable(memory.Protect) || std::memcmp(address, expected, size))) return nullptr;
    return reinterpret_cast<Fn>(const_cast<void*>(address));
}

} // namespace steam_detail

// The game build supplies SteamUser019 in slot 1 and SteamFriends015 in slot 2.
// The audited flat wrappers dispatch through precisely these vtable slots.
inline SteamInterfaces check_steam_interfaces(void** context) {
    using namespace steam_detail;
    if (!readable_range(context, 3 * sizeof(void*))) return {nullptr, nullptr, nullptr, {}, "Steam context unavailable"};
    const auto* user = checked_table(context[1], 3);
    const auto* friends = checked_table(context[2], 18);
    if (!user || !friends) return {nullptr, nullptr, nullptr, {}, "Steam object or vtable unavailable"};
    const std::array<uintptr_t, 5> methods{friends[3], friends[4], friends[17], user[1], user[2]};
    if (!checked_targets(methods)) return {nullptr, nullptr, nullptr, {}, "Steam dispatch method is outside an executable image"};
    return {context, context[1], context[2], methods};
}

// Holds only the game's already loaded flat exports. No FPS host or Steam
// initialization dependency. Ephemeral interface objects are supplied by callers.
class SteamApi {
    using Count = int (*)(void*, int);
    using IndexedId = uint64_t (*)(void*, int, int);
    using HasFriend = bool (*)(void*, uint64_t, int);
    using LoggedOn = bool (*)(void*);
    using AccountId = uint64_t (*)(void*);

    HMODULE module_ = nullptr;
    ContextInit context_init_ = nullptr;
    Count count_ = nullptr;
    IndexedId indexed_id_ = nullptr;
    HasFriend has_friend_ = nullptr;
    LoggedOn logged_on_ = nullptr;
    AccountId account_id_ = nullptr;

public:
    bool bind(HMODULE module, ContextInit stock_init) {
        *this = {};
        if (!module || !stock_init) return false;
        using steam_detail::checked_export;
        SteamApi api;
        api.context_init_ = checked_export<ContextInit>(module, "SteamInternal_ContextInit");
        if (api.context_init_ != stock_init) return false;

        // Fingerprint the complete adapter bodies in the game-bundled DLL.
        // Index and account translate the Win64 virtual return into a scalar.
        constexpr uint8_t count[] = {0x48,0x8B,0x01,0x48,0xFF,0x60,0x18};
        constexpr uint8_t indexed[] = {0x48,0x83,0xEC,0x28,0x48,0x8B,0x01,0x45,0x8B,0xC8,0x44,0x8B,0xC2,
                                       0x48,0x8D,0x54,0x24,0x30,0xFF,0x50,0x20,0x48,0x8B,0x00,0x48,0x83,0xC4,0x28,0xC3};
        constexpr uint8_t has_friend[] = {0x48,0x83,0xEC,0x28,0x48,0x8B,0x01,0xFF,0x90,0x88,0,0,0,0x48,0x83,0xC4,0x28,0xC3};
        constexpr uint8_t logged_on[] = {0x48,0x8B,0x01,0x48,0xFF,0x60,0x08};
        constexpr uint8_t account[] = {0x48,0x83,0xEC,0x28,0x48,0x8B,0x01,0x48,0x8D,0x54,0x24,0x30,0xFF,0x50,0x10,
                                       0x48,0x8B,0x00,0x48,0x83,0xC4,0x28,0xC3};
        api.count_ = checked_export<Count>(module, "SteamAPI_ISteamFriends_GetFriendCount", count, sizeof(count));
        api.indexed_id_ = checked_export<IndexedId>(module, "SteamAPI_ISteamFriends_GetFriendByIndex", indexed, sizeof(indexed));
        api.has_friend_ = checked_export<HasFriend>(module, "SteamAPI_ISteamFriends_HasFriend", has_friend, sizeof(has_friend));
        api.logged_on_ = checked_export<LoggedOn>(module, "SteamAPI_ISteamUser_BLoggedOn", logged_on, sizeof(logged_on));
        api.account_id_ = checked_export<AccountId>(module, "SteamAPI_ISteamUser_GetSteamID", account, sizeof(account));
        if (!api.count_ || !api.indexed_id_ || !api.has_friend_ || !api.logged_on_ || !api.account_id_) return false;
        api.module_ = module;
        *this = api;
        return true;
    }

    HMODULE module() const { return module_; }

    SteamInterfaces interfaces(ContextInit stock_init, void* stock_context) const {
        if (!module_ || GetModuleHandleW(L"steam_api64.dll") != module_) {
            return {nullptr, nullptr, nullptr, {}, "game Steam API DLL absent or changed"};
        }
        if (stock_init != context_init_) return {nullptr, nullptr, nullptr, {}, "stock Steam context initializer changed"};
        return check_steam_interfaces(context_init_(stock_context));
    }

    int count(const SteamInterfaces& live, int flags) const { return count_(live.friends, flags); }
    uint64_t indexed_id(const SteamInterfaces& live, int index, int flags) const { return indexed_id_(live.friends, index, flags); }
    bool has_friend(const SteamInterfaces& live, uint64_t id, int flags) const { return has_friend_(live.friends, id, flags); }
    bool logged_on(const SteamInterfaces& live) const { return logged_on_(live.user); }
    uint64_t account_id(const SteamInterfaces& live) const { return account_id_(live.user); }
};

} // namespace relationship
