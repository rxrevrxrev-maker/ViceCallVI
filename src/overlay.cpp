#include "overlay.hpp"

#include "call_state.hpp"
#include "catalog.hpp"
#include "config.hpp"
#include "game_hooks.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace vicecall::overlay {

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_click_through{true};
HWND g_overlay_hwnd = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swapchain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_pending_w = 0;
UINT g_pending_h = 0;

int g_active_tab = 0; // 0=Clubs, 1=Dances, 2=Active, 3=Settings
int g_venue_filter = -1; // -1 = All
int g_selected_dance = 0;

const wchar_t* kWindowClass = L"ViceCallVIOverlayClass";

ImVec4 rgba(uint32_t hex_rgba, float alpha_mul = 1.0f) {
    const float r = static_cast<float>((hex_rgba >> 24) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((hex_rgba >> 16) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((hex_rgba >> 8) & 0xFFu) / 255.0f;
    const float a = static_cast<float>(hex_rgba & 0xFFu) / 255.0f;
    return ImVec4(r, g, b, a * alpha_mul);
}

ImU32 rgba_u32(uint32_t hex_rgba, float alpha_mul = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(rgba(hex_rgba, alpha_mul));
}

void cleanup_rtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

void create_rtv() {
    cleanup_rtv();
    if (!g_swapchain || !g_device) return;
    ID3D11Texture2D* back_buffer = nullptr;
    if (SUCCEEDED(g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) && back_buffer) {
        g_device->CreateRenderTargetView(back_buffer, nullptr, &g_rtv);
        back_buffer->Release();
    }
}

bool create_d3d(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_swapchain, &g_device, &got, &g_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_swapchain, &g_device, &got, &g_ctx);
    }
    if (FAILED(hr)) return false;

    create_rtv();
    return g_rtv != nullptr;
}

