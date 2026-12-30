#include "modules/meter/typed_meter.hpp"
#include <cassert>
#include <iostream>
using namespace combat::meter;
using E = EffectiveMeter;
static void personal_test() {
    EffectiveMeter meter;
    std::uint64_t order=0;
    auto send=[&](E::Event e) { meter.enqueue(++order,e); };
    auto state=[&]() { meter.pump(true); Snapshot s; meter.project(s); return s; };
    const CharacterKey me{9,11}, other{10,11};
    auto prepare=[&]() {
        send({E::Summon,101,3,1}); // can precede both appearances
        send({E::Character,1,11,100,9,1,"one"});
        send({E::Character,2,11,100,10,1,"two"});
        send({E::Actor,3,1,40,0,4,"pet"});
        send({E::Actor,4,0,-1,0,3,"boss",0,true});
    };
    auto number=[&](std::int64_t from, std::int64_t amount, std::uint64_t flags, std::int64_t shield=0) {
        E::Event e{E::Number,from,4,amount,shield}; e.flags=flags; send(e);
    };
    auto hit=[&](std::int64_t from,std::int32_t skill,std::uint64_t flags) {
        E::Event e{E::Hit,from,4}; e.flags=flags; e.skill=skill; send(e);
    };
    prepare();
    send({E::Begin});
    constexpr auto combo=1ULL|1024|(1ULL<<23)|(1ULL<<36);
    number(1,90,combo,10); number(1,60,512);
    hit(1,82,512); hit(1,81,combo); // interleaved, floating numbers first
    number(1,50,1ULL<<24); hit(1,83,1ULL<<24);
    number(1,20,0); number(1,30,0); hit(1,84,0); hit(1,85,0);
    number(3,25,1); hit(3,81,1);
    hit(2,81,1); // hit alone must not become a sample
    send({E::Number,4,1,500}); // incoming
    number(1,99,8192);number(1,0,1);
    assert(state().personal.empty());
    send({E::End});
    auto s=state();
    assert(s.personal.size()==2 && !s.personal_gap);
    const auto& p=s.personal.at(me);
    assert(p.own.damage==250 && p.own.count==5 && p.shield==10 && p.peak==90);
    assert(p.pet.count==1 && p.pet.damage==25 && p.summon_seen);
    assert(!s.personal.at(other).own.count);
    assert(p.traits[critical].count==1 && p.traits[rapid].count==2 &&
           p.traits[powerful].damage==60 && p.traits[periodic].damage==90);
    assert(p.skills.at(81).criticals==1 && p.skills.at(81).rapids==1 &&
           p.skills.at(82).damage==60 && p.skills.at(0).damage==50);
    assert(choose_personal(s.personal).key==me);
    assert(choose_personal(s.personal,other).key==other);
    send({E::Begin}); number(2,2000,0);number(1,10,1);hit(1,81,0);send({E::End});
    s=state();
    assert(choose_personal(s.personal).key==me && s.personal.at(me).skills.at(0).damage==60);
    s.personal.at(me).summon_seen=false;
    assert(!choose_personal(s.personal).key);
    send({E::Begin});number(1,999,1);meter.reset();send({E::End});
    assert(state().personal.empty());
    send({E::Begin});number(1,10,1);send({E::End});
    assert(state().personal.at(me).own.count==1);
    send({E::Begin});number(1,20,0);send({E::Character,1,99,10,9,1,"new"});send({E::End});
    assert(state().personal.at(me).own.damage==10 && state().personal_gap);
    send({E::Begin});number(1,40,1);send({E::End});
    assert(state().personal.at({9,99}).own.damage==40);
    meter.gap();send({E::Begin});number(1,900,1);send({E::End});
    assert(state().personal.at({9,99}).own.damage==40);
    meter.reset();prepare();
    send({E::Begin});number(1,42,1);meter.pump(true);
    meter.measurement_gap();send({E::End});
    assert(state().personal.empty() && state().personal_gap);
    // A dismissal for a retired player's pet must not retire a later
    // character which happens to reuse the same object ID.
    meter.reset();prepare();send({E::Remove,1});send({E::Character,3,33,100,9,1,"third"});
    send({E::Dismiss,101});send({E::Begin});number(3,27,1);send({E::End});
    assert(state().personal.at({9,33}).own.damage==27);
    PersonalDamage bounded;
    bounded.add(UINT64_MAX,0,1,4,false);bounded.add(1,0,1,4,false);
    assert(bounded.incomplete && bounded.own.count==1 && bounded.own.damage==UINT64_MAX);
    PersonalDamage bins;
    for(int id=1;id<=150;++id) bins.add(2,0,0,id,false);
    assert(bins.skills.size()==129 && bins.skills.at(0).damage==44 && bins.own.damage==300);
    std::cout<<"MMDD_PERSONAL_DAMAGE_OK\n";
}
static void dungeon_phase_test() {
    using Phase = DungeonPhase;
    for (const bool reverse : {false, true}) {
        E meter;
        std::uint64_t wire = 0;
        auto send = [&](E::Event event) {
            meter.enqueue(++wire, event);
        };
        auto phase = [&] {
            meter.pump(true);
            Snapshot snapshot;
            meter.project(snapshot);
            return snapshot.dungeon_phase;
        };
        auto appear = [&](int id, std::int64_t sheet, bool flagged) {
            E::Event event{E::Actor, id, -1, 100, 0, 3, "target", 0, flagged};
            event.sheet = sheet;
            send(event);
        };
        auto frame = [&](E::Event event) {
            send({E::Begin});
            send(event);
            send({E::End});
        };
        const auto first = reverse ? cavern::fire : cavern::lightning;
        const auto second = reverse ? cavern::lightning : cavern::fire;
        const auto arm = reverse ? cavern::left : cavern::right;
        const auto other = reverse ? cavern::right : cavern::left;
        send({E::Character, 1, 99, 100, 7, 1, "player"});
        appear(2, cavern::body, true);
        appear(3, first, true);
        appear(4, second, true);
        appear(5, arm, false);
        appear(6, other, false);
        assert(phase().active && phase().phase == Phase::Unknown);

        frame({E::Hit, 1, 2});
        frame({E::Number, 1, 2, 0});
        frame({E::BossBattle, 0, 0, 1});
        assert(phase().phase == Phase::Unknown);
        // Separate topic callbacks can arrive out of order.
        meter.enqueue(wire + 2, {E::Number, 1, 3, 50});
        meter.enqueue(wire + 1, {E::Begin});
        wire += 2;
        assert(phase().phase == Phase::Unknown);
        send({E::End});
        assert(phase().phase == Phase::FirstOrb && phase().target_sheet == first);

        E::Event opaque{E::Health, 0, 3, 0};
        opaque.health_topic = 170216;
        frame(opaque);
        frame({E::HealthMax, 0, 3, 0});
        frame({E::Hit, 1, 5});
        assert(phase().phase == Phase::FirstOrb);
        frame({E::Health, 0, 3, 0});
        frame({E::Number, 1, 3, 1});
        frame({E::Health, 0, 3, 0});
        frame({E::Number, 1, 5, 1, 2});
        frame({E::Number, 1, 5, 20, 20});
        assert(phase().phase == Phase::FirstArm && !phase().target_sheet);
        send({E::Begin});
        meter.reset();
        send({E::Number, 1, 5, 80});
        send({E::End});
        assert(phase().phase == Phase::FirstArm && phase().target_sheet == arm);
        meter.reset();
        assert(phase().target_sheet == arm);
        frame({E::Number, 1, 4, 10});
        assert(phase().phase == Phase::SecondOrb && phase().target_sheet == second);
        frame({E::Health, 0, 4, 0});
        frame({E::Hit, 1, 2});
        frame({E::Number, 1, 5, 1});
        assert(phase().phase == Phase::SecondArm && !phase().target_sheet);
        frame({E::Number, 1, 6, 20});
        assert(phase().target_sheet == other);
        frame({E::Number, 1, 2, 10});
        assert(phase().phase == Phase::Body && phase().target_sheet == cavern::body);
        assert(!phase().partial);
        frame({E::Health, 0, 4, 0});
        assert(phase().phase == Phase::Body);

        send({E::Remove, 2});
        assert(!phase().active);
        appear(2, cavern::body, true);
        assert(phase().phase == Phase::Unknown);
        frame({E::Number, 1, 2, 10});
        assert(phase().partial && phase().phase == Phase::Unknown);
        send({E::Remove, 2});
        appear(2, cavern::body, true);
        frame({E::Number, 1, 3, 30});
        auto before = phase();
        assert(before.phase == Phase::FirstOrb);
        meter.measurement_gap();
        assert(phase().partial && phase().phase == Phase::Unknown);
        meter.gap();
        assert(!phase().active);
        appear(2, cavern::body, true);
        appear(3, first, true);
        appear(4, second, true);
        appear(5, arm, false);
        send({E::Begin});
        send({E::Health, 0, 3, 0});
        send({E::Number, 1, 3, 20});
        send({E::End});
        assert(phase().phase == Phase::FirstArm && !phase().partial);
        frame({E::Number, 1, 5, 20});
        frame({E::Health, 0, 4, 0});
        assert(phase().phase == Phase::SecondArm && !phase().target_sheet && !phase().partial);
    }

    DungeonPhaseTracker tracker;
    tracker.appeared(1);
    tracker.observe(cavern::lightning, 2, false);
    tracker.observe(cavern::lightning, 3, true);
    tracker.complete_frame();
    assert(tracker.snapshot().partial); // Same sheet, different object.
    tracker.appeared(4);
    tracker.observe(cavern::fire, 5, false);
    tracker.observe(cavern::fire, 5, true);
    tracker.observe(cavern::left, 6, false);
    tracker.observe(cavern::right, 7, false);
    tracker.complete_frame();
    assert(tracker.snapshot().partial); // Cannot resolve two arms in the same window.
    tracker.appeared(8);
    tracker.observe(cavern::fire, 9, false);
    tracker.observe(cavern::fire, 9, true);
    tracker.observe(cavern::lightning, 10, true);
    tracker.complete_frame();
    assert(tracker.snapshot().partial); // Missing the first arm.
    std::cout << "MMDD_DUNGEON_PHASE_OK\n";
}

