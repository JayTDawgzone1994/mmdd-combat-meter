#pragma once
#include "modules/meter/combat_meter_core.hpp"
#include "modules/meter/pet_credits.hpp"
#include "modules/meter/effective_meter.hpp"
#include <algorithm>
#include <compare>
#include <set>
#include <stdexcept>
#include <tuple>

namespace combat::meter {
// Source identity is distinct from both the current Bus publisher and its
// per-topic cursor. Never use the global raw Source.sequence as a loss counter.
struct SourceScope {
    std::uint64_t raw_publisher = 0;
    std::uint64_t session = 0;
    std::uint64_t connection = 0;
    bool replay = false;
    std::uint8_t basis = 0;
    auto operator<=>(const SourceScope&) const = default;
};

class TypedMeter {
    struct Label {
        std::string name;
        std::uint64_t wire = 0;
        std::uint64_t entity = 0;
        std::int64_t character = 0;
        std::int32_t realm = 0;
    };
    struct Stream {
        Meter meter;
        PetCredits credits;
        EffectiveMeter effective;
        std::map<std::int64_t, std::pair<std::uint64_t, std::string>> pet_names;
        std::uint64_t ordinal = 0;
        std::uint64_t activity = 0;
        std::uint64_t last_raw = 0, raw_order = 0;
        std::uint64_t cleanup_at = 0;
        std::uint64_t removal_floor = 0;
        std::uint64_t generation = 1;
        std::uint64_t entity = 0;
        std::map<std::int64_t, Label> labels;
        std::map<std::int64_t, Label> previous;
        std::map<std::int64_t, std::uint64_t> removed_at;
        std::map<std::int64_t, std::uint64_t> last_hit;
        // The first scored identity is immutable for this row. An unknown hit
        // or conflicting character makes the entire history ineligible.
        struct Owner { std::int64_t character; std::int32_t realm; };
        std::map<std::int64_t, Owner> owners;
        std::set<std::int64_t> retired_rows;
        std::uint64_t cleared_at = 0;
        std::uint64_t observed = 0;
        std::set<std::int64_t> unlabelled_rows;
        bool labels_complete = true;
    };
    std::map<SourceScope, Stream> streams_;
    std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> cursors_;
    std::map<std::uint32_t, std::uint64_t> image_cursors_;
    SourceScope active_;
    std::uint64_t latest_time_ = 0;
    std::uint64_t activity_ = 0, focus_order_ = 0;
    void focus(const SourceScope& scope, std::uint64_t time, std::uint64_t order) {
        // Compare timestamps only within a common clock. A delayed commit
        // of an old frame cannot override a newer capture or a tied score.
        if (active_.connection) {
            const bool comparable = scope.raw_publisher == active_.raw_publisher &&
                scope.session == active_.session && scope.basis == active_.basis &&
                time && latest_time_ && time != latest_time_;
            if (comparable ? time < latest_time_ : order < focus_order_) return;
        }
        latest_time_ = time;
        focus_order_ = order;
        if (scope != active_) {
            forget_groups();
            active_ = scope;
        }
    }
    std::uint64_t damage_publisher_ = 0;
    std::uint64_t gaps_ = 0;
    bool incomplete_ = false;
    bool metadata_gap_ = false;
    bool damage_gap_ = false;
    bool label_capacity_ = false;
    std::uint32_t last_gap_topic_ = 0;
    std::uint64_t discontinuities_ = 0;
    std::uint64_t view_revision_ = 1;
    std::map<std::int64_t, std::int64_t> pets_;
    std::set<std::int64_t> ungrouped_;

