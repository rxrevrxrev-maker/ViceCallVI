#include "game_hooks.hpp"

#include "call_state.hpp"
#include "catalog.hpp"
#include "config.hpp"
#include "memory.hpp"

#include <Windows.h>
#include <ShlObj.h>
#include <intrin.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace vicecall::hooks {

namespace {

struct Gta6NativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t   arg_count;
    int32_t   reserved;
};

using NativeHandlerFn = void(__fastcall*)(Gta6NativeCallCtx* ctx);
using GuidToEntityFn  = void*(__fastcall*)(const EntityGuid* guid);
using EntityToGuidFn  = void(__fastcall*)(void* entity, EntityGuid* out_guid, int32_t mode);

// Verified GTA VI Xbox Series 1.0.2.1 native hashes (verified via dumpbin /disasm on stubs).
constexpr uint64_t kHashPlayerPedId                    = 0x6471F11FF69D8A77ull; // 0
constexpr uint64_t kHashDoesEntityExist                = 0xD1F0E9882BD42914ull; // 1
constexpr uint64_t kHashIsEntityDead                   = 0x18AFB44582A4E077ull; // 2
constexpr uint64_t kHashGetEntityCoords                = 0x6C660BB25792A0F9ull; // 3
constexpr uint64_t kHashGetEntityHeading               = 0x91D0AAF83DCF226Aull; // 4
constexpr uint64_t kHashGetGameplayCamRot              = 0xA7D6A859FDAD2D4Aull; // 5
constexpr uint64_t kHashRequestModel                   = 0x9DB903CF05D701C5ull; // 6
constexpr uint64_t kHashHasModelLoaded                 = 0x622A2E49ED7C4747ull; // 7 (verified -> 0x1B95E00)
constexpr uint64_t kHashIsModelValid                   = 0xF848F103C6D37271ull; // 8
constexpr uint64_t kHashIsModelAPed                    = 0x292E82253C0F6216ull; // 9
constexpr uint64_t kHashSetModelAsNoLongerNeeded       = 0xD742B065B5269106ull; // 10
constexpr uint64_t kHashCreatePed                      = 0xC3A8018F37C83A00ull; // 11 (verified -> 0x2145CF0)
constexpr uint64_t kHashDeleteEntity                   = 0x18DF83E9A16B15F6ull; // 12
constexpr uint64_t kHashSetEntityAsMissionEntity       = 0xF7D1A79123E63D77ull; // 13
constexpr uint64_t kHashSetBlockingNonTempEvents       = 0x9268240B607556B2ull; // 14
constexpr uint64_t kHashTaskGoToEntity                 = 0x14F2E77D95F8EDBAull; // 15
constexpr uint64_t kHashTaskTurnPedToFaceEntity        = 0xEEACAC53A52DC2BFull; // 16
constexpr uint64_t kHashTaskStartScenarioAtPosition    = 0xCB50C32EB2E09E03ull; // 17
constexpr uint64_t kHashClearPedTasksImmediately       = 0x8A0947B3918CD635ull; // 18

NativeHandlerFn g_fn_player_ped_id          = nullptr;
NativeHandlerFn g_fn_does_entity_exist      = nullptr;
NativeHandlerFn g_fn_is_entity_dead         = nullptr;
NativeHandlerFn g_fn_get_entity_coords      = nullptr;
NativeHandlerFn g_fn_get_entity_heading     = nullptr;
NativeHandlerFn g_fn_get_gameplay_cam_rot   = nullptr;
NativeHandlerFn g_fn_request_model          = nullptr;
NativeHandlerFn g_fn_has_model_loaded       = nullptr;
NativeHandlerFn g_fn_is_model_valid         = nullptr;
NativeHandlerFn g_fn_is_model_a_ped         = nullptr;
NativeHandlerFn g_fn_release_model          = nullptr;
NativeHandlerFn g_fn_create_ped             = nullptr;
NativeHandlerFn g_fn_delete_entity          = nullptr;
NativeHandlerFn g_fn_set_mission_entity     = nullptr;
NativeHandlerFn g_fn_set_blocking_events    = nullptr;
NativeHandlerFn g_fn_task_go_to_entity      = nullptr;
NativeHandlerFn g_fn_task_turn_to_face      = nullptr;
NativeHandlerFn g_fn_task_start_scenario    = nullptr;
NativeHandlerFn g_fn_clear_tasks_now        = nullptr;

GuidToEntityFn g_fn_guid_to_entity = nullptr;
EntityToGuidFn g_fn_entity_to_guid = nullptr;
uintptr_t      g_img_base          = 0;
size_t         g_img_size          = 0;
uintptr_t      g_player_vtable     = 0;

mem::EpilogueHook15 g_hook_runner;

std::atomic<bool>      g_initialized{false};
std::atomic<bool>      g_shutting_down{false};
std::atomic_flag       g_tick_busy = ATOMIC_FLAG_INIT;
std::atomic<ULONGLONG> g_last_tick_ms{0};

std::mutex  g_log_mutex;
std::string g_config_path;
std::string g_log_path;

CallManager g_manager;
std::unordered_set<uint64_t> g_dumped_raw_handles;
std::unordered_set<uint64_t> g_logged_model_checks;
std::unordered_set<uint64_t> g_logged_model_loaded;
std::unordered_set<uint64_t> g_logged_failures;
bool g_logged_first_tick = false;
bool g_logged_first_player = false;
uint32_t g_rng_state = 0x5643414Cu;

std::string dirname_of(const std::string& path) {
    const size_t pos = path.find_last_of("\\/");
    return (pos == std::string::npos) ? std::string{} : path.substr(0, pos);
}

