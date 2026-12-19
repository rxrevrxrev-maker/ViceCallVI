#include "call_state.hpp"

#include "catalog.hpp"

#include <algorithm>
#include <cmath>

namespace vicecall {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

constexpr uint64_t kDialDurationMs       = 350ull; // snappy response (esp. for F12 quick call on the beach!)
constexpr uint64_t kModelLoadTimeoutMs   = 6500ull;
constexpr uint64_t kSpawnGuidTimeoutMs   = 5000ull;
constexpr uint64_t kResolveRetryMs       = 250ull;
constexpr uint64_t kTurnDurationMs       = 850ull;
constexpr uint64_t kApproachRefreshMs    = 3500ull;
constexpr uint64_t kFailedLingerMs       = 4500ull;
constexpr float    kReapproachExtraDistM = 4.5f;

// GTA world forward from heading (degrees): 0=+Y (North), 90=-X (West), 180=-Y (South), 270=+X (East).
Vec3 forward_from_heading(float deg) noexcept {
    const float rad = normalize_heading(deg) * kDegToRad;
    return {-std::sin(rad), std::cos(rad), 0.0f};
}

} // namespace

bool Vec3::finite() const noexcept {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

float normalize_heading(float deg) noexcept {
    if (!std::isfinite(deg)) return 0.0f;
    float h = std::fmod(deg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    return h;
}

float heading_facing(Vec3 from, Vec3 to) noexcept {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    if (std::fabs(dx) < 1e-4f && std::fabs(dy) < 1e-4f) return 0.0f;
    // Matches GTA heading convention where 0 faces +Y and 90 faces -X.
    return normalize_heading(std::atan2(-dx, dy) * kRadToDeg);
}

float distance_2d(Vec3 a, Vec3 b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

Vec3 compute_spawn_pos(Vec3 player_pos, float cam_yaw_deg, float spawn_dist, int slot_index, bool in_front) noexcept {
    const float d = std::clamp(std::isfinite(spawn_dist) ? spawn_dist : 4.0f, 2.0f, 25.0f);
    // In-front arc (works cleanly on beaches/nature/rooftops where behind camera may be blocked),
    // or behind-camera arc if user explicitly toggles spawn_in_front=false.
    static constexpr float kFrontAngles[3] = {0.0f, -34.0f, 34.0f};
    static constexpr float kBackAngles[3]  = {180.0f, 152.0f, 208.0f};
    const int s = (slot_index >= 0 && slot_index < 3) ? slot_index : (slot_index % 3);
    const float offset = in_front ? kFrontAngles[s] : kBackAngles[s];
    const Vec3 dir = forward_from_heading(cam_yaw_deg + offset);
    return {
        player_pos.x + dir.x * d,
        player_pos.y + dir.y * d,
        player_pos.z + 0.15f,
    };
}

Vec3 compute_dance_spot(Vec3 player_pos, float player_heading_deg, float stop_dist,
                        int slot_index, int total_slots) noexcept {
    const float d = std::clamp(std::isfinite(stop_dist) ? stop_dist : 2.2f, 1.2f, 5.0f);
    float arc_offset = 0.0f;
    if (total_slots == 2) {
        arc_offset = (slot_index == 0) ? -28.0f : 28.0f;
    } else if (total_slots >= 3) {
        static constexpr float kArcs[3] = {-40.0f, 0.0f, 40.0f};
        const int s = std::clamp(slot_index, 0, 2);
        arc_offset = kArcs[s];
    }
    const Vec3 dir = forward_from_heading(player_heading_deg + arc_offset);
    return {
        player_pos.x + dir.x * d,
        player_pos.y + dir.y * d,
        player_pos.z,
    };
}

size_t CallManager::active_non_failed_count() const noexcept {
    size_t c = 0;
    for (const auto& d : dancers_) {
        if (d.stage != CallStage::Failed && d.stage != CallStage::Dismissing) {
            ++c;
        }
    }
    return c;
}

uint32_t CallManager::enqueue_call(size_t contact_index, size_t dance_index, uint64_t now_ms,
                                   int max_dancers, std::vector<CallAction>& out_actions) {
    const int cap = std::clamp(max_dancers, 1, 3);
    while (static_cast<int>(active_non_failed_count()) >= cap) {
        bool evicted = false;
        for (auto& existing : dancers_) {
            if (existing.stage != CallStage::Failed && existing.stage != CallStage::Dismissing) {
                begin_dismiss(existing, now_ms, out_actions);
                evicted = true;
                break;
            }
        }
        if (!evicted) break;
    }

    // Pick lowest free visual slot index [0..2].
    bool used[3]{false, false, false};
    for (const auto& existing : dancers_) {
        if (existing.stage != CallStage::Failed && existing.stage != CallStage::Dismissing && existing.slot_index < 3) {
            used[existing.slot_index] = true;
        }
    }
    uint8_t slot = 0;
    for (uint8_t i = 0; i < 3; ++i) {
        if (!used[i]) {
            slot = i;
            break;
        }
    }

    const ContactEntry& c = contact_at(contact_index);
    const size_t safe_dance = (dance_index < dance_style_count()) ? dance_index : c.default_dance_index;

    ActiveDancer d{};
    d.call_id = next_id_++;
    d.contact_index = contact_index < contact_count() ? contact_index : 0;
    d.dance_index = safe_dance;
    d.primary_model = c.model_hash;
    d.active_model = c.model_hash;
    d.stage = CallStage::Dialing;
    d.stage_start_ms = now_ms;
    d.slot_index = slot;
    dancers_.push_back(d);
    return d.call_id;
}

void CallManager::set_dance(uint32_t call_id, size_t dance_index, uint64_t now_ms) {
    if (dance_index >= dance_style_count()) return;
    for (auto& d : dancers_) {
        if (d.call_id == call_id) {
            d.dance_index = dance_index;
            if (d.stage == CallStage::Dancing) {
                d.last_task_ms = 0; // force re-trigger on next step
                d.stage_start_ms = now_ms;
            }
            return;
        }
    }
}

void CallManager::set_dance_all(size_t dance_index, uint64_t now_ms) {
    if (dance_index >= dance_style_count()) return;
    for (auto& d : dancers_) {
        if (d.stage == CallStage::Failed || d.stage == CallStage::Dismissing) continue;
        d.dance_index = dance_index;
        if (d.stage == CallStage::Dancing) {
            d.last_task_ms = 0;
            d.stage_start_ms = now_ms;
        }
    }
}

void CallManager::come_closer(uint32_t call_id, uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.call_id == call_id && d.ped.valid() &&
            (d.stage == CallStage::Dancing || d.stage == CallStage::Turning || d.stage == CallStage::Approaching)) {
            d.stage = CallStage::Approaching;
            d.stage_start_ms = now_ms;
            d.last_task_ms = 0;
            return;
        }
    }
}

void CallManager::come_closer_all(uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.ped.valid() &&
            (d.stage == CallStage::Dancing || d.stage == CallStage::Turning || d.stage == CallStage::Approaching)) {
            d.stage = CallStage::Approaching;
            d.stage_start_ms = now_ms;
            d.last_task_ms = 0;
        }
    }
}

