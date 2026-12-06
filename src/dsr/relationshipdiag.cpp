#include "relationshipdiag.h"

#if FPSU_DIAGNOSTICS
#include "log.h"
#include "relationship_policy.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include "relationship_steam.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace {

using Wide = bool (*)(void*, const wchar_t*);
using Narrow = bool (*)(void*, const char*);
using Numeric = bool (*)(void*, uint64_t);
using Refresh = void (*)(void*, float);
using OwnerSwitch = void (*)(void*);
using NetworkCheckConstructor = void* (*)(void*);
using SetGameMode = void (*)(uint8_t);
using relationship::ContextInit;
using relationship::SteamInterfaces;

constexpr uint32_t kContext = 0x1A25020;
constexpr uint32_t kContextIat = 0x201896C;
constexpr uint32_t kOwner = 0x1C7D010;
constexpr uint32_t kGameMan = 0x1C74E08;
constexpr uint32_t kGameDataMan = 0x1C8A530;
constexpr uint32_t kTimerReturn = 0x503C3D;
constexpr uint32_t kWideParser = 0xD92E70;
constexpr uint32_t kNarrowParser = 0xD92A90;
constexpr int kRelationshipFlags = 0x601;
constexpr int kIgnored = 0x200;
constexpr unsigned kFramesPerReport = 240;
constexpr unsigned kCoreHookCount = 6;
constexpr unsigned kHookCount = kCoreHookCount + 2;
constexpr uint32_t kSetGameMode = 0x2CB0C0;
constexpr uint32_t kOfflineCall = 0x803D96;
constexpr uint32_t kLoginStep = 0x803DD0;
constexpr uint32_t kLoginStepSlot = 0x1C8B1F0;
constexpr uint32_t kLoginCall = 0x803E4F;
constexpr uint32_t kNetworkCheckConstructor = 0x28A330;
constexpr unsigned kCodeStride = 64;
constexpr unsigned kRelayOffset = 32;
constexpr unsigned kUnwindOffset = 48;
constexpr DWORD kThreadAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;

uint8_t* g_image = nullptr;
Wide g_wide = nullptr;
Narrow g_narrow = nullptr;
Numeric g_numeric = nullptr;
Refresh g_refresh = nullptr;
OwnerSwitch g_arm = nullptr;
OwnerSwitch g_pause = nullptr;
relationship::SteamApi g_steam;
uint64_t g_frequency = 0;

std::atomic<bool> g_active{false};
bool g_on_demand = false;
bool g_observe_stock_launch = false;
std::atomic<bool> g_login_requested{false};
std::atomic<bool> g_offline_launch{false};
std::atomic<uint64_t> g_generation{1};
std::atomic<bool> g_foreign_lookup{false};
relationship::Policy g_policy;
std::atomic<bool> g_multiple_refresh_threads{false};
std::atomic<bool> g_query_ready{false};
std::atomic<DWORD> g_refresh_thread{0};
std::atomic<unsigned> g_refresh_number{0};
std::atomic<unsigned> g_arm_number{0};
std::atomic<unsigned> g_pause_number{0};
std::atomic<unsigned> g_frame_number{0};
std::array<RUNTIME_FUNCTION, 4> g_unwind{};

struct Metrics {
    unsigned queries = 0;
    unsigned union_queries = 0;
    unsigned same = 0;
    unsigned stock_only = 0;
    unsigned live_only = 0;
    unsigned invalid = 0;
    unsigned unavailable = 0;
    unsigned other_thread = 0;
    unsigned spans_present = 0;
    uint64_t total_ticks = 0;
    uint64_t union_ticks = 0;
    uint64_t max_ticks = 0;
};

struct Window {
    Metrics totals[3]{};
    unsigned batches[6]{};
    unsigned max_batch = 0;
    unsigned max_membership_batch = 0;
    unsigned max_union_batch = 0;
    uint64_t max_batch_ticks = 0;
    uint64_t max_union_batch_ticks = 0;
    unsigned count = 0;
};

struct ThreadObservation {
    DWORD id = 0;
    unsigned roles = 0;
};

SRWLOCK g_metrics_lock = SRWLOCK_INIT;
Metrics g_pending[3]{};
Window g_window{};
std::array<ThreadObservation, 32> g_thread_roles{};
bool g_thread_overflow = false;

void accumulate(Metrics& out, const Metrics& sample) {
    out.queries += sample.queries;
    out.union_queries += sample.union_queries;
    out.same += sample.same;
    out.stock_only += sample.stock_only;
    out.live_only += sample.live_only;
    out.invalid += sample.invalid;
    out.unavailable += sample.unavailable;
    out.other_thread += sample.other_thread;
    out.spans_present += sample.spans_present;
    out.total_ticks += sample.total_ticks;
    out.union_ticks += sample.union_ticks;
    out.max_ticks = std::max(out.max_ticks, sample.max_ticks);
}

void observe_thread(DWORD tid, unsigned role, const char* name) {
    bool first = false;
    bool overflow = false;
    AcquireSRWLockExclusive(&g_metrics_lock);
    for (auto& observed : g_thread_roles) {
        if (observed.id != 0 && observed.id != tid) continue;
        observed.id = tid;
        first = (observed.roles & role) == 0;
        observed.roles |= role;
        tid = 0;
        break;
    }
    if (tid && !g_thread_overflow) {
        g_thread_overflow = overflow = true;
    }
    ReleaseSRWLockExclusive(&g_metrics_lock);
    if (first) LOG_INFO("RelationshipDiagnostics thread: role=%s tid=%lu", name, GetCurrentThreadId());
    if (overflow) LOG_INFO("RelationshipDiagnostics: thread identity table is full");
}

double micros(uint64_t ticks) {
    return 1000000.0 * static_cast<double>(ticks) / static_cast<double>(g_frequency);
}

