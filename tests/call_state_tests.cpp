#include "call_state.hpp"
#include "catalog.hpp"
#include "config.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(expr)                                                                     \
    do {                                                                                \
        if (!(expr)) {                                                                  \
            std::fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #expr);     \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)

using namespace vicecall;

namespace {

bool approx(float a, float b, float eps = 0.05f) {
    return std::fabs(a - b) <= eps;
}

void test_catalog_integrity() {
    size_t vc = 0, dc = 0, cc = 0, fc = 0;
    const VenueEntry* v = venues(vc);
    const DanceStyle* d = dance_styles(dc);
    const ContactEntry* c = contacts(cc);
    const uint32_t* f = fallback_models(fc);

    CHECK(v != nullptr && vc >= 6);
    CHECK(d != nullptr && dc >= 15);
    CHECK(c != nullptr && cc >= 12);
    CHECK(f != nullptr && fc >= 6);

    for (size_t i = 0; i < dc; ++i) {
        CHECK(d[i].hash != 0);
        CHECK(d[i].label_ru != nullptr && d[i].label_en != nullptr);
    }
    for (size_t i = 0; i < cc; ++i) {
        CHECK(c[i].model_hash != 0);
        CHECK(c[i].default_dance_index < dc);
        CHECK(c[i].display_name_ru != nullptr && c[i].display_name_en != nullptr);
    }
}

void test_geometry_helpers() {
    CHECK(approx(normalize_heading(-10.0f), 350.0f));
    CHECK(approx(normalize_heading(370.0f), 10.0f));

    // North (+Y) should be heading 0, West (-X) should be 90.
    CHECK(approx(heading_facing({0, 0, 0}, {0, 10, 0}), 0.0f));
    CHECK(approx(heading_facing({0, 0, 0}, {-10, 0, 0}), 90.0f));
    CHECK(approx(heading_facing({0, 0, 0}, {0, -10, 0}), 180.0f));
    CHECK(approx(heading_facing({0, 0, 0}, {10, 0, 0}), 270.0f));

    const Vec3 sp = compute_spawn_pos({100.0f, 200.0f, 10.0f}, 0.0f, 4.0f, 0, true);
    CHECK(approx(distance_2d(sp, {100.0f, 200.0f, 10.0f}), 4.0f));
    CHECK(sp.y > 200.0f); // In front of camera looking North (+Y)

    const Vec3 sb = compute_spawn_pos({100.0f, 200.0f, 10.0f}, 0.0f, 14.0f, 0, false);
    CHECK(approx(distance_2d(sb, {100.0f, 200.0f, 10.0f}), 14.0f));
    CHECK(sb.y < 200.0f); // Behind camera when in_front=false

    const Vec3 s0 = compute_dance_spot({0, 0, 0}, 0.0f, 2.5f, 0, 2);
    const Vec3 s1 = compute_dance_spot({0, 0, 0}, 0.0f, 2.5f, 1, 2);
    CHECK(approx(distance_2d(s0, {0, 0, 0}), 2.5f));
    CHECK(approx(distance_2d(s1, {0, 0, 0}), 2.5f));
    CHECK(distance_2d(s0, s1) > 1.5f); // Spaced apart so dancers don't overlap
}

void test_full_call_lifecycle() {
    CallManager mgr;
    std::vector<CallAction> actions;
    PlayerContext p{true, {0.0f, 0.0f, 5.0f}, 0.0f, 0.0f};
    CallSettings s{3, 4.0f, 2.2f, 1.8f, true, true, 16.0f};

    const uint32_t id = mgr.enqueue_call(1, 0, 1000, 3, actions);
    CHECK(id == 1);
    CHECK(mgr.dancers().size() == 1);
    CHECK(mgr.dancers()[0].stage == CallStage::Dialing);

    // Still dialing at +200 ms.
    mgr.step(p, s, 1200, {{}}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::Dialing);

    // Moves to LoadingModel at +500 ms.
    mgr.step(p, s, 1500, {{}}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::LoadingModel);

    // Requests model.
    actions.clear();
    DancerTickInput in{};
    in.model_checked = true;
    in.model_valid = true;
    in.model_loaded = false;
    mgr.step(p, s, 2400, {in}, actions);
    CHECK(actions.size() == 1 && actions[0].kind == CallActionKind::RequestModel);

    // Model loaded -> spawns ped!
    actions.clear();
    in.model_loaded = true;
    mgr.step(p, s, 2600, {in}, actions);
    CHECK(actions.size() == 1 && actions[0].kind == CallActionKind::SpawnPed);
    CHECK(mgr.dancers()[0].stage == CallStage::Spawning);

    // Spawn returned valid EntityGuid immediately -> transitions to Approaching.
    mgr.notify_spawn_result(id, 0x12345, {0xAAA, 0xBBB}, 2600);
    CHECK(mgr.dancers()[0].stage == CallStage::Approaching);

    // Approaching far away -> configures mission ped, releases model, sends GoToEntity.
    actions.clear();
    DancerTickInput ped_in{};
    ped_in.ped_exists = true;
    ped_in.ped_dead = false;
    ped_in.ped_pos = {0.0f, -12.0f, 5.0f};
    ped_in.distance_to_player = 12.0f;
    mgr.step(p, s, 2700, {ped_in}, actions);
    CHECK(actions.size() == 3);
    CHECK(actions[0].kind == CallActionKind::ConfigureMissionPed);
    CHECK(actions[1].kind == CallActionKind::ReleaseModel);
    CHECK(actions[2].kind == CallActionKind::GoToEntity);

    // Arrives close -> turns to face player.
    actions.clear();
    ped_in.ped_pos = {0.0f, -2.1f, 5.0f};
    ped_in.distance_to_player = 2.1f;
    mgr.step(p, s, 4000, {ped_in}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::Turning);
    CHECK(actions.size() == 1 && actions[0].kind == CallActionKind::TurnToFacePlayer);

    // After turning duration -> starts dance scenario!
    actions.clear();
    mgr.step(p, s, 5000, {ped_in}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::Dancing);
    CHECK(actions.size() == 1 && actions[0].kind == CallActionKind::StartDanceScenario);
    CHECK(actions[0].scenario_hash == dance_style_at(0).hash);

    // Live dance switch -> clears tasks and triggers new scenario hash!
    mgr.set_dance(id, 1, 5500);
    actions.clear();
    mgr.step(p, s, 5600, {ped_in}, actions);
    CHECK(actions.size() == 2);
    CHECK(actions[0].kind == CallActionKind::ClearTasks);
    CHECK(actions[1].kind == CallActionKind::StartDanceScenario);
    CHECK(actions[1].scenario_hash == dance_style_at(1).hash);

    // Auto-mix fires after 16 seconds and switches to a new dance style automatically!
    actions.clear();
    mgr.step(p, s, 22000, {ped_in}, actions);
    CHECK(actions.size() == 2);
    CHECK(actions[0].kind == CallActionKind::ClearTasks);
    CHECK(actions[1].kind == CallActionKind::StartDanceScenario);
    CHECK(actions[1].scenario_hash != dance_style_at(1).hash);

    // Dismiss -> deletes entity and removes card.
    mgr.dismiss(id, 6000);
    actions.clear();
    mgr.step(p, s, 6100, {ped_in}, actions);
    CHECK(actions.size() == 1 && actions[0].kind == CallActionKind::DeleteEntity);
    CHECK(mgr.dancers().empty());
}

void test_fallback_and_max_cap() {
    CallManager mgr;
    std::vector<CallAction> actions;
    PlayerContext p{true, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f};
    CallSettings s{2, 4.0f, 2.2f, 1.8f, true, true, 16.0f};

    // Call 1 with invalid primary model -> automatically swaps to verified fallback.
    const uint32_t id1 = mgr.enqueue_call(0, 0, 0, 2, actions); // Mandy (unverified primary)
    const uint32_t primary = mgr.dancers()[0].primary_model;
    mgr.step(p, s, 1300, {{}}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::LoadingModel);

    DancerTickInput bad_in{};
    bad_in.model_checked = true;
    bad_in.model_valid = false;
    mgr.step(p, s, 1400, {bad_in}, actions);
    CHECK(mgr.dancers()[0].stage == CallStage::LoadingModel);
    CHECK(mgr.dancers()[0].used_fallback);
    CHECK(mgr.dancers()[0].active_model != primary);

    // Enqueue 2 more with max_dancers=2 -> oldest (id1) is evicted immediately.
    actions.clear();
    const uint32_t id2 = mgr.enqueue_call(1, 0, 2000, 2, actions);
    const uint32_t id3 = mgr.enqueue_call(3, 1, 2100, 2, actions);
    CHECK(id2 != id1 && id3 != id2);
    CHECK(mgr.active_non_failed_count() == 2);
}

void test_config_roundtrip() {
    ModConfig cfg{};
    cfg.language = 1;
    cfg.max_dancers = 99; // should clamp to 3
    cfg.spawn_distance = 100.0f; // clamp to 35
    cfg.dance_stop_dist = 0.2f; // clamp to 1.2
    cfg.approach_speed = 9.0f; // clamp to 2.5
    cfg.show_hud_pill = false;
    clamp_config(cfg);
    CHECK(cfg.max_dancers == 3);
    CHECK(approx(cfg.spawn_distance, 25.0f));
    CHECK(approx(cfg.dance_stop_dist, 1.2f));
    CHECK(approx(cfg.approach_speed, 2.5f));

    const std::string path = "vicecall_test_tmp.ini";
    CHECK(save_config_file(path, cfg));
    ModConfig loaded{};
    CHECK(load_config_file(path, loaded));
    CHECK(loaded.language == 1);
    CHECK(loaded.max_dancers == 3);
    CHECK(!loaded.show_hud_pill);
    std::remove(path.c_str());
}

} // namespace

int main() {
    test_catalog_integrity();
    test_geometry_helpers();
    test_full_call_lifecycle();
    test_fallback_and_max_cap();
    test_config_roundtrip();
    std::printf("All ViceCallVI unit tests passed!\n");
    return 0;
}
