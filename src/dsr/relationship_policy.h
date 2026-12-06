#pragma once

#include <array>
#include <cstdint>

namespace relationship {

struct Snapshot {
    uint64_t generation = 0;
    const void* owner = nullptr;
    const void* list = nullptr;
    const void* head = nullptr;
    uint64_t count = 0;
    const void* context = nullptr;
    const void* user = nullptr;
    const void* friends = nullptr;
    uintptr_t steam_api = 0;
    uint64_t account = 0;
    std::array<uintptr_t, 5> steam_methods{};

    const char* difference_before_account(const Snapshot& other) const {
        if (generation != other.generation) return "lifecycle generation changed";
        if (owner != other.owner || list != other.list) return "stock owner or list changed";
        if (head != other.head || count != other.count) return "stock snapshot sentinel or count changed";
        if (context != other.context || user != other.user || friends != other.friends) return "Steam context changed";
        if (steam_api != other.steam_api) return "game Steam API DLL changed";
        if (steam_methods != other.steam_methods) return "Steam dispatch methods changed";
        return nullptr;
    }

    const char* difference(const Snapshot& other) const {
        if (const char* reason = difference_before_account(other)) return reason;
        if (account != other.account) return "active Steam account changed";
        return nullptr;
    }
};

// Owned by the verified stock refresh thread. Other threads only invalidate
// its generation. Default construction and every uncertain state run stock.
class Policy {
    Snapshot verified_{};

public:
    void invalidate() { verified_ = {}; }

    void complete_rebuild(const Snapshot& snapshot, bool verified) {
        verified_ = verified && snapshot.count != 0 ? snapshot : Snapshot{};
    }

    bool ready() const { return verified_.owner != nullptr; }

    const char* check_before_account(const Snapshot& current) const {
        return ready() ? verified_.difference_before_account(current) : nullptr;
    }

    bool use_live(const Snapshot& current, bool eligible, const char** rejection = nullptr) {
        const char* reason = !eligible ? "live state unavailable" :
                             !ready() ? "no verified stock snapshot" : verified_.difference(current);
        if (rejection) *rejection = reason;
        if (!reason) return true;
        invalidate();
        return false;
    }

    bool skip_periodic(const Snapshot& current, bool known_timer_call, bool eligible, const char** rejection = nullptr) {
        if (known_timer_call) return use_live(current, eligible, rejection);
        if (rejection) *rejection = "refresh caller is not the stock timer";
        invalidate();
        return false;
    }
};

template <typename CheckLive>
bool decision(bool stock, bool valid, CheckLive check_live) {
    return stock || (valid && check_live());
}

} // namespace relationship