// Build 10943698 checks at RVAs 0x107F7E7..0x107F849.
bool valid_id(uint64_t id) {
    const unsigned type = (id >> 52) & 15;
    const unsigned universe = id >> 56;
    const unsigned instance = (id >> 32) & 0xFFFFF;
    const auto account = static_cast<uint32_t>(id);
    return type >= 1 && type <= 10 && universe >= 1 && universe <= 4 &&
           (type != 1 || (account && instance <= 4)) &&
           (type != 7 || (account && instance == 0)) &&
           (type != 3 || account);
}

SteamInterfaces steam_interfaces() {
    // Reacquire stock's context on its own observed refresh thread.
    return g_steam.interfaces(*reinterpret_cast<const ContextInit*>(g_image + kContextIat), g_image + kContext);
}

template <class T>
T field(const void* object, unsigned offset) {
    return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(object) + offset);
}

const char* offline_rejection() {
    if (g_observe_stock_launch && g_login_requested.load(std::memory_order_acquire)) return "stock login requested";
    if (!g_offline_launch.load(std::memory_order_acquire)) return "offline launch not confirmed";
    const void* game = field<void*>(g_image, kGameMan);
    if (!game || field<uint8_t>(game, 0xB7D) != 0) return "stock offline state unavailable";
    if (GetModuleHandleW(L"ds1sc.dll")) return "Seamless Co-op loaded";
    if (g_observe_stock_launch) {
        using relationship::steam_detail::readable_range;
        const auto* data = field<const uint8_t*>(g_image, kGameDataMan);
        if (!data || !readable_range(data + 0x58, sizeof(void*))) return "stock network options unavailable";
        const auto* options = field<const uint8_t*>(data, 0x58);
        if (!options || !readable_range(options + 0x3F, 1)) return "stock network options unavailable";
        if (options[0x3F] != 0) return "stock launch setting is online";
    }
    return nullptr;
}

struct LiveState {
    relationship::Snapshot snapshot{};
    SteamInterfaces steam{};
    const char* rejection = nullptr;
};

LiveState inspect_live(void* list) {
    if (g_multiple_refresh_threads.load(std::memory_order_acquire)) return {{}, {}, "refresh thread changed"};
    if (g_foreign_lookup.load(std::memory_order_acquire)) return {{}, {}, "membership ran on a different thread"};
    if (const char* reason = offline_rejection()) return {{}, {}, reason};
    const auto generation = g_generation.load(std::memory_order_acquire);
    const void* owner = field<void*>(g_image, kOwner);
    if (!owner || !list || field<void*>(owner, 0x320) != list) return {{}, {}, "stock owner or list unavailable"};
    if (field<uint8_t>(owner, 0x36C) != 1) return {{}, {}, "stock timer disabled"};
    if (field<int>(owner, 0x368) != 0) return {{}, {}, "stock refresh failure state"};
    const auto steam = steam_interfaces();
    if (!steam) return {{}, {}, steam.rejection};
    relationship::Snapshot snapshot{generation, owner, list, field<void*>(list, 0x10), field<uint64_t>(list, 0x18),
                                    steam.context, steam.user, steam.friends, reinterpret_cast<uintptr_t>(g_steam.module()),
                                    0, steam.methods};
    if (const char* reason = g_policy.check_before_account(snapshot)) return {{}, {}, reason};
    if (!g_steam.logged_on(steam)) return {{}, {}, "Steam disconnected"};
    snapshot.account = g_steam.account_id(steam);
    if (!valid_id(snapshot.account)) return {{}, {}, "Steam account unavailable"};
    if (g_generation.load(std::memory_order_acquire) != generation) return {{}, {}, "lifecycle changed during validation"};
    return {snapshot, steam};
}

bool verify_rebuilt_list(void* list, const LiveState& live) {
    if (!live.steam || !live.snapshot.head || !live.snapshot.count) return false;
    const int count = g_steam.count(live.steam, kRelationshipFlags);
    if (count <= 0 || static_cast<uint64_t>(count) != live.snapshot.count) return false;
    const uint64_t witness = g_steam.indexed_id(live.steam, 0, kRelationshipFlags);
    return valid_id(witness) && g_numeric(list, witness) && g_steam.has_friend(live.steam, witness, kRelationshipFlags) &&
           g_generation.load(std::memory_order_acquire) == live.snapshot.generation;
}

bool lookup_on_stock_thread() {
    const DWORD owner = g_refresh_thread.load(std::memory_order_acquire);
    if (!owner) return false;
    if (GetCurrentThreadId() == owner) return true;
    if (!g_foreign_lookup.exchange(true, std::memory_order_acq_rel)) {
        g_generation.fetch_add(1, std::memory_order_acq_rel);
        LOG_INFO("RelationshipFix: stock membership ran on another thread; reverting to stock polling");
    }
    return false;
}

bool union_miss(void* list, uint64_t id) {
    if (!g_policy.ready()) return false;
    const auto live = inspect_live(list);
    const char* reason = nullptr;
    if (!g_policy.use_live(live.snapshot, bool(live.steam), &reason)) {
        LOG_INFO("RelationshipFix: live state uncertain on membership; reverting to stock polling; reason=%s",
                 live.rejection ? live.rejection : reason);
        return false;
    }
    return g_steam.has_friend(live.steam, id, kRelationshipFlags);
}

