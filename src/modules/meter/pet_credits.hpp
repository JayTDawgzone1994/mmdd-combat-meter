#pragma once
#include "modules/meter/combat_meter_core.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace combat::meter {
// One instance per raw publisher / capture / connection. The two pet topics
// and damage have independent delivery cursors but share Source.sequence.
class PetCredits {
    using Id = std::int64_t;
    using Seq = std::uint64_t;
    enum class Kind { add, remove, retire, clear, score, character, automaton };
    struct Event {
        Kind kind;
        Id key{}, object{}, owner{}, damage{}, shield{}, pet_id{}, target{};
        Seq time_ns{};
    };
public:
    struct Credit { Seq damage{}, shield{}, hits{}; Id pet_id{}; Directions directions; };
    using Totals = std::map<std::pair<Id,Id>, Credit>;
private:
    static constexpr std::size_t window = 512, capacity = 1024;
    struct State {
        std::map<Id, Event> summoned;
        std::set<Id> characters;
        std::map<Id, Directions> by_actor;
        Totals totals;
        CombatView latest_page = CombatView::unknown;
        Id page_player = 0;
        // Recomputed in source order during late owner / pet corrections.
        Seq output_time = 0;
        Id output_player = 0;
        bool apply(const Event& event) {
            switch (event.kind) {
            case Kind::character:
                // A confirmed character cannot still be someone else's pet.
                // Repeated evidence for the same owner preserves their pets.
                std::erase_if(summoned, [&](const auto& item) {
                    return item.second.object == event.object ||
                           (event.key && item.second.owner == event.object);
                });
                if (!characters.contains(event.object) && characters.size() >= capacity) return false;
                characters.insert(event.object);
                break;
            case Kind::add: {
                // NonStackableId is the dictionary key used for removal.
                // CoId, not PetId or the dictionary key, is the attacker.
                summoned.erase(event.key);
                std::erase_if(summoned, [&](const auto& item) {
                    const auto& prior = item.second;
                    return prior.object == event.object || prior.pet_id == event.pet_id ||
                        prior.object == event.owner || prior.owner == event.object;
                });
                if (!event.key || !event.pet_id || event.object <= 0 || event.owner <= 0 ||
                    event.object == event.owner || summoned.size() >= capacity) return false;
                summoned.emplace(event.key, event);
                break;
            }
            case Kind::remove:
                summoned.erase(event.key);
                break;
            case Kind::automaton:
                characters.erase(event.object);
                std::erase_if(summoned, [&](const auto& item) {
                    const auto& link = item.second;
                    return link.owner == event.object ||
                        (link.object == event.object && link.owner != event.owner) ||
                        (event.key && (link.owner == event.key || link.object == event.key));
                });
                if (event.key) characters.erase(event.key);
                break;
            case Kind::retire:
                characters.erase(event.object);
                std::erase_if(summoned, [&](const auto& item) {
                    return item.second.object == event.object || item.second.owner == event.object;
                });
                break;
            case Kind::clear:
                // A cleanup of disappeared objects is not a new connection.
                // Retain only links with an independently observed owner.
                std::erase_if(summoned, [&](const auto& item) {
                    return !characters.contains(item.second.owner);
                });
                break;
            case Kind::score: {
                // Resolve direction at Source.sequence, not from the name visible now.
                Credit* pet = nullptr;
                Id player = characters.contains(event.object) ? event.object : 0;
                for (const auto& item : summoned) {
                    const auto& link = item.second;
                    if (link.object != event.object) continue;
                    const auto pair = std::make_pair(link.object, link.owner);
                    if (!totals.contains(pair) && totals.size() >= capacity) return false;
                    auto& t = totals[pair];
                    pet = &t;
                    player = characters.contains(link.owner) ? link.owner : 0;
                    if (!t.hits) t.pet_id = link.pet_id;
                    else if (t.pet_id != link.pet_id) t.pet_id = 0;
                    const auto damage = static_cast<Seq>(std::max<Id>(event.damage, 0));
                    const auto shield = static_cast<Seq>(std::max<Id>(event.shield, 0));
                    if (UINT64_MAX - t.damage < damage || UINT64_MAX - t.shield < shield ||
                        t.hits == UINT64_MAX) return false;
                    t.damage += damage;
                    t.shield += shield;
                    ++t.hits;
                    break;
                }
                if (!by_actor.contains(event.object) && by_actor.size() >= capacity) return false;
                Directions direction;
                const Amount amount{static_cast<Seq>(std::max<Id>(event.damage,0)),
                    static_cast<Seq>(std::max<Id>(event.shield,0)),1};
                if (characters.contains(event.target)) direction.incoming = amount;
                else if (player) direction.output = amount;
                // A stray unidentified hit must not take over a live ranking.
                // Remember only a direction that had a proven player involved.
                if (direction.output.hits) {
                    output_time = event.time_ns;
                    output_player = player;
                }
                if (direction.output.hits || direction.incoming.hits) {
                    latest_page = direction.output.hits ? CombatView::output : CombatView::incoming;
                    page_player = direction.incoming.hits ? event.target : player;
                }
                by_actor[event.object].add(direction);
                if (pet) pet->directions.add(direction);
                break;
            }
            }
            if (output_player && !characters.contains(output_player)) {
                output_player = 0;
                output_time = 0;
            }
            if (page_player && !characters.contains(page_player)) {
                page_player = 0;
                latest_page = CombatView::unknown;
            }
            return true;
        }
    };
    State base_, current_;
    std::map<Seq,Event> recent_;
    Seq floor_ = 0;
    bool uncertain_ = false;
    void reject(Seq sequence) {
        // Outside our reorder window we cannot certify old attribution.
        // Raw rows still account for every admitted hit.
        uncertain_ = true;
        if (!recent_.empty()) sequence = std::max(sequence, recent_.rbegin()->first);
        floor_ = std::max(floor_, sequence);
        current_ = base_ = {};
        recent_.clear();
    }
    void insert(Seq sequence, Event event) {
        if (!sequence || sequence <= floor_ || recent_.contains(sequence)) {
            // A late number has no authority over earlier ownership. Leave
            // this one raw/unknown instead of erasing all classified totals.
            if (event.kind == Kind::score) { uncertain_ = true; return; }
            return reject(sequence);
        }
        bool append = recent_.empty() || sequence > recent_.rbegin()->first;
        recent_.emplace(sequence, event);
        if (append) {
            if (!current_.apply(event)) return reject(sequence);
        } else {
            current_ = base_;
            for (const auto& item : recent_)
                if (!current_.apply(item.second)) return reject(sequence);
        }
        if (recent_.size() > window) {
            auto first = recent_.begin();
            if (!base_.apply(first->second)) return reject(sequence);
            floor_ = first->first;
            recent_.erase(first);
        }
    }
public:
    Seq output_time() const { return current_.output_time; }
    CombatView latest_page() const { return current_.latest_page; }
    const Totals& totals() const { return current_.totals; }
    Directions directions(Id actor) const {
        auto it = current_.by_actor.find(actor);
        return it == current_.by_actor.end() ? Directions{} : it->second;
    }
    void character(Seq seq, Id actor, bool replaced) {
        insert(seq, {Kind::character, replaced ? 1 : 0, actor});
    }
    bool uncertain() const { return uncertain_; }
    bool active(Id object, Id owner, Id pet_id) const {
        for (const auto& [key, link] : current_.summoned)
            if (link.object == object && link.owner == owner && link.pet_id == pet_id) return true;
        return false;
    }
    void add(Seq seq, Id key, Id pet_id, Id object, Id owner) {
        insert(seq, {Kind::add, key, object, owner, 0, 0, pet_id});
    }
    void remove(Seq seq, Id key) { insert(seq, {Kind::remove, key}); }
    void automaton(Seq seq, Id object, Id previous, Id owner) {
        insert(seq, {Kind::automaton, previous, object, owner});
    }
    void retire(Seq seq, Id object) { insert(seq, {Kind::retire, 0, object}); }
    void clear(Seq seq) { insert(seq, {Kind::clear}); }
    void score(Seq seq, Id actor, Id amount, Id shield, Id target, Seq time_ns) {
        insert(seq, {Kind::score, 0, actor, 0, amount, shield, 0, target, time_ns});
    }
    void boundary(Seq sequence, bool reset) {
        if (!recent_.empty()) sequence = std::max(sequence, recent_.rbegin()->first);
        floor_ = std::max(floor_, sequence);
        recent_.clear();
        current_.latest_page = CombatView::unknown;
        current_.page_player = 0;
        current_.output_player = 0;
        current_.output_time = 0;
        if (reset) {
            current_.totals.clear();
            current_.by_actor.clear();
            uncertain_ = false;
        } else {
            current_.summoned.clear();
            current_.characters.clear();
        }
        base_ = current_;
    }
};
} // namespace combat::meter