static void encounter_engine_test() {
    using P = DungeonPhase;
    E meter;
    std::uint64_t wire = 0;
    auto send = [&](E::Event e) { meter.enqueue(++wire, std::move(e)); };
    auto appear = [&](int id, std::int64_t sheet, bool boss=false, int previous=0) {
        E::Event e{E::Actor, id, -1, 100, previous, 3, "", 0, boss};
        e.sheet = sheet;
        send(e);
    };
    auto action = [&](int id, int skill, std::string name) {
        E::Event e{E::Action, id};
        e.name = std::move(name);
        e.skill = skill;
        send(e);
    };
    auto state = [&] {
        meter.pump(true);
        Snapshot view;
        meter.project(view);
        return view.dungeon_phase;
    };
    auto frame = [&](auto work) {
        send({E::Begin});
        work();
        send({E::End});
        return state();
    };
    auto zero = [&](int id) { send({E::Health, 0, id, 0}); };
    auto damage = [&](int id) { send({E::Number, 1, id, 10}); };
    auto remove = [&](int id) { send({E::Remove, id}); };

    for (bool right : {true,false}) {
        const auto cast = right ? cavern::right_cast : cavern::left_cast;
        const std::string prefix = right ? "SelfDestruct_Right" : "SelfDestruct_Left";
        appear(2, cavern::body, true);
        appear(3, cavern::fire, true);
        auto arm = frame([&] {
            zero(3);
            action(3, cast, prefix+"_Casting");
            action(2, 0, prefix+"_Fail");
        });
        assert(arm.arm_cast == ArmCast::None);
        assert(frame([&]{action(2,cast,prefix+"_Casting");}).arm_cast == ArmCast::Casting);
        arm = frame([&]{action(2,0,prefix+"_Fail");});
        assert(arm.arm_cast == ArmCast::Interrupted && arm.phase == P::FirstArm && !arm.target_sheet);
        assert(frame([&]{action(2,cast,prefix);}).arm_cast == ArmCast::Interrupted);
        frame([&]{action(2,cast,prefix+"_Casting");});
        assert(frame([&]{action(2,cast,prefix);}).arm_cast == ArmCast::Released);
        meter.context_gap(E::Action);
        assert(state().arm_cast == ArmCast::None && state().phase == P::FirstArm);
        remove(2);
        assert(!state().active);
    }

    appear(2,temple::body,true);
    appear(3,585600154);
    appear(4,811243357);
    assert(frame([&]{damage(4);}).phase == P::Crystal);
    assert(frame([&]{zero(4);damage(4);}).phase == P::Boss);
    appear(5,temple::room); // Not a transfer, cannot carry a room across a despawn.
    remove(2);
    assert(!state().active);
    appear(2,temple::body,true);
    for (unsigned cycle=1;cycle<=3;++cycle) {
        auto room = frame([&]{
            appear(5,temple::room,false,3);
            remove(2);
        });
        assert(room.encounter == Encounter::Temple && room.phase == P::Room && room.rooms == cycle);
        meter.reset();
        assert(state().rooms == cycle && state().phase == P::Room);
        auto back = frame([&]{
            appear(3,585600154,false,5);
            appear(2,temple::body,true);
        });
        assert(back.phase == P::Boss && back.rooms == cycle);
    }
    frame([&]{appear(5,temple::room,false,3);remove(2);});
    frame([&]{appear(3,585600154,false,5);appear(8,temple::body,true);});
    assert(!state().rooms); // Different boss object.
    remove(8);
    assert(!state().active);

    appear(2,altar::body,true);
    appear(9,929867499); // Same display name, unrelated object.
    assert(frame([&]{action(9,altar::purgatory,"Purgatory_Casting");zero(9);}).phase==P::Boss);
    assert(frame([&]{action(2,altar::purgatory,"Purgatory_Casting");}).phase==P::Purgatory);
    auto altars = frame([&]{
        for (int i:{3,4,5,5}) appear(i,altar::shrine);
        damage(2);
        damage(5);
        zero(5);
        zero(5);
        zero(9);
        remove(5);
    });
    assert(altars.total==3 && altars.completed==1 && altars.phase==P::Altars);
    meter.reset();
    assert(state().completed==1);
    assert(frame([&]{action(2,altar::purgatory,"Purgatory_Channeling");zero(3);}).completed==2);
    auto wait = frame([&]{zero(4);send({E::Hit,1,2});});
    assert(wait.completed==3 && wait.phase==P::WaitingBoss);
    assert(frame([&]{damage(2);}).phase==P::Boss);
    for (int i=0;i<2;++i) {
        assert(frame([&]{action(2,altar::collapse,"Flight_Collapse_Casting");}).phase==P::Collapse);
        assert(frame([&]{action(2,altar::collapse,"Flight_Collapse");}).phase==P::Boss);
    }
    altars=frame([&]{action(2,altar::purgatory,"Purgatory_Casting");appear(6,altar::shrine);});
    assert(altars.completed==0 && altars.total==1);
    frame([&]{remove(6);});
    assert(state().partial && !state().completed); // Disappearance is not a zero sample.
    remove(2);
    assert(!state().active);
    appear(2,altar::body,true);
    assert(frame([&]{appear(6,altar::shrine);zero(6);}).completed==1);
    // A different generation with the same channel object must not count twice.
    frame([&]{remove(6);});
    assert(frame([&]{appear(6,altar::shrine);zero(6);}).partial);
    meter.gap();
    assert(!state().active);
    std::cout << "MMDD_ENCOUNTER_ENGINE_OK\n";
}