void record(unsigned route, uint64_t id, bool stock) {
    static const char* const names[] = {"wide", "narrow", "numeric"};
    const DWORD tid = GetCurrentThreadId();
    observe_thread(tid, 1u << route, names[route]);
    Metrics sample{};
    if (!valid_id(id)) {
        sample.invalid = 1;
    } else if (tid != g_refresh_thread.load(std::memory_order_acquire) ||
               g_multiple_refresh_threads.load(std::memory_order_acquire)) {
        sample.other_thread = 1;
    } else if (!g_query_ready.load(std::memory_order_acquire)) {
        sample.unavailable = 1;
    } else {
        if (const auto steam = steam_interfaces()) {
            const unsigned frame = g_frame_number.load(std::memory_order_relaxed);
            LARGE_INTEGER begin{}, end{};
            QueryPerformanceCounter(&begin);
            const bool live = g_steam.has_friend(steam, id, kRelationshipFlags);
            QueryPerformanceCounter(&end);
            sample.queries = 1;
            sample.union_queries = !stock;
            sample.same = stock == live;
            sample.stock_only = stock && !live;
            sample.live_only = live && !stock;
            sample.spans_present = frame != g_frame_number.load(std::memory_order_relaxed);
            sample.total_ticks = sample.max_ticks = static_cast<uint64_t>(end.QuadPart - begin.QuadPart);
            sample.union_ticks = stock ? 0 : sample.total_ticks;
        } else {
            sample.unavailable = 1;
        }
    }

    AcquireSRWLockExclusive(&g_metrics_lock);
    accumulate(g_pending[route], sample);
    ReleaseSRWLockExclusive(&g_metrics_lock);
}

template <class Char>
uint64_t parsed_id(const Char* text, uint32_t rva) {
    uint64_t id = 0;
    if (text) {
        // A second read by the same stock parser, after the stock decision.
        // Its output is for measurement only.
        const auto parse = reinterpret_cast<bool (*)(const Char*, uint64_t*, int)>(g_image + rva);
        if (!parse(text, &id, 16)) return 0;
    }
    return id;
}

bool wide_hook(void* list, const wchar_t* text) {
    const bool stock = g_wide(list, text);
    if (!g_active.load(std::memory_order_acquire)) return stock;
    if (g_on_demand) {
        if (!lookup_on_stock_thread() || stock) return stock;
        const uint64_t id = parsed_id(text, kWideParser);
        return relationship::decision(stock, valid_id(id), [&] { return union_miss(list, id); });
    }
    record(0, parsed_id(text, kWideParser), stock);
    return stock;
}

bool narrow_hook(void* list, const char* text) {
    const bool stock = g_narrow(list, text);
    if (!g_active.load(std::memory_order_acquire)) return stock;
    if (g_on_demand) {
        if (!lookup_on_stock_thread() || stock) return stock;
        const uint64_t id = parsed_id(text, kNarrowParser);
        return relationship::decision(stock, valid_id(id), [&] { return union_miss(list, id); });
    }
    record(1, parsed_id(text, kNarrowParser), stock);
    return stock;
}

bool numeric_hook(void* list, uint64_t id) {
    const bool stock = g_numeric(list, id);
    if (!g_active.load(std::memory_order_acquire)) return stock;
    if (g_on_demand) {
        if (!lookup_on_stock_thread()) return stock;
        return relationship::decision(stock, valid_id(id), [&] { return union_miss(list, id); });
    }
    record(2, id, stock);
    return stock;
}

const char* probe_ignored(void* list, const SteamInterfaces& steam) {
    const int count = g_steam.count(steam, kIgnored);
    if (count < 0) return "indexed relationship state unavailable";
    if (count == 0) return "no existing Ignored entries";
    uint64_t id = 0;
    for (int index = 0; index < std::min(count, 4); ++index) {
        const uint64_t candidate = g_steam.indexed_id(steam, index, kIgnored);
        if (valid_id(candidate)) {
            id = candidate;
            break;
        }
    }
    if (!id) return "no valid ID among the first four Ignored entries";

    char narrow[17]{};
    wchar_t wide[17]{};
    std::snprintf(narrow, sizeof(narrow), "%016llX", static_cast<unsigned long long>(id));
    for (size_t i = 0; i < std::size(wide); ++i) wide[i] = narrow[i];
    const unsigned stock_paths = unsigned(g_wide(list, wide)) | (unsigned(g_narrow(list, narrow)) << 1) |
                                 (unsigned(g_numeric(list, id)) << 2);
    const bool live = g_steam.has_friend(steam, id, kRelationshipFlags);
    const bool live_ignored = g_steam.has_friend(steam, id, kIgnored);

    // The bounded repeated sample stays separate from organic route metrics.
    const unsigned batches[] = {1, 4, 16};
    unsigned changed = 0;
    std::array<uint64_t, std::size(batches)> sums{}, peaks{};
    for (size_t batch = 0; batch < std::size(batches); ++batch) {
        for (unsigned sample = 0; sample < batches[batch]; ++sample) {
            LARGE_INTEGER begin{}, end{};
            QueryPerformanceCounter(&begin);
            const bool answer = g_steam.has_friend(steam, id, kRelationshipFlags);
            QueryPerformanceCounter(&end);
            changed += answer != live;
            const auto ticks = static_cast<uint64_t>(end.QuadPart - begin.QuadPart);
            sums[batch] += ticks;
            peaks[batch] = std::max(peaks[batch], ticks);
        }
    }
    const auto check = steam_interfaces();
    if (!check || check.context != steam.context || check.user != steam.user || check.friends != steam.friends ||
        check.methods != steam.methods) return "Steam context changed during sample";
    if (!g_steam.logged_on(check)) return "Steam login became unavailable during sample";
    if (changed) return "live combined-mask answer changed during sample";
    LOG_INFO("RelationshipDiagnostics fixture: indexed_flag=0x200 stock_paths=0x%x live=%d live_ignored=%d thread=%lu",
             stock_paths, int(live), int(live_ignored), GetCurrentThreadId());
    for (size_t batch = 0; batch < std::size(batches); ++batch) {
        LOG_INFO("RelationshipDiagnostics fixture: n=%u mean_us=%.2f max_us=%.2f total_query_us=%.2f",
                 batches[batch], micros(sums[batch]) / batches[batch], micros(peaks[batch]), micros(sums[batch]));
    }
    return nullptr;
}