bool dir_is_writable(const std::string& dir) {
    if (dir.empty()) return false;
    const std::string probe = dir + "\\.vicecallvi_write_test";
    HANDLE h = CreateFileA(probe.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

inline void pack_vec3(uint64_t& lo, uint64_t& hi, Vec3 v) noexcept {
    const float arr[4] = {v.x, v.y, v.z, 0.0f};
    std::memcpy(&lo, arr, 8);
    std::memcpy(&hi, arr + 2, 8);
}

inline Vec3 unpack_vec3(uint64_t lo, uint64_t hi) noexcept {
    float arr[4]{};
    std::memcpy(arr, &lo, 8);
    std::memcpy(arr + 2, &hi, 8);
    return {arr[0], arr[1], arr[2]};
}

inline uint64_t pack_float(float v) noexcept {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return static_cast<uint64_t>(bits);
}

bool seh_call_native(NativeHandlerFn fn, uint64_t* args, int32_t arg_count, uint64_t* result) noexcept {
    if (!fn) return false;
    Gta6NativeCallCtx ctx{};
    ctx.args = args;
    ctx.result = result;
    ctx.arg_count = arg_count;
    ctx.reserved = 0;
    __try {
        fn(&ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* seh_guid_to_entity(const EntityGuid& guid) noexcept {
    if (!g_fn_guid_to_entity || !guid.valid()) return nullptr;
    __try {
        return g_fn_guid_to_entity(&guid);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool seh_entity_to_guid(void* entity, EntityGuid& out_guid) noexcept {
    out_guid = {};
    if (!g_fn_entity_to_guid || !entity) return false;
    __try {
        g_fn_entity_to_guid(entity, &out_guid, 2);
        return out_guid.valid();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_guid = {};
        return false;
    }
}

bool seh_read_title_tid(uint32_t& out_tid) noexcept {
    out_tid = 0xFFFFFFFFu;
    __try {
        const uintptr_t tls_array = static_cast<uintptr_t>(__readgsqword(0x58));
        if (!mem::is_canonical_ptr(tls_array)) return false;
        const uintptr_t slot0 = *reinterpret_cast<const uintptr_t*>(tls_array);
        if (!mem::is_canonical_ptr(slot0)) return false;

        thread_local uintptr_t cached_slot0 = 0;
        if (slot0 != cached_slot0) {
            if (!mem::is_readable(slot0 + 0x1454u, sizeof(uint32_t))) return false;
            cached_slot0 = slot0;
        }
        std::memcpy(&out_tid, reinterpret_cast<const void*>(slot0 + 0x1454u), sizeof(out_tid));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_tid = 0xFFFFFFFFu;
        return false;
    }
}

bool has_valid_title_thread_tls() noexcept {
    uint32_t tid = 0xFFFFFFFFu;
    return seh_read_title_tid(tid) && tid != 0xFFFFFFFFu;
}

// --- Typed native wrappers ---

EntityGuid n_player_ped_id() noexcept {
    alignas(32) uint64_t args[4]{};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_player_ped_id, args, 0, res)) return {};
    return {res[0], res[1]};
}

bool n_does_entity_exist(EntityGuid ent) noexcept {
    if (!ent.valid()) return false;
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_does_entity_exist, args, 2, res)) return false;
    return (res[0] & 0xFFu) != 0u;
}

bool n_is_entity_dead(EntityGuid ent) noexcept {
    if (!ent.valid()) return false;
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_is_entity_dead, args, 2, res)) return false;
    return (res[0] & 0xFFu) != 0u;
}

Vec3 n_get_entity_coords(EntityGuid ent, bool alive = true) noexcept {
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, alive ? 1ull : 0ull, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_get_entity_coords, args, 3, res)) return {};
    return unpack_vec3(res[0], res[1]);
}

float n_get_entity_heading(EntityGuid ent) noexcept {
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_get_entity_heading, args, 2, res)) return 0.0f;
    float h = 0.0f;
    std::memcpy(&h, &res[0], sizeof(h));
    return std::isfinite(h) ? h : 0.0f;
}

Vec3 n_get_gameplay_cam_rot(int32_t order = 2) noexcept {
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(static_cast<uint32_t>(order)), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_get_gameplay_cam_rot, args, 1, res)) return {};
    return unpack_vec3(res[0], res[1]);
}

void n_request_model(uint32_t model) noexcept {
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(model), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_request_model, args, 1, res);
}

bool n_has_model_loaded(uint32_t model) noexcept {
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(model), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_has_model_loaded, args, 1, res)) return false;
    return (res[0] & 0xFFu) != 0u;
}

bool n_is_model_valid(uint32_t model) noexcept {
    if (!g_fn_is_model_valid) return true;
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(model), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_is_model_valid, args, 1, res)) return false;
    return (res[0] & 0xFFu) != 0u;
}

bool n_is_model_a_ped(uint32_t model) noexcept {
    if (!g_fn_is_model_a_ped) return true;
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(model), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_is_model_a_ped, args, 1, res)) return false;
    return (res[0] & 0xFFu) != 0u;
}

void n_set_model_as_no_longer_needed(uint32_t model) noexcept {
    if (!g_fn_release_model) return;
    alignas(32) uint64_t args[4]{static_cast<uint64_t>(model), 0, 0, 0};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_release_model, args, 1, res);
}

uint64_t n_create_ped(uint32_t model, Vec3 pos, float heading) noexcept {
    if (!pos.finite() || !std::isfinite(heading)) return 0;
    alignas(32) uint64_t args[16]{};
    args[0] = static_cast<uint64_t>(model);
    pack_vec3(args[1], args[2], pos);
    args[3] = pack_float(normalize_heading(heading));
    args[4] = 0; // p4 bool (network)
    args[5] = 1; // p5 bool (snap ground offset)
    args[6] = 0;
    args[7] = 0; // optional 12-byte struct lo
    args[8] = 0; // optional 12-byte struct hi
    args[9] = 0; // p9 bool
    args[10] = 0;
    args[11] = 0;
    args[12] = 0; // script key >= 0
    alignas(32) uint64_t res[16]{};
    if (!seh_call_native(g_fn_create_ped, args, 13, res)) return 0;
    return res[0];
}

