#include "config.hpp"
#include "game_hooks.hpp"
#include "overlay.hpp"

#include <Windows.h>

#include <atomic>

namespace {

std::atomic<bool> g_running{false};
HMODULE g_self_module = nullptr;

DWORD WINAPI init_worker(LPVOID /*param*/) {
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&init_worker), &pinned);

    vicecall::hooks::init_paths(g_self_module);
    vicecall::hooks::log_line("ViceCallVI v1.0.0 loaded - waiting for GTA VI 1.0.2.1 image...");

    vicecall::ModConfig cfg{};
    if (vicecall::load_config_file(vicecall::hooks::config_path(), cfg)) {
        vicecall::set_active_config(cfg);
        vicecall::hooks::log_line("Loaded config from %s (max_dancers=%d spawn_dist=%.1f stop_dist=%.1f)",
                                  vicecall::hooks::config_path().c_str(),
                                  cfg.max_dancers, cfg.spawn_distance, cfg.dance_stop_dist);
    } else {
        vicecall::set_active_config(cfg);
        vicecall::save_config_file(vicecall::hooks::config_path(), cfg);
    }

    HANDLE ov = CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
        vicecall::overlay::run_loop();
        return 0;
    }, nullptr, 0, nullptr);
    if (ov) CloseHandle(ov);

    bool saw_image = false;
    int retries = 0;
    while (g_running.load(std::memory_order_acquire) && !vicecall::hooks::is_initialized()) {
        if (!saw_image) {
            if (vicecall::hooks::try_initialize()) break;
            if (vicecall::telemetry().image_found.load(std::memory_order_relaxed)) {
                saw_image = true;
                retries = 1;
                Sleep(1500);
            } else {
                Sleep(500);
            }
        } else {
            Sleep(1500);
            if (vicecall::hooks::try_initialize()) break;
            retries++;
            if (retries >= 3 ||
                (vicecall::telemetry().natives_total.load(std::memory_order_relaxed) > 0 &&
                 vicecall::telemetry().natives_found.load(std::memory_order_relaxed) < 16)) {
                vicecall::hooks::log_line("Stopping hook retries after %d attempts.", retries);
                break;
            }
        }
    }
    return 0;
}

void start_mod(HMODULE hmodule) {
    if (g_running.exchange(true)) return;
    g_self_module = hmodule;
    HANDLE th = CreateThread(nullptr, 0, init_worker, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
}

void stop_mod(bool process_terminating) {
    if (!g_running.exchange(false)) return;
    vicecall::overlay::request_stop();
    if (!process_terminating) {
        vicecall::hooks::shutdown();
    }
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hModule);
            start_mod(hModule);
            break;
        case DLL_PROCESS_DETACH:
            stop_mod(lpReserved != nullptr);
            break;
    }
    return TRUE;
}