struct OwnerState {
    int enabled = -1;
    int failures = -1;
    uint64_t members = 0;
    double elapsed = 0;
};

OwnerState owner_state(const void* owner, const void* list) {
    OwnerState result{};
    if (owner && field<void*>(owner, 0x320) == list) {
        result.enabled = field<uint8_t>(owner, 0x36C);
        result.failures = field<int>(owner, 0x368);
    }
    if (list) {
        result.members = field<uint64_t>(list, 0x18);
        result.elapsed = field<float>(list, 0x24);
    }
    return result;
}

void on_demand_refresh(void* list, float delta, bool known_timer_call) {
    const DWORD tid = GetCurrentThreadId();
    DWORD first = 0;
    if (!g_refresh_thread.compare_exchange_strong(first, tid) && first != tid) {
        if (!g_multiple_refresh_threads.exchange(true, std::memory_order_acq_rel)) {
            g_generation.fetch_add(1, std::memory_order_acq_rel);
            LOG_INFO("RelationshipFix: stock refresh changed threads; reverting to stock polling");
        }
        g_refresh(list, delta);
        return;
    }

    if (g_policy.ready()) {
        const auto live = known_timer_call ? inspect_live(list) : LiveState{};
        const char* reason = nullptr;
        if (g_policy.skip_periodic(live.snapshot, known_timer_call, bool(live.steam), &reason)) {
            LOG_INFO("RelationshipFix: skipped verified periodic refresh");
            return;
        }
        LOG_INFO("RelationshipFix: verification expired; running stock rebuild; reason=%s",
                 live.rejection ? live.rejection : reason);
    }

    const auto generation = g_generation.load(std::memory_order_acquire);
    g_refresh(list, delta);
    const auto live = known_timer_call ? inspect_live(list) : LiveState{};
    const bool verified = live.snapshot.generation == generation && verify_rebuilt_list(list, live);
    g_policy.complete_rebuild(live.snapshot, verified);
    LOG_INFO("RelationshipFix: stock rebuild completed; snapshot_verified=%d%s%s", int(verified),
             live.rejection ? " reason=" : "", live.rejection ? live.rejection : "");
}

void refresh_hook(void* list, float delta) {
    if (!g_active.load(std::memory_order_acquire)) {
        g_refresh(list, delta);
        return;
    }
    if (g_on_demand) {
#if defined(_MSC_VER)
        const auto caller = _ReturnAddress();
#else
        const auto caller = __builtin_extract_return_addr(__builtin_return_address(0));
#endif
        on_demand_refresh(list, delta, caller == g_image + kTimerReturn);
        return;
    }
    const DWORD tid = GetCurrentThreadId();
    observe_thread(tid, 1u << 3, "refresh");
    DWORD first_thread = 0;
    if (!g_refresh_thread.compare_exchange_strong(first_thread, tid) && first_thread != tid &&
        !g_multiple_refresh_threads.exchange(true)) {
        LOG_INFO("RelationshipDiagnostics: refresh moved threads, live comparisons disabled");
    }
    const auto before = owner_state(field<void*>(g_image, kOwner), list);
    g_query_ready.store(false, std::memory_order_release);
    const unsigned attempt = g_refresh_number.fetch_add(1, std::memory_order_relaxed) + 1;
    const unsigned armed = g_arm_number.load(std::memory_order_acquire);
    const unsigned present = g_frame_number.load(std::memory_order_relaxed);
    LARGE_INTEGER begin{}, end{};
    QueryPerformanceCounter(&begin);
    g_refresh(list, delta);
    QueryPerformanceCounter(&end);
    const auto after = owner_state(field<void*>(g_image, kOwner), list);
    const auto steam = steam_interfaces();
    // The existing SteamUser pointer in this context is sampled only on stock refresh.
    const int logged_on = steam ? int(g_steam.logged_on(steam)) : -1;
    g_query_ready.store(steam && logged_on == 1, std::memory_order_release);
    LOG_INFO("RelationshipDiagnostics refresh: n=%u arm=%u thread=%lu timer=%d->%d failures=%d->%d "
             "members=%llu->%llu stock_ms=%.3f verified_friends=%d steam_logged_on=%d "
             "tick_delta_ms=%.6f present=%u begin_ms=%.3f",
             attempt, armed, tid, before.enabled, after.enabled, before.failures, after.failures,
             static_cast<unsigned long long>(before.members), static_cast<unsigned long long>(after.members),
             micros(end.QuadPart - begin.QuadPart) / 1000.0, int(bool(steam)), logged_on,
             static_cast<double>(delta) * 1000.0, present, micros(begin.QuadPart) / 1000.0);
    static std::atomic<bool> fixture_finished{false};
    if (fixture_finished.load(std::memory_order_acquire)) return;
    const char* skip = nullptr;
    if (g_multiple_refresh_threads.load(std::memory_order_acquire)) skip = "stock refresh has multiple owner threads";
    else if (!steam) skip = steam.rejection;
    else if (logged_on == 0) skip = "Steam client disconnected";
    else if (after.enabled != 1) skip = "stock refresh owner or timer unavailable";
    else if (after.failures != 0) skip = "stock refresh failed";
    else if (after.members == 0) skip = "stock snapshot empty";
    if (skip) {
        LOG_INFO("RelationshipDiagnostics fixture: skipped refresh=%u reason=%s", attempt, skip);
        return;
    }
    if (fixture_finished.exchange(true, std::memory_order_acq_rel)) return;
    if (const char* reason = probe_ignored(list, steam)) {
        LOG_INFO("RelationshipDiagnostics fixture: skipped refresh=%u reason=%s", attempt, reason);
    }
}