void n_delete_entity(EntityGuid ent) noexcept {
    if (!g_fn_delete_entity || !ent.valid()) return;
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, 0, 0};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_delete_entity, args, 2, res);
}

void n_set_entity_as_mission_entity(EntityGuid ent) noexcept {
    if (!g_fn_set_mission_entity || !ent.valid()) return;
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, 1, 1};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_set_mission_entity, args, 4, res);
}

void n_set_blocking_of_non_temporary_events(EntityGuid ent, bool block) noexcept {
    if (!g_fn_set_blocking_events || !ent.valid()) return;
    alignas(32) uint64_t args[4]{ent.lo, ent.hi, block ? 1ull : 0ull, 0};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_set_blocking_events, args, 3, res);
}

void n_task_go_to_entity(EntityGuid ped, EntityGuid target, int32_t dur_ms, float stop_dist, float speed) noexcept {
    if (!g_fn_task_go_to_entity || !ped.valid() || !target.valid()) return;
    alignas(32) uint64_t args[8]{
        ped.lo, ped.hi,
        target.lo, target.hi,
        static_cast<uint64_t>(static_cast<uint32_t>(dur_ms)),
        pack_float(stop_dist),
        pack_float(speed),
        0
    };
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_task_go_to_entity, args, 7, res);
}

void n_task_turn_ped_to_face_entity(EntityGuid ped, EntityGuid target, int32_t dur_ms) noexcept {
    if (!g_fn_task_turn_to_face || !ped.valid() || !target.valid()) return;
    alignas(32) uint64_t args[8]{
        ped.lo, ped.hi,
        target.lo, target.hi,
        static_cast<uint64_t>(static_cast<uint32_t>(dur_ms)),
        0,
        pack_float(0.0f),
        0
    };
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_task_turn_to_face, args, 7, res);
}

void n_task_start_scenario_at_position(EntityGuid ped, uint32_t scenario_hash, Vec3 pos, float heading, int32_t dur_ms) noexcept {
    if (!g_fn_task_start_scenario || !ped.valid() || !pos.finite()) return;
    alignas(32) uint64_t args[16]{};
    args[0] = ped.lo;
    args[1] = ped.hi;
    args[2] = static_cast<uint64_t>(scenario_hash);
    pack_vec3(args[3], args[4], pos);
    args[5] = pack_float(normalize_heading(heading));
    args[6] = static_cast<uint64_t>(static_cast<uint32_t>(dur_ms));
    args[7] = 0; // sittingScenario
    args[8] = 0; // teleport
    args[9] = 0;
    args[10] = pack_float(0.0f);
    args[11] = 0;
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_task_start_scenario, args, 12, res);
}

void n_clear_ped_tasks_immediately(EntityGuid ped) noexcept {
    if (!g_fn_clear_tasks_now || !ped.valid()) return;
    alignas(32) uint64_t args[4]{ped.lo, ped.hi, 0, 0};
    alignas(32) uint64_t res[16]{};
    seh_call_native(g_fn_clear_tasks_now, args, 2, res);
}

// Safely resolves CREATE_PED's 8-byte return value into a verified 16-byte EntityGuid.
bool resolve_spawned_ped_guid(uint64_t raw_handle, EntityGuid& out_guid, bool allow_dump) noexcept {
    out_guid = {};
    if (raw_handle == 0) return false;

    // 1. Direct {raw_handle, 0} probe.
    {
        const EntityGuid g{raw_handle, 0};
        if (n_does_entity_exist(g)) {
            out_guid = g;
            return true;
        }
    }

    if (!mem::is_canonical_ptr(static_cast<uintptr_t>(raw_handle))) {
        return false;
    }

    // 2. Safely read header bytes of the returned ped/ticket object.
    uint64_t words[8]{};
    if (!mem::safe_read(static_cast<uintptr_t>(raw_handle), words, sizeof(words))) {
        return false;
    }

    if (allow_dump && g_dumped_raw_handles.size() < 6 && g_dumped_raw_handles.insert(raw_handle).second) {
        log_line("CREATE_PED raw=0x%016llX player_vt=0x%016llX words=[%016llX %016llX %016llX %016llX %016llX %016llX]",
                 static_cast<unsigned long long>(raw_handle),
                 static_cast<unsigned long long>(g_player_vtable),
                 static_cast<unsigned long long>(words[0]),
                 static_cast<unsigned long long>(words[1]),
                 static_cast<unsigned long long>(words[2]),
                 static_cast<unsigned long long>(words[3]),
                 static_cast<unsigned long long>(words[4]),
                 static_cast<unsigned long long>(words[5]));
    }

    // 3. Check embedded EntityGuid pairs at offsets +0x00, +0x08, +0x10, +0x18, +0x20.
    for (int i = 0; i < 6; ++i) {
        const EntityGuid cand{words[i], words[i + 1]};
        if (cand.valid() && n_does_entity_exist(cand)) {
            out_guid = cand;
            return true;
        }
    }

    // 4. If raw_handle itself or one of its first pointer fields matches player CPed vtable,
    // convert CPed* -> EntityGuid via engine helper discovered from PLAYER_PED_ID.
    if (g_player_vtable != 0 && g_fn_entity_to_guid != nullptr) {
        auto try_ptr = [&](uint64_t p) noexcept -> bool {
            if (!mem::is_canonical_ptr(static_cast<uintptr_t>(p))) return false;
            uintptr_t vt = 0;
            if (!mem::read_val(static_cast<uintptr_t>(p), vt)) return false;
            if (vt != g_player_vtable) return false;
            EntityGuid g{};
            if (seh_entity_to_guid(reinterpret_cast<void*>(p), g) && n_does_entity_exist(g)) {
                out_guid = g;
                return true;
            }
            return false;
        };
        if (try_ptr(raw_handle)) return true;
        for (int i = 0; i < 8; ++i) {
            if (try_ptr(words[i])) return true;
        }
    }

    return false;
}