    void forget_groups() {
        pets_.clear();
        ungrouped_.clear();
        ++view_revision_;
    }
    void forget_actor(const SourceScope& scope, std::int64_t actor) {
        if (scope != active_) return;
        std::erase_if(pets_, [=](const auto& pair) {
            return pair.first == actor || pair.second == actor;
        });
        ++view_revision_;
    }
    // Forget stale evidence, but accept fresh metadata above this scope's watermark.
    void expire_labels(const SourceScope& scope, Stream& value, bool metadata = true) {
        incomplete_ = true;
        metadata_gap_ |= metadata;
        if (scope == active_) forget_groups();
        value.cleared_at = std::max(value.cleared_at, value.observed);
        value.credits.boundary(value.observed, false);
        value.effective.gap();
        value.pet_names.clear();
        // Keep a separate last-observed hint. Never feed it to Meter::names.
        if (!value.labels.empty()) value.previous = std::move(value.labels);
        value.labels.clear();
        value.removed_at.clear();
        value.meter.names({scope.session, 0, 0, 1, false});
        for (const auto& [actor, wire] : value.last_hit) protect_row(value, actor);
    }
    void lost(std::uint32_t id, const SourceScope& origin, std::uint64_t wire) {
        last_gap_topic_ = id;
        switch (id) {
        case 170158: case 170509: case 170070: // Context only. Never drop damage or identities.
            ++discontinuities_;
            incomplete_=true;
            for (auto& [key,s]:streams_)
                s.effective.context_gap(id==170070 ? EffectiveMeter::Action :
                                        id==170509 ? EffectiveMeter::BossBattle : EffectiveMeter::HealthMax,
                                        key==origin && wire ? std::optional<std::uint64_t>{wire-1} : std::nullopt);
            return;
        case 20138: case 20328: // frame edges
        case 20548: case 170212: case 21236: // hit, health, number
        case 170213: case 170214: case 170215: case 170216: case 170217:
        case 20228: // cleanup of already disappeared objects
            ++discontinuities_;
            incomplete_ = damage_gap_ = true;
            // The missing row's connection is unknown. Fence measurements
            // everywhere, but compare wire counters only in the same scope.
            for (auto& [key,s] : streams_)
                s.effective.measurement_gap(key==origin && wire ? wire-1 : 0);
            forget_groups();
            return;
        case 170091: case 170957: // display names cannot establish identity
            ++discontinuities_;
            incomplete_ = true;
            for (auto& [key,s] : streams_) {
                if (id==170957) s.pet_names.clear();
                else std::erase_if(s.labels, [](const auto& entry){ return !entry.second.character; });
            }
            return;
        default:
            // A missed appearance, retirement or transfer may hide an ID reuse.
            mark_incomplete();
        }
    }

    void protect_row(Stream& value, std::int64_t actor) {
        if (value.unlabelled_rows.contains(actor)) {
            return;
        }
        if (value.unlabelled_rows.size() == maximum_history_keys) {
            value.labels_complete = false;
            value.labels.clear();
            incomplete_ = true;
            return;
        }
        value.unlabelled_rows.insert(actor);
    }