void log_switch(void* owner, OwnerSwitch call, bool arm) {
    if (!g_active.load(std::memory_order_acquire)) {
        call(owner);
        return;
    }
    if (g_on_demand) {
        const auto generation = g_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
        call(owner);
        LOG_INFO("RelationshipFix: lifecycle=%s generation=%llu", arm ? "arm" : "pause",
                 static_cast<unsigned long long>(generation));
        return;
    }
    g_query_ready.store(false, std::memory_order_release);
    const auto before = owner_state(owner, field<void*>(owner, 0x320));
    call(owner);
    const auto after = owner_state(owner, field<void*>(owner, 0x320));
    const unsigned number = (arm ? g_arm_number : g_pause_number).fetch_add(1, std::memory_order_release) + 1;
    LOG_INFO("RelationshipDiagnostics %s: n=%u thread=%lu enable=%d->%d elapsed=%.3f->%.3f members=%llu->%llu",
             arm ? "arm" : "pause", number, GetCurrentThreadId(), before.enabled, after.enabled,
             before.elapsed, after.elapsed, static_cast<unsigned long long>(before.members),
             static_cast<unsigned long long>(after.members));
}

void arm_hook(void* owner) { log_switch(owner, g_arm, true); }
void pause_hook(void* owner) { log_switch(owner, g_pause, false); }

void stock_offline_call(uint8_t mode) {
    // The verified CALL instruction is in the offline branch. Keep the
    // original setter and its arguments, then publish the observed result.
    reinterpret_cast<SetGameMode>(g_image + kSetGameMode)(mode);
    relationship_offline_launch(mode == 0);
}

void* stock_login_call(void* task) {
    // Stock title step 0x2E constructs NetworkCheckStep here before it
    // submits the job. The generic queue also serves ordinary save tasks.
    if (!g_login_requested.exchange(true, std::memory_order_acq_rel)) {
        relationship_offline_launch(false);
        LOG_INFO("RelationshipFix: stock login requested; using stock polling for this process");
    }
    return reinterpret_cast<NetworkCheckConstructor>(g_image + kNetworkCheckConstructor)(task);
}

struct Hook {
    uint32_t rva;
    unsigned prefix;
    std::array<uint8_t, 16> entry;
    uintptr_t replacement;
    std::array<uint8_t, 8> unwind;
    bool call_site = false;
};

const std::array<Hook, kHookCount> kHooks{{
    {0x503C50, 6, {0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xC2,0x48,0x8B,0xD9,0x48,0x85,0xD2,0x74},
     reinterpret_cast<uintptr_t>(wide_hook), {1,6,2,0,6,0x32,2,0x30}},
    {0x503CC0, 6, {0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xC2,0x48,0x8B,0xD9,0x48,0x85,0xD2,0x74},
     reinterpret_cast<uintptr_t>(narrow_hook), {1,6,2,0,6,0x32,2,0x30}},
    {0x503D30, 7, {0x4C,0x8B,0x41,0x10,0x49,0x8B,0x08,0x49,0x3B,0xC8,0x74,0x12,0x0F,0x1F,0x40,0x00},
     reinterpret_cast<uintptr_t>(numeric_hook), {}},
    {0x503E70, 6, {0x48,0x8B,0xC4,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xEC,0x50,0x48,0xC7,0x40,0xB8},
     reinterpret_cast<uintptr_t>(refresh_hook), {1,6,2,0,6,0xE0,4,0x70}},
    {0x50FE00, 7, {0xC6,0x81,0x6C,0x03,0x00,0x00,0x01,0x48,0x8B,0x89,0x20,0x03,0x00,0x00,0x48,0x85},
     reinterpret_cast<uintptr_t>(arm_hook), {}},
    {0x50FDF0, 7, {0xC6,0x81,0x6C,0x03,0x00,0x00,0x00,0xC3,0x64,0xE1,0x05,0x3C,0x00,0x00,0x00,0x00},
     reinterpret_cast<uintptr_t>(pause_hook), {}},
    {kLoginCall, 5, {0xE8,0xDC,0x64,0xA8,0xFF,0x48,0x8B,0xD8,0x45,0x33,0xC9,0x4C,0x8B,0xC3,0x41,0x8D},
     reinterpret_cast<uintptr_t>(stock_login_call), {}, true},
    {kOfflineCall, 5, {0xE8,0x25,0x73,0xAC,0xFF,0x48,0x8B,0x05,0xFE,0x6B,0x48,0x01,0xC6,0x40,0x0A,0x00},
     reinterpret_cast<uintptr_t>(stock_offline_call), {}, true},
}};

unsigned hook_count() { return g_observe_stock_launch ? kHookCount : kCoreHookCount; }

