#include "modules/meter/combat_meter_core.hpp"
#include <algorithm>
#include <limits>

namespace combat::meter {
namespace {
constexpr std::uint64_t name_freshness_ns = 2'000'000'000ULL;
constexpr std::size_t max_name_snapshot_actors = 256;
constexpr std::size_t max_connection_streams = 16;
constexpr std::size_t max_segment_rows = 1024;

void add_checked(std::uint64_t& total, std::uint64_t value, bool& incomplete) {
    if (value > std::numeric_limits<std::uint64_t>::max() - total) {
        total = std::numeric_limits<std::uint64_t>::max();
        incomplete = true;
    } else {
        total += value;
    }
}
} // namespace

// Clearing statistics deliberately keeps publisher/session/subscriber sequence cursors.
void Meter::reset() {
    streams_.clear();
    names_.clear();
    active_ = 0;
    followed_player_time_ = 0;
    gaps_ = 0;
    incomplete_ = false;
}

void Meter::follow_player(std::uint64_t connection, const Row& row) {
    // Follow new verified live damage, including identity arriving after the hit.
    // Repeated snapshots must not override manual browsing of older connections.
    if (row.player && row.last_time_ns > followed_player_time_) {
        followed_player_time_ = row.last_time_ns;
        active_ = connection;
    }
}

void Meter::label(Row& row, const Names& name_snapshot) const {
    row.name.clear();
    row.formal_name = false;
    const auto damage_time_ns = row.last_time_ns;
    if (!row.name_eligible || !damage_time_ns || !name_snapshot.ready || !name_snapshot.time_ns) {
        row.player = false;
        return;
    }
    const bool is_fresh = (damage_time_ns > name_snapshot.time_ns
                               ? damage_time_ns - name_snapshot.time_ns
                               : name_snapshot.time_ns - damage_time_ns) <= name_freshness_ns;
    for (const auto& identity : name_snapshot.actors) {
        if (identity.actor == row.actor) {
            // Keep already verified historical damage while the same entity remains in the scene.
            // New damage resets this proof and must match a fresh snapshot again.
            row.player = identity.player && identity.entity_key &&
                         (is_fresh || (row.player && row.entity_key == identity.entity_key));
            if (is_fresh) {
                if (row.verified_name_key != identity.entity_key) {
                    row.verified_name.clear();
                    row.verified_formal_name = false;
                    row.verified_name_key = 0;
                }
                // Empty/temporarily missing labels must not erase an already verified name.
                if (!identity.name.empty() && identity.entity_key) {
                    row.verified_name = identity.name;
                    row.verified_formal_name = identity.formal;
                    row.verified_name_key = identity.entity_key;
                }
                row.entity_key = identity.entity_key;
                // Preserve the existing diagnostic behavior for unkeyed names, without caching
                // them.
                if (!identity.entity_key) {
                    row.name = identity.name;
                    row.formal_name = identity.formal;
                }
            }
            if (row.verified_name_key == identity.entity_key &&
                identity.entity_key) {
                row.name = row.verified_name;
                row.formal_name = row.verified_formal_name;
            }
            return;
        }
    }
    row.player = false;
}

void Meter::names(Names batch) {
    if (!batch.session || batch.session != session_ ||
        batch.actors.size() > max_name_snapshot_actors) {
        return;
    }
    if (batch.connection == 0) {
        names_.clear();
        for (auto& [id, segment] : streams_) {
            for (auto& [actor, row] : segment.rows) {
                row.name.clear();
                row.formal_name = false;
                row.name_eligible = false;
                row.player = false;
                row.verified_name.clear();
                row.verified_name_key = 0;
            }
        }
        return;
    }
    auto stream_entry = streams_.find(batch.connection);
    if (stream_entry == streams_.end()) {
        return;
    }
    auto previous_names = names_.find(batch.connection);
    if (previous_names != names_.end() && batch.time_ns < previous_names->second.time_ns) {
        return;
    }
    bool new_scene = false;
    if (batch.ready && previous_names != names_.end() && previous_names->second.ready) {
        new_scene = previous_names->second.generation != batch.generation;
        for (const auto& identity : batch.actors) {
            for (const auto& previous_identity : previous_names->second.actors) {
                if (identity.actor == previous_identity.actor &&
                    identity.entity_key != previous_identity.entity_key &&
                    stream_entry->second.rows.contains(identity.actor)) {
                    new_scene = true;
                }
            }
        }
    }
    if (new_scene) {
        const auto next = stream_entry->second.index + 1;
        stream_entry->second = Segment{};
        stream_entry->second.index = next;
    }
    for (auto& [id, row] : stream_entry->second.rows) {
        bool changed = !batch.ready;
        if (previous_names != names_.end() && previous_names->second.ready) {
            changed |= previous_names->second.generation != batch.generation;
            auto before =
                std::find_if(previous_names->second.actors.begin(),
                             previous_names->second.actors.end(), [&](const auto& identity) {
                                 return identity.actor == id;
                             });
            auto after =
                std::find_if(batch.actors.begin(), batch.actors.end(), [&](const auto& identity) {
                    return identity.actor == id;
                });
            if (before != previous_names->second.actors.end() &&
                (after == batch.actors.end() || before->entity_key != after->entity_key)) {
                changed = true;
            }
        }
        // A reused slot must not rename a row earned by the previous occupant.
        if (changed) {
            row.name_eligible = false;
            row.verified_name.clear();
            row.verified_name_key = 0;
        }
        label(row, batch);
        follow_player(batch.connection, row);
    }
    names_[batch.connection] = std::move(batch);
}

bool Meter::add(const Damage& event, bool continuous) {
    if (!event.publisher || !event.connection || !event.sequence) {
        incomplete_ = true;
        return false;
    }
    if (publisher_ != event.publisher || session_ != event.session) {
        reset();
        publisher_ = event.publisher;
        session_ = event.session;
        sequence_ = 0;
    }
    if (event.sequence <= sequence_) {
        return false;
    }
    if (event.sequence > sequence_ + 1) {
        gaps_ += event.sequence - sequence_ - 1;
    }
    sequence_ = event.sequence;
    if (!streams_.contains(event.connection) && streams_.size() >= max_connection_streams) {
        incomplete_ = true;
        return false;
    }
    auto& segment = streams_[event.connection];
    if (!active_) {
        active_ = event.connection;
    }
    // Unknown signed sentinels are excluded per field; never subtract from totals.
    if (event.damage <= 0 && event.shield <= 0) {
        if (event.damage < 0 || event.shield < 0) {
            ++segment.excluded;
        }
        return true;
    }
    const bool valid_time = event.time_ns > 0 && (event.time_basis == 1 || event.time_basis == 2);
    std::uint64_t last_player_time_ns = 0;
    bool incoming_is_player = false;
    if ((event.time_basis == 1 || event.time_basis == 2)) {
        if (auto name_entry = names_.find(event.connection); name_entry != names_.end()) {
            Row candidate;
            candidate.actor = event.actor;
            candidate.last_time_ns = event.time_ns;
            candidate.name_eligible = true;
            label(candidate, name_entry->second);
            incoming_is_player = candidate.player;
        }
    }
    for (const auto& [id, existing_row] : segment.rows) {
        if (existing_row.player) {
            last_player_time_ns = std::max(last_player_time_ns, existing_row.last_time_ns);
        }
    }
    const bool player_was_idle = incoming_is_player && last_player_time_ns &&
                                 event.time_ns > last_player_time_ns &&
                                 event.time_ns - last_player_time_ns > idle_ns;
    if (!continuous && (player_was_idle ||
        (segment.has_time && valid_time && segment.basis == event.time_basis &&
         event.time_ns > segment.last && event.time_ns - segment.last > idle_ns))) {
        const auto next_segment_index = segment.index + 1;
        segment = Segment{};
        segment.index = next_segment_index;
    }
    if (segment.rows.empty()) {
        segment.replay = event.replay;
        segment.basis = event.time_basis;
    }
    if (!valid_time || segment.basis != event.time_basis || segment.replay != event.replay ||
        (segment.has_time && event.time_ns < segment.last)) {
        segment.invalid_time = true;
    }
    if (valid_time) {
        if (!segment.has_time) {
            segment.first = event.time_ns;
            segment.last = event.time_ns;
            segment.has_time = true;
        }
        segment.last = std::max(segment.last, event.time_ns);
    }
    if (!segment.rows.contains(event.actor) && segment.rows.size() >= max_segment_rows) {
        segment.incomplete = true;
        return false;
    }
    auto& row = segment.rows[event.actor];
    row.actor = event.actor;
    if (!row.hits) {
        row.first_time_ns = event.time_ns;
    }
    row.invalid_time |= !valid_time || (row.hits && event.time_ns < row.last_time_ns);
    row.player = false;
    row.last_time_ns = event.time_ns;
    row.name.clear();
    row.formal_name = false;
    row.name_eligible = (event.time_basis == 1 || event.time_basis == 2);
    if ((event.time_basis == 1 || event.time_basis == 2)) {
        if (auto name_entry = names_.find(event.connection); name_entry != names_.end()) {
            label(row, name_entry->second);
        }
    }
    const auto damage = static_cast<std::uint64_t>(std::max<std::int64_t>(0, event.damage));
    const auto shield = static_cast<std::uint64_t>(std::max<std::int64_t>(0, event.shield));
    if (event.damage < 0 || event.shield < 0) {
        ++segment.excluded;
    }
    add_checked(row.damage, damage, segment.incomplete);
    add_checked(row.shield, shield, segment.incomplete);
    add_checked(row.hits, 1, segment.incomplete);
    add_checked(segment.total, damage, segment.incomplete);
    add_checked(segment.shield, shield, segment.incomplete);
    follow_player(event.connection, row);
    return true;
}

void Meter::next_connection() {
    if (streams_.empty()) {
        return;
    }
    auto entry = streams_.upper_bound(active_);
    if (entry == streams_.end()) {
        entry = streams_.begin();
    }
    active_ = entry->first;
}

// Preserve integer saturation and the original event-time, division and sort expressions.
Snapshot Meter::snapshot(bool players_only) const {
    Snapshot snapshot;
    snapshot.players_only = players_only;
    snapshot.gaps = gaps_;
    snapshot.incomplete = incomplete_ || gaps_ > 0;
    const auto active_stream = streams_.find(active_);
    if (active_stream == streams_.end()) {
        return snapshot;
    }
    const auto& segment = active_stream->second;
    snapshot.connection = active_;
    snapshot.segment = segment.index;
    snapshot.total = segment.total;
    snapshot.shield = segment.shield;
    snapshot.excluded = segment.excluded;
    snapshot.replay = segment.replay;
    snapshot.incomplete |= segment.incomplete;
    snapshot.timed = segment.has_time && !segment.invalid_time && segment.last > segment.first;
    snapshot.seconds = snapshot.timed ? static_cast<double>(segment.last - segment.first) / 1e9 : 0;
    if (players_only) {
        snapshot.total = 0;
        snapshot.shield = 0;
        std::uint64_t first = UINT64_MAX;
        std::uint64_t last = 0;
        bool valid = true;
        for (const auto& [id, row] : segment.rows) {
            if (row.player) {
                add_checked(snapshot.total, row.damage, snapshot.incomplete);
                add_checked(snapshot.shield, row.shield, snapshot.incomplete);
                first = std::min(first, row.first_time_ns);
                last = std::max(last, row.last_time_ns);
                valid &= !row.invalid_time && row.first_time_ns > 0;
            }
        }
        snapshot.timed = valid && first != UINT64_MAX && last > first;
        snapshot.seconds = snapshot.timed ? static_cast<double>(last - first) / 1e9 : 0;
    }
    for (const auto& [id, row] : segment.rows) {
        if (players_only && !row.player) {
            continue;
        }
        auto result_row = row;
        result_row.share = snapshot.total ? 100.0 * static_cast<double>(result_row.damage) /
                                                static_cast<double>(snapshot.total)
                                          : 0;
        result_row.dps =
            snapshot.timed ? static_cast<double>(result_row.damage) / snapshot.seconds : 0;
        snapshot.rows.push_back(result_row);
    }
    std::sort(snapshot.rows.begin(), snapshot.rows.end(), [](const Row& left, const Row& right) {
        return left.damage != right.damage ? left.damage > right.damage : left.actor < right.actor;
    });
    return snapshot;
}
Snapshot ranking(Snapshot state, CombatView view) {
    if (view == CombatView::personal) {
        state.rows.clear();
        state.total=state.shield=0;
        state.incomplete |= state.personal_gap;
        return state;
    }
    if (view == CombatView::boss) {
        state.rows = std::move(state.boss);
        state.total = state.boss_observed;
        state.shield = 0;
        state.seconds = 0;
        state.timed = false;
        state.incomplete |= state.boss_gap;
        std::sort(state.rows.begin(), state.rows.end(), [](const Row& a, const Row& b) {
            return a.hits != b.hits ? a.hits > b.hits : a.actor < b.actor;
        });
        return state;
    }
    if (view==CombatView::effective || view==CombatView::enemy) {
        state.rows=view==CombatView::effective?std::move(state.effective):std::move(state.enemy);
        state.seconds=state.effective_seconds;
        state.timed=state.seconds>0;
        if(view==CombatView::enemy)state.unassigned+=state.missing_enemy_health;
        state.incomplete|=state.effective_gap || state.unassigned>0;
        state.total=state.shield=0;
        for(auto& r:state.rows) {
            if(UINT64_MAX-state.total<r.damage) {
                state.incomplete=true;state.total=0;state.rows.clear();return state;
            }
            state.total+=r.damage;
        }
        for(auto& r:state.rows) {
            r.share=state.total?100.*r.damage/state.total:0;
            r.dps=state.timed?r.damage/state.seconds:0;
        }
        std::sort(state.rows.begin(),state.rows.end(),[](auto& a,auto& b){
            return a.damage!=b.damage?a.damage>b.damage:a.actor<b.actor;
        });
        return state;
    }
    state.total = state.shield = 0;
    for (auto& row : state.rows) {
        const auto part = row.directions.select(view, {row.damage,row.shield,row.hits});
        const auto pet = row.pet_directions.select(view, {row.pet_damage,row.pet_shield,row.pet_hits});
        row.damage = part.damage;
        row.shield = part.shield;
        row.hits = part.hits;
        row.pet_damage = pet.damage;
        row.pet_shield = pet.shield;
        row.pet_hits = pet.hits;
        row.includes_pet = pet.hits > 0;
        add_checked(state.total, row.damage, state.incomplete);
        add_checked(state.shield, row.shield, state.incomplete);
    }
    std::erase_if(state.rows, [](const Row& row) { return !row.hits; });
    for (auto& row : state.rows) {
        row.dps = state.timed ? static_cast<double>(row.damage) / state.seconds : 0;
        row.share = state.total ? 100.0 * static_cast<double>(row.damage) / state.total : 0;
    }
    std::sort(state.rows.begin(),state.rows.end(),[](const Row& a, const Row& b) {
        return a.damage != b.damage ? a.damage > b.damage : a.actor < b.actor;
    });
    return state;
}
} // namespace combat::meter