void CallManager::dismiss(uint32_t call_id, uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.call_id == call_id && d.stage != CallStage::Dismissing) {
            if (d.stage == CallStage::Failed) {
                d.stage = CallStage::Dismissing;
                d.stage_start_ms = now_ms;
            } else {
                d.stage = CallStage::Dismissing;
                d.stage_start_ms = now_ms;
                d.last_task_ms = 0;
            }
            return;
        }
    }
}

void CallManager::dismiss_all(uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.stage != CallStage::Dismissing) {
            d.stage = CallStage::Dismissing;
            d.stage_start_ms = now_ms;
            d.last_task_ms = 0;
        }
    }
}

void CallManager::begin_dismiss(ActiveDancer& d, uint64_t now_ms, std::vector<CallAction>& out_actions) {
    if (d.ped.valid()) {
        CallAction del{};
        del.kind = CallActionKind::DeleteEntity;
        del.call_id = d.call_id;
        del.ped = d.ped;
        out_actions.push_back(del);
        d.ped = {};
    }
    if (d.model_requested && d.active_model != 0) {
        CallAction rel{};
        rel.kind = CallActionKind::ReleaseModel;
        rel.call_id = d.call_id;
        rel.model_hash = d.active_model;
        out_actions.push_back(rel);
        d.model_requested = false;
    }
    d.stage = CallStage::Dismissing;
    d.stage_start_ms = now_ms;
    d.last_task_ms = 1;
}