bool entries_match() {
    for (unsigned i = 0; i < hook_count(); ++i) {
        const auto& hook = kHooks[i];
        if (std::memcmp(g_image + hook.rva, hook.entry.data(), hook.entry.size())) return false;
    }
    constexpr uint8_t context_call[] = {0x48,0x8D,0x0D,0x9B,0x58,0x9A,0x00,0xFF,0x15,0xE1,0x91,0xF9,0x00};
    constexpr uint8_t parser[] = {0x40,0x53,0x48,0x83,0xEC,0x20,0x45,0x33,0xC9,0x48,0x8B,0xDA};
    constexpr uint8_t timer_call[] = {0xE8,0x33,0x02,0x00,0x00};
    constexpr uint8_t offline_reader[] = {0x48,0x8B,0x05,0x21,0x9D,0x9A,0x01,0x0F,0xB6,0x80,0x7D,0x0B,0x00,0x00,0xC3};
    constexpr uint8_t offline_branch[] = {0x80,0x78,0x3F,0,0x75,0x1F,0x33,0xC9};
    constexpr uint8_t setter[] = {0x48,0x8B,0x05,0x41,0x9D,0x9A,0x01,0x88,0x88,0x7D,0x0B,0,0,0xC3};
    constexpr uint8_t options[] = {0x48,0x8B,0x05,0xE9,0x47,0x53,0x01,0x48,0x8B,0x40,0x58,0xC3};
    constexpr uint8_t allocated[] = {0x48,0x85,0xC0,0x74,0x0B,0x48,0x8B,0xC8};
    constexpr uint8_t network_check_head[] = {0x48,0x89,0x4C,0x24,0x08,0x53,0x48,0x83,0xEC,0x30,0x48,0xC7,0x44,0x24,0x20,0xFE};
    constexpr uint8_t network_check_type[] = {0x48,0x8D,0x05,0x0F,0x7A,0x07,0x01,0x48,0x89,0x03};
    if (g_observe_stock_launch &&
        (std::memcmp(g_image + kOfflineCall - sizeof(offline_branch), offline_branch, sizeof(offline_branch)) ||
         std::memcmp(g_image + kSetGameMode, setter, sizeof(setter)) ||
         std::memcmp(g_image + 0x755D40, options, sizeof(options)) ||
         field<const void*>(g_image, kLoginStepSlot) != g_image + kLoginStep ||
         std::memcmp(g_image + kLoginCall - sizeof(allocated), allocated, sizeof(allocated)) ||
         std::memcmp(g_image + kNetworkCheckConstructor, network_check_head, sizeof(network_check_head)) ||
         std::memcmp(g_image + kNetworkCheckConstructor + 0x32, network_check_type, sizeof(network_check_type)))) return false;
    return !std::memcmp(g_image + 0x107F77E, context_call, sizeof(context_call)) &&
           !std::memcmp(g_image + kWideParser, parser, sizeof(parser)) &&
           !std::memcmp(g_image + kNarrowParser, parser, sizeof(parser)) &&
           (!g_on_demand || (!std::memcmp(g_image + kTimerReturn - 5, timer_call, sizeof(timer_call)) &&
                             !std::memcmp(g_image + 0x2CB0E0, offline_reader, sizeof(offline_reader))));
}

bool jump_bytes(std::array<uint8_t, 7>& bytes, const void* site, const void* relay, bool call_site = false) {
    const int64_t delta = reinterpret_cast<intptr_t>(relay) - reinterpret_cast<intptr_t>(site) - 5;
    if (delta < std::numeric_limits<int32_t>::min() || delta > std::numeric_limits<int32_t>::max()) return false;
    bytes.fill(0x90);
    bytes[0] = call_site ? 0xE8 : 0xE9;
    const int32_t rel = static_cast<int32_t>(delta);
    std::memcpy(bytes.data() + 1, &rel, sizeof(rel));
    return true;
}

void indirect_jump(uint8_t* destination, uintptr_t target) {
    const uint8_t indirect[] = {0xFF,0x25,0,0,0,0};
    std::memcpy(destination, indirect, sizeof(indirect));
    std::memcpy(destination + sizeof(indirect), &target, sizeof(target));
}

constexpr unsigned kResumeSize = 13;

void resume_jump(uint8_t* destination, uintptr_t target) {
    // R11 is volatile and unused by these prefixes. A register jump avoids the
    // memory-indirect epilogue form while the copied prologue is still active.
    const uint8_t mov[] = {0x49, 0xBB};
    const uint8_t jump[] = {0x41, 0xFF, 0xE3};
    std::memcpy(destination, mov, sizeof(mov));
    std::memcpy(destination + sizeof(mov), &target, sizeof(target));
    std::memcpy(destination + sizeof(mov) + sizeof(target), jump, sizeof(jump));
}

class StoppedThreads {
    struct Entry { DWORD id = 0; HANDLE handle = nullptr; bool suspended = false; };
    std::array<Entry, 256> entries_{};
    unsigned count_ = 0;

    bool snapshot_threads(bool initial) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 item{};
        item.dwSize = sizeof(item);
        bool ok = Thread32First(snapshot, &item) != FALSE;
        const DWORD process = GetCurrentProcessId(), self = GetCurrentThreadId();
        unsigned matched = 0;
        if (ok) {
            do {
                if (item.th32OwnerProcessID != process || item.th32ThreadID == self) continue;
                if (initial) {
                    if (count_ == entries_.size()) { ok = false; break; }
                    entries_[count_++].id = item.th32ThreadID;
                } else {
                    if (std::none_of(entries_.begin(), entries_.begin() + count_,
                                     [&](const Entry& entry) { return entry.id == item.th32ThreadID; })) {
                        ok = false;
                        break;
                    }
                    ++matched;
                }
            } while (Thread32Next(snapshot, &item));
            if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
        }
        CloseHandle(snapshot);
        return ok && (initial || matched == count_);
    }

public:
    const char* stop() {
        // Complete discovery and handle acquisition before suspending any peer.
        // In Wine a snapshot may wait on work owned by another process thread.
        if (!snapshot_threads(true)) return "initial thread snapshot failed";
        for (unsigned i = 0; i < count_; ++i) {
            auto& entry = entries_[i];
            entry.handle = OpenThread(kThreadAccess, FALSE, entry.id);
            if (!entry.handle || GetProcessIdOfThread(entry.handle) != GetCurrentProcessId()) {
                return "could not open a current game thread";
            }
        }
        if (!snapshot_threads(false)) return "thread set changed before suspension";

        for (unsigned i = 0; i < count_; ++i) {
            auto& entry = entries_[i];
            const DWORD previous = SuspendThread(entry.handle);
            if (previous == DWORD(-1)) return "could not suspend a game thread";
            entry.suspended = true;
            if (previous != 0) return "a game thread was already suspended";
        }
        for (unsigned i = 0; i < count_; ++i) {
            CONTEXT registers{};
            registers.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(entries_[i].handle, &registers)) return "could not read a thread instruction pointer";
            for (unsigned j = 0; j < hook_count(); ++j) {
                const auto& hook = kHooks[j];
                const auto address = reinterpret_cast<uintptr_t>(g_image + hook.rva);
                if (registers.Rip >= address && registers.Rip < address + hook.prefix) {
                    return "thread executing a guarded instruction prefix";
                }
            }
        }
        return nullptr;
    }

    bool resume() {
        bool ok = true;
        for (unsigned i = count_; i-- > 0;) {
            auto& entry = entries_[i];
            if (entry.suspended) {
                if (ResumeThread(entry.handle) == DWORD(-1)) ok = false;
                else entry.suspended = false;
            }
        }
        return ok;
    }

    ~StoppedThreads() {
        resume();
        for (const auto& entry : entries_) if (entry.handle) CloseHandle(entry.handle);
    }
};

