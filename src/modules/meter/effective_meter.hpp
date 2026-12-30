#pragma once
#include "modules/meter/combat_meter_core.hpp"
#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <tuple>

namespace combat::meter {
// Each instance owns one connection in one capture epoch. Wire order, not
// callback order, is authoritative across the independent topics.
class EffectiveMeter {
public:
    enum Kind { Begin, End, Character, Actor, Remove, Clear, Health, Hit, Number, Rename, Summon, Dismiss, HealthMax, BossBattle, Action };
    struct Event {
        Kind kind;
        std::int64_t id=0, target=0, amount=0, extra=0;
        std::int32_t type=0;
        std::string name;
        std::uint64_t time=0;
        bool boss=false;
        std::uint64_t order=0;
        std::uint64_t flags=0;
        std::int32_t skill=0;
        std::uint32_t health_topic=170212;
        std::int64_t max_hp=-1, sheet=0;
    };
private:
    struct Entity {
        int type=0; // internal character=1, monster=3, pet=4
        std::int64_t owner=0, identity=0;
        std::int64_t hp=-1;
        std::string name;
        std::uint64_t generation=0;
        bool boss=false;
        bool unavailable=false;
        std::int64_t maximum=-1, sheet=0;
        std::uint64_t updates=0;
        bool opaque=false, display_only=false;
        std::uint64_t credited_hits=0, credited_loss=0;
        void clear_sample() {
            hp=-1;
            opaque=display_only=false;
        }
    };
    // A hit and a floating number are two separate observations. Never estimate
    // missing numbers from hit count or add observed amounts to effective loss.
    struct BossObservation {
        std::int64_t source, player;
        std::uint64_t generation, time;
        std::optional<std::uint64_t> amount;
        std::int64_t target;
        std::uint64_t target_generation, order;
    };
    struct Bucket {
        std::map<std::int64_t,unsigned> hits;
        std::map<std::int64_t,std::vector<std::int64_t>> numbers;
        std::vector<std::int64_t> changes;
        bool invalid=false;
        std::uint64_t time=0, order=0;
    };
    static constexpr std::size_t limit=1024;
    std::map<std::uint64_t,Event> pending_;
    std::map<std::int64_t,Entity> actors_;
    // A summon can precede either actor. Expire the entire binding when
    // either object retires, so a late dismissal cannot remove its successor.
    struct SummonBinding { std::int64_t pet, owner; };
    std::map<std::int64_t,SummonBinding> summons_;
    PersonalRows personal_;
    bool personal_gap_=false;
    struct PersonalGroup {
        std::int64_t player=0;
        std::uint64_t source_generation=0, owner_generation=0, target_generation=0;
        std::int32_t skill=0;
        unsigned hits=0;
        struct Number { std::uint64_t amount, shield; };
        std::vector<Number> numbers;
    };
    using PersonalGroupKey=std::tuple<std::int64_t,std::int64_t,std::uint64_t>;
    std::map<PersonalGroupKey,PersonalGroup> personal_frame_;
    std::map<std::int64_t,Bucket> frame_;
    std::map<std::uint64_t,Row> players_,enemies_,boss_;
    std::vector<BossObservation> boss_frame_;
    std::uint64_t boss_last_=0, boss_hits_=0, boss_numbers_=0, boss_observed_=0;
    // Every observation keeps the connection live. Only confirmed outgoing
    // HP loss refreshes the effective-damage page, never a boss hit or floater.
    std::uint64_t outgoing_last_=0, activity_order_=0;
    void activity(std::uint64_t order) {
        activity_order_=(std::max)(activity_order_,order);
    }
    bool boss_gap_=false;
    std::optional<bool> battle_;
    std::uint64_t battle_transitions_=0, battle_fence_=0, maximum_fence_=0;
    DungeonPhaseTracker dungeon_;
    std::uint64_t action_fence_ = 0;
    std::int64_t boss_focus_=0;
    std::uint64_t boss_health_signals_=0, boss_health_readable_=0;
    std::uint64_t boss_credited_hits_=0, boss_credited_loss_=0;
    std::uint64_t high_=0, consumed_=0, generation_=0, first_=0, last_=0, skipped_=0, missing_enemy_health_=0;
    bool open_=false, discard_=false, partial_=false;
    unsigned events_=0;
    void forget() {
        dungeon_ = {};
        personal_frame_.clear(); personal_gap_=true;
        for (auto& [key,row]:personal_) row.summon_seen=false;
        boss_focus_=0;
        battle_.reset();
        actors_.clear(); summons_.clear(); frame_.clear(); retired_.clear(); open_=false; events_=0;
        if (!boss_frame_.empty()) boss_gap_=true;
        boss_frame_.clear();
    }
    // A missing measurement invalidates a comparison, not the actor roster.
    // Hold the fence in wire order: callbacks for earlier topics may still be
    // pending, including retirements and ID transfers that must take effect.
    std::uint64_t discard_through_ = 0;
    void abandon_frame() {
        dungeon_.gap();
        personal_frame_.clear(); personal_gap_=true;
        for (auto id : retired_) remove(id);
        retired_.clear();
        for (auto& [id, actor] : actors_) actor.clear_sample();
        frame_.clear();
        boss_frame_.clear();
        boss_gap_ = partial_ = true;
        open_ = false;
        events_ = 0;
    }
    void reject() { partial_=true; ++skipped_; }
    void expire_summon(std::int64_t id) {
        std::erase_if(summons_,[&](const auto& p){return p.second.pet==id || p.second.owner==id;});
    }
    void remove(std::int64_t id) {
        if (boss_focus_==id) boss_focus_=0;
        expire_summon(id);
        if (auto it=actors_.find(id);it!=actors_.end()) {
            dungeon_.retired(it->second.generation);
            // Disappearances can follow the final hit in the same frame.
            actors_.erase(it);
            std::erase_if(actors_,[&](const auto& p){return p.second.type==4 && p.second.owner==id;});
        }
    }
    // The status stream can alternate a sentinel with ordinary samples
    // (notably on pets). It cannot be either endpoint of an HP delta.
    static std::int64_t sample(std::int64_t hp) {
        return hp < 0 || hp == INT64_MAX ? -1 : hp;
    }
    void actor(const Event& e) {
        std::int64_t previous_sheet = 0;
        std::uint64_t previous_generation = 0;
        if (e.kind == Actor && e.extra > 0) {
            auto old = actors_.find(e.extra);
            if (old != actors_.end() && old->second.type == 3 && e.type == 3 &&
                !old->second.boss && !e.boss && !retired_.contains(e.extra)) {
                previous_sheet = old->second.sheet;
                previous_generation = old->second.generation;
                dungeon_.before_transfer(previous_sheet, previous_generation, e.sheet);
            }
            remove(e.extra);
        }
        if (e.kind==Actor && e.type!=3 && e.type!=4) {
            // Gimmicks are world objects. Invalidate a reused identity, but
            // never classify the object as a combatant or a pet.
            remove(e.id);
            return;
        }
        if (actors_.size()>=limit && !actors_.contains(e.id)) {reject();return;}
        auto& a=actors_[e.id];
        const int type=e.kind==Character?1:e.type;
        if (!a.generation || a.type!=type || a.identity!=e.target || (type==1 && a.owner!=e.extra) ||
            a.boss!=(type==3 && e.boss) || (type==3 && a.sheet!=e.sheet)) {
            if (a.generation) {
                dungeon_.retired(a.generation);
                if (boss_focus_==e.id) boss_focus_=0;
                // Identity reuse also invalidates summon tokens for the old actor.
                expire_summon(e.id);
                if (!frame_.empty()) { frame_.clear(); discard_=true; reject(); }
                std::erase_if(actors_,[&](const auto& p){return p.second.type==4 && p.second.owner==e.id;});
            }
            a={type,type==1?e.extra:e.target,e.target,sample(e.amount),e.name,++generation_};
        } else {
            a.hp=sample(e.amount);
            if(!e.name.empty()) a.name=e.name;
        }
        a.boss=type==3 && e.boss;
        a.unavailable=type==3 && a.hp<0;
        a.maximum=consumed_>maximum_fence_ && e.max_hp>0 ? sample(e.max_hp) : -1;
        a.sheet=e.sheet;
        if (a.boss) dungeon_.appeared(a.generation, a.sheet, e.id);
        else if (type == 3) dungeon_.monster(e.id, a.sheet, a.generation, previous_sheet, previous_generation);
        a.opaque=a.display_only=false;
        if (a.boss && !boss_focus_) boss_focus_=e.id;
    }
    // Floaters can arrive BEFORE their presentation. Join only inside one
    // complete frame using both endpoints and all 64 bits of HitFlags.
    void observe_personal(const Event& e) {
        const auto src=actors_.find(e.id), dst=actors_.find(e.target);
        if (src==actors_.end() || dst==actors_.end()) {
            if (e.kind==Number && e.amount>0 && (src==actors_.end() || src->second.type!=3))
                personal_gap_=true;
            return;
        }
        if (dst->second.type!=3 || (src->second.type!=1 && src->second.type!=4)) return;
        const auto player=src->second.type==4 ? src->second.owner : e.id;
        const auto owner=actors_.find(player);
        if (owner==actors_.end() || owner->second.type!=1 || retired_.contains(player) ||
            retired_.contains(e.id) || retired_.contains(e.target)) {
            if (e.kind==Number) personal_gap_=true;
            return;
        }
        auto& g=personal_frame_[{e.id,e.target,e.flags}];
        if (!g.player) {
            g.player=player;
            g.source_generation=src->second.generation;
            g.target_generation=dst->second.generation;
            g.owner_generation=owner->second.generation;
        }
        if (e.kind==Hit) {
            if (!g.hits) g.skill=e.skill;
            else if (g.skill!=e.skill) g.skill=0;
            ++g.hits;
        } else if (e.amount>=0 && e.extra>=0 && e.extra<=e.amount) {
            g.numbers.push_back({static_cast<std::uint64_t>(e.amount),static_cast<std::uint64_t>(e.extra)});
        } else personal_gap_=true;
    }
    bool confirmed_summon(std::int64_t player) const {
        for (const auto& [token,binding]:summons_) {
            const auto [pet,owner]=binding;
            if (owner!=player || retired_.contains(pet)) continue;
            auto a=actors_.find(pet);
            if (a!=actors_.end() && a->second.type==4 && a->second.owner==player) return true;
        }
        return false;
    }
    void commit_personal() {
        for (const auto& [group,g]:personal_frame_) {
            const auto [source,target,flags]=group;
            const auto src=actors_.find(source), dst=actors_.find(target), who=actors_.find(g.player);
            if (src==actors_.end() || dst==actors_.end() || who==actors_.end() ||
                src->second.generation!=g.source_generation || dst->second.generation!=g.target_generation ||
                who->second.generation!=g.owner_generation) {
                personal_gap_=true; continue;
            }
            const auto& actor=who->second;
            const CharacterKey key{actor.owner,actor.identity};
            if (!key || (personal_.size()>=128 && !personal_.contains(key))) {
                personal_gap_=true; continue;
            }
            auto& row=personal_[key];
            row.actor=g.player;
            if (!actor.name.empty()) row.name=actor.name;
            row.summon_seen |= confirmed_summon(g.player);
            const auto skill=g.hits==g.numbers.size() ? g.skill : 0;
            for (auto n:g.numbers) row.add(n.amount,n.shield,flags,skill,source!=g.player);
        }
    }
    void observe_boss(const Event& e) {
        const auto target=actors_.find(e.target);
        if(target==actors_.end() || !target->second.boss)return;
        const auto from=actors_.find(e.id);
        if(from==actors_.end() || retired_.contains(e.id) || retired_.contains(e.target)) {
            boss_gap_=true; return;
        }
        if(from->second.type!=1 && from->second.type!=4)return;
        const auto player=from->second.type==4 ? from->second.owner : e.id;
        const auto owner=actors_.find(player);
        if(owner==actors_.end() || owner->second.type!=1 || retired_.contains(player)) {
            boss_gap_=true; return;
        }
        std::optional<std::uint64_t> amount;
        if(e.kind==Number) {
            if(e.amount<0 || e.extra<0) {boss_gap_=true;return;}
            amount=static_cast<std::uint64_t>(e.amount);
        }
        boss_frame_.push_back({e.id,player,owner->second.generation,e.time,amount,e.target,
                               target->second.generation,e.order});
    }
    void commit_boss(const BossObservation& e) {
        const auto owner=actors_.find(e.player), from=actors_.find(e.source);
        if(owner==actors_.end() || from==actors_.end() || owner->second.generation!=e.generation ||
           (boss_.size()>=limit && !boss_.contains(e.generation)) ||
           (e.amount ? (boss_numbers_==UINT64_MAX || UINT64_MAX-boss_observed_<*e.amount) :
                       boss_hits_==UINT64_MAX)) {
            boss_gap_=true;return;
        }
        const bool pet=e.player!=e.source;
        auto& row=boss_[e.generation];
        // Keep the existing per-spawn key when copying this row to the UI.
        row.entity_key=e.generation;
        row.actor=e.player;row.name=owner->second.name;row.player=true;
        if(pet) {
            if(!row.includes_pet)row.pet_name=from->second.name;
            else if(row.pet_name!=from->second.name)row.pet_name.clear();
            row.includes_pet=true;
        }
        if(e.amount) {
            ++boss_numbers_;boss_observed_+=*e.amount;
            ++row.numbers;row.damage+=*e.amount;
            if(pet){++row.pet_numbers;row.pet_damage+=*e.amount;}
        } else {
            ++boss_hits_;++row.hits;
            if(pet)++row.pet_hits;
        }
        if (auto target=actors_.find(e.target); target!=actors_.end() &&
            target->second.generation==e.target_generation) boss_focus_=e.target;
        boss_last_=(std::max)(boss_last_,e.time);
        activity(e.order);
    }
    void credit(std::int64_t attacker,std::int64_t target,std::uint64_t loss,
                unsigned hits,std::uint64_t time,std::uint64_t order) {
        auto who=actors_.find(attacker);
        if (who==actors_.end()) {reject();return;}
        const auto& from=who->second;
        const auto kind=actors_.at(target).type;
        const bool enemy=from.type==3,pet=from.type==4;
        if ((enemy && kind!=1 && kind!=4) || (!enemy && kind!=3)) {reject();return;}
        if(pet) {
            who=actors_.find(from.owner);
            if(who==actors_.end() || who->second.type!=1) {reject();return;}
        }
        auto& rows=enemy?enemies_:players_;
        auto& entity=who->second;
        if (rows.size()>=limit && !rows.contains(entity.generation)) {reject();return;}
        auto& row=rows[entity.generation];
        if(UINT64_MAX-row.damage<loss || UINT64_MAX-row.hits<hits) {reject();return;}
        row.entity_key=entity.generation;
        row.actor=who->first; row.name=entity.name; row.player=!enemy;
        row.damage+=loss; row.hits+=hits;
        if (!enemy && actors_.at(target).boss) {
            if (UINT64_MAX-boss_credited_loss_<loss || UINT64_MAX-boss_credited_hits_<hits) {
                boss_gap_=true;
            } else {
                boss_credited_loss_+=loss; boss_credited_hits_+=hits;
                auto& boss=actors_.at(target);
                boss.credited_loss+=loss; boss.credited_hits+=hits;
            }
        }
        if(pet) {
            if(!row.includes_pet) row.pet_name=from.name;
            else if(row.pet_name!=from.name) row.pet_name.clear();
            row.includes_pet=true; row.pet_damage+=loss; row.pet_hits+=hits;
        }
        if(time && (!first_ || time<first_))first_=time;
        if(!enemy) outgoing_last_=(std::max)(outgoing_last_,time);
        activity(order);
        last_=(std::max)(last_,time);
    }
    void settle(std::int64_t target,const Bucket& b) {
        if(!b.hits.size())return; // pure healing, stat changes or despawn
        auto at=actors_.find(target);
        unsigned count=0;
        for(auto [id,n]:b.hits)count+=n;
        // An explicitly unavailable monster baseline is a known limitation, not
        // a separate packet loss for every hit. Observations are kept above.
        if(!b.invalid && b.changes.empty() && at!=actors_.end() && at->second.unavailable)return;
        if(!b.invalid && b.changes.empty() && at!=actors_.end() &&
           (at->second.type==1 || at->second.type==4) &&
           std::all_of(b.hits.begin(), b.hits.end(), [&](const auto& item) {
               auto attacker=actors_.find(item.first);
               return attacker!=actors_.end() && attacker->second.type==3;
           })) {
            ++missing_enemy_health_;
            return;
        }
        if(b.invalid || at==actors_.end() || count!=b.changes.size()) {reject();return;}
        // Every change must have a positive, observed baseline. A zero
        // endpoint caps damage at HP remaining, never at the floater.
        std::uint64_t loss=0;
        for(auto delta:b.changes) {
            if(delta<=0 || UINT64_MAX-loss<static_cast<std::uint64_t>(delta)){reject();return;}
            loss+=delta;
        }
        if(b.hits.size()==1) {
            const auto [id,n]=*b.hits.begin();
            credit(id,target,loss,n,b.time,b.order);
            return;
        }
        // Never guess by event order. Match known direct values as a
        // multiset, and allow at most one residual attacker.
        if(!at->second.hp){reject();return;}
        std::multiset<std::int64_t> rest(b.changes.begin(),b.changes.end());
        std::map<std::int64_t,std::uint64_t> allocated;
        std::optional<std::int64_t> residual;
        for(auto& [id,values]:b.numbers) {
            if(!b.hits.contains(id) || b.hits.at(id)!=values.size()){reject();return;}
            for(auto v:values) {
                auto i=rest.find(v);
                if(i==rest.end()){reject();return;}
                allocated[id]+=v;
                rest.erase(i);
            }
        }
        for(auto [id,n]:b.hits) if(!allocated.contains(id)) {
            if(residual){reject();return;}
            residual=id;
        }
        if(residual) for(auto v:rest)allocated[*residual]+=v;
        for(auto [id,n]:b.hits)credit(id,target,allocated.at(id),n,b.time,b.order);
    }
    std::set<std::int64_t> retired_;
    void apply(const Event& e) {
        if (e.kind == Action) {
            if (consumed_ <= action_fence_ || retired_.contains(e.id)) return;
            auto actor = actors_.find(e.id);
            if (actor != actors_.end() && actor->second.boss)
                dungeon_.action(actor->second.generation, e.skill, e.name);
            return;
        }
        // Neither notice is a hit, a sample of current HP, or a frame boundary.
        if(e.kind==BossBattle) {
            if (consumed_<=battle_fence_) return;
            const bool now=e.amount!=0;
            if (battle_.has_value() && *battle_!=now) ++battle_transitions_;
            battle_=now;
            return;
        }
        if(e.kind==HealthMax) {
            if (consumed_<=maximum_fence_ || retired_.contains(e.target)) return;
            auto it=actors_.find(e.target);
            if(it!=actors_.end()) it->second.maximum=e.amount>0 ? sample(e.amount) : -1;
            return;
        }
        if(e.kind==Begin) {
            if(open_){reject();abandon_frame();}
            open_=true;discard_=false;events_=0;retired_.clear();return;
        }
        if(e.kind==End) {
            // A score reset may discard damage mid-frame. It must not lose
            // a complete phase observation on the same connection.
            if (!open_) dungeon_.gap();
            if(open_ && !discard_) {
                commit_personal();
                for(const auto& item:boss_frame_)commit_boss(item);
                for(auto& [id,b]:frame_)settle(id,b);
            } else {
                if(!boss_frame_.empty())boss_gap_=true;
                if(!personal_frame_.empty())personal_gap_=true;
            }
            personal_frame_.clear();
            boss_frame_.clear();
            for(auto id:retired_)remove(id);
            // A removal can close the current objective or expose a missing zero.
            if (open_) dungeon_.complete_frame();
            retired_.clear();frame_.clear();open_=false;return;
        }
        if(e.kind==Clear) {
            // CHANNEL_ClearDisappearedChannelObjects_NTF does not remove the
            // standing roster. Retire only objects already marked absent.
            // Never apply an HP delta spanning this cleanup.
            for(auto id:retired_)remove(id);
            retired_.clear();
            for(auto& [id,a]:actors_)a.clear_sample();
            if(!frame_.empty()) {frame_.clear();reject();}
            if(!boss_frame_.empty()) {boss_frame_.clear();boss_gap_=true;}
            if(!personal_frame_.empty()) {personal_frame_.clear();personal_gap_=true;}
            return;
        }
        if(open_ && ++events_>4096){reject();abandon_frame();}
        if(e.kind==Remove) {
            if(open_)retired_.insert(e.id);else remove(e.id);
            return;
        }
        if(e.kind==Dismiss) {
            if(auto i=summons_.find(e.id);i!=summons_.end()) {
                const auto [pet,owner]=i->second;
                summons_.erase(i);
                auto a=actors_.find(pet);
                if (a!=actors_.end() && a->second.type==4 && a->second.owner==owner) {
                    if(open_) retired_.insert(pet); else remove(pet);
                }
            }
            return;
        }
        if(e.kind==Summon) {
            if (e.target>0 && e.amount>0 && (summons_.size()<limit || summons_.contains(e.id))) {
                std::erase_if(summons_,[&](const auto& p){return p.second.pet==e.target;});
                summons_[e.id]={e.target,e.amount};
            }
            if(auto i=actors_.find(e.target);i!=actors_.end() &&
                (i->second.type!=4 || i->second.owner!=e.amount)){remove(e.target);reject();}
            return;
        }
        if(e.kind==Character || e.kind==Actor) {
            if(retired_.erase(e.id)) { remove(e.id); discard_=true;reject(); }
            actor(e);return;
        }
        if(e.kind==Rename) {
            if(auto it=actors_.find(e.id);it!=actors_.end() && !e.name.empty()) {
                auto& a=it->second;
                a.name=e.name;
                if(a.type==1) {
                    auto it=personal_.find({a.owner,a.identity});
                    if(it!=personal_.end())it->second.name=e.name;
                }
                auto& rows=a.type==3?enemies_:players_;
                if(auto r=rows.find(a.generation);r!=rows.end())r->second.name=e.name;
                if(auto r=boss_.find(a.generation);r!=boss_.end())r->second.name=e.name;
            }
            return;
        }
        if (e.kind==Health) {
            auto it=actors_.find(e.target);
            // Only the established SetHealth contract supplies numeric HP.
            // An opaque update breaks comparison for this target alone. Do
            // not add it to the list of losses or interpolate between samples.
            const bool variant=e.health_topic!=170212;
            if (it!=actors_.end()) {
                auto& a=it->second;
                if (a.boss) {
                    ++boss_health_signals_;
                    ++a.updates;
                    if (!variant && sample(e.amount)>=0) ++boss_health_readable_;
                    if (!boss_focus_) boss_focus_=e.target;
                }
                if (variant || !open_) {
                    // An unframed sample can update the display, never a delta.
                    a.hp=variant ? -1 : sample(e.amount);
                    a.display_only=true;
                    a.opaque=a.hp<0;
                    a.unavailable=a.type==3 && a.hp<0;
                }
                if (variant) {
                    if (auto bucket=frame_.find(e.target);
                        bucket!=frame_.end() && !bucket->second.changes.empty())
                        bucket->second.invalid=true;
                }
            }
            if (variant) return;
        }
        if(!open_) {
            if(e.kind==Hit)reject();
            if(e.kind==Number && e.amount>0)personal_gap_=true;
            return;
        }
        if(e.kind==Hit || e.kind==Number) {
            observe_boss(e);
            observe_personal(e);
        }
        // A target can be identified even when its attacker has no owner
        // record. Recognition never changes attribution or HP settlement.
        const bool numeric_zero = e.kind == Health && e.amount == 0;
        const bool positive = e.kind == Number && e.id > 0 && e.extra >= 0 && e.amount > e.extra;
        if ((numeric_zero || positive) && e.target > 0 && !retired_.contains(e.target)) {
            auto target = actors_.find(e.target);
            if (target != actors_.end() && target->second.type == 3) {
                const auto& monster = target->second;
                dungeon_.observe(monster.sheet, monster.generation, numeric_zero);
            }
        }
        auto& b=frame_[e.target];
        if(e.kind==Health) {
            auto a=actors_.find(e.target);
            if(a==actors_.end()){b.invalid=true;return;}
            auto& hp=a->second.hp;
            const auto current=sample(e.amount);
            if(a->second.display_only || hp<0 || current<0) b.invalid=true;
            else b.changes.push_back(hp-current);
            hp=current;
            a->second.opaque=hp<0;
            a->second.display_only=false;
            a->second.unavailable=a->second.type==3 && hp<0;
        } else if(e.kind==Hit) {
            ++b.hits[e.id];b.time=e.time;b.order=e.order;
            if(!actors_.contains(e.id) || retired_.contains(e.id) || retired_.contains(e.target))b.invalid=true;
        } else if(e.kind==Number) {
            if(e.amount>=0 && e.extra>=0 && e.amount>=e.extra)
                b.numbers[e.id].push_back(e.amount-e.extra);
            else b.invalid=true;
        }
    }
public:
    void gap(){partial_=true;boss_gap_=true;forget();pending_.clear();retired_.clear();}
    void context_gap(Kind kind, std::optional<std::uint64_t> before=std::nullopt) {
        // A delayed callback before this fence cannot restore stale context.
        const auto through=before.value_or(pending_.empty() ? consumed_ : pending_.rbegin()->first);
        if (kind == Action) {
            dungeon_.action_gap();
            action_fence_ = (std::max)(action_fence_, through);
        } else if (kind==BossBattle) {
            battle_.reset();
            battle_fence_=(std::max)(battle_fence_,through);
        } else if (kind==HealthMax) {
            maximum_fence_=(std::max)(maximum_fence_,through);
            for(auto& [id,a]:actors_) a.maximum=-1;
        }
    }
    void measurement_gap(std::uint64_t through = 0) {
        if (!pending_.empty()) through = (std::max)(through, pending_.rbegin()->first);
        discard_through_ = (std::max)(discard_through_, through);
        abandon_frame();
    }
    void reset(){
        pump(true);
        if(open_) {
            for(auto& [id,a]:actors_)a.clear_sample();
            discard_=true;
        }
        personal_.clear();personal_frame_.clear();personal_gap_=false;
        players_.clear();enemies_.clear();missing_enemy_health_=skipped_=first_=last_=0;partial_=false;
        boss_frame_.clear();boss_.clear();boss_hits_=boss_numbers_=boss_observed_=boss_last_=0;
        boss_gap_=false;boss_focus_=0;
        battle_transitions_=0; // Reset scores, not the last explicit dungeon state.
        boss_health_signals_=boss_health_readable_=boss_credited_hits_=boss_credited_loss_=0;
        for(auto& [id,actor]:actors_) {
            actor.updates=actor.credited_hits=actor.credited_loss=0;
            actor.opaque=false;
        }
        outgoing_last_=activity_order_=0;
        // Keep metadata, but a partially observed frame must never be scored.
        frame_.clear();
    }
    void enqueue(std::uint64_t wire,Event e) {
        if (wire && wire<=consumed_ && (e.kind==HealthMax || e.kind==BossBattle || e.kind==Action)) {
            context_gap(e.kind,consumed_);
            return;
        }
        if (wire && wire<=consumed_ &&
            (e.kind==Begin || e.kind==End || e.kind==Hit || e.kind==Health || e.kind==Number)) {
            // Reset can drain another topic first. A late measurement is not
            // evidence of a different occupant of an object ID.
            measurement_gap();
            return;
        }
        if(!wire || wire<=consumed_ || pending_.size()>=4096 ||
            !pending_.emplace(wire,std::move(e)).second)gap();
    }
    // pumpOnce freezes per-topic boundaries successively. Wait one more
    // pump before consuming that watermark, then order within this scope.
    bool pump(bool drain=false) {
        auto cutoff=drain?UINT64_MAX:high_;
        if(!pending_.empty())high_=pending_.rbegin()->first;
        const auto prior=activity_order_;
        const bool started=scored();
        while(!pending_.empty() && pending_.begin()->first<=cutoff) {
            auto it=pending_.begin();
            consumed_=it->first;
            auto& e=it->second;
            if (consumed_ > discard_through_) {
                apply(e);
            } else if (e.kind!=Begin && e.kind!=End && e.kind!=Health &&
                       e.kind!=Hit && e.kind!=Number && e.kind!=Action) {
                // Preserve the original role and boss flags, but never use a
                // baseline from an appearance before a measurement discontinuity.
                apply(e);
                if (e.kind==Character || e.kind==Actor)
                    if (auto a=actors_.find(e.id); a!=actors_.end()) a->second.clear_sample();
            }
            pending_.erase(it);
        }
        return activity_order_!=prior || (!started && scored());
    }
    bool has_player() const {
        return std::any_of(actors_.begin(), actors_.end(), [](const auto& a){return a.second.type==1;});
    }
    bool in_encounter() const { return dungeon_.snapshot().active; }
    bool scored() const {return !players_.empty() || !enemies_.empty() || !boss_.empty();}
    std::uint64_t last() const {return (std::max)(last_,boss_last_);}
    std::uint64_t order() const {return activity_order_;}
    std::uint64_t player_time() const {return outgoing_last_;}
    void project(Snapshot& result) const {
        result.personal=personal_;
        result.personal_gap=personal_gap_;
        result.boss_hits=boss_hits_;
        result.boss_numbers=boss_numbers_;
        result.boss_observed=boss_observed_;
        result.dungeon_phase = dungeon_.snapshot();
        result.boss_battle_in_progress=battle_;
        result.boss_battle_transitions=battle_transitions_;
        result.boss_health_signals=boss_health_signals_;
        result.boss_health_readable=boss_health_readable_;
        result.boss_credited_hits=boss_credited_hits_;
        result.boss_credited_loss=boss_credited_loss_;
        result.focus_hp={};
        if (auto it=actors_.find(boss_focus_); it!=actors_.end() && it->second.boss) {
            const auto& a=it->second;
            result.focus_hp={true,a.hp,a.maximum,a.sheet,a.updates,a.opaque,a.credited_hits,a.credited_loss};
        }
        result.boss_health_unknown=result.focus_hp.present && result.focus_hp.current<0;
        result.boss_gap=boss_gap_;
        for(auto& [k,row]:boss_)result.boss.push_back(row);
        result.unassigned=skipped_;
        result.missing_enemy_health=missing_enemy_health_;
        result.effective_gap=partial_;
        result.effective_seconds=first_ && last_>first_?static_cast<double>(last_-first_)/1e9:0;
        for(auto& [k,row]:players_)result.effective.push_back(row);
        for(auto& [k,row]:enemies_)result.enemy.push_back(row);
    }
};
} // namespace combat::meter