void cleanup_d3d() {
    cleanup_rtv();
    if (g_swapchain) { g_swapchain->Release(); g_swapchain = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_click_through.load(std::memory_order_relaxed) && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
        case WM_NCHITTEST:
            if (g_click_through.load(std::memory_order_relaxed)) return HTTRANSPARENT;
            break;
        case WM_SIZE:
            if (g_device && wp != SIZE_MINIMIZED) {
                g_pending_w = LOWORD(lp);
                g_pending_h = HIWORD(lp);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct FindWndCtx {
    DWORD pid = 0;
    HWND best = nullptr;
    long best_area = 0;
};

BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindWndCtx*>(lp);
    if (hwnd == g_overlay_hwnd || !IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    const long w = rc.right - rc.left;
    const long h = rc.bottom - rc.top;
    if (w >= 640 && h >= 400 && w * h > ctx->best_area) {
        ctx->best = hwnd;
        ctx->best_area = w * h;
    }
    return TRUE;
}

HWND find_game_window() {
    FindWndCtx ctx{};
    ctx.pid = GetCurrentProcessId();
    EnumWindows(enum_windows_cb, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

void set_click_through(HWND hwnd, bool through) {
    const bool prev = g_click_through.exchange(through, std::memory_order_relaxed);
    if (prev == through) return;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (through) ex |= (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
    else ex &= ~(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void apply_phone_theme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding    = 26.0f;
    s.ChildRounding     = 14.0f;
    s.FrameRounding     = 10.0f;
    s.GrabRounding      = 8.0f;
    s.PopupRounding     = 12.0f;
    s.ScrollbarRounding = 8.0f;
    s.ScrollbarSize     = 7.0f;
    s.WindowBorderSize  = 2.0f;
    s.FrameBorderSize   = 0.0f;
    s.WindowPadding     = ImVec2(14.0f, 12.0f);
    s.ItemSpacing       = ImVec2(8.0f, 7.0f);

    auto* c = s.Colors;
    c[ImGuiCol_WindowBg]         = rgba(0x110C1DF2u);
    c[ImGuiCol_ChildBg]          = rgba(0x1A132BE6u);
    c[ImGuiCol_Border]           = rgba(0xFF3E9DC8u);
    c[ImGuiCol_Text]             = rgba(0xF8F2FFFFu);
    c[ImGuiCol_TextDisabled]     = rgba(0x9E90B8FFu);
    c[ImGuiCol_FrameBg]          = rgba(0x261B3CFFu);
    c[ImGuiCol_FrameBgHovered]   = rgba(0x342452FFu);
    c[ImGuiCol_FrameBgActive]    = rgba(0x412D66FFu);
    c[ImGuiCol_Button]           = rgba(0x2C1F45FFu);
    c[ImGuiCol_ButtonHovered]    = rgba(0xFF3E9DCCu);
    c[ImGuiCol_ButtonActive]     = rgba(0xD9247EFFu);
    c[ImGuiCol_Header]           = rgba(0x31214EFFu);
    c[ImGuiCol_HeaderHovered]    = rgba(0x422B68FFu);
    c[ImGuiCol_HeaderActive]     = rgba(0xFF3E9DB0u);
    c[ImGuiCol_SliderGrab]       = rgba(0x00E5FFFFu);
    c[ImGuiCol_SliderGrabActive] = rgba(0xFF3E9DFFu);
    c[ImGuiCol_CheckMark]        = rgba(0x00E5FFFFu);
    c[ImGuiCol_Separator]        = rgba(0x3D2D5CFFu);
    c[ImGuiCol_ScrollbarBg]      = rgba(0x0E091880u);
    c[ImGuiCol_ScrollbarGrab]    = rgba(0x4C3770FFu);
}

const char* stage_label(uint8_t st, bool ru) noexcept {
    switch (static_cast<CallStage>(st)) {
        case CallStage::Dialing:      return ru ? "Набор..." : "Dialing...";
        case CallStage::LoadingModel: return ru ? "Загрузка..." : "Loading...";
        case CallStage::Spawning:     return ru ? "Появление..." : "Spawning...";
        case CallStage::Approaching:  return ru ? "В пути" : "Approaching";
        case CallStage::Turning:      return ru ? "Подходит" : "Turning";
        case CallStage::Dancing:      return ru ? "Танцует" : "Dancing";
        case CallStage::Dismissing:   return ru ? "Уходит..." : "Dismissing...";
        case CallStage::Failed:       return ru ? "Ошибка" : "Failed";
        default:                      return "?";
    }
}

uint32_t stage_color(uint8_t st) noexcept {
    switch (static_cast<CallStage>(st)) {
        case CallStage::Dialing:      return 0xFFAE34FFu;
        case CallStage::LoadingModel: return 0x00E5FFFFu;
        case CallStage::Spawning:     return 0x00E5FFFFu;
        case CallStage::Approaching:  return 0x5EC8FFFFu;
        case CallStage::Turning:      return 0xA8FF60FFu;
        case CallStage::Dancing:      return 0xFF3E9DFFu;
        case CallStage::Failed:       return 0xFF5555FFu;
        default:                      return 0x9E90B8FFu;
    }
}

const char* fail_label(uint8_t r, bool ru) noexcept {
    switch (static_cast<FailReason>(r)) {
        case FailReason::ModelInvalid:      return ru ? "Модель не найдена" : "Invalid model";
        case FailReason::ModelLoadTimeout:  return ru ? "Таймаут загрузки" : "Load timeout";
        case FailReason::SpawnFailed:       return ru ? "CREATE_PED = 0" : "CREATE_PED = 0";
        case FailReason::SpawnGuidTimeout:  return ru ? "Нет GUID педа" : "Ped GUID timeout";
        case FailReason::EntityLost:        return ru ? "Модель потеряна" : "Entity lost";
        case FailReason::PlayerUnavailable: return ru ? "Игрок вне мира" : "Player unavailable";
        default:                            return "";
    }
}

void draw_avatar_badge(const ContactEntry& c, float size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 center(p.x + size * 0.5f, p.y + size * 0.5f);
    dl->AddCircleFilled(center, size * 0.5f, rgba_u32(c.avatar_rgba, 0.24f), 24);
    dl->AddCircle(center, size * 0.5f, rgba_u32(c.avatar_rgba, 0.92f), 24, 1.8f);

    char init[4]{};
    // Safe first UTF-8 glyph (handles 2-byte Cyrillic letters).
    const char* s = c.display_name_en;
    init[0] = s[0];
    const ImVec2 ts = ImGui::CalcTextSize(init);
    dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f), rgba_u32(0xFFFFFFFFu), init);
    ImGui::Dummy(ImVec2(size, size));
}

void draw_clubs_tab(bool ru, const ModConfig& cfg, uint32_t active_cnt) {
    // Quick top bar: Random + Beach hint
    ImGui::PushStyleColor(ImGuiCol_Button, rgba(0xFF3E9DC8u));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(0xFF60B2FFu));
    if (ImGui::Button(ru ? "Позвать рядом (F12)" : "Quick Call Here (F12)", ImVec2(-1.0f, 34.0f))) {
        enqueue_command({CommandKind::CallRandom, 0, 0, 0});
    }
    ImGui::PopStyleColor(2);

    ImGui::Spacing();
    ImGui::TextColored(rgba(0x9E90B8FFu), ru ? "Активно: %u / %d  •  Перед тобой" : "Active: %u / %d  •  Spawns near you",
                       active_cnt, cfg.max_dancers);

    // Venue filter chips (wrapped horizontal scroll).
    ImGui::BeginChild("##venue_chips", ImVec2(0, 34), false, ImGuiWindowFlags_HorizontalScrollbar);
    auto chip = [&](int id, const char* label, uint32_t col) {
        const bool sel = (g_venue_filter == id);
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? rgba(col, 0.90f) : rgba(0x261B3CFFu));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(col, 0.72f));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? rgba(0x0B0812FFu) : rgba(0xEFE8FAFFu));
        if (ImGui::SmallButton(label)) g_venue_filter = id;
        ImGui::PopStyleColor(3);
        ImGui::SameLine(0, 5);
    };
    chip(-1, ru ? "Все" : "All", 0x00E5FFFFu);
    size_t vcount = 0;
    const VenueEntry* vlist = venues(vcount);
    for (size_t i = 0; i < vcount; ++i) {
        chip(static_cast<int>(i), ru ? vlist[i].name_ru : vlist[i].name_en, vlist[i].accent_rgba);
    }
    ImGui::EndChild();

    // Contact cards
    ImGui::BeginChild("##contacts_scroll", ImVec2(0, -1), false);
    size_t ccount = 0;
    const ContactEntry* clist = contacts(ccount);
    for (size_t i = 0; i < ccount; ++i) {
        const ContactEntry& c = clist[i];
        if (g_venue_filter >= 0 && static_cast<int>(c.venue) != g_venue_filter) continue;
        const VenueEntry& v = venue_by_id(c.venue);

        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, rgba(0x1D1530EEu));
        ImGui::BeginChild("##card", ImVec2(0, 66), true, ImGuiWindowFlags_NoScrollbar);

        draw_avatar_badge(c, 42.0f);
        ImGui::SameLine(0, 10);

        ImGui::BeginGroup();
        ImGui::Text("%s", ru ? c.display_name_ru : c.display_name_en);
        if (c.hash_verified) {
            ImGui::SameLine(0, 5);
            ImGui::TextColored(rgba(0x3DF5A8FFu), "●");
        }
        ImGui::TextColored(rgba(v.accent_rgba, 0.95f), "%s", ru ? v.name_ru : v.name_en);
        ImGui::TextColored(rgba(0x9E90B8FFu), "%s", ru ? c.tagline_ru : c.tagline_en);
        ImGui::EndGroup();

        ImGui::SameLine(ImGui::GetContentRegionMax().x - 76.0f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, rgba(c.avatar_rgba, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(c.avatar_rgba, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, rgba(0x0E0916FFu));
        if (ImGui::Button(ru ? "Позвать" : "Call", ImVec2(72.0f, 30.0f))) {
            enqueue_command({CommandKind::CallContact, 0, i, static_cast<size_t>(g_selected_dance)});
        }
        ImGui::PopStyleColor(3);

        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void draw_dances_tab(bool ru) {
    ImGui::TextColored(rgba(0x00E5FFFFu), ru ? "Стиль танца (сценарии GTA VI)" : "Dance Style (GTA VI Scenarios)");
    ImGui::Spacing();

    if (ImGui::Button(ru ? "Подойди ко мне" : "Come closer", ImVec2(146.0f, 30.0f))) {
        enqueue_command({CommandKind::ComeCloserAll, 0, 0, 0});
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, rgba(0x521C35FFu));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(0xA82450FFu));
    if (ImGui::Button(ru ? "Отпустить всех" : "Dismiss all", ImVec2(-1.0f, 30.0f))) {
        enqueue_command({CommandKind::DismissAll, 0, 0, 0});
    }
    ImGui::PopStyleColor(2);

    ImGui::Separator();
    ImGui::BeginChild("##dances_scroll", ImVec2(0, -1), false);
    size_t dcount = 0;
    const DanceStyle* dlist = dance_styles(dcount);
    for (size_t i = 0; i < dcount; ++i) {
        const DanceStyle& ds = dlist[i];
        const bool sel = (g_selected_dance == static_cast<int>(i));
        ImGui::PushID(static_cast<int>(i));

        ImGui::PushStyleColor(ImGuiCol_Button, sel ? rgba(0xFF3E9DD8u) : rgba(0x211836FFu));
        if (ImGui::Button(ru ? ds.label_ru : ds.label_en, ImVec2(ImGui::GetContentRegionAvail().x - 84.0f, 30.0f))) {
            g_selected_dance = static_cast<int>(i);
            enqueue_command({CommandKind::SetDanceAll, 0, 0, i});
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextColored(rgba(0x9E90B8FFu), "%s", ru ? ds.category_ru : ds.category_en);
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void draw_active_tab(bool ru, const std::vector<DancerSnapshot>& snaps) {
    if (!snaps.empty()) {
        if (ImGui::Button(ru ? "Все ко мне" : "All come here", ImVec2(146.0f, 28.0f))) {
            enqueue_command({CommandKind::ComeCloserAll, 0, 0, 0});
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, rgba(0x521C35FFu));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(0xA82450FFu));
        if (ImGui::Button(ru ? "Отпустить всех" : "Dismiss all", ImVec2(-1.0f, 28.0f))) {
            enqueue_command({CommandKind::DismissAll, 0, 0, 0});
        }
        ImGui::PopStyleColor(2);
        ImGui::Spacing();
    }

    ImGui::BeginChild("##active_scroll", ImVec2(0, -1), false);
    if (snaps.empty()) {
        ImGui::Spacing();
        ImGui::Spacing();
        ImGui::TextColored(rgba(0x9E90B8FFu), ru ? "Нет активных вызовов.\nОткрой «Клубы» и нажми «Позвать»." : "No active calls.\nOpen 'Clubs' and tap 'Call'.");
        ImGui::EndChild();
        return;
    }

    for (const auto& sn : snaps) {
        const ContactEntry& c = contact_at(sn.contact_index);
        const DanceStyle& ds = dance_style_at(sn.dance_index);
        ImGui::PushID(static_cast<int>(sn.call_id));
        ImGui::BeginChild("##active_card", ImVec2(0, 96), true, ImGuiWindowFlags_NoScrollbar);

        ImGui::Text("%s", ru ? c.display_name_ru : c.display_name_en);
        ImGui::SameLine();
        ImGui::TextColored(rgba(stage_color(sn.stage)), "• %s", stage_label(sn.stage, ru));

        if (static_cast<CallStage>(sn.stage) == CallStage::Failed) {
            ImGui::TextColored(rgba(0xFF7777FFu), "%s (0x%08X)", fail_label(sn.fail_reason, ru), sn.active_model);
        } else {
            ImGui::TextColored(rgba(0xC6B8DCFFu), "%s  •  %.1f м  •  0x%08X%s",
                               ru ? ds.label_ru : ds.label_en,
                               sn.distance_m,
                               sn.active_model,
                               sn.used_fallback ? " (fb)" : "");
        }

        if (ImGui::SmallButton(ru ? "Танец +" : "Next Dance")) {
            const size_t next_d = (sn.dance_index + 1) % dance_style_count();
            enqueue_command({CommandKind::SetDanceOne, sn.call_id, 0, next_d});
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ru ? "Ко мне" : "Come")) {
            enqueue_command({CommandKind::ComeCloserOne, sn.call_id, 0, 0});
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(ru ? "Отпустить" : "Dismiss")) {
            enqueue_command({CommandKind::DismissOne, sn.call_id, 0, 0});
        }

        ImGui::EndChild();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void draw_settings_tab(bool ru, ModConfig& cfg) {
    bool dirty = false;

    ImGui::BeginChild("##settings_scroll", ImVec2(0, -1), false);
    ImGui::TextColored(rgba(0x00E5FFFFu), ru ? "Язык интерфейса" : "Language");
    if (ImGui::RadioButton("Русский", cfg.language == 0)) { cfg.language = 0; dirty = true; }
    ImGui::SameLine();
    if (ImGui::RadioButton("English", cfg.language == 1)) { cfg.language = 1; dirty = true; }

    ImGui::Separator();
    dirty |= ImGui::SliderInt(ru ? "Макс. танцовщиц" : "Max dancers", &cfg.max_dancers, 1, kMaxDancersLimit);
    dirty |= ImGui::Checkbox(ru ? "Появляться передо мной" : "Spawn in front of me", &cfg.spawn_in_front);
    dirty |= ImGui::SliderFloat(ru ? "Дистанция появления (м)" : "Spawn distance (m)", &cfg.spawn_distance, 2.0f, 25.0f, "%.1f");
    dirty |= ImGui::SliderFloat(ru ? "Дистанция танца (м)" : "Dance distance (m)", &cfg.dance_stop_dist, 1.2f, 5.0f, "%.1f");
    dirty |= ImGui::SliderFloat(ru ? "Скорость подхода" : "Approach speed", &cfg.approach_speed, 0.8f, 2.5f, "%.1f");
    dirty |= ImGui::Checkbox(ru ? "Авто-смена танцев (микс)" : "Auto-mix dances", &cfg.auto_mix_dance);
    if (cfg.auto_mix_dance) {
        dirty |= ImGui::SliderFloat(ru ? "Интервал смены (сек)" : "Mix interval (s)", &cfg.mix_interval_s, 6.0f, 60.0f, "%.0f");
    }
    dirty |= ImGui::Checkbox(ru ? "Показывать индикатор (справа)" : "Show HUD pill", &cfg.show_hud_pill);
    dirty |= ImGui::Checkbox(ru ? "Только при фокусе игры" : "Only when focused", &cfg.only_when_focused);

    ImGui::Separator();
    ImGui::TextColored(rgba(0x9E90B8FFu), ru ? "Телефон: %s  |  Быстрый вызов: %s" : "Phone: %s  |  Quick call: %s",
                       vk_to_label(cfg.toggle_vk), vk_to_label(cfg.quick_call_vk));
    if (dirty) {
        clamp_config(cfg);
        set_active_config(cfg);
        set_config_dirty_save();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(rgba(0x00E5FFFFu), ru ? "Диагностика" : "Diagnostics");
    auto& tel = telemetry();
    ImGui::Text("Hooks: %s  |  Tick: %s",
                tel.hooks_ready.load(std::memory_order_relaxed) ? "OK" : "WAIT",
                tel.script_tick_seen.load(std::memory_order_relaxed) ? "OK" : "WAIT");
    ImGui::Text("Natives: %u / %u (%u stubs)",
                tel.natives_found.load(std::memory_order_relaxed),
                tel.natives_total.load(std::memory_order_relaxed),
                tel.stubs_scanned.load(std::memory_order_relaxed));
    ImGui::Text("Spawned: %u  |  Failed: %u",
                tel.total_spawned.load(std::memory_order_relaxed),
                tel.total_failed.load(std::memory_order_relaxed));
    ImGui::TextWrapped("%s", get_status_message().c_str());
    ImGui::EndChild();
}

void draw_phone_window(bool ru, ModConfig& cfg, const std::vector<DancerSnapshot>& snaps, float screen_w, float screen_h) {
    const float phone_w = 340.0f;
    const float phone_h = std::min(560.0f, screen_h - 60.0f);
    ImGui::SetNextWindowPos(ImVec2(screen_w - phone_w - 28.0f, std::max(28.0f, screen_h - phone_h - 28.0f)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(phone_w, phone_h), ImGuiCond_Always);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar;

    if (!ImGui::Begin("##ViceCallPhone", nullptr, flags)) {
        ImGui::End();
        return;
    }

    // Top smartphone status bar (clock, title, notch, close X).
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char clk[16]{};
    std::snprintf(clk, sizeof(clk), "%02u:%02u", st.wHour, st.wMinute);
    ImGui::TextColored(rgba(0x00E5FFFFu), "%s", clk);
    ImGui::SameLine(phone_w * 0.5f - 46.0f);
    ImGui::TextColored(rgba(0xFF3E9DFFu), "VICE CALL");
    ImGui::SameLine(phone_w - 46.0f);
    if (ImGui::SmallButton(" X ")) {
        set_phone_open(false);
    }

    ImGui::Separator();

    // Content area leaving room for bottom nav bar.
    ImGui::BeginChild("##phone_body", ImVec2(0, -44.0f), false);
    const uint32_t active_cnt = telemetry().active_count.load(std::memory_order_relaxed);
    switch (g_active_tab) {
        case 0: draw_clubs_tab(ru, cfg, active_cnt); break;
        case 1: draw_dances_tab(ru); break;
        case 2: draw_active_tab(ru, snaps); break;
        case 3: draw_settings_tab(ru, cfg); break;
        default: break;
    }
    ImGui::EndChild();

    ImGui::Separator();

    // Smartphone bottom navigation bar.
    const float btn_w = (ImGui::GetContentRegionAvail().x - 18.0f) * 0.25f;
    auto nav_btn = [&](int idx, const char* lbl) {
        const bool sel = (g_active_tab == idx);
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? rgba(0xFF3E9DD0u) : rgba(0x1C1430FFu));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? rgba(0x0E0916FFu) : rgba(0xC9B8E0FFu));
        if (ImGui::Button(lbl, ImVec2(btn_w, 30.0f))) g_active_tab = idx;
        ImGui::PopStyleColor(2);
    };

    char active_lbl[32]{};
    std::snprintf(active_lbl, sizeof(active_lbl), ru ? "Выз(%u)" : "Live(%u)", active_cnt);
    nav_btn(0, ru ? "Клубы" : "Clubs");
    ImGui::SameLine(0, 6);
    nav_btn(1, ru ? "Танцы" : "Dance");
    ImGui::SameLine(0, 6);
    nav_btn(2, active_lbl);
    ImGui::SameLine(0, 6);
    nav_btn(3, ru ? "Опции" : "Opts");

    ImGui::End();
}

void draw_hud_pill(bool ru, const ModConfig& cfg, float screen_w) {
    if (!cfg.show_hud_pill) return;
    const uint32_t cnt = telemetry().active_count.load(std::memory_order_relaxed);
    const bool ready = telemetry().hooks_ready.load(std::memory_order_relaxed);
    if (!ready && !is_phone_open()) return;

    // Position cleanly at y=104 (below GodAmmoVI y=20 and FlyTeleportVI y=62).
    char txt[80]{};
    if (cnt > 0) {
        std::snprintf(txt, sizeof(txt), "%s/%s ViceCall  %u/%d", vk_to_label(cfg.toggle_vk), vk_to_label(cfg.quick_call_vk), cnt, cfg.max_dancers);
    } else {
        std::snprintf(txt, sizeof(txt), ru ? "%s Тел. | %s Вызов" : "%s Phone | %s Call", vk_to_label(cfg.toggle_vk), vk_to_label(cfg.quick_call_vk));
    }

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ts = ImGui::CalcTextSize(txt);
    const float pw = ts.x + 26.0f;
    const float ph = 28.0f;
    const ImVec2 p0(screen_w - pw - 20.0f, 104.0f);
    const ImVec2 p1(p0.x + pw, p0.y + ph);

    dl->AddRectFilled(p0, p1, rgba_u32(0x110C1DD8u), 14.0f);
    dl->AddRect(p0, p1, rgba_u32(cnt > 0 ? 0xFF3E9DFFu : 0x00E5FF90u), 14.0f, 0, 1.4f);
    dl->AddCircleFilled(ImVec2(p0.x + 11.0f, p0.y + ph * 0.5f), 4.0f,
                        rgba_u32(cnt > 0 ? 0xFF3E9DFFu : 0x3DF5A8FFu));
    dl->AddText(ImVec2(p0.x + 20.0f, p0.y + (ph - ts.y) * 0.5f), rgba_u32(0xF6F0FFFFu), txt);
}

void draw_toast(float screen_w, float screen_h) {
    std::string text;
    float alpha = 1.0f;
    if (!get_active_toast(text, alpha)) return;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    const float pw = ts.x + 28.0f;
    const float ph = 32.0f;
    const ImVec2 p0((screen_w - pw) * 0.5f, screen_h - 86.0f);
    const ImVec2 p1(p0.x + pw, p0.y + ph);
    dl->AddRectFilled(p0, p1, rgba_u32(0x130D22E6u, alpha), 16.0f);
    dl->AddRect(p0, p1, rgba_u32(0xFF3E9DFFu, alpha), 16.0f, 0, 1.5f);
    dl->AddText(ImVec2(p0.x + 14.0f, p0.y + (ph - ts.y) * 0.5f), rgba_u32(0xFFFFFFFFu, alpha), text.c_str());
}

void load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    const ImWchar* cyr = io.Fonts->GetGlyphRangesCyrillic();
    static const char* kPaths[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\tahoma.ttf",
    };
    for (const char* p : kPaths) {
        if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF(p, 15.5f, nullptr, cyr);
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

} // namespace

void request_stop() noexcept {
    g_stop.store(true, std::memory_order_release);
}

void run_loop() {
    g_stop.store(false, std::memory_order_release);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kWindowClass, L"ViceCallVI Overlay", WS_POPUP,
        0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        UnregisterClassW(kWindowClass, wc.hInstance);
        return;
    }
    g_overlay_hwnd = hwnd;

    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    if (!create_d3d(hwnd)) {
        DestroyWindow(hwnd);
        UnregisterClassW(kWindowClass, wc.hInstance);
        g_overlay_hwnd = nullptr;
        return;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    load_fonts();
    apply_phone_theme();

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);

    bool prev_toggle_down = false;
    bool prev_quick_down = false;
    bool prev_esc_down = false;
    bool prev_dismiss_down = false;
    HWND game_hwnd = nullptr;
    ULONGLONG last_wnd_search = 0;

    while (!g_stop.load(std::memory_order_acquire)) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_stop.store(true, std::memory_order_release);
        }
        if (g_stop.load(std::memory_order_acquire)) break;

        if (consume_config_dirty_save()) {
            save_config_file(hooks::config_path(), get_active_config());
        }

        const ULONGLONG now = GetTickCount64();
        if (!game_hwnd || !IsWindow(game_hwnd) || (now - last_wnd_search) >= 1500ull) {
            game_hwnd = find_game_window();
            last_wnd_search = now;
        }

        ModConfig cfg = get_active_config();
        const HWND fg = GetForegroundWindow();
        const bool focused = (!game_hwnd) || (fg == game_hwnd) || (fg == hwnd);

        if (focused || !cfg.only_when_focused) {
            const bool t_down = (GetAsyncKeyState(cfg.toggle_vk) & 0x8000) != 0;
            if (t_down && !prev_toggle_down) {
                toggle_phone_open();
            }
            prev_toggle_down = t_down;

            if (cfg.quick_call_vk > 0) {
                const bool q_down = (GetAsyncKeyState(cfg.quick_call_vk) & 0x8000) != 0;
                if (q_down && !prev_quick_down) {
                    hooks::log_line("Hotkey %s pressed -> queued CallRandom", vk_to_label(cfg.quick_call_vk));
                    enqueue_command({CommandKind::CallRandom, 0, 0, 0});
                }
                prev_quick_down = q_down;
            }

            const bool esc_down = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
            if (is_phone_open() && esc_down && !prev_esc_down) {
                set_phone_open(false);
            }
            prev_esc_down = esc_down;

            if (cfg.dismiss_all_vk > 0) {
                const bool d_down = (GetAsyncKeyState(cfg.dismiss_all_vk) & 0x8000) != 0;
                if (d_down && !prev_dismiss_down) {
                    enqueue_command({CommandKind::DismissAll, 0, 0, 0});
                }
                prev_dismiss_down = d_down;
            }
        } else {
            prev_toggle_down = false;
            prev_quick_down = false;
            prev_esc_down = false;
            prev_dismiss_down = false;
        }

        if (game_hwnd && IsWindow(game_hwnd)) {
            RECT cr{};
            if (GetClientRect(game_hwnd, &cr)) {
                POINT tl{cr.left, cr.top};
                ClientToScreen(game_hwnd, &tl);
                const int w = cr.right - cr.left;
                const int h = cr.bottom - cr.top;
                if (w > 100 && h > 100) {
                    SetWindowPos(hwnd, HWND_TOPMOST, tl.x, tl.y, w, h, SWP_NOACTIVATE);
                }
            }
        }

        const bool phone_open = is_phone_open();
        set_click_through(hwnd, !phone_open);

        if (g_pending_w > 0 && g_pending_h > 0) {
            cleanup_rtv();
            g_swapchain->ResizeBuffers(0, g_pending_w, g_pending_h, DXGI_FORMAT_UNKNOWN, 0);
            g_pending_w = 0;
            g_pending_h = 0;
            create_rtv();
        }

        std::string dummy_toast;
        float dummy_alpha = 0.0f;
        const bool has_toast = get_active_toast(dummy_toast, dummy_alpha);
        const bool should_draw = (focused || !cfg.only_when_focused) &&
                                 (phone_open || has_toast || (cfg.show_hud_pill && telemetry().hooks_ready.load(std::memory_order_relaxed)));

        const float clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);

        if (should_draw) {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            const bool ru = (static_cast<UiLanguage>(cfg.language) == UiLanguage::Russian);
            const float sw = io.DisplaySize.x;
            const float sh = io.DisplaySize.y;

            draw_hud_pill(ru, cfg, sw);
            if (phone_open) {
                const auto snaps = get_dancer_snapshots();
                draw_phone_window(ru, cfg, snaps, sw, sh);
            }
            if (has_toast) {
                draw_toast(sw, sh);
            }

            ImGui::Render();
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swapchain->Present(1, 0);
        } else {
            g_swapchain->Present(0, 0);
            Sleep(35);
        }
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_d3d();
    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClass, wc.hInstance);
    g_overlay_hwnd = nullptr;
}

} // namespace vicecall::overlay