enum class Commit { unchanged, active, uncertain };

Commit write_entries(const std::array<std::array<uint8_t, 7>, kHookCount>& patches) {
    if (!entries_match()) return Commit::unchanged;
    // Secure every page before writing any entry. Both standalone call
    // sites are on the same stock title-flow page.
    const uint32_t pages[] = {0x503000, 0x50F000, 0x803000};
    DWORD protections[std::size(pages)]{};
    const unsigned page_count = g_observe_stock_launch ? std::size(pages) : 2;
    unsigned writable = 0;
    while (writable < page_count && VirtualProtect(g_image + pages[writable], 0x1000, PAGE_EXECUTE_READWRITE,
                                                   &protections[writable])) ++writable;
    auto write = [&](bool original) {
        for (unsigned i = 0; i < hook_count(); ++i) {
            const auto& hook = kHooks[i];
            std::memcpy(g_image + hook.rva, original ? hook.entry.data() : patches[i].data(), hook.prefix);
        }
        bool flushed = true;
        for (unsigned i = 0; i < page_count; ++i) {
            if (!FlushInstructionCache(GetCurrentProcess(), g_image + pages[i], 0x1000)) flushed = false;
        }
        return flushed;
    };
    const bool all_writable = writable == page_count;
    const bool ok = all_writable && write(false);
    bool restored = !all_writable || ok || write(true);
    for (unsigned i = writable; i-- > 0;) {
        DWORD unused = 0;
        if (!VirtualProtect(g_image + pages[i], 0x1000, protections[i], &unused)) restored = false;
    }
    if (!restored) return Commit::uncertain;
    return ok ? Commit::active : Commit::unchanged;
}

Commit commit_entries(const std::array<std::array<uint8_t, 7>, kHookCount>& patches, const char*& reason,
                      const char* (*install_rejection)(const uint8_t*)) {
    StoppedThreads threads;
    reason = threads.stop();
    // The title flow can advance during gateway preparation. Repeat the
    // read-only startup witness check before changing any executable page.
    if (!reason && install_rejection) reason = install_rejection(g_image);
    const Commit result = reason ? Commit::unchanged : write_entries(patches);
    if (!threads.resume()) {
        reason = "could not resume all game threads on the first attempt";
        return Commit::uncertain;
    }
    if (!reason && result != Commit::active) reason = "site validation or page transaction failed";
    return result;
}

unsigned batch_bucket(unsigned queries) {
    if (queries <= 1) return queries;
    if (queries <= 4) return 2;
    if (queries <= 16) return 3;
    if (queries <= 64) return 4;
    return 5;
}

unsigned membership_calls(const Metrics& metrics) {
    return metrics.queries + metrics.invalid + metrics.unavailable + metrics.other_thread;
}

}  // namespace

void relationship_offline_launch(bool offline) {
    const auto generation = g_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    g_offline_launch.store(offline, std::memory_order_release);
    if (g_active.load(std::memory_order_acquire) && g_on_demand) {
        LOG_INFO("RelationshipFix: lifecycle=%s generation=%llu", offline ? "offline launch confirmed" : "launch transition",
                 static_cast<unsigned long long>(generation));
    }
}