void resolve_dynamic_guid_helpers(uintptr_t player_ped_stub, uintptr_t task_go_stub) noexcept {
    // Follow PLAYER_PED_ID (+0x27 call) -> inner (+0x1D jmp) -> helper (+0x36 call EntityToGuid).
    if (player_ped_stub) {
        const uintptr_t p1 = mem::scan_pattern(player_ped_stub, 0x38, "48 89 D9 E8 ?? ?? ?? ??", false);
        if (p1) {
            const uintptr_t f1 = mem::follow_rel32(p1 + 3);
            if (f1) {
                const uintptr_t p2 = mem::scan_pattern(f1, 0x28, "41 B8 02 00 00 00 E9 ?? ?? ?? ??", false);
                if (p2) {
                    const uintptr_t f2 = mem::follow_rel32(p2 + 6);
                    if (f2) {
                        const uintptr_t p3 = mem::scan_pattern(f2, 0x70, "41 B8 02 00 00 00 4C 89 F2 E8 ?? ?? ?? ??", false);
                        if (p3) {
                            const uintptr_t f3 = mem::follow_rel32(p3 + 9);
                            if (f3) {
                                g_fn_entity_to_guid = reinterpret_cast<EntityToGuidFn>(f3);
                            }
                        }
                    }
                }
            }
        }
    }

    // Follow TASK_GO_TO_ENTITY -> guid_to_entity (48 8D 4C 24 30 E8 rel32).
    if (task_go_stub) {
        const uintptr_t pg = mem::scan_pattern(task_go_stub, 0x70, "48 8D 4C 24 30 E8 ?? ?? ?? ??", false);
        if (pg) {
            const uintptr_t fg = mem::follow_rel32(pg + 5);
            if (fg) {
                g_fn_guid_to_entity = reinterpret_cast<GuidToEntityFn>(fg);
            }
        }
    }
}

uint32_t next_rand_u32() noexcept {
    uint32_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng_state = x ? x : 0xA3C59AC3u;
    return g_rng_state;
}

void execute_action(const CallAction& act, EntityGuid player_ped, bool ru, ULONGLONG now) noexcept {
    switch (act.kind) {
        case CallActionKind::RequestModel:
            n_request_model(act.model_hash);
            log_line("[call %u] REQUEST_MODEL 0x%08X", act.call_id, act.model_hash);
            break;
        case CallActionKind::ReleaseModel:
            n_set_model_as_no_longer_needed(act.model_hash);
            break;
        case CallActionKind::SpawnPed: {
            const uint64_t raw = n_create_ped(act.model_hash, act.pos, act.heading);
            EntityGuid resolved{};
            if (raw != 0) {
                resolve_spawned_ped_guid(raw, resolved, true);
            }
            log_line("[call %u] CREATE_PED model=0x%08X pos=(%.1f, %.1f, %.1f) h=%.1f -> raw=0x%016llX guid=(%016llX,%016llX)",
                     act.call_id, act.model_hash, act.pos.x, act.pos.y, act.pos.z, act.heading,
                     static_cast<unsigned long long>(raw),
                     static_cast<unsigned long long>(resolved.lo),
                     static_cast<unsigned long long>(resolved.hi));
            g_manager.notify_spawn_result(act.call_id, raw, resolved, now);
            if (resolved.valid()) {
                telemetry().total_spawned.fetch_add(1, std::memory_order_relaxed);
            }
            break;
        }
        case CallActionKind::ResolvePedHandle: {
            EntityGuid resolved{};
            if (resolve_spawned_ped_guid(act.raw_handle, resolved, false)) {
                log_line("[call %u] Resolved raw=0x%016llX -> guid=(%016llX,%016llX)",
                         act.call_id, static_cast<unsigned long long>(act.raw_handle),
                         static_cast<unsigned long long>(resolved.lo),
                         static_cast<unsigned long long>(resolved.hi));
                g_manager.notify_resolve_result(act.call_id, resolved, now);
                telemetry().total_spawned.fetch_add(1, std::memory_order_relaxed);
            }
            break;
        }
        case CallActionKind::ConfigureMissionPed:
            n_set_entity_as_mission_entity(act.ped);
            n_set_blocking_of_non_temporary_events(act.ped, true);
            break;
        case CallActionKind::GoToEntity:
            n_task_go_to_entity(act.ped, player_ped, act.duration_ms, act.stop_dist, act.speed);
            break;
        case CallActionKind::TurnToFacePlayer:
            n_task_turn_ped_to_face_entity(act.ped, player_ped, act.duration_ms);
            break;
        case CallActionKind::StartDanceScenario:
            n_task_start_scenario_at_position(act.ped, act.scenario_hash, act.pos, act.heading, act.duration_ms);
            log_line("[call %u] START_SCENARIO 0x%08X pos=(%.1f, %.1f, %.1f) h=%.1f",
                     act.call_id, act.scenario_hash, act.pos.x, act.pos.y, act.pos.z, act.heading);
            post_toast(ru ? "Танцовщица на месте!" : "Dancer arrived!");
            break;
        case CallActionKind::ClearTasks:
            n_clear_ped_tasks_immediately(act.ped);
            break;
        case CallActionKind::DeleteEntity:
            n_delete_entity(act.ped);
            log_line("[call %u] DELETE_ENTITY (%016llX,%016llX)",
                     act.call_id, static_cast<unsigned long long>(act.ped.lo),
                     static_cast<unsigned long long>(act.ped.hi));
            break;
        default:
            break;
    }
}

