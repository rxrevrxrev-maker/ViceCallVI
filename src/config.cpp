#include "config.hpp"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <queue>
#include <sstream>

namespace vicecall {

namespace {

std::mutex g_cfg_mutex;
ModConfig  g_cfg{};
std::atomic<bool> g_cfg_dirty{false};

Telemetry g_tel{};

std::mutex  g_status_mutex;
std::string g_status_msg = "Waiting for GTA VI 1.0.2.1...";

std::mutex g_snap_mutex;
std::vector<DancerSnapshot> g_snapshots;

std::mutex g_cmd_mutex;
std::queue<PendingCommand> g_cmd_queue;

std::mutex  g_toast_mutex;
std::string g_toast_text;
ULONGLONG   g_toast_start_ms = 0;
uint32_t    g_toast_dur_ms   = 0;

std::atomic<bool> g_phone_open{false};

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool parse_int(const std::string& v, int& out) noexcept {
    char* end = nullptr;
    const long val = std::strtol(v.c_str(), &end, 0);
    if (end == v.c_str()) return false;
    out = static_cast<int>(val);
    return true;
}

bool parse_float(const std::string& v, float& out) noexcept {
    char* end = nullptr;
    const float val = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(val)) return false;
    out = val;
    return true;
}

bool parse_bool(const std::string& v, bool& out) noexcept {
    if (v == "1" || v == "true" || v == "True" || v == "yes") {
        out = true;
        return true;
    }
    if (v == "0" || v == "false" || v == "False" || v == "no") {
        out = false;
        return true;
    }
    return false;
}

} // namespace

void clamp_config(ModConfig& cfg) noexcept {
    cfg.language = (cfg.language == 1) ? 1 : 0;
    if (cfg.toggle_vk <= 0 || cfg.toggle_vk > 255) cfg.toggle_vk = VK_F11;
    if (cfg.quick_call_vk < 0 || cfg.quick_call_vk > 255) cfg.quick_call_vk = VK_F12;
    if (cfg.dismiss_all_vk < 0 || cfg.dismiss_all_vk > 255) cfg.dismiss_all_vk = 0;
    cfg.max_dancers = std::clamp(cfg.max_dancers, 1, kMaxDancersLimit);
    if (!std::isfinite(cfg.spawn_distance)) cfg.spawn_distance = 4.0f;
    cfg.spawn_distance = std::clamp(cfg.spawn_distance, 2.0f, 25.0f);
    if (!std::isfinite(cfg.dance_stop_dist)) cfg.dance_stop_dist = 2.2f;
    cfg.dance_stop_dist = std::clamp(cfg.dance_stop_dist, 1.2f, 5.0f);
    if (!std::isfinite(cfg.approach_speed)) cfg.approach_speed = 1.8f;
    cfg.approach_speed = std::clamp(cfg.approach_speed, 0.8f, 2.5f);
    if (!std::isfinite(cfg.mix_interval_s)) cfg.mix_interval_s = 16.0f;
    cfg.mix_interval_s = std::clamp(cfg.mix_interval_s, 6.0f, 60.0f);
}

ModConfig get_active_config() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg;
}

void set_active_config(const ModConfig& cfg) {
    ModConfig copy = cfg;
    clamp_config(copy);
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = copy;
}

bool load_config_file(const std::string& path, ModConfig& cfg) {
    std::ifstream in(path);
    if (!in) return false;

    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string val = trim(line.substr(eq + 1));

        if (key == "language") parse_int(val, cfg.language);
        else if (key == "toggle_vk") parse_int(val, cfg.toggle_vk);
        else if (key == "quick_call_vk") parse_int(val, cfg.quick_call_vk);
        else if (key == "dismiss_all_vk") parse_int(val, cfg.dismiss_all_vk);
        else if (key == "max_dancers") parse_int(val, cfg.max_dancers);
        else if (key == "spawn_distance") parse_float(val, cfg.spawn_distance);
        else if (key == "dance_stop_dist") parse_float(val, cfg.dance_stop_dist);
        else if (key == "approach_speed") parse_float(val, cfg.approach_speed);
        else if (key == "spawn_in_front") parse_bool(val, cfg.spawn_in_front);
        else if (key == "auto_mix_dance") parse_bool(val, cfg.auto_mix_dance);
        else if (key == "mix_interval_s") parse_float(val, cfg.mix_interval_s);
        else if (key == "show_hud_pill") parse_bool(val, cfg.show_hud_pill);
        else if (key == "only_when_focused") parse_bool(val, cfg.only_when_focused);
    }
    clamp_config(cfg);
    return true;
}

