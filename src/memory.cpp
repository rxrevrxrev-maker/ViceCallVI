#include "memory.hpp"

#include <cstring>
#include <limits>
#include <vector>

namespace vicecall::mem {

namespace {

constexpr DWORD kScarlettImageSize = 0x0B06D000u;
constexpr DWORD kScarlettTimestamp = 0x6AF783D4u;
constexpr uintptr_t kMaxUserAddress = 0x00007FFFFFFEFFFFull;

constexpr DWORD kReadMask =
    PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
    PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

bool seh_memcpy(void* dst, const void* src, size_t len) noexcept {
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool check_pe_scarlett(uintptr_t base, size_t region_size, ImageInfo& out) noexcept {
    if (region_size < sizeof(IMAGE_DOS_HEADER)) return false;

    uint8_t mz[2]{};
    if (!seh_memcpy(mz, reinterpret_cast<const void*>(base), 2)) return false;
    if (mz[0] != 'M' || mz[1] != 'Z') return false;

    IMAGE_DOS_HEADER dos{};
    if (!seh_memcpy(&dos, reinterpret_cast<const void*>(base), sizeof(dos))) return false;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 0x1000) return false;

    const size_t nt_off = static_cast<size_t>(dos.e_lfanew);
    if (nt_off + sizeof(IMAGE_NT_HEADERS64) > region_size) return false;

    IMAGE_NT_HEADERS64 nt{};
    if (!seh_memcpy(&nt, reinterpret_cast<const void*>(base + nt_off), sizeof(nt))) return false;

    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != kScarlettImageSize ||
        nt.FileHeader.TimeDateStamp != kScarlettTimestamp) {
        return false;
    }

    out = {};
    out.base = base;
    out.size = nt.OptionalHeader.SizeOfImage;
    out.timestamp = nt.FileHeader.TimeDateStamp;