void run_script_tick() noexcept {
    if (!has_valid_title_thread_tls()) return;

    auto& tel = telemetry();
    if (!tel.script_tick_seen.load(std::memory_order_relaxed)) {
        tel.script_tick_seen.store(true, std::memory_order_relaxed);
    }
    if (!g_logged_first_tick) {
        g_logged_first_tick = true;
        log_line("First script runner epilogue tick seen!");
    }

    const ULONGLONG now = GetTickCount64();
    PendingCommand cmd{};
    const bool has_cmd = pop_command(cmd);
    const bool has_active = !g_manager.dancers().empty();

    // Near-zero overhead when idle and phone menu is closed.
    if (!has_cmd && !has_active) {
        const ULONGLONG min_idle_ms = is_phone_open() ? 180ull : 500ull;
        if (now - g_last_tick_ms.load(std::memory_order_relaxed) < min_idle_ms) return;
    } else if (!has_cmd) {
        if (now - g_last_tick_ms.load(std::memory_order_relaxed) < 80ull) return;
    }
    g_last_tick_ms.store(now, std::memory_order_relaxed);

    const ModConfig cfg = get_active_config();
    const bool ru = (static_cast<UiLanguage>(cfg.language) == UiLanguage::Russian);

    const EntityGuid player_ped = n_player_ped_id();
    const bool p_valid = player_ped.valid() && n_does_entity_exist(player_ped) && !n_is_entity_dead(player_ped);
    tel.player_valid.store(p_valid, std::memory_order_relaxed);

    PlayerContext pctx{};
    pctx.valid = p_valid;
    if (p_valid) {
        pctx.pos = n_get_entity_coords(player_ped, true);
        pctx.heading_deg = n_get_entity_heading(player_ped);
        const Vec3 cam_rot = n_get_gameplay_cam_rot(2);
        pctx.cam_yaw_deg = cam_rot.z;

        tel.player_x.store(pctx.pos.x, std::memory_order_relaxed);
        tel.player_y.store(pctx.pos.y, std::memory_order_relaxed);
        tel.player_z.store(pctx.pos.z, std::memory_order_relaxed);

        if (!g_logged_first_player) {
            g_logged_first_player = true;
            log_line("Player ready: guid=(%016llX,%016llX) pos=(%.1f, %.1f, %.1f) h=%.1f cam_yaw=%.1f",
                     static_cast<unsigned long long>(player_ped.lo),
                     static_cast<unsigned long long>(player_ped.hi),
                     pctx.pos.x, pctx.pos.y, pctx.pos.z,
                     pctx.heading_deg, pctx.cam_yaw_deg);
        }

        // Cache player CPed vtable once so CREATE_PED pointer probe can match safely.
        if (g_player_vtable == 0 && g_fn_guid_to_entity != nullptr) {
            void* p_ent = seh_guid_to_entity(player_ped);
            if (p_ent && mem::is_canonical_ptr(reinterpret_cast<uintptr_t>(p_ent))) {
                uintptr_t vt = 0;
                if (mem::read_val(reinterpret_cast<uintptr_t>(p_ent), vt) &&
                    vt >= g_img_base && vt < g_img_base + g_img_size) {
                    g_player_vtable = vt;
                    log_line("Cached player CPed vtable=0x%016llX", static_cast<unsigned long long>(vt));
                }
            }
        }
    }

    std::vector<CallAction> actions;
    actions.reserve(8);

    // Handle queued user command from smartphone UI.
    if (has_cmd) {
        switch (cmd.kind) {
            case CommandKind::CallContact: {
                if (!p_valid) {
                    log_line("CallContact ignored: player not valid (guid=%016llX,%016llX)",
                             static_cast<unsigned long long>(player_ped.lo),
                             static_cast<unsigned long long>(player_ped.hi));
                    post_toast(ru ? "Игрок не в мире" : "Player not ready");
                    break;
                }
                const ContactEntry& c = contact_at(cmd.contact_index);
                const size_t dance_idx = (cmd.dance_index < dance_style_count()) ? cmd.dance_index : c.default_dance_index;
                const uint32_t id = g_manager.enqueue_call(cmd.contact_index, dance_idx, now, cfg.max_dancers, actions);
                char msg[96]{};
                std::snprintf(msg, sizeof(msg), ru ? "Вызов: %s..." : "Calling %s...",
                              ru ? c.display_name_ru : c.display_name_en);
                post_toast(msg, 2200);
                log_line("[call %u] Queued contact=%s model=0x%08X dance=0x%08X",
                         id, c.id, c.model_hash, dance_style_at(dance_idx).hash);
                break;
            }
            case CommandKind::CallRandom: {
                if (!p_valid) {
                    log_line("CallRandom ignored: player not valid (guid=%016llX,%016llX)",
                             static_cast<unsigned long long>(player_ped.lo),
                             static_cast<unsigned long long>(player_ped.hi));
                    post_toast(ru ? "Игрок не в мире" : "Player not ready");
                    break;
                }
                const size_t idx = next_rand_u32() % contact_count();
                const ContactEntry& c = contact_at(idx);
                const uint32_t id = g_manager.enqueue_call(idx, c.default_dance_index, now, cfg.max_dancers, actions);
                char msg[96]{};
                std::snprintf(msg, sizeof(msg), ru ? "Вызов: %s..." : "Calling %s...",
                              ru ? c.display_name_ru : c.display_name_en);
                post_toast(msg, 2200);
                log_line("[call %u] Queued random contact=%s model=0x%08X", id, c.id, c.model_hash);
                break;
            }
            case CommandKind::SetDanceOne:
                g_manager.set_dance(cmd.call_id, cmd.dance_index, now);
                break;
            case CommandKind::SetDanceAll: {
                g_manager.set_dance_all(cmd.dance_index, now);
                const DanceStyle& ds = dance_style_at(cmd.dance_index);
                char msg[96]{};
                std::snprintf(msg, sizeof(msg), ru ? "Танец: %s" : "Dance: %s",
                              ru ? ds.label_ru : ds.label_en);
                post_toast(msg, 1800);
                break;
            }
            case CommandKind::ComeCloserOne:
                g_manager.come_closer(cmd.call_id, now);
                break;
            case CommandKind::ComeCloserAll:
                g_manager.come_closer_all(now);
                post_toast(ru ? "Идут к тебе" : "Coming to you", 1600);
                break;
            case CommandKind::DismissOne:
                g_manager.dismiss(cmd.call_id, now);
                break;
            case CommandKind::DismissAll:
                g_manager.dismiss_all(now);
                post_toast(ru ? "Все отпущены" : "Dismissed all", 1800);
                break;
            default:
                break;
        }
    }

    // Gather live inputs for every active dancer.
    const auto& dancers = g_manager.dancers();
    std::vector<DancerTickInput> inputs;
    inputs.resize(dancers.size());
    for (size_t i = 0; i < dancers.size(); ++i) {
        const auto& d = dancers[i];
        DancerTickInput& in = inputs[i];
        if (d.stage == CallStage::LoadingModel) {
            in.model_checked = true;
            const bool is_valid = n_is_model_valid(d.active_model);
            const bool is_ped = is_valid ? n_is_model_a_ped(d.active_model) : false;
            in.model_valid = is_valid && is_ped;
            const uint64_t key = (static_cast<uint64_t>(d.call_id) << 32) | static_cast<uint64_t>(d.active_model);
            if (!in.model_valid && g_logged_model_checks.size() < 64 && g_logged_model_checks.insert(key).second) {
                log_line("[call %u] Model 0x%08X rejected: is_valid=%d is_ped=%d",
                         d.call_id, d.active_model, is_valid ? 1 : 0, is_ped ? 1 : 0);
            }
            if (in.model_valid && d.model_requested) {
                in.model_loaded = n_has_model_loaded(d.active_model);
                if (in.model_loaded && g_logged_model_loaded.size() < 64 && g_logged_model_loaded.insert(key).second) {
                    log_line("[call %u] Model 0x%08X loaded!", d.call_id, d.active_model);
                }
            }
        } else if (d.ped.valid() &&
                   (d.stage == CallStage::Approaching || d.stage == CallStage::Turning || d.stage == CallStage::Dancing)) {
            in.ped_exists = n_does_entity_exist(d.ped);
            if (in.ped_exists) {
                in.ped_dead = n_is_entity_dead(d.ped);
                in.ped_pos = n_get_entity_coords(d.ped, true);
                in.distance_to_player = pctx.valid ? distance_2d(in.ped_pos, pctx.pos) : 0.0f;
            }
        }
    }

    const CallSettings cs{
        cfg.max_dancers,
        cfg.spawn_distance,
        cfg.dance_stop_dist,
        cfg.approach_speed,
        cfg.spawn_in_front,
        cfg.auto_mix_dance,
        cfg.mix_interval_s,
    };
    const uint32_t prev_failed = [&]() {
        uint32_t cnt = 0;
        for (const auto& d : g_manager.dancers()) {
            if (d.stage == CallStage::Failed) ++cnt;
        }
        return cnt;
    }();

    g_manager.step(pctx, cs, now, inputs, actions);

    for (const auto& act : actions) {
        execute_action(act, player_ped, ru, now);
    }

    // Track newly failed calls & publish UI snapshots.
    uint32_t cur_failed = 0;
    std::vector<DancerSnapshot> snaps;
    snaps.reserve(g_manager.dancers().size());
    for (const auto& d : g_manager.dancers()) {
        if (d.stage == CallStage::Failed) {
            ++cur_failed;
            const uint64_t fkey = (static_cast<uint64_t>(d.call_id) << 8) | static_cast<uint64_t>(d.fail_reason);
            if (g_logged_failures.size() < 64 && g_logged_failures.insert(fkey).second) {
                log_line("[call %u] FAILED reason=%u model=0x%08X raw=0x%016llX fb=%d",
                         d.call_id, static_cast<unsigned>(d.fail_reason), d.active_model,
                         static_cast<unsigned long long>(d.raw_handle), d.used_fallback ? 1 : 0);
            }
        }
        DancerSnapshot s{};
        s.call_id = d.call_id;
        s.contact_index = d.contact_index;
        s.dance_index = d.dance_index;
        s.active_model = d.active_model;
        s.stage = static_cast<uint8_t>(d.stage);
        s.fail_reason = static_cast<uint8_t>(d.fail_reason);
        s.used_fallback = d.used_fallback;
        s.distance_m = d.distance_m;
        s.stage_elapsed_s = static_cast<float>(now - d.stage_start_ms) * 0.001f;
        snaps.push_back(s);
    }
    if (cur_failed > prev_failed) {
        telemetry().total_failed.fetch_add(cur_failed - prev_failed, std::memory_order_relaxed);
    }

    set_dancer_snapshots(snaps);
    tel.active_count.store(static_cast<uint32_t>(g_manager.active_non_failed_count()), std::memory_order_relaxed);
    tel.ticks_processed.fetch_add(1, std::memory_order_relaxed);
}