static void boss_context_test() {
    E meter;
    std::uint64_t wire=0;
    auto send=[&](E::Event e) { meter.enqueue(++wire,e); };
    auto snapshot=[&] { meter.pump(true); Snapshot s; meter.project(s); return s; };
    assert(!snapshot().boss_battle_in_progress.has_value());
    send({E::HealthMax,0,2,9999}); // Unknown target. Never cache across a spawn.
    E::Event boss{E::Actor,2,-1,-1,0,3,"boss",0,true};
    boss.max_hp=500;
    send(boss);
    send({E::BossBattle,0,0,1});send({E::BossBattle,0,0,1});
    send({E::HealthMax,0,3,700});
    auto s=snapshot();
    assert(s.focus_hp.maximum==500 && s.boss_battle_in_progress==true && !s.boss_battle_transitions);
    send({E::HealthMax,0,2,800});send({E::BossBattle,0,0,0});
    s=snapshot();
    assert(s.focus_hp.maximum==800 && s.focus_hp.current==-1 && s.boss_health_unknown);
    assert(s.boss_battle_in_progress==false && s.boss_battle_transitions==1);
    assert(!s.boss_health_signals && !s.boss_hits && !s.boss_credited_loss && s.effective.empty());
    for (auto invalid : std::array<std::int64_t,3>{-1,0,INT64_MAX}) {
        send({E::HealthMax,0,2,600});send({E::HealthMax,0,2,invalid});
        assert(snapshot().focus_hp.maximum==-1);
    }
    send({E::BossBattle,0,0,1});send({E::HealthMax,0,2,1000});
    meter.context_gap(E::BossBattle);meter.context_gap(E::HealthMax);
    s=snapshot();
    assert(!s.boss_battle_in_progress && s.focus_hp.maximum==-1);
    send({E::BossBattle,0,0,0});send({E::HealthMax,0,2,1000});
    s=snapshot();
    assert(s.boss_battle_in_progress==false && s.boss_battle_transitions==1 && s.focus_hp.maximum==1000);
    meter.reset();s=snapshot();
    assert(s.boss_battle_in_progress==false && !s.boss_battle_transitions);
    send({E::Remove,2});send({E::HealthMax,0,2,888});
    send({E::Begin});boss.max_hp=-1;send(boss);send({E::End});
    assert(snapshot().focus_hp.maximum==-1);
    send({E::HealthMax,0,2,300});
    assert(snapshot().focus_hp.maximum==300);
    meter.enqueue(wire-1,{E::BossBattle,0,0,1});
    s=snapshot();assert(!s.boss_battle_in_progress && s.focus_hp.maximum==300);
    meter.gap();assert(!snapshot().focus_hp.present);
}

