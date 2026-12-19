#pragma once

#include <cstddef>
#include <cstdint>

namespace vicecall {

enum class VenueId : uint8_t {
    ViceBeach = 0,
    DelightsCabaret,
    JackOfHearts,
    Nine1Nine,
    LoungeJagua,
    VoodooTiki,
    Effluvia,
};

struct VenueEntry {
    VenueId     id;
    const char* name_en;
    const char* name_ru;
    const char* district_en;
    const char* district_ru;
    float       pin_x;
    float       pin_y;
    float       pin_z;
    uint32_t    accent_rgba; // ImGui packed color helper stored as 0xRRGGBBAA
};

struct DanceStyle {
    uint32_t    hash;
    const char* id_name;
    const char* label_en;
    const char* label_ru;
    const char* category_en;
    const char* category_ru;
};

struct ContactEntry {
    const char* id;
    const char* display_name_en;
    const char* display_name_ru;
    const char* tagline_en;
    const char* tagline_ru;
    VenueId     venue;
    uint32_t    model_hash;
    const char* model_name;
    bool        hash_verified;
    size_t      default_dance_index;
    uint32_t    avatar_rgba; // 0xRRGGBBAA
};

const VenueEntry* venues(size_t& count) noexcept;
const VenueEntry& venue_by_id(VenueId id) noexcept;

const DanceStyle* dance_styles(size_t& count) noexcept;
size_t dance_style_count() noexcept;
const DanceStyle& dance_style_at(size_t idx) noexcept;

const ContactEntry* contacts(size_t& count) noexcept;
size_t contact_count() noexcept;
const ContactEntry& contact_at(size_t idx) noexcept;

// Verified fallback model hashes tried in order if a contact's primary model fails validation/loading.
const uint32_t* fallback_models(size_t& count) noexcept;

} // namespace vicecall
