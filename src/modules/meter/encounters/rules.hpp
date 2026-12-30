#pragma once
#include "state.hpp"
#include <string_view>

// Actor and skill identities for the 20261217 profile. Never key a fight by
// maximum health, localized display name or the duration of a silence.
namespace combat::meter {
namespace cavern {
inline constexpr std::int64_t body = 656306467;
inline constexpr std::int64_t lightning = 315234046;
inline constexpr std::int64_t fire = 676418007;
inline constexpr std::int64_t left = 289765101;
inline constexpr std::int64_t right = 1479371486;

constexpr bool orb(std::int64_t sheet) {
    return sheet == lightning || sheet == fire;
}

constexpr bool arm(std::int64_t sheet) {
    return sheet == left || sheet == right;
}
} // namespace cavern

namespace temple {
inline constexpr std::int64_t body = 1700365375;
inline constexpr std::int64_t room = 1686849438;
inline constexpr std::int32_t origin = 1485361359;
constexpr bool outside(std::int64_t sheet) { return sheet == 585600154 || sheet == 391464009; }
constexpr bool crystal(std::int64_t sheet) { return sheet == 811243357 || sheet == 1406258138; }
} // namespace temple

namespace altar {
inline constexpr std::int64_t body = 1603262991;
inline constexpr std::int64_t shrine = 419936999;
inline constexpr unsigned count = 3;
inline constexpr std::int32_t purgatory = 309786943;
inline constexpr std::int32_t collapse = 1702120859;
} // namespace altar

namespace cavern {
inline constexpr std::int32_t right_cast = 1039109741;
inline constexpr std::int32_t left_cast = 392789619;
} // namespace cavern

constexpr bool is_encounter_skill(std::int32_t skill) {
    return skill == cavern::right_cast || skill == cavern::left_cast ||
           skill == temple::origin ||
           skill == altar::purgatory || skill == altar::collapse;
}

// The caller has already identified a positive skill ID on an Action.
constexpr bool is_action_fire(std::string_view name) {
    return !name.ends_with("_Casting") && !name.ends_with("_Channeling") &&
           !name.ends_with("_Cancel") && !name.ends_with("_Fail");
}

constexpr Encounter encounter_for(std::int64_t sheet) {
    switch (sheet) {
    case cavern::body: return Encounter::Cavern;
    case temple::body: return Encounter::Temple;
    case altar::body: return Encounter::Altar;
    default: return Encounter::None;
    }
}
} // namespace combat::meter