static void health_updates_test() {
    E meter;
    std::uint64_t wire=0;
    auto send=[&](E::Event e) {meter.enqueue(++wire,e);};
    auto snapshot=[&] { meter.pump(true); Snapshot s; meter.project(s); return s; };
    auto health=[&](int object, std::int64_t value, std::uint32_t topic=170212) {
        E::Event e{E::Health,0,object,value}; e.health_topic=topic; send(e);
    };
    send({E::Character,1,99,100,7,1,"player"});
    E::Event boss{E::Actor,2,-1,-1,0,3,"target",0,true};
    boss.max_hp=500;boss.sheet=90;
    send(boss);
    auto s=snapshot();
    assert(s.boss_health_unknown && !s.focus_hp.opaque && s.focus_hp.maximum==500);
    for(unsigned id=170213;id<=170217;++id) {
        send({E::Begin});send({E::Number,1,2,20});send({E::Hit,1,2});
        health(2,100-(id-170213)*10,id); // numeric-looking input is still opaque
        send({E::End});
    }
    s=snapshot();
    assert(s.boss_hits==5 && s.boss_observed==100 && s.effective.empty());
    assert(s.boss_health_signals==5 && !s.boss_health_readable && s.focus_hp.updates==5);
    assert(s.focus_hp.current==-1 && s.focus_hp.opaque && s.boss_health_unknown && !s.boss_credited_hits);
    send({E::Begin});health(2,200);send({E::End});
    s=snapshot();
    assert(s.focus_hp.current==200 && !s.focus_hp.opaque && !s.boss_health_unknown);
    assert(!s.boss_credited_loss && s.boss_health_readable==1);
    send({E::Begin});send({E::Hit,1,2});health(2,180);send({E::End});
    assert(snapshot().boss_credited_loss==20);
    send({E::Begin});send({E::HealthMax,0,2,300});send({E::BossBattle,0,0,0});send({E::End});
    s=snapshot();
    assert(s.focus_hp.maximum==300 && s.focus_hp.current==180 && s.boss_credited_loss==20);
    // Never bridge an unknown transition, including a mixed update frame.
    send({E::Begin});send({E::Hit,1,2});health(2,150);health(2,-1,170217);send({E::End});
    send({E::Begin});send({E::Hit,1,2});health(2,80);send({E::End});
    assert(snapshot().boss_credited_loss==20);
    send({E::Begin});send({E::HealthMax,0,2,300});send({E::BossBattle,0,0,0});send({E::End});
    s=snapshot();
    assert(s.focus_hp.maximum==300 && s.focus_hp.current==80 && s.boss_credited_loss==20);
    send({E::Begin});send({E::Hit,1,2});health(2,70);send({E::End});
    assert(snapshot().boss_credited_loss==30);
    // A second boss-flagged object must not inherit the first object's health.
    boss.id=3;boss.sheet=95;send(boss);
    send({E::Begin});send({E::Hit,1,3});health(3,-1,170214);send({E::End});
    s=snapshot();
    assert(s.focus_hp.sheet==95 && s.boss_health_unknown);
    assert(!s.focus_hp.credited_hits && s.boss_credited_loss==30);
    send({E::Begin});send({E::Hit,1,2});health(2,60);send({E::End});
    s=snapshot();
    assert(s.focus_hp.sheet==90 && !s.boss_health_unknown && s.focus_hp.credited_loss==40);
    send({E::Remove,2});s=snapshot();assert(!s.focus_hp.present && !s.boss_health_unknown);
    meter.reset();s=snapshot();assert(!s.boss_health_signals && !s.boss_credited_hits);
    send({E::Begin});send({E::Hit,1,3});health(3,-1,170215);send({E::End});
    assert(snapshot().focus_hp.updates==1);
    meter.reset();
    send({E::Begin});send({E::Hit,1,3});send({E::End});
    s=snapshot();assert(!s.focus_hp.opaque && !s.focus_hp.updates);
    health(3,-1,170216);health(3,120);
    s=snapshot();assert(s.focus_hp.current==120 && !s.focus_hp.opaque);
    send({E::Begin});send({E::Hit,1,3});health(3,100);send({E::End});
    assert(!snapshot().boss_credited_hits); // no unframed baseline
    send({E::Begin});health(3,INT64_MAX);send({E::End});
    assert(snapshot().focus_hp.opaque && snapshot().boss_health_unknown);
    meter.measurement_gap();s=snapshot();assert(!s.focus_hp.opaque && s.boss_health_unknown);
    meter.gap();assert(!snapshot().focus_hp.present);
    std::cout<<"MMDD_HEALTH_VARIANTS_OK\n";
}
int main() {
    dungeon_phase_test();
    encounter_engine_test();
    boss_context_test();
    health_updates_test();
    personal_test();
    TypedMeter t;
    SourceScope s{1,1,1,false,2};
    std::uint64_t wire=0;
    auto emit=[&](E::Event e) {
        e.time=(++wire)*1'000'000;
        t.observe(s,wire,e);
    };
    auto seed=[&](){
        emit({E::Character,1,501,100,10,1,"one"});
        emit({E::Character,2,502,100,10,1,"two"});
        emit({E::Actor,3,0,1000,0,3,"target"});
        emit({E::Actor,4,1,50,0,4,"pet"});
    };
    auto hit=[&](int from,int to,std::int64_t hp) {
        emit({E::Begin});emit({E::Hit,from,to});
        emit({E::Health,0,to,hp});emit({E::End});
    };
    auto view=[&](CombatView page=CombatView::effective) {
        t.finish_batch(true);return ranking(t.display(),page);
    };
    seed();
    emit({E::Begin});
    t.observe(s,wire+3,{E::End}); // Cross-topic arrival over two pump boundaries.
    t.finish_batch();
    emit({E::Hit,4,3}); emit({E::Health,0,3,975}); ++wire;
    t.finish_batch();
    hit(1,3,925);hit(3,1,83);
    auto v=view();
    assert(v.total==75 && v.rows.size()==1 && v.rows[0].actor==1);
    assert(v.rows[0].pet_name=="pet" && v.rows[0].pet_damage==25 && v.rows[0].name=="one");
    assert(view(CombatView::enemy).total==17);
    emit({E::Begin});emit({E::Hit,3,1});emit({E::End});
    assert(view().unassigned==0 && view(CombatView::enemy).unassigned==1);
    emit({E::Rename,1,0,0,0,0,"updated"});
    assert(view().rows[0].name=="updated");
    t.reset();
    assert(view().total==0 && view(CombatView::enemy).total==0);
    emit({E::Begin});
    emit({E::Number,1,3,110,10});emit({E::Hit,1,3});emit({E::Hit,2,3});
    emit({E::Health,0,3,865});emit({E::Health,0,3,765});emit({E::End});
    v=view();
    assert(v.total==160 && v.rows[0].damage==100 && v.rows[1].damage==60);
    emit({E::Begin});emit({E::Hit,1,3});emit({E::Hit,2,3});
    emit({E::Health,0,3,740});emit({E::Health,0,3,725});emit({E::End});
    assert(view().total==160 && view().unassigned==1);
    emit({E::Actor,5,2,50,4,4,"new"});
    hit(4,3,720);hit(5,3,715);
    assert(view().total==165 && view().rows[1].pet_damage==5);
    emit({E::Begin});emit({E::Number,1,3,5000});emit({E::Hit,1,3});
    emit({E::Health,0,3,0});emit({E::Remove,3});emit({E::End});
    assert(view().total==880);
    hit(1,3,0);
    assert(view().total==880);
    ++s.connection;hit(1,3,300);
    assert(view().total==880);
    seed();hit(2,3,990);assert(view().total==10);
    t.mark_incomplete();hit(1,3,800);assert(view().total==10 && view().incomplete);
    seed();emit({E::Begin});emit({E::Hit,1,3});t.reset();
    emit({E::Health,0,3,500});emit({E::End});hit(1,3,490);
    assert(view().total==10);
    emit({E::Clear});hit(1,3,480);assert(view().total==10);
    // A full party with pet ownership and partially observable boss damage.
    t.reset();
    ++s.connection;
    emit({E::Actor,30,-1,-1,0,3,"boss",0,true});
    for(int i=1;i<=8;++i) {
        emit({E::Character,i,100+i,200,11,1,"player"+std::to_string(i)});
        emit({E::Actor,i+10,i,10,0,4,"pet"+std::to_string(i)});
    }
    emit({E::Begin});
    for(int i=1;i<=8;++i) {
        emit({E::Hit,i,30});
        emit({E::Hit,i+10,30});
    }
    emit({E::Hit,3,30});
    emit({E::Number,1,30,110,10});
    emit({E::Number,11,30,7});
    emit({E::Number,3,30,0});
    emit({E::Hit,30,1});
    emit({E::Number,30,1,50});
    emit({E::Health,0,1,150});
    assert(view(CombatView::boss).rows.empty()); // not yet a closed frame
    emit({E::End});
    auto boss=[&](){return view(CombatView::boss);};
    auto b=boss();
    assert(b.rows.size()==8 && b.boss_hits==17 && b.boss_numbers==3 && b.boss_observed==117);
    assert(b.total==117 && !b.timed && !b.boss_gap && b.boss_health_unknown);
    assert(b.rows[0].actor==3 && b.rows[0].hits==3 && b.rows[0].numbers==1 && !b.rows[0].damage);
    assert(b.rows[1].actor==1 && b.rows[1].damage==117 && b.rows[1].numbers==2);
    assert(b.rows[1].pet_hits==1 && b.rows[1].pet_damage==7 && b.rows[1].pet_numbers==1);
    assert(b.rows[1].pet_name=="pet1" && b.rows[1].name=="player1");
    assert(b.rows[2].actor==2 && !b.rows[2].numbers); // missing, distinct from zero
    assert(view().total==0 && view().unassigned==0 && view(CombatView::enemy).total==50);
    emit({E::Actor,31,-1,200,0,3,"ordinary"});
    hit(1,31,120);
    assert(view().total==80 && view().boss_health_unknown && boss().total==117);
    emit({E::Rename,3,0,0,0,0,"renamed"});
    assert(boss().rows[0].name=="renamed");
    t.reset();
    assert(boss().rows.empty());
    emit({E::Begin});emit({E::Hit,11,30});emit({E::End});
    b=boss();
    assert(b.connection==s.connection && b.rows.size()==1 && b.rows[0].actor==1);
    assert(b.boss_hits==1 && !b.boss_numbers && b.boss_health_unknown);
    emit({E::Begin});emit({E::Hit,1,30});t.reset();
    emit({E::Number,1,30,50});emit({E::End});
    assert(boss().rows.empty());
    emit({E::Begin});emit({E::Hit,1,30});emit({E::End});
    assert(boss().boss_hits==1);
    emit({E::Remove,1});
    emit({E::Begin});emit({E::Hit,11,30});emit({E::End});
    assert(boss().boss_hits==1 && boss().boss_gap);
    emit({E::Character,1,601,100,11,1,"new"});
    emit({E::Begin});emit({E::Hit,1,30});emit({E::Remove,30});emit({E::End});
    assert(boss().boss_hits==2 && boss().rows.size()==2);
    emit({E::Begin});emit({E::Hit,1,30});emit({E::End});
    assert(boss().boss_hits==2);
    t.reset();
    emit({E::Actor,30,-1,100,0,3,"boss",0,true});
    hit(1,30,55);
    assert(!boss().boss_health_unknown && boss().boss_hits==1 && view().total==45);
    t.mark_incomplete();
    hit(1,30,5);
    assert(boss().boss_hits==1 && boss().boss_gap && view().total==45);
    ++s.connection;
    emit({E::Actor,30,-1,-1,0,3,"boss",0,true});
    emit({E::Begin});emit({E::Hit,1,30});emit({E::End});
    assert(boss().connection!=s.connection); // no cross-scope ownership
    emit({E::Character,1,501,100,10,1,"one"});
    emit({E::Begin});emit({E::Hit,1,30});emit({E::End});
    assert(boss().connection==s.connection && boss().boss_hits==1);
    // A cleanup of disappeared objects does not resend player/pet spawns.
    emit({E::Actor,11,1,100,0,4,"pet"});
    emit({E::Clear});
    emit({E::Actor,31,-1,-1,0,3,"ordinary"});
    emit({E::Actor,32,-1,1,0,6,"gimmick"});
    emit({E::Begin});
    emit({E::Hit,11,30});emit({E::Hit,1,31});emit({E::Hit,32,30});emit({E::End});
    b=boss();
    assert(b.boss_hits==2 && b.rows[0].pet_hits==1 && t.display().auto_view==CombatView::effective);
    emit({E::Actor,11,-1,100,0,6,"gimmick"});
    emit({E::Begin});emit({E::Hit,11,30});emit({E::End});
    assert(boss().boss_hits==2);
    emit({E::Actor,33,-1,200,0,3,"mob"});
    hit(1,33,180);
    assert(view().total==20 && t.display().auto_view==CombatView::effective);
    // Sentinel and first resynchronization sample cannot bound a loss.
    emit({E::Actor,12,1,INT64_MAX,0,4,"pet"});
    hit(33,12,300);hit(33,12,INT64_MAX);hit(33,12,120);hit(33,12,100);
    assert(view(CombatView::enemy).total==20 && view().total==20);
    emit({E::Actor,40,-1,500,0,3,"known boss",0,true});
    emit({E::Begin});emit({E::Hit,1,40});emit({E::End});
    t.finish_batch(true);
    assert(t.display().auto_view==CombatView::effective && boss().boss_hits==3);
    // A later raw number cannot beat the verified loss in the very same frame.
    emit({E::Begin}); emit({E::Hit,1,40}); emit({E::Health,0,40,475});
    emit({E::Number,1,40,30}); emit({E::End});
    assert(view().total==45 && t.display().auto_view==CombatView::effective);
    assert(boss().boss_observed==30);
    t.capture_interrupted();
    t.damage(s,300,5'000'000'000ULL,20,10,0,true);
    assert(t.display().auto_view==CombatView::unknown);
    // An older capture's delayed frame closes after the new raw score.
    // The two capture clocks cannot be compared.
    t.reset();
    emit({E::Character,1,501,100,11,1,"one"});
    emit({E::Actor,2,-1,500,0,3,"enemy"});
    hit(1,2,450);
    auto next=s;
    ++next.session;
    t.damage(next,1,1,70,5,0,true);
    t.finish_batch(true);
    assert(t.scope()==next && t.display().total==5);
    // The first post-loss HP is a baseline, never damage. A queued removal
    // survives the fence even if the measuring topic arrived first.
    t.reset(); ++s.connection;
    seed(); hit(1,3,960);
    assert(view().total==40);
    emit({E::Begin});emit({E::Hit,1,3});emit({E::Remove,2});
    assert(t.accept(170212,1,1,1));
    assert(t.accept(170212,1,3,3,s,wire+1));
    emit({E::Health,0,3,760}); emit({E::End});
    hit(1,3,700);
    assert(view().total==40);
    hit(1,3,660); hit(2,3,620);
    assert(view().total==80 && view().rows.size()==1);
    t.reset();
    hit(4,3,600);
    assert(view().total==20 && view().rows[0].pet_damage==20);
    // A missing end marker cannot erase the whole roster either.
    emit({E::Begin}); emit({E::Hit,1,3});
    hit(1,3,500); hit(1,3,470);
    assert(view().total==50 && view().effective_gap);
    t.observe(s,wire-1,{E::Health,0,3,9999});
    hit(1,3,440); hit(1,3,410);
    assert(view().total==80);
    // One player has floaters; another has only hits. Neither the boss
    // counter nor incoming damage can take over a working damage page.
    ++s.connection; t.reset(); seed();
    t.appearance(s,++wire,1,501,10,"one");
    t.appearance(s,++wire,2,502,10,"two");
    emit({E::Actor,30,-1,-1,0,3,"boss",0,true});
    hit(1,3,950);
    auto known_at=(wire-2)*1'000'000ULL;
    auto raw=[&](std::uint64_t tm,int from,int to){
        t.damage(s,++wire,tm,from,50,0,true,to);
    };
    raw(known_at+2'000'000'000ULL,1,30);
    assert(view().total==50 && t.display().auto_view==CombatView::effective);
    raw(known_at+2'100'000'000ULL,30,1);
    raw(known_at+2'200'000'000ULL,444,30);
    assert(t.display().auto_view==CombatView::effective);
    wire+=2500;
    emit({E::Begin});emit({E::Hit,2,30});emit({E::End});
    assert(view().total==50 && t.display().auto_view==CombatView::effective);
    assert(boss().boss_hits==1 && !boss().boss_numbers);
    raw(wire*1'000'000ULL,1,30);
    for(int i=0;i<10;i++){
        emit({E::Begin}); emit({E::Hit,2,30}); emit({E::End});
        assert(view(CombatView::output).total==100 && t.display().auto_view==CombatView::output);
    }
    raw(wire*1'000'000ULL,30,1);
    assert(view(CombatView::incoming).total==100 && t.display().auto_view==CombatView::output);
    assert(boss().boss_hits==11 && !boss().boss_numbers && view().total==50);
    hit(2,3,900);
    assert(view().total==100 && t.display().auto_view==CombatView::effective);
    t.reset();
    emit({E::Begin}); emit({E::Hit,2,30}); emit({E::End});
    assert(boss().boss_hits==1 && t.display().auto_view==CombatView::effective);
    raw(wire*1'000'000ULL,2,30);
    assert(view(CombatView::output).total==50 && t.display().auto_view==CombatView::output);
    std::cout<<"MMDD_EFFECTIVE_METER_OK\n";
}