void __fastcall on_script_runner_exit() {
    if (g_shutting_down.load(std::memory_order_acquire)) return;

    static thread_local bool s_in_hook = false;
    if (s_in_hook) return;
    if (g_tick_busy.test_and_set(std::memory_order_acquire)) return;

    s_in_hook = true;
    run_script_tick();
    s_in_hook = false;
    g_tick_busy.clear(std::memory_order_release);
}

} // namespace

void init_paths(void* module_handle) {
    g_rng_state ^= static_cast<uint32_t>(GetTickCount64());

    char buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameA(static_cast<HMODULE>(module_handle), buf, MAX_PATH);
    std::string dir;
    if (len > 0 && len < MAX_PATH) {
        dir = dirname_of(std::string(buf, len));
    }

    if (!dir_is_writable(dir)) {
        char local_app[MAX_PATH]{};
        if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local_app))) {
            dir = std::string(local_app) + "\\ViceCallVI";
            CreateDirectoryA(dir.c_str(), nullptr);
        }
    }

    g_config_path = dir + "\\ViceCallVI.ini";
    g_log_path = dir + "\\ViceCallVI.log";
}

const std::string& config_path() noexcept {
    return g_config_path;
}

const std::string& log_path() noexcept {
    return g_log_path;
}

void log_line(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_path.empty()) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char msg[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::ofstream out(g_log_path, std::ios::app);
    if (out) {
        char prefix[64]{};
        std::snprintf(prefix, sizeof(prefix), "[%02u:%02u:%02u.%03u] ",
                      st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        out << prefix << msg << "\n";
    }
}

bool try_initialize() {
    if (g_initialized.load(std::memory_order_acquire)) return true;

    mem::ImageInfo img{};
    if (!mem::find_scarlett_image(img)) {
        telemetry().image_found.store(false, std::memory_order_relaxed);
        return false;
    }
    g_img_base = img.base;
    g_img_size = img.size;
    telemetry().image_found.store(true, std::memory_order_relaxed);
    log_line("Found GTA VI 1.0.2.1 image at 0x%llX (.text=0x%llX size=0x%zX .pdata=0x%llX size=0x%zX ts=0x%08X)",
             static_cast<unsigned long long>(img.base),
             static_cast<unsigned long long>(img.text_base), img.text_size,
             static_cast<unsigned long long>(img.pdata_base), img.pdata_size, img.timestamp);

    // Primary: wildcard over the 9-byte gs:[0x58] instruction (VODKA rewrites TLS accesses at load time).
    int hits = 0;
    uintptr_t runner_va = mem::scan_pattern(
        img.text_base, img.text_size,
        "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08 48 89 CE ?? ?? ?? ?? ?? ?? ?? ?? ?? 4C 89 CB 44 89 C5 49 89 D6 44 8B B8 48 03 00 00",
        true, &hits);
    if (!runner_va) {
        // Fallback: anchor on unpatched tail of scrThread_interp (+12 bytes past GodAmmoVI hook)
        // and locate the 21-byte script runner prefix in the preceding 0x800 bytes.
        int anchor_hits = 0;
        const uintptr_t anchor = mem::scan_pattern(
            img.text_base, img.text_size,
            "48 81 EC D8 04 00 00 C5 F9 7F B4 24 C0 04 00 00 80 79 10 01",
            true, &anchor_hits);
        if (anchor && anchor > img.text_base + 0x800) {
            runner_va = mem::scan_pattern(
                anchor - 0x800, 0x800,
                "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 48 8B 41 08 48 89 CE",
                true, &hits);
            log_line("  [INFO] fallback anchor RVA 0x%07llX (hits=%d) -> runner RVA 0x%07llX (hits=%d)",
                     static_cast<unsigned long long>(anchor - img.base), anchor_hits,
                     runner_va ? static_cast<unsigned long long>(runner_va - img.base) : 0ull, hits);
        }
    }
    if (!runner_va) {
        set_status_message("Script runner signature mismatch.");
        log_line("  [FAIL] script runner sig (hits=%d)", hits);
        return false;
    }
    log_line("  [OK] script runner -> RVA 0x%07llX (hits=%d)",
             static_cast<unsigned long long>(runner_va - img.base), hits);

    mem::NativeTarget targets[] = {
        {kHashPlayerPedId,                 0}, // 0
        {kHashDoesEntityExist,             0}, // 1
        {kHashIsEntityDead,                0}, // 2
        {kHashGetEntityCoords,             0}, // 3
        {kHashGetEntityHeading,            0}, // 4
        {kHashGetGameplayCamRot,           0}, // 5
        {kHashRequestModel,                0}, // 6
        {kHashHasModelLoaded,              0}, // 7
        {kHashIsModelValid,                0}, // 8
        {kHashIsModelAPed,                 0}, // 9
        {kHashSetModelAsNoLongerNeeded,    0}, // 10
        {kHashCreatePed,                   0}, // 11
        {kHashDeleteEntity,                0}, // 12
        {kHashSetEntityAsMissionEntity,    0}, // 13
        {kHashSetBlockingNonTempEvents,    0}, // 14
        {kHashTaskGoToEntity,              0}, // 15
        {kHashTaskTurnPedToFaceEntity,     0}, // 16
        {kHashTaskStartScenarioAtPosition, 0}, // 17
        {kHashClearPedTasksImmediately,    0}, // 18
    };
    static constexpr const char* kNames[] = {
        "PLAYER_PED_ID",
        "DOES_ENTITY_EXIST",
        "IS_ENTITY_DEAD",
        "GET_ENTITY_COORDS",
        "GET_ENTITY_HEADING",
        "GET_GAMEPLAY_CAM_ROT",
        "REQUEST_MODEL",
        "HAS_MODEL_LOADED",
        "IS_MODEL_VALID",
        "IS_MODEL_A_PED",
        "SET_MODEL_AS_NO_LONGER_NEEDED",
        "CREATE_PED",
        "DELETE_ENTITY",
        "SET_ENTITY_AS_MISSION_ENTITY",
        "SET_BLOCKING_NON_TEMP_EVENTS",
        "TASK_GO_TO_ENTITY",
        "TASK_TURN_PED_TO_FACE_ENTITY",
        "TASK_START_SCENARIO_AT_POSITION",
        "CLEAR_PED_TASKS_IMMEDIATELY",
    };

    uint32_t total_stubs = 0;
    const size_t target_count = sizeof(targets) / sizeof(targets[0]);
    const uint32_t found = mem::scan_native_handlers_pdata(img, targets, target_count, &total_stubs);

    telemetry().stubs_scanned.store(total_stubs, std::memory_order_relaxed);
    telemetry().natives_total.store(static_cast<uint32_t>(target_count), std::memory_order_relaxed);
    telemetry().natives_found.store(found, std::memory_order_relaxed);

    for (size_t i = 0; i < target_count; ++i) {
        if (targets[i].address) {
            log_line("  [OK] %-32s -> RVA 0x%07llX", kNames[i],
                     static_cast<unsigned long long>(targets[i].address - img.base));
        } else {
            log_line("  [MISS] %-30s (hash=0x%016llX)", kNames[i],
                     static_cast<unsigned long long>(targets[i].hash));
        }
    }

    // Core required: 0..7, 11, 12, 15, 16, 17, 18.
    static constexpr size_t kRequired[] = {0, 1, 2, 3, 4, 5, 6, 7, 11, 12, 15, 16, 17, 18};
    for (size_t idx : kRequired) {
        if (!targets[idx].address) {
            set_status_message("Native handler mismatch.");
            log_line("Aborting hook install: missing required native %s", kNames[idx]);
            return false;
        }
    }

    g_fn_player_ped_id        = reinterpret_cast<NativeHandlerFn>(targets[0].address);
    g_fn_does_entity_exist    = reinterpret_cast<NativeHandlerFn>(targets[1].address);
    g_fn_is_entity_dead       = reinterpret_cast<NativeHandlerFn>(targets[2].address);
    g_fn_get_entity_coords    = reinterpret_cast<NativeHandlerFn>(targets[3].address);
    g_fn_get_entity_heading   = reinterpret_cast<NativeHandlerFn>(targets[4].address);
    g_fn_get_gameplay_cam_rot = reinterpret_cast<NativeHandlerFn>(targets[5].address);
    g_fn_request_model        = reinterpret_cast<NativeHandlerFn>(targets[6].address);
    g_fn_has_model_loaded     = reinterpret_cast<NativeHandlerFn>(targets[7].address);
    g_fn_is_model_valid       = reinterpret_cast<NativeHandlerFn>(targets[8].address);
    g_fn_is_model_a_ped       = reinterpret_cast<NativeHandlerFn>(targets[9].address);
    g_fn_release_model        = reinterpret_cast<NativeHandlerFn>(targets[10].address);
    g_fn_create_ped           = reinterpret_cast<NativeHandlerFn>(targets[11].address);
    g_fn_delete_entity        = reinterpret_cast<NativeHandlerFn>(targets[12].address);
    g_fn_set_mission_entity   = reinterpret_cast<NativeHandlerFn>(targets[13].address);
    g_fn_set_blocking_events  = reinterpret_cast<NativeHandlerFn>(targets[14].address);
    g_fn_task_go_to_entity    = reinterpret_cast<NativeHandlerFn>(targets[15].address);
    g_fn_task_turn_to_face    = reinterpret_cast<NativeHandlerFn>(targets[16].address);
    g_fn_task_start_scenario  = reinterpret_cast<NativeHandlerFn>(targets[17].address);
    g_fn_clear_tasks_now      = reinterpret_cast<NativeHandlerFn>(targets[18].address);

    resolve_dynamic_guid_helpers(targets[0].address, targets[15].address);
    log_line("  [HELPER] EntityToGuid=%p GuidToEntity=%p",
             reinterpret_cast<void*>(g_fn_entity_to_guid),
             reinterpret_cast<void*>(g_fn_guid_to_entity));

    int ep_hits = 0;
    const uintptr_t epilogue_va = mem::scan_pattern(
        runner_va + 0x160, 0xC0,
        "48 83 C4 30 5B 5D 5F 5E 41 5C 41 5E 41 5F C3",
        true, &ep_hits);
    if (!epilogue_va) {
        set_status_message("Script runner epilogue mismatch.");
        log_line("  [FAIL] script runner epilogue (hits=%d)", ep_hits);
        return false;
    }
    log_line("  [OK] script runner epilogue -> RVA 0x%07llX (hits=%d)",
             static_cast<unsigned long long>(epilogue_va - img.base), ep_hits);

    static constexpr uint8_t kExpected15[15] = {
        0x48, 0x83, 0xC4, 0x30, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5E, 0x41, 0x5F, 0xC3
    };
    if (!g_hook_runner.install(epilogue_va, reinterpret_cast<void*>(&on_script_runner_exit), kExpected15)) {
        set_status_message("Failed to install script runner epilogue hook.");
        log_line("EpilogueHook15 install failed at 0x%llX", static_cast<unsigned long long>(epilogue_va));
        return false;
    }

    g_initialized.store(true, std::memory_order_release);
    telemetry().hooks_ready.store(true, std::memory_order_relaxed);
    set_status_message("Active - GTA VI 1.0.2.1 hooked");
    log_line("ViceCallVI v1.0.4 initialized successfully! (%u/%zu natives, %u stubs scanned)",
             found, target_count, total_stubs);
    return true;
}

bool is_initialized() noexcept {
    return g_initialized.load(std::memory_order_acquire);
}

void shutdown() noexcept {
    g_shutting_down.store(true, std::memory_order_release);
    g_hook_runner.uninstall();
    g_initialized.store(false, std::memory_order_release);
    telemetry().hooks_ready.store(false, std::memory_order_relaxed);
}

} // namespace vicecall::hooks