bool CallManager::try_next_fallback_model(ActiveDancer& d, uint64_t now_ms,
                                          std::vector<CallAction>& out_actions) {
    if (d.model_requested && d.active_model != 0) {
        CallAction rel{};
        rel.kind = CallActionKind::ReleaseModel;
        rel.call_id = d.call_id;
        rel.model_hash = d.active_model;
        out_actions.push_back(rel);
        d.model_requested = false;
    }

    size_t fb_count = 0;
    const uint32_t* fbs = fallback_models(fb_count);
    while (d.fallback_cursor < fb_count) {
        const uint32_t cand = fbs[d.fallback_cursor++];
        if (cand == d.active_model || cand == d.primary_model) continue;
        d.active_model = cand;
        d.used_fallback = true;
        d.raw_handle = 0;
        d.stage = CallStage::LoadingModel;
        d.stage_start_ms = now_ms;
        return true;
    }
    return false;
}

void CallManager::fail_dancer(ActiveDancer& d, FailReason reason, uint64_t now_ms,
                              std::vector<CallAction>& out_actions) {
    if (d.ped.valid()) {
        CallAction del{};
        del.kind = CallActionKind::DeleteEntity;
        del.call_id = d.call_id;
        del.ped = d.ped;
        out_actions.push_back(del);
        d.ped = {};
    }
    if (d.model_requested && d.active_model != 0) {
        CallAction rel{};
        rel.kind = CallActionKind::ReleaseModel;
        rel.call_id = d.call_id;
        rel.model_hash = d.active_model;
        out_actions.push_back(rel);
        d.model_requested = false;
    }
    d.stage = CallStage::Failed;
    d.fail_reason = reason;
    d.stage_start_ms = now_ms;
}

void CallManager::notify_spawn_result(uint32_t call_id, uint64_t raw_handle,
                                      EntityGuid resolved_guid, uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.call_id != call_id || d.stage != CallStage::Spawning) continue;
        d.raw_handle = raw_handle;
        d.last_resolve_ms = now_ms;
        if (resolved_guid.valid()) {
            d.ped = resolved_guid;
            d.ped_configured = false;
            d.stage = CallStage::Approaching;
            d.stage_start_ms = now_ms;
            d.last_task_ms = 0;
        }
        return;
    }
}

void CallManager::notify_resolve_result(uint32_t call_id, EntityGuid resolved_guid, uint64_t now_ms) {
    for (auto& d : dancers_) {
        if (d.call_id != call_id || d.stage != CallStage::Spawning) continue;
        d.last_resolve_ms = now_ms;
        if (resolved_guid.valid()) {
            d.ped = resolved_guid;
            d.ped_configured = false;
            d.stage = CallStage::Approaching;
            d.stage_start_ms = now_ms;
            d.last_task_ms = 0;
        }
        return;
    }
}

