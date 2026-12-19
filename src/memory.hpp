#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>

namespace vicecall::mem {

struct ImageInfo {
    uintptr_t base = 0;
    size_t size = 0;
    uintptr_t text_base = 0;
    size_t text_size = 0;
    uintptr_t pdata_base = 0;
    size_t pdata_size = 0;
    DWORD timestamp = 0;
};

struct NativeTarget {
    uint64_t hash = 0;
    uintptr_t address = 0;
};

bool find_scarlett_image(ImageInfo& out) noexcept;

bool is_canonical_ptr(uintptr_t addr) noexcept;
bool is_readable(uintptr_t addr, size_t len) noexcept;
bool safe_read(uintptr_t addr, void* dst, size_t len) noexcept;

template <typename T>
bool read_val(uintptr_t addr, T& out) noexcept {
    return safe_read(addr, &out, sizeof(T));
}

uintptr_t scan_pattern(uintptr_t start, size_t size, const char* pattern,
                       bool require_unique = true, int* out_hits = nullptr) noexcept;

uint32_t scan_native_handlers_pdata(const ImageInfo& img, NativeTarget* targets,
                                    size_t target_count, uint32_t* out_total_stubs = nullptr) noexcept;

// Resolves the target VA of a direct E8 (call rel32) or E9 (jmp rel32) instruction.
uintptr_t follow_rel32(uintptr_t insn_addr) noexcept;

// 15-byte epilogue hook for the script runner function (RVA 0x3DE20BF),
// which has zero overlap with GodAmmoVI (0x3DE2550) or FlyTeleportVI (0x3DE7D6E)
// and avoids forwarding stack arguments (arg5/arg6) of RVA 0x3DE1F10.
class EpilogueHook15 {
public:
    EpilogueHook15() = default;
    ~EpilogueHook15();

    EpilogueHook15(const EpilogueHook15&) = delete;
    EpilogueHook15& operator=(const EpilogueHook15&) = delete;

    bool install(uintptr_t target, void* callback, const uint8_t expected15[15]) noexcept;
    void uninstall() noexcept;

    bool installed() const noexcept { return installed_; }

private:
    uintptr_t target_ = 0;
    void* stub_ = nullptr;
    uint8_t saved_[15]{};
    bool installed_ = false;
};

} // namespace vicecall::mem