    const size_t sec_off = nt_off + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    const WORD num_sec = nt.FileHeader.NumberOfSections;
    if (sec_off + static_cast<size_t>(num_sec) * sizeof(IMAGE_SECTION_HEADER) <= region_size) {
        for (WORD i = 0; i < num_sec; ++i) {
            IMAGE_SECTION_HEADER sh{};
            if (!seh_memcpy(&sh, reinterpret_cast<const void*>(base + sec_off + i * sizeof(IMAGE_SECTION_HEADER)), sizeof(sh)))
                break;
            if ((sh.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
                out.text_base = base + sh.VirtualAddress;
                out.text_size = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
                break;
            }
        }
    }
    if (out.text_base == 0 || out.text_size == 0) {
        out.text_base = base + 0x1000u;
        out.text_size = 0x05F3F966u;
    }

    if (nt.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        const auto& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (dir.VirtualAddress != 0 && dir.Size >= 12 &&
            static_cast<size_t>(dir.VirtualAddress) + dir.Size <= out.size) {
            out.pdata_base = base + dir.VirtualAddress;
            out.pdata_size = dir.Size;
        }
    }
    return true;
}

bool seh_scan_segment(uintptr_t seg_start, size_t limit, const uint8_t* bytes, const uint8_t* mask,
                      size_t plen, bool require_unique, uintptr_t& first, int& hits) noexcept {
    __try {
        const auto* p = reinterpret_cast<const uint8_t*>(seg_start);
        const uint8_t first_b = bytes[0];
        const uint8_t first_m = mask[0];
        for (size_t i = 0; i < limit; ++i) {
            if (first_m && p[i] != first_b) continue;
            bool ok = true;
            for (size_t j = 1; j < plen; ++j) {
                if (mask[j] && p[i + j] != bytes[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                if (hits == 0) first = seg_start + i;
                hits++;
                if (!require_unique || hits >= 2) {
                    return true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool seh_extract_stub_hash(const uint8_t* fn, size_t fn_len, uint64_t& out_hash) noexcept {
    __try {
        size_t cmp_pos = fn_len;
        const size_t search_end = (fn_len > 0x24u) ? 0x24u : fn_len;
        for (size_t i = 0; i + 4 <= search_end; ++i) {
            if (fn[i] == 0x83 && fn[i + 1] == 0x79 && fn[i + 2] == 0x10 && fn[i + 3] == 0x00) {
                cmp_pos = i;
                break;
            }
        }
        if (cmp_pos == fn_len) return false;

        const size_t js_end = (cmp_pos + 12u < fn_len) ? (cmp_pos + 12u) : fn_len;
        int64_t target_rel = -1;
        for (size_t p = cmp_pos + 4; p + 2 <= js_end; ++p) {
            if (fn[p] == 0x78) {
                const int8_t disp = static_cast<int8_t>(fn[p + 1]);
                target_rel = static_cast<int64_t>(p + 2) + disp;
                break;
            }
            if (p + 6 <= fn_len && fn[p] == 0x0F && fn[p + 1] == 0x88) {
                int32_t disp = 0;
                std::memcpy(&disp, fn + p + 2, sizeof(disp));
                target_rel = static_cast<int64_t>(p + 6) + disp;
                break;
            }
        }
        if (target_rel < 0 || static_cast<size_t>(target_rel) + 10 > fn_len) return false;

        const uint8_t* blk = fn + static_cast<size_t>(target_rel);
        const size_t rem = fn_len - static_cast<size_t>(target_rel);
        const size_t blk_scan = (rem > 16u) ? 16u : rem;
        for (size_t q = 0; q + 10 <= blk_scan; ++q) {
            if ((blk[q] == 0x48 || blk[q] == 0x49) && blk[q + 1] >= 0xB8 && blk[q + 1] <= 0xBF) {
                uint64_t h = 0;
                std::memcpy(&h, blk + q + 2, sizeof(h));
                out_hash = h;
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return false;
}

int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_pattern(const char* pattern, std::vector<uint8_t>& bytes, std::vector<uint8_t>& mask) noexcept {
    bytes.clear();
    mask.clear();
    if (!pattern) return false;
    const char* p = pattern;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '?') {
            bytes.push_back(0);
            mask.push_back(0);
            p++;
            if (*p == '?') p++;
        } else {
            const int hi = hex_nibble(p[0]);
            const int lo = p[1] ? hex_nibble(p[1]) : -1;
            if (hi < 0 || lo < 0) return false;
            bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
            mask.push_back(1);
            p += 2;
        }
    }
    return !bytes.empty();
}

} // namespace

bool is_canonical_ptr(uintptr_t addr) noexcept {
    return addr >= 0x10000u && addr <= kMaxUserAddress;
}

bool is_readable(uintptr_t addr, size_t len) noexcept {
    if (!is_canonical_ptr(addr) || len == 0) return false;
    if (addr > (std::numeric_limits<uintptr_t>::max)() - len || addr + len > kMaxUserAddress + 1u) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || (mbi.Protect & kReadMask) == 0) return false;
    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return addr + len <= end;
}

bool safe_read(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!dst || !is_readable(addr, len)) return false;
    return seh_memcpy(dst, reinterpret_cast<const void*>(addr), len);
}

bool find_scarlett_image(ImageInfo& out) noexcept {
    {
        MEMORY_BASIC_INFORMATION mbi{};
        const uintptr_t preferred = 0x140000000ull;
        if (VirtualQuery(reinterpret_cast<const void*>(preferred), &mbi, sizeof(mbi)) &&
            mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 &&
            (mbi.Protect & kReadMask) != 0) {
            if (check_pe_scarlett(preferred, mbi.RegionSize, out)) {
                return true;
            }
        }
    }

    uintptr_t cur = 0x10000ull;
    while (cur < kMaxUserAddress) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi))) break;
        const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const size_t rsize = mbi.RegionSize;
        if (mbi.State == MEM_COMMIT &&
            mbi.AllocationBase == mbi.BaseAddress &&
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 &&
            (mbi.Protect & kReadMask) != 0 &&
            rsize >= 0x1000) {
            if (check_pe_scarlett(base, rsize, out)) {
                return true;
            }
        }
        const uintptr_t next = base + rsize;
        if (next <= cur) break;
        cur = next;
    }
    return false;
}

uintptr_t scan_pattern(uintptr_t start, size_t size, const char* pattern,
                       bool require_unique, int* out_hits) noexcept {
    if (out_hits) *out_hits = 0;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask;
    if (!parse_pattern(pattern, bytes, mask)) return 0;
    const size_t plen = bytes.size();
    if (size < plen) return 0;

    uintptr_t first = 0;
    int hits = 0;

    const uintptr_t range_end = start + size;
    uintptr_t cur = start;
    while (cur < range_end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi))) break;
        const uintptr_t rbase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t rend = rbase + mbi.RegionSize;
        const uintptr_t seg_start = (cur > rbase) ? cur : rbase;
        const uintptr_t seg_end = (range_end < rend) ? range_end : rend;