void CallManager::step(const PlayerContext& player, const CallSettings& settings, uint64_t now_ms,
                       const std::vector<DancerTickInput>& inputs, std::vector<CallAction>& out_actions) {
    const int live_count = static_cast<int>(active_non_failed_count());

    for (size_t i = 0; i < dancers_.size(); ++i) {
        ActiveDancer& d = dancers_[i];
        const DancerTickInput in = (i < inputs.size()) ? inputs[i] : DancerTickInput{};

        if (d.stage == CallStage::Dismissing) {
            if (d.last_task_ms == 0) {
                begin_dismiss(d, now_ms, out_actions);
            }
            continue;
        }

        if (d.stage == CallStage::Failed) {
            continue;
        }

        if (!player.valid) {
            fail_dancer(d, FailReason::PlayerUnavailable, now_ms, out_actions);
            continue;
        }

        switch (d.stage) {
            case CallStage::Dialing: {
                if (now_ms - d.stage_start_ms >= kDialDurationMs) {
                    d.stage = CallStage::LoadingModel;
                    d.stage_start_ms = now_ms;
                }
                break;
            }
            case CallStage::LoadingModel: {
                if (in.model_checked && !in.model_valid) {
                    if (!try_next_fallback_model(d, now_ms, out_actions)) {
                        fail_dancer(d, FailReason::ModelInvalid, now_ms, out_actions);
                    }
                    break;
                }
                if (!d.model_requested) {
                    if (!in.model_checked || in.model_valid) {
                        CallAction req{};
                        req.kind = CallActionKind::RequestModel;
                        req.call_id = d.call_id;
                        req.model_hash = d.active_model;
                        out_actions.push_back(req);
                        d.model_requested = true;
                    }
                }
                if (in.model_loaded) {
                    const Vec3 sp = compute_spawn_pos(player.pos, player.cam_yaw_deg,
                                                      settings.spawn_distance, d.slot_index,
                                                      settings.spawn_in_front);
                    CallAction spawn{};
                    spawn.kind = CallActionKind::SpawnPed;
                    spawn.call_id = d.call_id;
                    spawn.model_hash = d.active_model;
                    spawn.pos = sp;
                    spawn.heading = heading_facing(sp, player.pos);
                    out_actions.push_back(spawn);

                    d.raw_handle = 0;
                    d.stage = CallStage::Spawning;
                    d.stage_start_ms = now_ms;
                    d.last_resolve_ms = now_ms;
                } else if (now_ms - d.stage_start_ms >= kModelLoadTimeoutMs) {
                    if (!try_next_fallback_model(d, now_ms, out_actions)) {
                        fail_dancer(d, FailReason::ModelLoadTimeout, now_ms, out_actions);
                    }
                }
                break;
            }
            case CallStage::Spawning: {
                if (d.raw_handle == 0) {
                    if (!try_next_fallback_model(d, now_ms, out_actions)) {
                        fail_dancer(d, FailReason::SpawnFailed, now_ms, out_actions);
                    }
                    break;
                }
                if (now_ms - d.stage_start_ms >= kSpawnGuidTimeoutMs) {
                    if (!try_next_fallback_model(d, now_ms, out_actions)) {
                        fail_dancer(d, FailReason::SpawnGuidTimeout, now_ms, out_actions);
                    }
                    break;
                }
                if (now_ms - d.last_resolve_ms >= kResolveRetryMs) {
                    CallAction res{};
                    res.kind = CallActionKind::ResolvePedHandle;
                    res.call_id = d.call_id;
                    res.raw_handle = d.raw_handle;
                    out_actions.push_back(res);
                    d.last_resolve_ms = now_ms;
                }
                break;
            }
            case CallStage::Approaching: {
                if (!in.ped_exists || in.ped_dead) {
                    fail_dancer(d, FailReason::EntityLost, now_ms, out_actions);
                    break;
                }
                d.last_pos = in.ped_pos;
                d.distance_m = in.distance_to_player;

                if (!d.ped_configured) {
                    CallAction cfg{};
                    cfg.kind = CallActionKind::ConfigureMissionPed;
                    cfg.call_id = d.call_id;
                    cfg.ped = d.ped;
                    out_actions.push_back(cfg);
                    d.ped_configured = true;

                    // Model is now instantiated on an entity; release streaming ref.
                    if (d.model_requested && d.active_model != 0) {
                        CallAction rel{};
                        rel.kind = CallActionKind::ReleaseModel;
                        rel.call_id = d.call_id;
                        rel.model_hash = d.active_model;
                        out_actions.push_back(rel);
                        d.model_requested = false;
                    }
                }

                const float stop_d = std::clamp(settings.dance_stop_dist, 1.2f, 5.0f);
                if (in.distance_to_player <= stop_d + 0.85f) {
                    CallAction turn{};
                    turn.kind = CallActionKind::TurnToFacePlayer;
                    turn.call_id = d.call_id;
                    turn.ped = d.ped;
                    turn.duration_ms = static_cast<int32_t>(kTurnDurationMs);
                    out_actions.push_back(turn);

                    d.stage = CallStage::Turning;
                    d.stage_start_ms = now_ms;
                    d.last_task_ms = now_ms;
                    break;
                }

                if (d.last_task_ms == 0 || (now_ms - d.last_task_ms >= kApproachRefreshMs)) {
                    CallAction go{};
                    go.kind = CallActionKind::GoToEntity;
                    go.call_id = d.call_id;
                    go.ped = d.ped;
                    go.stop_dist = stop_d;
                    go.speed = std::clamp(settings.approach_speed, 0.8f, 2.5f);
                    go.duration_ms = 20000;
                    out_actions.push_back(go);
                    d.last_task_ms = now_ms;
                }
                break;
            }
            case CallStage::Turning: {
                if (!in.ped_exists || in.ped_dead) {
                    fail_dancer(d, FailReason::EntityLost, now_ms, out_actions);
                    break;
                }
                d.last_pos = in.ped_pos;
                d.distance_m = in.distance_to_player;

                if (now_ms - d.stage_start_ms >= kTurnDurationMs) {
                    const DanceStyle& style = dance_style_at(d.dance_index);
                    const Vec3 spot = (live_count > 1)
                        ? compute_dance_spot(player.pos, player.heading_deg,
                                             settings.dance_stop_dist, d.slot_index, live_count)
                        : in.ped_pos;
                    d.dance_anchor = in.ped_pos;

                    CallAction dance{};
                    dance.kind = CallActionKind::StartDanceScenario;
                    dance.call_id = d.call_id;
                    dance.ped = d.ped;
                    dance.pos = (distance_2d(spot, in.ped_pos) <= 2.5f) ? spot : in.ped_pos;
                    dance.heading = heading_facing(dance.pos, player.pos);
                    dance.scenario_hash = style.hash;
                    dance.duration_ms = -1;
                    out_actions.push_back(dance);

                    d.stage = CallStage::Dancing;
                    d.stage_start_ms = now_ms;
                    d.last_task_ms = now_ms;
                }
                break;
            }
            case CallStage::Dancing: {
                if (!in.ped_exists || in.ped_dead) {
                    fail_dancer(d, FailReason::EntityLost, now_ms, out_actions);
                    break;
                }
                d.last_pos = in.ped_pos;
                d.distance_m = in.distance_to_player;

                const float stop_d = std::clamp(settings.dance_stop_dist, 1.2f, 5.0f);
                if (in.distance_to_player > stop_d + kReapproachExtraDistM) {
                    CallAction clr{};
                    clr.kind = CallActionKind::ClearTasks;
                    clr.call_id = d.call_id;
                    clr.ped = d.ped;
                    out_actions.push_back(clr);

                    d.stage = CallStage::Approaching;
                    d.stage_start_ms = now_ms;
                    d.last_task_ms = 0;
                    break;
                }

                // Triggered when user switches dance style live, or auto-mix timer fires.
                const uint64_t mix_ms = static_cast<uint64_t>(std::clamp(settings.mix_interval_s, 6.0f, 60.0f) * 1000.0f);
                const bool mix_due = settings.auto_mix_dance && d.last_task_ms != 0 && (now_ms - d.last_task_ms >= mix_ms);
                if (d.last_task_ms == 0 || mix_due) {
                    if (mix_due && dance_style_count() > 1) {
                        d.dance_index = (d.dance_index + 1 + static_cast<size_t>(d.slot_index)) % dance_style_count();
                    }
                    const DanceStyle& style = dance_style_at(d.dance_index);
                    CallAction clr{};
                    clr.kind = CallActionKind::ClearTasks;
                    clr.call_id = d.call_id;
                    clr.ped = d.ped;
                    out_actions.push_back(clr);

                    CallAction dance{};
                    dance.kind = CallActionKind::StartDanceScenario;
                    dance.call_id = d.call_id;
                    dance.ped = d.ped;
                    dance.pos = in.ped_pos;
                    dance.heading = heading_facing(in.ped_pos, player.pos);
                    dance.scenario_hash = style.hash;
                    dance.duration_ms = -1;
                    out_actions.push_back(dance);

                    d.last_task_ms = now_ms;
                }
                break;
            }
            default:
                break;
        }
    }

    // Prune dismissed entries immediately and failed cards after kFailedLingerMs.
    dancers_.erase(
        std::remove_if(dancers_.begin(), dancers_.end(), [now_ms](const ActiveDancer& d) {
            if (d.stage == CallStage::Dismissing && d.last_task_ms != 0) return true;
            if (d.stage == CallStage::Failed && (now_ms - d.stage_start_ms >= kFailedLingerMs)) return true;
            return false;
        }),
        dancers_.end());
}

} // namespace vicecall