    Stream* stream(const SourceScope& scope) {
        if (!scope.raw_publisher || !scope.session || !scope.connection) {
            incomplete_ = true;
            return nullptr;
        }
        if (!streams_.contains(scope) && streams_.size() >= maximum_scopes) {
            // Reclaim unused metadata first. Even after sixteen fights the
            // current combat connection must remain admissible and isolated.
            auto rank = [&](const auto& entry) {
                const auto& s = entry.second;
                return std::tuple{entry.first == active_,
                    !s.last_hit.empty() || s.effective.scored(), s.activity};
            };
            auto oldest = std::min_element(streams_.begin(), streams_.end(),
                [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
            streams_.erase(oldest);
            metadata_gap_ = incomplete_ = true;
        }
        streams_[scope].activity = ++activity_;
        return &streams_[scope];
    }

public:
    static constexpr std::size_t maximum_scopes = 16;
    static constexpr std::size_t maximum_labels = 256;
    static constexpr std::size_t maximum_history_keys = 1024;

    // The caller validates the public typed identity/revision before entering.
    // A fresh damage publisher is a new transport epoch, including a new Replay.
    bool accept(std::uint32_t id, std::uint64_t publisher, std::uint64_t delivery,
                std::uint64_t image_sequence, const SourceScope& origin = {}, std::uint64_t wire = 0) {
        if (!publisher || !delivery || !image_sequence) {
            incomplete_ = true;
            return false;
        }
        if (id == 21236 && damage_publisher_ && damage_publisher_ != publisher) {
            forget_groups();
            streams_.clear();
            cursors_.clear();
            image_cursors_.clear();
            active_ = {};
            latest_time_ = 0;
            gaps_ = 0;
            incomplete_ = true;
        }
        if (id == 21236) {
            damage_publisher_ = publisher;
        }
        auto& cursor = cursors_[id];
        if (cursor.first != publisher) {
            const bool replaced = cursor.first != 0;
            cursor = {publisher, 0};
            image_cursors_.erase(id);
            // Metadata from another epoch cannot certify existing labels.
            if (id == 170070 && replaced) {
                lost(id, origin, wire);
            } else if (id != 21236 && replaced) {
                last_gap_topic_ = id;
                mark_incomplete();
                for (auto& entry : streams_) entry.second.previous.clear();
            }
        }
        if (delivery <= cursor.second) {
            return false;
        }
        const bool gap = delivery != cursor.second + 1;
        if (gap) {
            gaps_ += delivery - cursor.second - 1;
            lost(id, origin, wire);
        }
        auto previous = image_cursors_.find(id);
        if (previous != image_cursors_.end()) {
            if (image_sequence <= previous->second) {
                if (!gap) lost(id, origin, wire);
                cursor.second = delivery;
                return false;
            }
            if (!gap && image_sequence != previous->second + 1) {
                lost(id, origin, wire);
            }
        }
        cursor.second = delivery;
        image_cursors_[id] = image_sequence;
        return true;
    }

    bool damage(const SourceScope& scope, std::uint64_t source_sequence,
                std::uint64_t time_ns, std::int64_t actor, std::int64_t damage,
                std::int64_t shield, bool continuous = false, std::int64_t target = 0) {
        auto* value = stream(scope);
        if (!value || !source_sequence) {
            incomplete_ = true;
            return false;
        }
        value->observed = std::max(value->observed, source_sequence);
        Names names{scope.session, scope.connection, time_ns, value->generation,
                    value->labels_complete};
        // An observed appearance remains valid only in this exact Source scope,
        // until removal/reappearance or metadata uncertainty. Never infer a team.
        // Meter::names compares each pair of snapshots. Do not feed it the
        // entire crowd on every hit when only a handful have scoring rows.
        for (const auto& [id, label] : value->labels) {
            if ((id == actor || value->last_hit.contains(id)) &&
                label.wire <= source_sequence && !value->unlabelled_rows.contains(id)) {
                names.actors.push_back({id, label.name, true, label.entity, false});
            }
        }
        // Resolve a changed entity before adding its first hit, not afterwards.
        value->meter.names(names);
        const auto before = value->meter.snapshot().segment;
        const bool added = value->meter.add({1, scope.connection, ++value->ordinal,
            time_ns, actor, damage, shield, scope.basis, scope.replay, scope.session}, continuous);
        const auto after = value->meter.snapshot();
        if (before && before != after.segment) {
            value->credits.boundary(0, true);
            if (scope == active_) forget_groups();
            value->unlabelled_rows.clear();
            value->retired_rows.clear();
            value->last_hit.clear();
            value->owners.clear();
        }
        const auto label = value->labels.find(actor);
        if (added && (damage > 0 || shield > 0)) {
            value->credits.score(source_sequence, actor, damage, shield, target, time_ns);
            value->last_raw = time_ns;
            value->raw_order = value->activity;
            focus(scope, time_ns, value->activity);
            if (value->last_hit.contains(actor) || value->last_hit.size() < maximum_history_keys) {
                value->last_hit[actor] = source_sequence;
                if (continuous && !scope.replay) {
                    const bool known = value->labels_complete && label != value->labels.end() &&
                        label->second.wire <= source_sequence && label->second.character > 0 &&
                        label->second.realm > 0;
                    auto& owner = value->owners.try_emplace(actor, Stream::Owner{
                        known ? label->second.character : 0, known ? label->second.realm : 0}).first->second;
                    if (!known || owner.character != label->second.character || owner.realm != label->second.realm)
                        owner = {};
                }
            }
        }
        if ((!value->labels_complete || label == value->labels.end() || label->second.wire > source_sequence) &&
            std::any_of(after.rows.begin(), after.rows.end(), [actor](const auto& row) { return row.actor == actor; })) {
            protect_row(*value, actor);
        }
        names.actors.erase(std::remove_if(names.actors.begin(), names.actors.end(),
            [&](const auto& name) { return value->unlabelled_rows.contains(name.actor); }), names.actors.end());
        value->meter.names(std::move(names));
        return added;
    }

    void appearance(const SourceScope& scope, std::uint64_t wire,
                    std::int64_t actor, std::int64_t character, std::int32_t realm,
                    std::string name, bool display_only = false) {
        auto* value = stream(scope);
        if (!value || wire <= value->cleared_at || wire <= value->cleanup_at || wire <= value->removal_floor || !value->labels_complete) {
            return;
        }
        auto removed = value->removed_at.find(actor);
        if (removed != value->removed_at.end() && wire <= removed->second) return;
        if (character <= 0 || realm <= 0) character = 0;
        if (!value->labels.contains(actor) && value->labels.size() >= maximum_labels) {
            // An unverified display hint cannot displace a confirmed actor.
            // If all slots are verified, reject only the new entry. Never
            // convert the entire party into historical hints under pressure.
            const auto hint = std::min_element(value->labels.begin(), value->labels.end(),
                [](const auto& a, const auto& b) {
                    return std::pair{a.second.character != 0, a.second.wire} <
                           std::pair{b.second.character != 0, b.second.wire};
                });
            if (hint->second.character) {
                // Even if the name cannot be kept, a real appearance ends
                // any pet interval on this ID. A rename has no such authority.
                if (!display_only) this->removed(scope, wire, actor);
                label_capacity_ = incomplete_ = true;
                return;
            }
            value->labels.erase(hint);
        }
        value->previous.erase(actor);
        value->observed = std::max(value->observed, wire);
        auto previous = value->labels.find(actor);
        if (previous != value->labels.end() && previous->second.wire >= wire) {
            return;
        }
        const bool replaced = previous != value->labels.end() && previous->second.character &&
            (previous->second.character != character || previous->second.realm != realm);
        if (actor > 0 && character > 0) value->credits.character(wire, actor, replaced);
        else if (!display_only) value->credits.retire(wire, actor);
        if (previous != value->labels.end() && character && previous->second.character == character &&
            previous->second.realm == realm) {
            if (!name.empty()) previous->second.name = std::move(name);
            previous->second.wire = wire;
            return;
        }
        forget_actor(scope, actor);
        const auto rows = value->meter.snapshot().rows;
        if (std::any_of(rows.begin(), rows.end(), [actor](const auto& row) { return row.actor == actor; })) {
            // Do not rename historic anonymous damage or erase other actors.
            // Reused IDs retain anonymous numeric totals until explicit reset.
            protect_row(*value, actor);
            if (previous != value->labels.end() && previous->second.character)
                value->retired_rows.insert(actor);
        }
        value->labels[actor] = {std::move(name), wire, ++value->entity, character, realm};
    }

    void rename(const SourceScope& scope, std::uint64_t wire,
                std::int64_t actor, std::string name) {
        auto* value = stream(scope);
        if (!value || !value->labels_complete || wire <= value->cleared_at || wire <= value->cleanup_at || wire <= value->removal_floor || name.empty()) {
            return;
        }
        auto found = value->labels.find(actor);
        if (found == value->labels.end()) {
            // ActorDisplay can arrive without an appearance on a mid-session join.
            appearance(scope, wire, actor, 0, 0, std::move(name), true);
        } else if (wire > found->second.wire) {
            value->observed = std::max(value->observed, wire);
            found->second.name = std::move(name);
            found->second.wire = wire;
        }
    }

    void automaton(const SourceScope& scope, std::uint64_t wire, std::int64_t actor,
                   std::int64_t previous, int type, std::int64_t owner) {
        auto* value=stream(scope);
        if (!value || wire <= value->cleared_at) return;
        value->credits.automaton(wire, actor, previous, type==4 ? owner : 0);
        if (previous>0) removed(scope,wire,previous,false);
        // Keep an existing display-only hint for a continuing pet.
        if (type!=4 || (value->labels.contains(actor) && value->labels.at(actor).character))
            removed(scope,wire,actor,false);
    }

    void removed(const SourceScope& scope, std::uint64_t wire, std::int64_t actor, bool retire_credit=true) {
        auto* value = stream(scope);
        if (!value) return;
        if (auto past = value->previous.find(actor);
            past != value->previous.end() && wire >= past->second.wire) value->previous.erase(past);
        if (wire <= value->cleared_at || !value->labels_complete) return;
        if (!value->removed_at.contains(actor) && value->removed_at.size() == maximum_history_keys) {
            // A despawn of scenery cannot invalidate unrelated players. Keep
            // a sequence watermark so an evicted tombstone cannot be revived
            // by an older appearance arriving on a different topic.
            auto oldest = std::min_element(value->removed_at.begin(), value->removed_at.end(),
                [](const auto& a, const auto& b) { return a.second < b.second; });
            value->removal_floor = std::max(value->removal_floor, oldest->second);
            value->removed_at.erase(oldest);
        }
        value->observed = std::max(value->observed, wire);
        if (retire_credit) value->credits.retire(wire, actor);
        if (value->last_hit.contains(actor)) forget_actor(scope, actor);
        auto& last = value->removed_at[actor];
        last = std::max(last, wire);
        if (value->last_hit.contains(actor) && value->last_hit.at(actor) <= wire) {
            protect_row(*value, actor);
            value->retired_rows.insert(actor);
        }
        auto found = value->labels.find(actor);
        if (found != value->labels.end() && wire > found->second.wire) {
            value->labels.erase(found);
        }
    }

    void clear_objects(const SourceScope& scope, std::uint64_t wire) {
        auto* value = stream(scope);
        if (!value) return;
        std::erase_if(value->previous, [=](const auto& pair) { return pair.second.wire <= wire; });
        if (wire <= value->cleared_at || wire <= value->cleanup_at) return;
        // GC 20228 clears *disappeared* objects only. A retry need not
        // resend active players or pets. Explicit retirements (20284), ID
        // reuse and loss still end their attribution.
        // Keep late removals and transfers admissible across topics.
        // Only a true gap advances the hard cleared_at barrier.
        value->cleanup_at = wire;
        value->observed = std::max(value->observed, wire);
        value->credits.clear(wire);
        if (scope == active_) forget_groups();
        std::erase_if(value->labels, [=](const auto& pair) {
            return !pair.second.character && pair.second.wire <= wire;
        });
        std::erase_if(value->removed_at, [=](const auto& pair) { return pair.second <= wire; });
    }

    void pet_name(const SourceScope& scope, std::uint64_t wire, std::int64_t id, std::string name) {
        auto* value = stream(scope);
        if (!value || !id || wire <= value->cleared_at) return;
        value->observed = std::max(value->observed, wire);
        if (!value->pet_names.contains(id) && value->pet_names.size() >= maximum_labels) {
            metadata_gap_ = incomplete_ = true;
            return;
        }
        auto& previous = value->pet_names[id];
        if (previous.first < wire) previous = {wire, std::move(name)};
    }

    void summoned(const SourceScope& scope, std::uint64_t wire, std::int64_t key,
                  std::int64_t pet_id, std::int64_t actor, std::int64_t owner) {
        auto* value = stream(scope);
        if (!value || wire <= value->cleared_at) return;
        value->observed = std::max(wire, value->observed);
        forget_actor(scope, actor);
        forget_actor(scope, owner);
        value->credits.add(wire, key, pet_id, actor, owner);
    }

    void dismissed(const SourceScope& scope, std::uint64_t wire, std::int64_t key) {
        auto* value = stream(scope);
        if (!value || wire <= value->cleared_at) return;
        value->observed = std::max(wire, value->observed);
        if (scope == active_) forget_groups();
        value->credits.remove(wire, key);
    }

    void observe(const SourceScope& key, std::uint64_t wire, EffectiveMeter::Event e) {
        if (auto* s=stream(key)) {
            e.order=s->activity;
            s->effective.enqueue(wire,std::move(e));
        }
    }
    void finish_batch(bool drain=false) {
        for(auto& [key,s]:streams_) {
            if (s.effective.pump(drain)) focus(key, s.effective.last(), s.effective.order());
        }
    }

    void reset() {
        forget_groups();
        incomplete_ = damage_gap_ = metadata_gap_ = label_capacity_ = false;
        last_gap_topic_ = 0;
        for (auto& [key, value] : streams_) {
            value.meter.reset();
            value.raw_order = value.last_raw = 0;
            value.effective.reset();
            value.credits.boundary(0, true);
            value.labels_complete = true;
            value.previous.clear();
            value.unlabelled_rows.clear();
            value.retired_rows.clear();
            value.last_hit.clear();
            value.owners.clear();
        }
        // Keep the current mechanic visible even in a no-damage room.
        if (!streams_.contains(active_) || !streams_.at(active_).effective.in_encounter()) active_ = {};
        latest_time_ = 0;
        // Delivery/image cursors and local sequence ordinals survive reset.
        gaps_ = 0;
    }

    void mark_incomplete(bool unknown_topic = false) {
        damage_gap_ |= unknown_topic;
        ++discontinuities_;
        metadata_gap_ = incomplete_ = true;
        for (auto& [key, value] : streams_) {
            expire_labels(key, value);
        }
    }

    std::uint64_t discontinuities() const { return discontinuities_; }
    void capture_interrupted() {
        incomplete_ = true;
        for (auto& [scope, value] : streams_) expire_labels(scope, value, false);
    }

    SourceScope scope() const { return active_; }

    // An explicit user annotation on this one live view. Zero pet means
    // ungroup this owner. Never infer ownership from rank, amount or text.
    bool group_pet(std::uint64_t revision, std::int64_t pet, std::int64_t owner) {
        if (revision != view_revision_ || !active_.connection || active_.replay ||
            owner <= 0 || pet == owner || pets_.contains(owner)) return false;
        if (!pet) {
            bool manual = std::erase_if(pets_, [=](const auto& item) { return item.second == owner; }) != 0;
            const auto& credits = streams_.at(active_).credits.totals();
            const bool automatic = std::any_of(credits.begin(), credits.end(),
                [=](const auto& item) { return item.first.second == owner; });
            if (!manual && !automatic) return false;
            if (automatic) ungrouped_.insert(owner);
        } else {
            const auto& s = streams_.at(active_);
            if (pet < 0 || !s.owners.contains(pet) || !s.owners.contains(owner) ||
                s.retired_rows.contains(pet) || s.retired_rows.contains(owner) ||
                pets_.contains(pet) || std::any_of(pets_.begin(), pets_.end(),
                    [=](const auto& item) { return item.second == pet; })) return false;
            pets_.emplace(pet, owner);
        }
        ++view_revision_;
        return true;
    }

    Snapshot display() const {
        auto result = snapshot();
        if (!streams_.contains(active_)) return result;
        const auto& stream = streams_.at(active_);
        if (pets_.empty() && stream.credits.totals().empty()) return result;
        auto find_row = [&](auto actor) {
            return std::find_if(result.rows.begin(), result.rows.end(),
                [=](const Row& row) { return row.actor == actor; });
        };
        // Debit only hits within the confirmed ownership interval. Use a
        // separate pass to prevent recursive credit or counting a hit twice.
        std::map<std::int64_t, PetCredits::Credit> additions;
        std::map<std::int64_t, std::string> names;
        for (const auto& [pair, credit] : stream.credits.totals()) {
            const auto [pet, owner] = pair;
            if (ungrouped_.contains(owner) || pets_.contains(pet) || pets_.contains(owner)) continue;
            auto from = find_row(pet);
            if (from == result.rows.end() || from->damage < credit.damage ||
                from->shield < credit.shield || from->hits < credit.hits) return snapshot();
            from->damage -= credit.damage;
            from->shield -= credit.shield;
            from->hits -= credit.hits;
            from->directions.subtract(credit.directions);
            auto& sum = additions[owner];
            auto& name = names[owner];
            if (sum.hits || !credit.pet_id) name.clear();
            else if (auto it = stream.pet_names.find(credit.pet_id); it != stream.pet_names.end())
                name = it->second.second;
            else if (stream.credits.active(pet, owner, credit.pet_id) &&
                     stream.labels.contains(pet) && !stream.labels.at(pet).character)
                name = stream.labels.at(pet).name;
            if (UINT64_MAX - sum.damage < credit.damage || UINT64_MAX - sum.shield < credit.shield ||
                UINT64_MAX - sum.hits < credit.hits) return snapshot();
            sum.damage += credit.damage;
            sum.shield += credit.shield;
            sum.hits += credit.hits;
            sum.directions.add(credit.directions);
        }
        for (const auto& [owner, credit] : additions) {
            auto to = find_row(owner);
            if (to == result.rows.end()) {
                auto& row = result.rows.emplace_back();
                row.actor = owner;
                if (stream.labels.contains(owner) && !stream.retired_rows.contains(owner))
                    row.current_display = stream.labels.at(owner).name;
                to = std::prev(result.rows.end());
            }
            if (UINT64_MAX - to->damage < credit.damage || UINT64_MAX - to->shield < credit.shield ||
                UINT64_MAX - to->hits < credit.hits) return snapshot();
            to->includes_pet = true;
            to->pet_name = names[owner];
            to->pet_damage = credit.damage;
            to->pet_hits = credit.hits;
            to->pet_directions = credit.directions;
            to->directions.add(credit.directions);
            to->pet_shield = credit.shield;
            to->damage += credit.damage;
            to->shield += credit.shield;
            to->hits += credit.hits;
        }
        for (auto [pet, owner] : pets_) {
            auto from = find_row(pet);
            auto to = find_row(owner);
            if (from == result.rows.end() || to == result.rows.end() ||
                UINT64_MAX - to->damage < from->damage || UINT64_MAX - to->shield < from->shield ||
                UINT64_MAX - to->hits < from->hits) return snapshot();
            to->pet_name = to->includes_pet ? std::string{} :
                (from->name.empty() ? from->current_display : from->name);
            to->includes_pet = true;
            to->pet_damage += from->damage;
            to->pet_hits += from->hits;
            to->pet_directions.add(from->directions);
            to->directions.add(from->directions);
            to->pet_shield += from->shield;
            to->damage += from->damage;
            to->shield += from->shield;
            to->hits += from->hits;
        }
        std::erase_if(result.rows, [&](const Row& row) { return !row.hits || pets_.contains(row.actor); });
        for (auto& row : result.rows) {
            row.dps = result.timed ? static_cast<double>(row.damage) / result.seconds : 0;
            row.share = result.total ? 100.0 * static_cast<double>(row.damage) / result.total : 0;
        }
        std::sort(result.rows.begin(), result.rows.end(), [](const Row& a, const Row& b) {
            return a.damage != b.damage ? a.damage > b.damage : a.actor < b.actor;
        });
        return result;
    }

    Snapshot snapshot() const {
        auto found = streams_.find(active_);
        auto result = found == streams_.end() ? Snapshot{} : found->second.meter.snapshot();
        if (found != streams_.end()) {
            const auto& stream = found->second;
            result.incomplete |= stream.credits.uncertain();
            stream.effective.project(result);
            result.personal_session={active_.raw_publisher,active_.session,active_.replay,active_.basis};
            if (!result.connection && stream.effective.scored()) {
                result.connection=active_.connection;
                result.replay=active_.replay;
            }
            for (auto& row : result.rows) {
                row.directions = stream.credits.directions(row.actor);
                const auto label = stream.labels.find(row.actor);
                const auto owner = stream.owners.find(row.actor);
                const bool live = owner != stream.owners.end();
                // A confirmed reappearance on this exact connection can revive
                // the display even before the next hit. Never join by name.
                if (!stream.labels_complete || label == stream.labels.end()) {
                    row.name.clear();
                    row.formal_name = false;
                    const auto hint = stream.previous.find(row.actor);
                    if (live && hint != stream.previous.end() && !stream.retired_rows.contains(row.actor) &&
                        stream.last_hit.contains(row.actor) && hint->second.wire <= stream.last_hit.at(row.actor))
                        row.previously_seen = hint->second.name;
                } else if (live && owner->second.character > 0 &&
                    owner->second.character == label->second.character &&
                    owner->second.realm == label->second.realm && !label->second.name.empty()) {
                    row.name = label->second.name;
                } else if (stream.retired_rows.contains(row.actor)) {
                    row.name.clear();
                    row.formal_name = false;
                } else if (stream.unlabelled_rows.contains(row.actor) || !label->second.character) {
                    row.name.clear();
                    row.formal_name = false;
                    auto hit = stream.last_hit.find(row.actor);
                    if (hit != stream.last_hit.end() && (live || label->second.wire <= hit->second))
                        row.current_display = label->second.name;
                }
            }
        }
        if (found != streams_.end()) {
            const auto& s=found->second;
            const auto player_time=s.effective.player_time();
            // Boss is a manual observation page. A hit alone says nothing about
            // damage. Decide between monetary pages with outgoing timestamps
            // on this exact stream, independently of cross-topic callback order.
            constexpr std::uint64_t grace_ns=2'000'000'000;
            const auto newer = [&](std::uint64_t time) {
                return !player_time || (time>player_time && time-player_time>grace_ns);
            };
            const auto output=s.credits.output_time();
            const auto raw=s.credits.latest_page();
            const bool raw_rows=s.raw_order && !result.rows.empty();
            if (raw_rows && output && newer(output)) {
                result.auto_view=CombatView::output;
            } else if (raw_rows && raw==CombatView::unknown && newer(s.last_raw) &&
                       (!s.effective.scored() || s.credits.uncertain() || metadata_gap_ || !s.effective.has_player())) {
                result.auto_view=CombatView::unknown;
            } else if (result.effective.empty()) {
                if (raw_rows && raw==CombatView::output) result.auto_view=raw;
                else if (!result.boss.empty()) {
                    // No usable player amount yet. Keep Effective visible with
                    // its explicit missing-data hint instead of showing a hit ranking.
                    result.auto_view=CombatView::effective;
                } else if (!result.enemy.empty()) result.auto_view=CombatView::enemy;
                else if (raw_rows) result.auto_view=raw;
            }
        }
        result.gaps += gaps_;
        result.metadata_gap = metadata_gap_;
        result.damage_gap = damage_gap_;
        result.label_capacity = label_capacity_;
        result.last_gap_topic = last_gap_topic_;
        result.view_revision = view_revision_;
        result.incomplete |= incomplete_;
        return result;
    }
};
} // namespace combat::meter