        if (mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 &&
            (mbi.Protect & kReadMask) != 0 &&
            seg_end > seg_start && (seg_end - seg_start) >= plen) {
            const size_t limit = (seg_end - seg_start) - plen + 1;
            if (seh_scan_segment(seg_start, limit, bytes.data(), mask.data(), plen, require_unique, first, hits)) {
                if (out_hits) *out_hits = hits;
                return require_unique ? 0 : first;
            }
        }
        if (rend <= cur) break;
        cur = rend;
    }

    if (out_hits) *out_hits = hits;
    return (hits == 1) ? first : 0;
}

uint32_t scan_native_handlers_pdata(const ImageInfo& img, NativeTarget* targets,
                                    size_t target_count, uint32_t* out_total_stubs) noexcept {
    if (out_total_stubs) *out_total_stubs = 0;
    if (!targets || target_count == 0 || img.pdata_base == 0 || img.pdata_size < 12) return 0;
    if (!is_readable(img.pdata_base, img.pdata_size)) return 0;

    for (size_t i = 0; i < target_count; ++i) {
        targets[i].address = 0;
    }

    const size_t entry_count = img.pdata_size / 12u;
    const uintptr_t text_end = img.text_base + img.text_size;
    uint32_t total_stubs = 0;
    uint32_t matched = 0;

    for (size_t i = 0; i < entry_count; ++i) {
        uint32_t entry[3]{};
        if (!safe_read(img.pdata_base + i * 12u, entry, sizeof(entry))) break;
        const uint32_t begin_rva = entry[0];
        const uint32_t end_rva = entry[1];
        if (end_rva <= begin_rva) continue;
        const size_t fn_len = static_cast<size_t>(end_rva - begin_rva);
        if (fn_len < 32u || fn_len > 0x400u) continue;

        const uintptr_t fn_va = img.base + begin_rva;
        if (fn_va < img.text_base || fn_va + fn_len > text_end) continue;

        uint64_t hash = 0;
        if (!seh_extract_stub_hash(reinterpret_cast<const uint8_t*>(fn_va), fn_len, hash)) continue;

        total_stubs++;
        for (size_t t = 0; t < target_count; ++t) {
            if (targets[t].hash == hash && targets[t].address == 0) {
                targets[t].address = fn_va;
                matched++;
                break;
            }
        }
    }

    if (out_total_stubs) *out_total_stubs = total_stubs;
    return matched;
}

uintptr_t follow_rel32(uintptr_t insn_addr) noexcept {
    uint8_t buf[5]{};
    if (!safe_read(insn_addr, buf, 5)) return 0;
    if (buf[0] != 0xE8 && buf[0] != 0xE9) return 0;
    int32_t disp = 0;
    std::memcpy(&disp, buf + 1, 4);
    const intptr_t target = static_cast<intptr_t>(insn_addr + 5) + disp;
    return is_canonical_ptr(static_cast<uintptr_t>(target)) ? static_cast<uintptr_t>(target) : 0;
}

