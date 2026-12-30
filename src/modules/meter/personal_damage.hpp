#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <string>

namespace combat::meter {
// Never persist the key or infer identity from damage rank, display name or object ID.
struct CharacterKey {
    std::int64_t realm = 0, character = 0;
    auto operator<=>(const CharacterKey&) const = default;
    explicit operator bool() const { return realm > 0 && character > 0; }
};

struct PersonalSession {
    std::uint64_t publisher = 0, session = 0;
    bool replay = false;
    std::uint8_t basis = 0;
    auto operator<=>(const PersonalSession&) const = default;
};

// GC 21236 HitFlags. The presentation's HighlightFlags has a different layout.
// Each positive player floater contributes once per matching trait, even if
// both the base flag and a strong/weak variant are set.
enum Trait : std::size_t { critical, rapid, powerful, pursuit, weakness, broken,
                           basic, multiple, additional, counter, periodic, trait_count };
inline constexpr std::array<std::uint64_t,trait_count> trait_masks{
    1, (1ULL<<10)|(1ULL<<23)|(1ULL<<24), (1ULL<<9)|(1ULL<<21)|(1ULL<<22),
    1ULL<<27, 2, 4, 128, 256, 2048, 1ULL<<25, 1ULL<<36
};
inline constexpr std::uint64_t heal_mask = 1ULL<<13;

struct PersonalAmount {
    std::uint64_t count=0, damage=0;
    void add(std::uint64_t amount) { ++count; damage+=amount; }
};
struct SkillAmount : PersonalAmount {
    std::uint64_t criticals=0, rapids=0;
};
struct PersonalDamage {
    std::int64_t actor=0;
    std::string name;
    PersonalAmount own, pet;
    std::uint64_t peak=0, shield=0;
    std::array<PersonalAmount,trait_count> traits{};
    // Zero is an explicit unassigned bucket. Do not split ambiguous damage.
    std::map<std::int32_t,SkillAmount> skills;
    bool summon_seen=false;
    bool incomplete=false;

    void add(std::uint64_t amount, std::uint64_t absorbed, std::uint64_t flags,
             std::int32_t skill, bool from_pet) {
        if (!amount || (flags & heal_mask)) return;
        auto& total=from_pet?pet:own;
        if (absorbed>amount || UINT64_MAX-total.damage<amount) { incomplete=true; return; }
        total.add(amount);
        if (from_pet) return;
        shield+=absorbed;
        peak=(std::max)(peak,amount);
        for (std::size_t i=0; i<trait_count; ++i)
            if (flags & trait_masks[i]) traits[i].add(amount);
        if (skill<=0 || (skills.size()>=128 && !skills.contains(skill))) skill=0;
        auto& row=skills[skill];
        row.add(amount);
        row.criticals+=(flags & trait_masks[critical])!=0;
        row.rapids+=(flags & trait_masks[rapid])!=0;
    }
};
using PersonalRows = std::map<CharacterKey,PersonalDamage>;

// A suggestion only. Several players can be visible. Never take the first row
// or substitute somebody else for an explicit choice on a new connection.
struct PersonalChoice {
    CharacterKey key{};
    bool manual=false, summon=false;
};
inline PersonalChoice choose_personal(const PersonalRows& players, CharacterKey chosen={}) {
    if (chosen) return {chosen,true,false};
    CharacterKey sole{}, linked{};
    unsigned sampled=0, matches=0;
    for (const auto& [key,p] : players) {
        if (!p.own.count) continue;
        ++sampled; sole=key;
        if (p.summon_seen) { ++matches; linked=key; }
    }
    if (matches==1) return {linked,false,true};
    if (sampled==1) return {sole,false,false};
    return {};
}
} // namespace combat::meter
