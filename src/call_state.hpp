#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vicecall {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    bool finite() const noexcept;
};

struct EntityGuid {
    uint64_t lo = 0;
    uint64_t hi = 0;

    bool valid() const noexcept { return lo != 0 || hi != 0; }
    bool operator==(const EntityGuid& o) const noexcept { return lo == o.lo && hi == o.hi; }
    bool operator!=(const EntityGuid& o) const noexcept { return !(*this == o); }
};

enum class CallStage : uint8_t {
    Dialing = 0,
    LoadingModel,
    Spawning,
    Approaching,
    Turning,
    Dancing,
    Dismissing,
    Failed,
};

enum class FailReason : uint8_t {
    None = 0,
    ModelInvalid,
    ModelLoadTimeout,
    SpawnFailed,
    SpawnGuidTimeout,
    EntityLost,
    PlayerUnavailable,
};

enum class CallActionKind : uint8_t {
    None = 0,
    RequestModel,
    ReleaseModel,
    SpawnPed,
    ResolvePedHandle,
    ConfigureMissionPed,
    GoToEntity,
    TurnToFacePlayer,
    StartDanceScenario,
    ClearTasks,
    DeleteEntity,
};

struct CallAction {
    CallActionKind kind          = CallActionKind::None;
    uint32_t       call_id       = 0;
    uint32_t       model_hash    = 0;
    uint64_t       raw_handle    = 0;
    EntityGuid     ped{};
    Vec3           pos{};
    float          heading       = 0.0f;
    uint32_t       scenario_hash = 0;
    float          stop_dist     = 2.2f;
    float          speed         = 1.8f;
    int32_t        duration_ms   = -1;
};

struct ActiveDancer {
    uint32_t    call_id         = 0;
    size_t      contact_index   = 0;
    size_t      dance_index     = 0;
    uint32_t    primary_model   = 0;
    uint32_t    active_model    = 0;
    size_t      fallback_cursor = 0;
    bool        used_fallback   = false;
    bool        model_requested = false;
    bool        ped_configured  = false;
    uint64_t    raw_handle      = 0;
    EntityGuid  ped{};
    Vec3        last_pos{};
    Vec3        dance_anchor{};
    float       distance_m      = 0.0f;
    CallStage   stage           = CallStage::Dialing;
    FailReason  fail_reason     = FailReason::None;
    uint64_t    stage_start_ms  = 0;
    uint64_t    last_task_ms    = 0;
    uint64_t    last_resolve_ms = 0;
    uint8_t     slot_index      = 0;
};

struct DancerTickInput {
    bool     model_checked   = false;
    bool     model_valid     = false;
    bool     model_loaded    = false;
    bool     ped_exists      = false;
    bool     ped_dead        = false;
    Vec3     ped_pos{};
    float    distance_to_player = 0.0f;
};

struct PlayerContext {
    bool  valid = false;
    Vec3  pos{};
    float heading_deg = 0.0f;
    float cam_yaw_deg = 0.0f;
};

struct CallSettings {
    int   max_dancers     = 3;
    float spawn_distance  = 4.0f;
    float dance_stop_dist = 2.2f;
    float approach_speed  = 1.8f;
    bool  spawn_in_front  = true;
    bool  auto_mix_dance  = true;
    float mix_interval_s  = 16.0f;
};

// Pure geometry helpers (unit-tested).
float normalize_heading(float deg) noexcept;
float heading_facing(Vec3 from, Vec3 to) noexcept;
float distance_2d(Vec3 a, Vec3 b) noexcept;
Vec3  compute_spawn_pos(Vec3 player_pos, float cam_yaw_deg, float spawn_dist, int slot_index, bool in_front = true) noexcept;
Vec3  compute_dance_spot(Vec3 player_pos, float player_heading_deg, float stop_dist, int slot_index, int total_slots) noexcept;

class CallManager {
public:
    uint32_t enqueue_call(size_t contact_index, size_t dance_index, uint64_t now_ms,
                          int max_dancers, std::vector<CallAction>& out_actions);
    void set_dance(uint32_t call_id, size_t dance_index, uint64_t now_ms);
    void set_dance_all(size_t dance_index, uint64_t now_ms);
    void come_closer(uint32_t call_id, uint64_t now_ms);
    void come_closer_all(uint64_t now_ms);
    void dismiss(uint32_t call_id, uint64_t now_ms);
    void dismiss_all(uint64_t now_ms);

    // Notify manager of async SpawnPed / ResolvePedHandle results.
    void notify_spawn_result(uint32_t call_id, uint64_t raw_handle, EntityGuid resolved_guid, uint64_t now_ms);
    void notify_resolve_result(uint32_t call_id, EntityGuid resolved_guid, uint64_t now_ms);

    // Advances all active dancers and produces native actions to execute.
    void step(const PlayerContext& player, const CallSettings& settings, uint64_t now_ms,
              const std::vector<DancerTickInput>& inputs, std::vector<CallAction>& out_actions);

    const std::vector<ActiveDancer>& dancers() const noexcept { return dancers_; }
    size_t active_non_failed_count() const noexcept;
    void clear_all_immediate() noexcept { dancers_.clear(); }

private:
    bool try_next_fallback_model(ActiveDancer& d, uint64_t now_ms, std::vector<CallAction>& out_actions);
    void fail_dancer(ActiveDancer& d, FailReason reason, uint64_t now_ms, std::vector<CallAction>& out_actions);
    void begin_dismiss(ActiveDancer& d, uint64_t now_ms, std::vector<CallAction>& out_actions);

    uint32_t next_id_ = 1;
    std::vector<ActiveDancer> dancers_;
};

} // namespace vicecall