bool save_config_file(const std::string& path, const ModConfig& cfg) {
    ModConfig clean = cfg;
    clamp_config(clean);
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;

    out << "[ViceCallVI]\n";
    out << "language=" << clean.language << "\n";
    out << "toggle_vk=" << clean.toggle_vk << "\n";
    out << "quick_call_vk=" << clean.quick_call_vk << "\n";
    out << "dismiss_all_vk=" << clean.dismiss_all_vk << "\n";
    out << "max_dancers=" << clean.max_dancers << "\n";
    out << "spawn_distance=" << clean.spawn_distance << "\n";
    out << "dance_stop_dist=" << clean.dance_stop_dist << "\n";
    out << "approach_speed=" << clean.approach_speed << "\n";
    out << "spawn_in_front=" << (clean.spawn_in_front ? 1 : 0) << "\n";
    out << "auto_mix_dance=" << (clean.auto_mix_dance ? 1 : 0) << "\n";
    out << "mix_interval_s=" << clean.mix_interval_s << "\n";
    out << "show_hud_pill=" << (clean.show_hud_pill ? 1 : 0) << "\n";
    out << "only_when_focused=" << (clean.only_when_focused ? 1 : 0) << "\n";
    return out.good();
}

void set_config_dirty_save() noexcept {
    g_cfg_dirty.store(true, std::memory_order_release);
}

bool consume_config_dirty_save() noexcept {
    return g_cfg_dirty.exchange(false, std::memory_order_acq_rel);
}

Telemetry& telemetry() noexcept {
    return g_tel;
}

void set_status_message(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_status_mutex);
    g_status_msg = msg;
}

std::string get_status_message() {
    std::lock_guard<std::mutex> lock(g_status_mutex);
    return g_status_msg;
}

void set_dancer_snapshots(const std::vector<DancerSnapshot>& list) {
    std::lock_guard<std::mutex> lock(g_snap_mutex);
    g_snapshots = list;
}

std::vector<DancerSnapshot> get_dancer_snapshots() {
    std::lock_guard<std::mutex> lock(g_snap_mutex);
    return g_snapshots;
}

void enqueue_command(const PendingCommand& cmd) {
    std::lock_guard<std::mutex> lock(g_cmd_mutex);
    if (g_cmd_queue.size() < 32) {
        g_cmd_queue.push(cmd);
    }
}

bool pop_command(PendingCommand& out) {
    std::lock_guard<std::mutex> lock(g_cmd_mutex);
    if (g_cmd_queue.empty()) return false;
    out = g_cmd_queue.front();
    g_cmd_queue.pop();
    return true;
}

void post_toast(const std::string& text, uint32_t duration_ms) {
    std::lock_guard<std::mutex> lock(g_toast_mutex);
    g_toast_text = text;
    g_toast_start_ms = GetTickCount64();
    g_toast_dur_ms = duration_ms;
}

bool get_active_toast(std::string& out_text, float& out_alpha) {
    std::lock_guard<std::mutex> lock(g_toast_mutex);
    if (g_toast_text.empty() || g_toast_dur_ms == 0) return false;
    const ULONGLONG elapsed = GetTickCount64() - g_toast_start_ms;
    if (elapsed >= g_toast_dur_ms) {
        g_toast_text.clear();
        return false;
    }
    const float rem = static_cast<float>(g_toast_dur_ms - elapsed);
    out_alpha = (rem < 450.0f) ? (rem / 450.0f) : 1.0f;
    out_text = g_toast_text;
    return true;
}

bool is_phone_open() noexcept {
    return g_phone_open.load(std::memory_order_acquire);
}

void set_phone_open(bool open) noexcept {
    g_phone_open.store(open, std::memory_order_release);
}

void toggle_phone_open() noexcept {
    bool cur = g_phone_open.load(std::memory_order_acquire);
    while (!g_phone_open.compare_exchange_weak(cur, !cur, std::memory_order_acq_rel)) {
    }
}

const char* vk_to_label(int vk) noexcept {
    switch (vk) {
        case 0:       return "—";
        case VK_F1:   return "F1";
        case VK_F2:   return "F2";
        case VK_F3:   return "F3";
        case VK_F4:   return "F4";
        case VK_F5:   return "F5";
        case VK_F6:   return "F6";
        case VK_F7:   return "F7";
        case VK_F8:   return "F8";
        case VK_F9:   return "F9";
        case VK_F10:  return "F10";
        case VK_F11:  return "F11";
        case VK_F12:  return "F12";
        case VK_END:  return "End";
        case VK_HOME: return "Home";
        case VK_INSERT: return "Ins";
        case VK_DELETE: return "Del";
        default:      return "Key";
    }
}

} // namespace vicecall
