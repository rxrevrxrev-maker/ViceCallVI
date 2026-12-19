#include "catalog.hpp"

namespace vicecall {

namespace {

// Real GTA VI venues & beach spots from map_pins.tsv.
constexpr VenueEntry kVenues[] = {
    {VenueId::ViceBeach,       "Resort / VIP",      "Курорт / VIP",      "Ocean Beach",   "Оушен-Бич",      1350.0f,  1100.0f,  3.5f, 0x00F5D4FF},
    {VenueId::DelightsCabaret, "Delights Cabaret",  "Delights Cabaret",  "Port Gellhorn", "Порт-Геллхорн", -6361.5f,  3588.9f,  8.0f, 0xFF3E9DFF},
    {VenueId::JackOfHearts,    "Jack of Hearts",    "Jack of Hearts",    "Vice City",     "Вайс-Сити",      -676.8f,  1231.5f,  2.9f, 0xFF6B4AFF},
    {VenueId::Nine1Nine,       "NINE1NINE",         "NINE1NINE",         "Vice City",     "Вайс-Сити",      -671.1f,   472.6f,  4.5f, 0x00E5FFFF},
    {VenueId::LoungeJagua,     "Lounge Jagua Club", "Lounge Jagua Club", "Vice City",     "Вайс-Сити",      -209.4f,   449.1f, 15.0f, 0xFFAE34FF},
    {VenueId::VoodooTiki,      "Voodoo Tiki",       "Voodoo Tiki",       "Peacock Bay",   "Пикок-Бэй",     -1273.1f, -1630.6f,  8.8f, 0x3DF5A8FF},
    {VenueId::Effluvia,        "Effluvia",          "Effluvia",          "Ocean Beach",   "Оушен-Бич",      1466.9f,  1338.8f, 44.1f, 0xB46CFFFF},
};

// Real GTA VI club, beach & party dance scenarios from scenarios.tsv (JOAAT hashes).
constexpr DanceStyle kDances[] = {
    {0xEB184842u, "stand_dance_techno_sexy_high",           "Techno High",     "Техно драйв",       "Techno",  "Техно"},
    {0xD447AFE4u, "stand_dance_techno_sexy_max",            "Techno Rave",     "Техно рейв",        "Techno",  "Техно"},
    {0x456735B1u, "stand_dance_techno_handsinair_max",      "Rave Hands Up",   "Рейв руки вверх",   "Party",   "Пати"},
    {0xC3ED327Fu, "stand_dance_techno_handsinair_high",     "Festival Wave",   "Фестиваль",         "Party",   "Пати"},
    {0xF9532E23u, "stand_dance_twerk",                      "Twerk",           "Тверк",             "Club",    "Клуб"},
    {0x2C16D55Cu, "stand_dance_sexy_waiting_dancer",        "VIP Waiting",     "VIP-танец",         "Club",    "Клуб"},
    {0x08F52994u, "stand_flirty",                           "Flirty Pose",     "Флирт",             "Club",    "Клуб"},
    {0x1A2F6C3Cu, "stand_dance_latin_sexy_high",            "Latin Fire",      "Латина драйв",      "Latin",   "Латина"},
    {0x53C30AFBu, "stand_dance_latin_sexy_handsinair_high", "Latin Hands Up",  "Латина руки вверх", "Latin",   "Латина"},
    {0xC698A304u, "stand_dance_latin_sexy_low",             "Latin Slow",      "Латина медл.",      "Latin",   "Латина"},
    {0x110F689Au, "stand_dance_latin_sexy_drink_low",       "Beach Cocktail",  "Пляжный коктейль",  "Beach",   "Пляж"},
    {0xC8C29E86u, "stand_dance_latin_high",                 "Samba High",      "Самба драйв",       "Latin",   "Латина"},
    {0xCB4A4E11u, "stand_dance_hiphop_sexy_high",           "Hip-Hop High",    "Хип-хоп драйв",     "Hip-Hop", "Хип-хоп"},
    {0x1A94DC17u, "stand_dance_hiphop_sexy_max",            "Hip-Hop Max",     "Хип-хоп макс",      "Hip-Hop", "Хип-хоп"},
    {0x332BA4D4u, "stand_dance_hiphop_sexy_med",            "Hip-Hop Groove",  "Хип-хоп грув",      "Hip-Hop", "Хип-хоп"},
    {0x07A03705u, "stand_dance_hiphop_sexy_low",            "Hip-Hop Soft",    "Хип-хоп лайт",      "Hip-Hop", "Хип-хоп"},
    {0xA9227024u, "stand_dance_hiphop_high",                "Street Bounce",   "Стрит баунс",       "Hip-Hop", "Хип-хоп"},
    {0x05FC4868u, "stand_dance_techno_sexy_low",            "Techno Soft",     "Техно лайт",        "Techno",  "Техно"},
    {0x84B11560u, "stand_dance_techno_sexy_med",            "Techno Groove",   "Техно грув",        "Techno",  "Техно"},
    {0x183B34EEu, "stand_dance_rock_sexy_low",              "Rock Slow",       "Рок лайт",          "Rock",    "Рок"},
    {0x777E1C7Eu, "stand_dance_rock_sexy_med",              "Rock Groove",     "Рок грув",          "Rock",    "Рок"},
    {0xD5B73992u, "stand_dance_rock_sexy_high",             "Rock High",       "Рок драйв",         "Rock",    "Рок"},
    {0xEF048FFDu, "stand_dance_rock_sexy_max",              "Rock Wild",       "Рок макс",          "Rock",    "Рок"},
    {0x4C3FB54Fu, "stand_dance_rock_drink_max",             "Party Drink",     "Тусовка драйв",     "Party",   "Пати"},
    {0x49BEC0A6u, "stand_dance_drunk_med",                  "Free Groove",     "Свободный вайб",    "Party",   "Пати"},
};

// Adult consenting nightclub/bar dancer contacts backed by real GTA VI ped model hashes
// from game_data.tsv. hash_verified=true models are also prioritized in the fallback chain.
constexpr ContactEntry kContacts[] = {
    // Beach, swimwear & activewear (vanilla GTA VI models from game_data.tsv).
    {"swim_hi",   "Alina",     "Алина",     "Beach swimwear VIP",  "Пляжный образ",      VenueId::ViceBeach,       0x29C13165u, "a_f_o_aa_tourist_swim_mixed_high_00", false,  7, 0x00F5D4FF},
    {"swim_loc",  "Marina",    "Марина",    "Local beach style",   "Пляж Оушен-Бич",     VenueId::ViceBeach,       0xBB8F10C7u, "a_f_x_aa_local_swim_mixed_high_00",   false,  8, 0x2CE8FFFF},
    {"swim_mid",  "Daria",     "Даша",      "Summer resort vibe",  "Курортный стиль",    VenueId::ViceBeach,       0xC3C118FDu, "a_f_x_aa_tourist_swim_mixed_high_00", false, 10, 0x62FFDAFF},
    {"beach_loc", "Talia",     "Талия",     "Ocean Beach local",   "Пляжная тусовка",    VenueId::ViceBeach,       0xE6602CB8u, "a_f_o_beach_00",                      false,  4, 0x45D9B8FF},
    {"yoga_f",    "Vika",      "Вика",      "Sport / yoga outfit", "Спорт и фитнес",     VenueId::ViceBeach,       0x8CE9A76Fu, "a_f_x_aa_yoga_sport_mixed_mid_00",    false, 12, 0x9DFF70FF},
    {"active_s",  "Nika",      "Ника",      "Activewear sport",    "Спортивный образ",   VenueId::ViceBeach,       0x5ACE96DEu, "a_f_x_aa_activewear_sport_mixed_mid_00", true, 13, 0x70E8FFFF},
    {"active_c",  "Liza",      "Лиза",      "Activewear casual",   "Фитнес-кэжуал",      VenueId::ViceBeach,       0x1770671Du, "a_f_x_aa_activewear_casual_mixed_mid_00", true, 2, 0xA2F5C4FF},

    {"mandy",     "Mandy",     "Мэнди",     "Cabaret headliner",   "Звезда кабаре",      VenueId::DelightsCabaret, 0xD7C0CDFFu, "cs_mandy",                 false,  5, 0xFF3E9DFF},
    {"delight_b", "Roxy",      "Рокси",     "Main stage queen",    "Главная сцена",      VenueId::DelightsCabaret, 0xF5E7B7FDu, "cs_nastydimez_roxyrashad", true,   4, 0xFF5FA2FF},
    {"bar_host",  "Chloe",     "Хлоя",      "Late shift bartender", "Бармен ночной смены", VenueId::DelightsCabaret, 0xE5E45568u, "cs_delights_bartender", false,  7, 0xFF8066FF},

    {"valentina", "Valentina", "Валентина", "VIP lounge dancer",   "Танцовщица VIP",     VenueId::JackOfHearts,    0xC53A43F1u, "cs_valentina",             true,   4, 0xFF4D6DFF},
    {"vip_guest", "Sasha",     "Саша",      "Afterparty regular",  "Гостья афтепати",    VenueId::JackOfHearts,    0x04608A96u, "cs_club_vip_guest",        false,  0, 0xFF7090FF},

    {"disco_f",   "Kira",      "Кира",      "Techno floor star",   "Звезда танцпола",    VenueId::Nine1Nine,       0x0FA8550Eu, "ex_discowmls_f_00",        true,   1, 0x00E5FFFF},
    {"hiphop_f",  "Nadia",     "Надя",      "Nightlife crew",      "Хип-хоп сет",        VenueId::Nine1Nine,       0xE579CC50u, "a_f_x_aa_hiphop_nightlife_mixed_mid_00", false, 12, 0x33C5FFFF},

    {"isabella",  "Isabella",  "Изабелла",  "Latin rhythm VIP",    "Латина VIP",         VenueId::LoungeJagua,     0xF16599C3u, "cs_isabella",              true,   8, 0xFFAE34FF},
    {"mia",       "Mia",       "Мия",       "Jagua cocktail host", "Хостес клуба",       VenueId::LoungeJagua,     0x591F1954u, "cs_mia_caminos",           false,  7, 0xFFC95CFF},

    {"party_ex",  "Lola",      "Лола",      "Tiki party host",     "Тики-вечеринка",     VenueId::VoodooTiki,      0x2603660Au, "cs_party_exassist",        true,   3, 0x3DF5A8FF},
    {"night_t",   "Diana",     "Диана",     "Summer nightlife",    "Ночная тусовка",     VenueId::VoodooTiki,      0x89AED9C3u, "a_f_x_aa_tourist_nightlife_mixed_mid_00", false, 10, 0x5CE6C8FF},

    {"secrearo",  "Eva",       "Ева",       "Effluvia resident",   "Резидент Effluvia",  VenueId::Effluvia,        0x06BFB6FDu, "ex_secrearo_f_00",         true,   2, 0xB46CFFFF},
    {"annabelle", "Annabelle", "Аннабель",  "Ocean Beach VIP",     "VIP Оушен-Бич",      VenueId::Effluvia,        0x944DDE2Fu, "cs_annabelle",             false, 22, 0xD08CFFFF},
    {"rosebud",   "Rose",      "Роуз",      "Late-night encore",   "Ночной бис",         VenueId::Effluvia,        0xDC136720u, "cs_rosebud",               false, 13, 0xE868C8FF},
};

constexpr uint32_t kFallbacks[] = {
    0x0FA8550Eu, // ex_discowmls_f_00 (verified)
    0xC53A43F1u, // cs_valentina (verified)
    0xF16599C3u, // cs_isabella (verified)
    0xF5E7B7FDu, // cs_nastydimez_roxyrashad (verified)
    0x2603660Au, // cs_party_exassist (verified)
    0x06BFB6FDu, // ex_secrearo_f_00 (verified)
    0x1770671Du, // a_f_x_aa_activewear_casual_mixed_mid_00 (verified)
    0x5ACE96DEu, // a_f_x_aa_activewear_sport_mixed_mid_00 (verified)
};

} // namespace

const VenueEntry* venues(size_t& count) noexcept {
    count = sizeof(kVenues) / sizeof(kVenues[0]);
    return kVenues;
}

const VenueEntry& venue_by_id(VenueId id) noexcept {
    const size_t idx = static_cast<size_t>(id);
    if (idx < sizeof(kVenues) / sizeof(kVenues[0])) {
        return kVenues[idx];
    }
    return kVenues[0];
}

const DanceStyle* dance_styles(size_t& count) noexcept {
    count = sizeof(kDances) / sizeof(kDances[0]);
    return kDances;
}

size_t dance_style_count() noexcept {
    return sizeof(kDances) / sizeof(kDances[0]);
}

const DanceStyle& dance_style_at(size_t idx) noexcept {
    const size_t n = dance_style_count();
    return kDances[(idx < n) ? idx : 0];
}

const ContactEntry* contacts(size_t& count) noexcept {
    count = sizeof(kContacts) / sizeof(kContacts[0]);
    return kContacts;
}

size_t contact_count() noexcept {
    return sizeof(kContacts) / sizeof(kContacts[0]);
}

const ContactEntry& contact_at(size_t idx) noexcept {
    const size_t n = contact_count();
    return kContacts[(idx < n) ? idx : 0];
}

const uint32_t* fallback_models(size_t& count) noexcept {
    count = sizeof(kFallbacks) / sizeof(kFallbacks[0]);
    return kFallbacks;
}

} // namespace vicecall
