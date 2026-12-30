#pragma once
#include "modules/meter/personal_damage.hpp"
#include "modules/meter/dungeon_phase.hpp"
#include <cstdint>
#include <map>
#include <optional>
#include <vector>
#include <string>

namespace combat::meter {
struct Damage {
    std::uint64_t publisher = 0;
    std::uint64_t connection = 0;
    std::uint64_t sequence = 0;
    std::uint64_t time_ns = 0;
    std::int64_t actor = 0;
    std::int64_t damage = 0;
    std::int64_t shield = 0;
    std::uint8_t time_basis = 0;
    bool replay = false;
    std::uint64_t session = 0;
};

enum class CombatView { output, incoming, unknown, effective, enemy, boss, personal };

struct Amount {
    std::uint64_t damage = 0, shield = 0, hits = 0;
    bool fits(const Amount& other) const {
        return damage >= other.damage && shield >= other.shield && hits >= other.hits;
    }
    void add(Amount other) {
        damage += other.damage; shield += other.shield; hits += other.hits;
    }
    void subtract(Amount other) {
        damage -= other.damage; shield -= other.shield; hits -= other.hits;
    }
};

// Proven subsets of the raw row. The residual stays unclassified.
struct Directions {
    Amount output, incoming;
    void add(const Directions& d) { output.add(d.output); incoming.add(d.incoming); }
    void subtract(const Directions& d) { output.subtract(d.output); incoming.subtract(d.incoming); }
    Amount select(CombatView view, Amount all) const {
        if (!all.fits(output)) return view == CombatView::unknown ? all : Amount{};
        Amount rest = all;
        rest.subtract(output);
        if (!rest.fits(incoming)) return view == CombatView::unknown ? all : Amount{};
        rest.subtract(incoming);
        return view == CombatView::output ? output : view == CombatView::incoming ? incoming : rest;
    }
};

struct Row {
    std::int64_t actor = 0;
    std::uint64_t damage = 0;
    std::uint64_t shield = 0;
    std::uint64_t hits = 0;
    double dps = 0;
    double share = 0;
    std::string name;
    // Current display only. Never used as a scoring key or historical identity.
    std::string current_display;
    // Same object number before an unresolved gap. Never a current identity.
    std::string previously_seen;
    bool formal_name = false;
    std::uint64_t last_time_ns = 0;
    bool name_eligible = false;
    bool player = false;
    bool invalid_time = false;
    std::uint64_t entity_key = 0;
    std::uint64_t first_time_ns = 0;
    // A label belongs to this segment/entity, not to the latest damage timestamp.
    std::string verified_name;
    bool verified_formal_name = false;
    std::uint64_t verified_name_key = 0;
    // Optional, local display grouping. Raw events and machine reports stay separate.
    std::uint64_t pet_damage = 0;
    std::uint64_t pet_shield = 0;
    bool includes_pet = false;
    std::string pet_name;
    Directions directions, pet_directions;
    std::uint64_t pet_hits = 0;
    // Boss observation rows only. A missing number is not measured zero damage.
    std::uint64_t numbers = 0, pet_numbers = 0;
};

struct ActorName {
    std::int64_t actor = 0;
    std::string name;
    bool formal = false;
    std::uint64_t entity_key = 0;
    bool player = false;
};

struct Names {
    std::uint64_t session = 0;
    std::uint64_t connection = 0;
    std::uint64_t time_ns = 0;
    std::uint64_t generation = 0;
    bool ready = false;
    std::vector<ActorName> actors;
};

// Last engaged, still present boss in the selected stream. These are
// observations, never a derived health estimate from damage or hit count.
struct BossHealth {
    bool present=false;
    std::int64_t current=-1, maximum=-1;
    std::int64_t sheet=0;
    std::uint64_t updates=0;
    bool opaque=false;
    std::uint64_t credited_hits=0, credited_loss=0;
};

struct Snapshot {
    std::uint64_t view_revision = 0;
    bool metadata_gap = false;
    bool label_capacity = false;
    std::uint32_t last_gap_topic = 0;
    bool damage_gap = false;
    bool capture_gap = false;
    bool listening = false;
    CombatView auto_view = CombatView::effective;
    std::uint64_t connection = 0;
    std::uint64_t segment = 0;
    std::uint64_t total = 0;
    std::uint64_t shield = 0;
    std::uint64_t gaps = 0;
    std::uint64_t excluded = 0;
    double seconds = 0;
    bool replay = false;
    bool timed = false;
    bool incomplete = false;
    bool players_only = false;
    std::vector<Row> rows;
    std::vector<Row> effective, enemy, boss;
    std::uint64_t boss_hits = 0, boss_numbers = 0, boss_observed = 0;
    bool boss_health_unknown = false, boss_gap = false;
    BossHealth focus_hp;
    DungeonPhaseState dungeon_phase;
    // Dungeon-wide state on the selected connection, not a target's vulnerability.
    std::optional<bool> boss_battle_in_progress;
    std::uint64_t boss_battle_transitions=0;
    // Counts cover ALL boss-flagged objects, including encounter mechanics.
    std::uint64_t boss_health_signals=0, boss_health_readable=0;
    std::uint64_t boss_credited_hits=0, boss_credited_loss=0;
    std::uint64_t unassigned=0, missing_enemy_health=0;
    bool effective_gap=false;
    double effective_seconds=0;
    PersonalSession personal_session;
    PersonalRows personal;
    bool personal_gap=false;
};

// Only the visible ranking changes. Keep the same observation interval for DPS.
Snapshot ranking(Snapshot state, CombatView view);

// Observation slices, not inferred raid encounters. No team / owner attribution.
class Meter {
    struct Segment {
        std::uint64_t index = 1;
        std::uint64_t first = 0;
        std::uint64_t last = 0;
        std::uint64_t total = 0;
        std::uint64_t shield = 0;
        std::uint64_t excluded = 0;
        std::uint8_t basis = 0;
        bool replay = false;
        bool has_time = false;
        bool invalid_time = false;
        bool incomplete = false;
        std::map<std::int64_t, Row> rows;
    };

    std::map<std::uint64_t, Segment> streams_;
    std::uint64_t publisher_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t active_ = 0;
    std::uint64_t gaps_ = 0;
    bool incomplete_ = false;
    std::uint64_t session_ = 0;
    std::uint64_t followed_player_time_ = 0;
    std::map<std::uint64_t, Names> names_;
    void label(Row&, const Names&) const;
    void follow_player(std::uint64_t connection, const Row&);

public:
    static constexpr std::uint64_t idle_ns = 10'000'000'000ULL;
    bool add(const Damage&, bool continuous = false);
    void names(Names);
    void reset(); // Preserve the subscriber cursor: reset must not replay old events.

    void mark_incomplete() {
        incomplete_ = true;
    }

    void next_connection();
    Snapshot
    snapshot(bool players_only = false) const; // Raw view remains available for capture accounting.
};
} // namespace combat::meter