void relationship_diagnostics_install(uint8_t* image, void* (*allocate_near)(uint8_t*), bool on_demand,
                                      bool observe_stock_launch, const char* (*install_rejection)(const uint8_t*)) {
    g_image = image;
    g_on_demand = on_demand;
    g_observe_stock_launch = on_demand && observe_stock_launch;
    if (g_observe_stock_launch && !install_rejection) {
        LOG_INFO("RelationshipFix: standalone startup guard missing; using stock behaviour");
        return;
    }
    LARGE_INTEGER frequency{};
    if (!entries_match() || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        LOG_INFO("RelationshipDiagnostics disabled: stock entries or clock did not match");
        return;
    }
    if (!g_steam.bind(GetModuleHandleW(L"steam_api64.dll"), *reinterpret_cast<const ContextInit*>(image + kContextIat))) {
        LOG_INFO("RelationshipDiagnostics disabled: game Steam API exports or context import did not match");
        return;
    }
    g_frequency = frequency.QuadPart;
    auto* page = static_cast<uint8_t*>(allocate_near(image + kHooks[0].rva));
    if (!page) {
        LOG_INFO("RelationshipDiagnostics disabled: could not allocate entry gateways");
        return;
    }
    std::array<std::array<uint8_t, 7>, kHookCount> patches{};
    bool prepared = true;
    unsigned unwind_count = 0;
    for (unsigned i = 0; i < hook_count(); ++i) {
        const auto& hook = kHooks[i];
        const unsigned offset = i * kCodeStride;
        auto* code = page + offset;
        if (!jump_bytes(patches[i], image + hook.rva, code + kRelayOffset, hook.call_site)) {
            prepared = false;
            break;
        }
        if (!hook.call_site) {
            std::memcpy(code, hook.entry.data(), hook.prefix);
            resume_jump(code + hook.prefix, reinterpret_cast<uintptr_t>(image + hook.rva + hook.prefix));
        }
        indirect_jump(code + kRelayOffset, hook.replacement);
        if (hook.unwind[0]) {
            std::memcpy(code + kUnwindOffset, hook.unwind.data(), hook.unwind.size());
            g_unwind[unwind_count++] = {offset, offset + hook.prefix + kResumeSize, offset + kUnwindOffset};
        }
    }
    DWORD old = 0;
    if (!prepared || !VirtualProtect(page, 0x1000, PAGE_EXECUTE_READ, &old) ||
        !FlushInstructionCache(GetCurrentProcess(), page, 0x1000) ||
        !RtlAddFunctionTable(g_unwind.data(), unwind_count, reinterpret_cast<DWORD64>(page))) {
        VirtualFree(page, 0, MEM_RELEASE);
        LOG_INFO("RelationshipDiagnostics disabled: entry gateways or unwind registration failed");
        return;
    }
    g_wide = reinterpret_cast<Wide>(page);
    g_narrow = reinterpret_cast<Narrow>(page + kCodeStride);
    g_numeric = reinterpret_cast<Numeric>(page + 2 * kCodeStride);
    g_refresh = reinterpret_cast<Refresh>(page + 3 * kCodeStride);
    g_arm = reinterpret_cast<OwnerSwitch>(page + 4 * kCodeStride);
    g_pause = reinterpret_cast<OwnerSwitch>(page + 5 * kCodeStride);
    const char* reason = nullptr;
    const Commit committed = commit_entries(patches, reason, install_rejection);
    if (committed == Commit::unchanged) {
        RtlDeleteFunctionTable(g_unwind.data());
        VirtualFree(page, 0, MEM_RELEASE);
        LOG_INFO("RelationshipDiagnostics disabled: %s", reason);
        return;
    }
    if (committed == Commit::uncertain) {
        LOG_ERROR("RelationshipDiagnostics: uncertain entry transaction (%s); stop this test", reason);
        return;  // Keep the gateways valid for any entries that still reference them.
    }
    g_active.store(true, std::memory_order_release);
    if (on_demand) {
        LOG_INFO("RelationshipFix: offline prototype installed; waiting for a verified stock rebuild");
        return;
    }
    LOG_INFO("RelationshipDiagnostics active: three stock decisions, refresh, arm and pause; stock always decides");
    LOG_INFO("RelationshipDiagnostics fixture: awaiting eligible stock refresh for one existing Ignored entry");
}

void relationship_diagnostics_present() {
    if (!g_active.load(std::memory_order_acquire) || g_on_demand) return;
    observe_thread(GetCurrentThreadId(), 1u << 4, "present");
    Window report{};
    bool ready = false;
    AcquireSRWLockExclusive(&g_metrics_lock);
    g_frame_number.fetch_add(1, std::memory_order_relaxed);
    unsigned queries = 0, union_queries = 0, membership = 0;
    uint64_t batch_ticks = 0, union_batch_ticks = 0;
    for (unsigned i = 0; i < 3; ++i) {
        auto& pending = g_pending[i];
        auto& total = g_window.totals[i];
        queries += pending.queries;
        union_queries += pending.union_queries;
        membership += membership_calls(pending);
        batch_ticks += pending.total_ticks;
        union_batch_ticks += pending.union_ticks;
        accumulate(total, pending);
        pending = {};
    }
    ++g_window.batches[batch_bucket(queries)];
    g_window.max_batch = std::max(g_window.max_batch, queries);
    g_window.max_membership_batch = std::max(g_window.max_membership_batch, membership);
    g_window.max_union_batch = std::max(g_window.max_union_batch, union_queries);
    g_window.max_batch_ticks = std::max(g_window.max_batch_ticks, batch_ticks);
    g_window.max_union_batch_ticks = std::max(g_window.max_union_batch_ticks, union_batch_ticks);
    if (++g_window.count == kFramesPerReport) {
        report = g_window;
        g_window = {};
        ready = true;
    }
    ReleaseSRWLockExclusive(&g_metrics_lock);
    if (!ready) return;
    const unsigned total = report.totals[0].queries + report.totals[1].queries + report.totals[2].queries;
    const unsigned membership_total = membership_calls(report.totals[0]) + membership_calls(report.totals[1]) +
                                      membership_calls(report.totals[2]);
    LOG_INFO("RelationshipDiagnostics frames: n=%u calls=%u mean_calls=%.3f max_batch=%u union_max_batch=%u "
             "max_batch_ms=%.3f union_max_batch_ms=%.3f batch_bins(0/1/2-4/5-16/17-64/65+)=%u/%u/%u/%u/%u/%u "
             "membership_calls=%u membership_max_batch=%u",
             report.count, total, double(total) / report.count, report.max_batch, report.max_union_batch,
             micros(report.max_batch_ticks) / 1000.0, micros(report.max_union_batch_ticks) / 1000.0,
             report.batches[0], report.batches[1], report.batches[2], report.batches[3],
             report.batches[4], report.batches[5], membership_total, report.max_membership_batch);
    for (unsigned i = 0; i < 3; ++i) {
        const auto& m = report.totals[i];
        if (!membership_calls(m)) continue;
        LOG_INFO("RelationshipDiagnostics path: n=%u calls=%u union_calls=%u same=%u stock_only=%u live_only=%u "
                 "invalid=%u unavailable=%u other_thread=%u crossed_present=%u mean_us=%.2f max_us=%.2f",
                 i, m.queries, m.union_queries, m.same, m.stock_only, m.live_only, m.invalid, m.unavailable,
                 m.other_thread, m.spans_present, m.queries ? micros(m.total_ticks) / m.queries : 0.0,
                 micros(m.max_ticks));
    }
}
#endif
