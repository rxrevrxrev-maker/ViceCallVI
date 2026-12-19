#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace vicecall {

enum class UiLanguage : uint8_t {
    Russian = 0,
    English = 1,
};

constexpr int kMaxDancersLimit = 3;

struct ModConfig {
    int   language          = 0;     // 0 = RU, 1 = EN
    int   toggle_vk         = 0x7A;  // VK_F11
    int   quick_call_vk     = 0x7B;  // VK_F12 (instant spawn near player without opening phone)
    int   dismiss_all_vk    = 0;     // Optional quick dismiss hotkey (0 = unbound)
    int   max_dancers       = 3;     // 1..3 active dancers
    float spawn_distance    = 4.0f;  // 2..25 m (default right near player!)
    float dance_stop_dist   = 2.2f;  // 1.2..5.0 m in front of player
    float approach_speed    = 1.8f;  // 0.8..2.5
    bool  spawn_in_front    = true;  // true = right in front of camera (beach/nature friendly)
    bool  auto_mix_dance    = true;  // auto-switch dance style every mix_interval_s
    float mix_interval_s    = 16.0f; // 6..60 s
    bool  show_hud_pill     = true;
    bool  only_when_focused = true;
};

struct DancerSnapshot {
    uint32_t call_id         = 0;
    size_t   contact_index   = 0;
    size_t   dance_index     = 0;
    uint32_t active_model    = 0;
    uint8_t  stage           = 0; // matches CallStage
    uint8_t  fail_reason     = 0; // matches FailReason
    bool     used_fallback   = false;
    float    distance_m      = 0.0f;
    float    stage_elapsed_s = 0.0f;
};

struct Telemetry {
    std::atomic<bool>     image_found{false};
    std::atomic<bool>     hooks_ready{false};
    std::atomic<bool>     script_tick_seen{false};
    std::atomic<bool>     player_valid{false};
    std::atomic<uint32_t> stubs_scanned{0};
    std::atomic<uint32_t> natives_found{0};
    std::atomic<uint32_t> natives_total{0};
    std::atomic<uint32_t> ticks_processed{0};
    std::atomic<uint32_t> active_count{0};
    std::atomic<uint32_t> total_spawned{0};
    std::atomic<uint32_t> total_failed{0};
    std::atomic<float>    player_x{0.0f};
    std::atomic<float>    player_y{0.0f};
    std::atomic<float>    player_z{0.0f};
};

enum class CommandKind : uint8_t {
    None = 0,
    CallContact,
    CallRandom,
    SetDanceOne,
    SetDanceAll,
    ComeCloserOne,
    ComeCloserAll,
    DismissOne,
    DismissAll,
};

struct PendingCommand {
    CommandKind kind          = CommandKind::None;
    uint32_t    call_id       = 0;
    size_t      contact_index = 0;
    size_t      dance_index   = 0;
};

// Config storage & INI persistence.
ModConfig get_active_config();
void set_active_config(const ModConfig& cfg);
void clamp_config(ModConfig& cfg) noexcept;
bool load_config_file(const std::string& path, ModConfig& cfg);
bool save_config_file(const std::string& path, const ModConfig& cfg);
void set_config_dirty_save() noexcept;
bool consume_config_dirty_save() noexcept;

// Telemetry & UI snapshots.
Telemetry& telemetry() noexcept;
void set_status_message(const std::string& msg);
std::string get_status_message();

void set_dancer_snapshots(const std::vector<DancerSnapshot>& list);
std::vector<DancerSnapshot> get_dancer_snapshots();

// Thread-safe command queue (UI -> script tick).
void enqueue_command(const PendingCommand& cmd);
bool pop_command(PendingCommand& out);

// Toast notifications (script tick -> overlay).
void post_toast(const std::string& text, uint32_t duration_ms = 2600);
bool get_active_toast(std::string& out_text, float& out_alpha);

// Overlay visibility.
bool is_phone_open() noexcept;
void set_phone_open(bool open) noexcept;
void toggle_phone_open() noexcept;

// Utility.
const char* vk_to_label(int vk) noexcept;

} // namespace vicecall