EpilogueHook15::~EpilogueHook15() {
    uninstall();
}

bool EpilogueHook15::install(uintptr_t target, void* callback, const uint8_t expected15[15]) noexcept {
    if (installed_ || !target || !callback || !expected15) return false;

    uint8_t cur[15]{};
    if (!safe_read(target, cur, 15)) return false;
    if (std::memcmp(cur, expected15, 15) != 0) return false;

    void* mem = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return false;

    // Executable trampoline preserving RAX and strict Win64 16-byte alignment:
    //   [0..13]  original 14 bytes (add rsp, 0x30; pop rbx; pop rbp; pop rdi; pop rsi; pop r12; pop r14; pop r15)
    //            (rsp now points to return address, so rsp % 16 == 8)
    //   [14]     push rax                 (rsp % 16 == 0)
    //   [15..18] sub rsp, 0x20            (Win64 shadow space, rsp % 16 == 0)
    //   [19..28] mov rax, imm64_callback
    //   [29..30] call rax                 (callee sees rsp % 16 == 8)
    //   [31..34] add rsp, 0x20
    //   [35]     pop rax
    //   [36]     ret
    uint8_t* code = static_cast<uint8_t*>(mem);
    std::memcpy(code, expected15, 14);
    code[14] = 0x50;
    code[15] = 0x48;
    code[16] = 0x83;
    code[17] = 0xEC;
    code[18] = 0x20;
    code[19] = 0x48;
    code[20] = 0xB8;
    const uint64_t cb_addr = reinterpret_cast<uint64_t>(callback);
    std::memcpy(code + 21, &cb_addr, 8);
    code[29] = 0xFF;
    code[30] = 0xD0;
    code[31] = 0x48;
    code[32] = 0x83;
    code[33] = 0xC4;
    code[34] = 0x20;
    code[35] = 0x58;
    code[36] = 0xC3;

    DWORD old_stub = 0;
    if (!VirtualProtect(mem, 4096, PAGE_EXECUTE_READ, &old_stub)) {
        VirtualFree(mem, 0, MEM_RELEASE);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), mem, 37);

    // 15-byte patch: mov rax, stub; jmp rax; nop; nop; nop.
    uint8_t patch[15]{};
    patch[0] = 0x48;
    patch[1] = 0xB8;
    const uint64_t stub_addr = reinterpret_cast<uint64_t>(mem);
    std::memcpy(patch + 2, &stub_addr, 8);
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    patch[12] = 0x90;
    patch[13] = 0x90;
    patch[14] = 0x90;

    DWORD old_prot = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), 15, PAGE_EXECUTE_READWRITE, &old_prot)) {
        VirtualFree(mem, 0, MEM_RELEASE);
        return false;
    }

    std::memcpy(saved_, cur, 15);
    const bool ok = seh_memcpy(reinterpret_cast<void*>(target), patch, 15);
    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(target), 15, old_prot, &unused);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(target), 15);

    if (!ok) {
        VirtualFree(mem, 0, MEM_RELEASE);
        return false;
    }

    target_ = target;
    stub_ = mem;
    installed_ = true;
    return true;
}

void EpilogueHook15::uninstall() noexcept {
    if (!installed_) return;
    DWORD old_prot = 0;
    if (VirtualProtect(reinterpret_cast<void*>(target_), 15, PAGE_EXECUTE_READWRITE, &old_prot)) {
        seh_memcpy(reinterpret_cast<void*>(target_), saved_, 15);
        DWORD unused = 0;
        VirtualProtect(reinterpret_cast<void*>(target_), 15, old_prot, &unused);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(target_), 15);
    }
    target_ = 0;
    installed_ = false;
}

} // namespace vicecall::mem
