#include "modules/meter/typed_meter.hpp"
#include "modules/meter/meter_status.hpp"
#include <iostream>
#include <stdexcept>

using namespace combat::meter;
namespace {
void check(bool value, const char* reason) {
    if (!value) { throw std::runtime_error(reason); }
}
const SourceScope source{7301, 4201, 71, false, 2};

void totals() {
    TypedMeter meter;
    auto add = [&](std::uint64_t seq, std::uint64_t raw, std::uint64_t sec,
                   std::int64_t actor, std::int64_t amount, std::int64_t shield) {
        check(meter.accept(21236, 7, seq, seq), "accepted contiguous topic sequence");
        meter.damage(source, raw, sec * 1'000'000'000, actor, amount, shield);
    };
    add(1, 10, 1, 101, 100, 20);
    add(2, 12, 2, 202, 300, 40);
    add(3, 19, 3, 101, 0, 50);
    add(4, 23, 4, 202, -1, 10);
    add(5, 24, 5, 101, 50, -1);
    add(6, 30, 6, 303, 0, 0);
    const auto state = meter.snapshot();
    check(state.total == 450 && state.shield == 120 && state.excluded == 2, "separate totals/sentinels");
    check(state.rows.size() == 2 && state.rows[0].actor == 202 && state.rows[0].hits == 2, "ranking/hits");
    check(state.seconds == 4 && state.rows[0].dps == 75 && state.rows[1].dps == 37.5, "event denominator");
    check(!state.incomplete && state.gaps == 0, "unrelated raw sequence jumps are valid");
    meter.reset();
    check(!meter.accept(21236, 7, 6, 6) && meter.snapshot().total == 0, "reset retains delivery cursor");
    check(meter.accept(21236, 7, 8, 8), "forward gap continues collecting");
    meter.damage(source, 40, 7'000'000'000, 101, 10, 0);
    check(meter.snapshot().total == 10 && meter.snapshot().incomplete, "gap is visible");
}

void contexts_and_names() {
    TypedMeter meter;
    meter.appearance(source, 1, 101, 501, 3, "Synthetic");
    check(meter.accept(21236, 7, 1, 1), "first owner");
    meter.damage(source, 2, 1'000'000'000, 101, 10, 0);
    check(meter.snapshot().rows[0].name == "Synthetic", "typed observed name in offline source");
    meter.removed(source, 3, 101);
    check(meter.snapshot().rows[0].name.empty() && meter.snapshot().total == 10,
          "immediate removal clears an already named row, retaining numbers");
    auto other = source;
    other.session++;
    check(meter.accept(21236, 7, 2, 2), "interleaved scope delivery");
    meter.damage(other, 3, 2'000'000'000, 101, 900, 0);
    check(meter.scope() == other, "follow a new session without merging");
    check(meter.snapshot().total == 900 && meter.snapshot().rows[0].name.empty(), "scope name isolation");
    meter.appearance(source, 4, 102, 502, 3, "Second");
    check(meter.accept(21236, 7, 3, 3), "next delivery");
    meter.damage(source, 5, 3'000'000'000, 102, 20, 0);
    check(meter.snapshot().total == 30, "new appearance preserves other actors");
    meter.appearance(source, 6, 101, 999, 4, "Reused");
    check(meter.accept(21236, 7, 4, 4), "reused actor delivery");
    meter.damage(source, 7, 4'000'000'000, 101, 5, 0);
    auto state = meter.snapshot();
    check(state.total == 35, "identity uncertainty never erases numerical history");
    for (const auto& row : state.rows) {
        if (row.actor == 101) { check(row.name.empty(), "reused actor history not renamed"); }
    }
    check(meter.accept(21236, 8, 1, 1), "replacement owner accepted as new slice");
    meter.damage(source, 8, 5'000'000'000, 101, 7, 0);
    check(meter.snapshot().total == 7 && meter.snapshot().incomplete, "new owner cannot claim continuous clean score");
}

void history_and_status() {
    TypedMeter meter;
    meter.appearance(source, 20, 101, 501, 3, "Future");
    meter.accept(21236, 7, 1, 1);
    meter.damage(source, 10, 1'000'000'000, 101, 10, 0);
    meter.accept(21236, 7, 2, 2);
    meter.damage(source, 21, 1'100'000'000, 101, 20, 0);
    check(meter.snapshot().rows[0].name.empty() && meter.snapshot().total == 30,
          "future metadata cannot rename earlier anonymous history");
    for (std::uint64_t i = 1; i <= 1100; ++i) {
        const auto actor = static_cast<std::int64_t>(i + 1000);
        meter.appearance(source, 100 + 3*i, actor, actor, 3, "X");
        meter.damage(source, 101 + 3*i, i * 11'000'000'000ULL, actor, 1, 0);
        meter.removed(source, 102 + 3*i, actor);
        check(meter.snapshot().rows.size() <= 2, "automatic slice bounds numeric rows");
    }
    MeterStatus status;
    status.fail();
    status.closed();
    check(status.failed() && status.result() == 1, "window close retains pump failure");
    MeterStatus normal;
    normal.closed();
    check(normal.result() == 0 && !normal.failed(), "normal close stays distinct");
}

void continuous_names() {
    TypedMeter m;
    auto hit = [&](int seq, int actor) {
        m.damage(source, seq, 12'000'000'000ULL * seq, actor, 100, 5, true);
    };
    hit(1, 101);
    m.appearance(source, 2, 101, 999, 1, "Late");
    hit(3, 101);
    auto s = m.snapshot();
    check(s.total == 200 && s.shield == 10 && s.seconds == 24 && s.segment == 1, "continuous timing");
    check(s.rows.front().name.empty() && s.rows.front().current_display == "Late", "late name marked current");
    m.reset();
    check(!m.snapshot().total && !m.snapshot().shield && !m.snapshot().timed, "clear totals");
    hit(4,101);
    check(m.snapshot().rows.front().name == "Late", "known identity survives reset");
    m.rename(source, 5, 102, "Display");
    hit(6,102);
    s = m.snapshot();
    check(s.rows.front().name == "Late" && s.rows.back().current_display == "Display", "independent name and stale label");
    m.removed(source,7,102);
    m.rename(source,5,102,"Stale");
    m.appearance(source,8,102,888,1,"Reused");
    hit(9,102);
    s = m.snapshot();
    check(s.total == 300 && s.rows.front().current_display.empty() && s.rows.front().name.empty()
        && s.rows.back().name == "Late", "retired identity does not rename totals or erase others");
    m.clear_objects(source,10);
    m.appearance(source,9,103,111,1,"Old");
    m.appearance(source,11,104,222,1,"New");
    hit(12,104);
    s = m.snapshot();
    check(s.total == 400 && s.rows.back().name == "New" && !s.incomplete, "scene refresh keeps totals");
    m.reset();
    hit(13,103);
    check(m.snapshot().rows.front().name.empty(), "no stale appearance after clear");
}

void live_map_change() {
    TypedMeter m;
    auto other = source;
    other.connection++;
    auto hit = [&](auto s, int n, int amount = 10, int shield = 0) {
        check(m.damage(s, n, n*1'000'000'000ULL, 101, amount, shield, true), "map hit");
    };
    hit(source, 1);
    m.appearance(source, 2, 101, 55, 3, "Late");
    auto row = m.snapshot().rows.front();
    check(row.name.empty() && row.current_display == "Late", "late current display without another hit");
    m.appearance(other, 3, 101, 55, 3, "New");
    hit(other, 4, 0);
    check(m.scope() == source, "metadata or empty hit cannot steal focus");
    hit(other, 5, 0, 8);
    check(m.scope() == other && m.snapshot().total == 0 && m.snapshot().shield == 8 &&
        m.snapshot().rows.front().name == "New", "new connection follows shield without merging");
    hit(source, 3);
    check(m.scope() == other, "old event cannot steal focus");
    hit(other, 6);
    check(m.scope() == other && m.snapshot().total == 10, "stay with newest scored connection");
    m.removed(other, 7, 101);
    check(m.snapshot().rows.front().name.empty(), "hidden on removal");
    m.appearance(other, 8, 101, 55, 3, "Same");
    check(m.snapshot().rows.front().name == "Same" && m.snapshot().total == 10, "same identity rejoined");
    m.clear_objects(other, 9);
    m.appearance(other, 10, 101, 55, 3, "Return");
    hit(other,11);
    check(m.snapshot().rows.front().name == "Return" && m.snapshot().total == 20, "scene rejoined");
    m.removed(other, 12, 101);
    m.appearance(other, 13, 101, 55, 4, "Other realm");
    hit(other,14);
    m.appearance(other, 15, 101, 55, 3, "Original");
    row = m.snapshot().rows.front();
    check(row.name.empty() && row.current_display.empty() && m.snapshot().total == 30, "mixed identity stays anonymous");
    m.reset();
    hit(other, 16);
    check(m.snapshot().rows.front().name == "Original" && m.snapshot().total == 10, "reset starts fresh");
    m.mark_incomplete();
    check(m.snapshot().rows.front().name.empty() && m.snapshot().incomplete, "loss still hides labels");
}

void recovery_and_pet_view() {
    TypedMeter m;
    auto hit = [&](int n, int id, int amount, int shield = 0) {
        check(m.damage(source, n, n * 1'000'000'000ULL, id, amount, shield, true), "live score");
    };
    m.accept(20056, 5, 1, 1);
    m.appearance(source, 1, 10, 555, 6, "Initial");
    hit(2, 10, 12);
    check(m.accept(20056, 5, 3, 3), "metadata gap delivered");
    m.appearance(source, 1, 10, 555, 6, "Stale");
    check(m.snapshot().metadata_gap && m.snapshot().rows.front().name.empty(), "watermark");
    m.appearance(source, 3, 10, 555, 6, "Back");
    check(m.snapshot().rows.front().name == "Back", "recover fresh identity while warning remains");
    m.reset();
    hit(4, 10, 30, 2);
    hit(5, 20, 70, 3);
    hit(6, 30, 80);
    auto raw = m.snapshot();
    check(!raw.incomplete && raw.gaps == 0 && raw.rows.back().name == "Back", "reset and recovery");
    check(!m.group_pet(raw.view_revision, 10, 10) && !m.group_pet(raw.view_revision, 40, 10),
          "no self or phantom attribution");
    check(m.group_pet(raw.view_revision, 20, 10), "explicit mapping only");
    auto s = m.display();
    auto row = s.rows.front();
    check(row.actor == 10 && row.damage == 100 && row.pet_damage == 70 && row.shield == 5 &&
        row.pet_shield == 3 && row.dps == 50 && row.hits == 2 && row.includes_pet &&
        s.rows.size() == 2 && s.total == 180 && row.share > 55 && row.share < 56 &&
        m.snapshot().rows.size() == 3, "reorder once; raw and denominator unchanged");
    check(!m.group_pet(raw.view_revision, 0, 10) && !m.group_pet(s.view_revision, 10, 30) &&
        !m.group_pet(s.view_revision, 30, 20), "stale popup / nesting");
    hit(7, 20, 10);
    check(m.display().rows.front().damage == 110, "updates without double counting");
    check(m.group_pet(s.view_revision, 0, 10) && m.display().rows.size() == 3, "undo");
    auto pair = [&] { check(m.group_pet(m.snapshot().view_revision, 20, 10), "pair again"); };
    pair();
    m.capture_interrupted();
    check(m.display().rows.size() == 3 && m.display().incomplete, "capture boundary");
    check(m.display().rows.back().name.empty() && m.display().rows.back().previously_seen == "Back",
          "old hint never proves name");
    m.appearance(source, 8, 10, 555, 6, "Back");
    pair();
    m.accept(21236, 7, 2, 2);
    check(m.display().damage_gap && m.display().rows.size() == 3 &&
        m.snapshot().rows.back().name == "Back", "damage loss separate from metadata");
    pair();
    const auto version = m.display().view_revision;
    m.removed(source, 8, 20);
    check(m.display().rows.size() == 3 && !m.group_pet(version, 20, 10), "retire pairing");
    m.reset();
    hit(9, 10, 3);
    hit(10, 20, 2);
    pair();
    auto other = source;
    other.connection++;
    m.damage(other, 1, 12'000'000'000ULL, 20, 7, 0, true);
    hit(13, 10, 1);
    check(m.scope()==source && m.display().rows.size() == 2, "return on combat with old grouping invalidated");
    pair();
    m.clear_objects(source, 13);
    check(m.display().rows.size() == 2, "scene invalidates");
}

void automatic_pet_credit() {
    TypedMeter m;
    auto hit = [&](int wire, int actor, int damage, int shield=0) {
        check(m.damage(source, wire, wire*1'000'000'000ULL,actor,damage,shield,true), "pet hit");
    };
    hit(1,100,10);
    hit(2,200,1);
    hit(4,200,100,80);
    check(m.display().rows.size()==2, "no magnitude heuristic");
    m.summoned(source,3,5001,9001,200,100);
    auto v=m.display();
    check(v.rows.size()==2 && v.rows[0].actor==100 && v.rows[0].damage==110 &&
          v.rows[0].pet_damage==100 && v.rows[0].pet_shield==80 && v.rows[1].damage==1 &&
          v.total==111 && v.shield==80 && v.rows[0].hits==2 && v.rows[1].hits==1,
          "late add orders by Source and doesn't claim previous damage");
    hit(6,200,15);
    m.dismissed(source,5,5001);
    check(m.display().rows[0].damage==110 && m.display().rows[1].damage==16,
          "remove by dictionary key before already delivered hit");
    m.summoned(source,7,6001,9001,200,300);
    hit(8,200,120);
    v=m.display();
    check(v.rows.size()==3 && v.rows.front().actor==300 && v.rows.front().pet_damage==120 &&
          v.rows.front().hits==1 && v.total==246 && m.snapshot().rows.size()==2,
          "new owner receives only new hits even when absent from raw ranking");
    m.reset();
    hit(9,200,40);
    check(m.display().rows[0].actor==300 && m.display().total==40,"reset retains active ownership");
    check(m.group_pet(m.display().view_revision,0,300) && m.display().rows[0].actor==200,
          "undo automatic view");
    m.reset();
    m.removed(source,10,300);
    hit(11,200,3);
    check(m.display().rows[0].actor==200,"owner disappeared");
    m.summoned(source,12,8001,80,200,101);
    m.clear_objects(source,13);
    hit(14,200,5);
    check(!m.display().rows[0].includes_pet,"clear invalidates");
    m.summoned(source,15,8001,80,200,101);
    m.mark_incomplete();
    hit(16,200,9);
    check(m.display().rows.size()==1 && m.display().total==17,"gap drops active association");
    auto other=source;
    other.connection++;
    m.summoned(other,17,8001,80,200,101);
    hit(18,200,4);
    check(m.display().rows.size()==1 && m.display().rows[0].actor==200,"never cross connections");
    m.summoned(source,19,8001,80,200,200);
    hit(20,200,15);
    check(!m.display().rows[0].includes_pet && m.display().total==36,"no self credit");
    m.reset();
    m.summoned(source,21,5001,80,200,100);
    for(int i=22;i<=650;++i) hit(i,200,1);
    check(m.display().rows[0].actor==100 && m.display().rows[0].damage==629,"bounded rolling history");
    m.dismissed(source,23,5001);
    check(m.display().incomplete && m.display().rows[0].actor==200 && m.display().total==629,
          "outside reorder window keeps original scores");
}

void observed_pet_name() {
    TypedMeter m;
    auto other = source;
    ++other.connection;
    m.pet_name(other,1,99,"Other connection");
    m.pet_name(source,1,77,"Dictionary key");
    m.summoned(source,2,77,99,30,10);
    m.damage(source,3,1,30,500,10,true);
    check(m.display().rows[0].pet_name.empty(),"no name from other scope/key");
    m.rename(source,4,30,"Field");
    check(m.display().rows[0].pet_name=="Field","object display fallback");
    m.pet_name(source,6,99,"Pet");
    m.pet_name(source,5,99,"Earlier");
    check(m.display().rows[0].pet_name=="Pet","PetId and freshness");
    m.summoned(source,7,111,222,31,10);
    m.damage(source,8,2,31,100,0,true);
    check(m.display().rows[0].pet_name.empty() && m.display().rows[0].pet_damage==600,
          "never present one name for multiple pets");
}

void directions() {
    TypedMeter m;
    auto hit=[&](unsigned n, int actor, int target, int amount) {
        m.damage(source,n,n*1000000000ULL,actor,amount,2,true,target);
    };
    auto view=[&](CombatView v){return ranking(m.display(),v);};
    hit(3,10,20,300);
    hit(4,20,10,40);
    hit(5,20,30,50);
    check(view(CombatView::unknown).total==390,"unidentified damage retained");
    m.appearance(source,1,10,100,1,"Player");
    auto out=view(CombatView::output);
    auto in=view(CombatView::incoming);
    check(out.total==300 && in.total==40 && in.rows[0].actor==20 &&
          view(CombatView::unknown).total==50 && out.rows[0].share==100 &&
          in.shield==2 && in.rows[0].hits==1,"late appearance and mixed direction");
    m.summoned(source,6,55,66,11,10);
    hit(7,11,20,60);
    hit(8,11,10,8);
    m.dismissed(source,9,55);
    hit(10,11,20,6);
    out=view(CombatView::output);
    check(out.total==360 && out.rows.size()==1 && out.rows[0].pet_damage==60 &&
          view(CombatView::incoming).total==48 && view(CombatView::unknown).total==56 &&
          m.snapshot().total==464,"non-overlapping pet intervals");
    m.reset();
    hit(11,10,20,22);
    m.removed(source,12,10);
    hit(13,10,20,7);
    m.rename(source,14,20,"Display only");
    hit(15,20,10,8);
    check(view(CombatView::output).total==22 && view(CombatView::unknown).total==15 &&
          !view(CombatView::incoming).total,"reset, removal, display-only identity");
    m.appearance(source,16,10,101,1,"Player2");
    m.mark_incomplete();
    hit(17,10,20,11);
    check(view(CombatView::unknown).total==26,"gap expires identity");
}

void dungeon_scope() {
    using E = EffectiveMeter;
    TypedMeter meter;
    auto other = source;
    ++other.connection;
    meter.damage(source, 1, 1, 1, 50, 0, true);
    E::Event body{E::Actor, 3, -1, -1, 0, 3, "boss", 0, true};
    body.sheet = cavern::body;
    E::Event orb{E::Actor, 4, -1, 100, 0, 3, "orb", 0, true};
    orb.sheet = cavern::fire;
    meter.observe(source, 2, body);
    meter.observe(source, 3, orb);
    meter.observe(source, 4, {E::Begin});
    meter.observe(source, 5, {E::Number, 1, 4, 15});
    meter.observe(source, 6, {E::End});
    meter.finish_batch(true);
    check(meter.display().dungeon_phase.phase == DungeonPhase::FirstOrb, "first scope has an orb");
    meter.damage(other, 7, 2, 1, 80, 0, true);
    check(!meter.display().dungeon_phase.active, "no encounter inherited on the next connection");
    meter.damage(source, 8, 3, 1, 60, 0, true);
    check(meter.display().dungeon_phase.target_sheet == cavern::fire, "same scope resumes");
    check(meter.accept(170070, 1, 1, 1, source, 9), "action cursor");
    check(meter.accept(170070, 2, 1, 1, source, 10), "action publisher replacement");
    check(!meter.display().damage_gap && !meter.display().metadata_gap &&
          meter.display().dungeon_phase.target_sheet == cavern::fire, "action loss preserves targets");
    meter.reset();
    check(meter.display().dungeon_phase.target_sheet == cavern::fire && !meter.snapshot().total,
          "reset keeps mechanic while clearing scores");
    meter.mark_incomplete();
    check(!meter.display().dungeon_phase.active, "roster gap drops encounter");
}

void battle_context() {
    TypedMeter m;
    m.damage(source,1,1,1,50,0,true);
    check(m.accept(170509,4,1,1,source,2),"first battle flag");
    m.observe(source,2,{EffectiveMeter::BossBattle,0,0,1});
    m.finish_batch(true);
    check(m.display().boss_battle_in_progress==true,"state on focused connection");
    check(!m.accept(170509,4,1,1,source,2),"duplicate flag not delivered");
    // A later topic callback can already be queued when the gap is discovered.
    m.observe(source,6,{EffectiveMeter::Begin});
    check(m.accept(170509,4,3,3,source,5),"battle state following gap");
    m.observe(source,5,{EffectiveMeter::BossBattle,0,0,0});
    m.finish_batch(true);
    auto s=m.display();
    check(s.boss_battle_in_progress==false && s.boss_battle_transitions==0 &&
          !s.metadata_gap && !s.damage_gap,"gap clears only the prior state");
    auto other=source;
    ++other.connection;
    m.damage(other,7,2,1,60,0,true);
    check(!m.display().boss_battle_in_progress.has_value(),"new connection starts unknown");
}

void partial_delivery() {
    for (const auto id : {20138u,20328u,20548u,170212u,170213u,170214u,170215u,170216u,170217u,170158u,170509u,170070u,21236u,20228u,170091u,170957u}) {
        for (const bool image_only : {true,false}) {
            TypedMeter m;
            m.appearance(source,1,1,551,3,"First");
            m.appearance(source,2,2,552,3,"Second");
            m.summoned(source,3,31,41,10,1);
            check(m.accept(id,8,1,1), "first sample");
            m.damage(source,4,1,1,90,0,true);
            check(m.accept(id,8,image_only?2:3,3), "continue past missing row");
            m.damage(source,5,2,2,100,0,true);
            m.damage(source,6,3,10,9,0,true);
            auto state=m.display();
            check(state.incomplete && state.last_gap_topic==id && !state.metadata_gap &&
                  m.discontinuities()==1 && state.rows.size()==2 &&
                  ranking(state,CombatView::output).total==199, "known gap is local to its dependencies");
            m.reset();
            m.damage(source,7,4,1,110,0,true);
            m.damage(source,8,5,2,100,0,true);
            m.damage(source,9,6,10,9,0,true);
            state=m.display();
            check(!state.incomplete && !state.last_gap_topic && state.rows.size()==2 &&
                  state.rows[0].name=="First" && state.rows[0].pet_damage==9 &&
                  state.rows[1].name=="Second" && ranking(state,CombatView::output).total==219,
                  "reset keeps confirmed players and pet");
        }
    }
    TypedMeter m;
    m.appearance(source,1,1,551,3,"First");
    m.damage(source,2,1,1,7,0,true);
    for (int i=0;i<800;++i) m.rename(source,3+i,1000+i,"Hint");
    m.appearance(source,804,2,552,3,"Second");
    m.damage(source,805,2,2,10,0,true);
    auto state=m.display();
    check(state.rows.size()==2 && state.rows[1].name=="First" &&
          state.rows[0].name=="Second" && ranking(state,CombatView::output).total==17,
          "display hints cannot evict verified players");
    m.mark_incomplete();
    // A delayed raw number preceding the barrier cannot erase earlier credit.
    m.damage(source,800,3,1,2,0,true);
    check(ranking(m.display(),CombatView::output).total==17 &&
          ranking(m.display(),CombatView::unknown).total==2, "late raw after loss");
    m.reset();
    m.rename(source,806,1,"First");
    m.damage(source,807,4,1,3,0,true);
    check(ranking(m.display(),CombatView::unknown).total==3, "no identity resurrection from display text");
}
void bounds() {
    TypedMeter meter;
    for (std::size_t i = 0; i <= TypedMeter::maximum_labels; ++i) {
        meter.appearance(source, i + 1, static_cast<std::int64_t>(i), 1, 1, "X");
    }
    check(meter.snapshot().incomplete, "label capacity fails visibly");
    for (const bool full : {false,true}) {
        TypedMeter reuse;
        reuse.appearance(source,1,1,300,3,"Owner");
        if (full) {
            for (std::size_t i=2;i<=TypedMeter::maximum_labels;++i)
                reuse.appearance(source,i,i,i+300,3,"Verified");
        }
        reuse.summoned(source,500,56,35,999,1);
        reuse.damage(source,501,1,1,10,0,true);
        reuse.rename(source,502,999,"Pet");
        reuse.damage(source,503,2,999,4,0,true);
        check(reuse.display().rows.size()==1 && reuse.display().rows[0].pet_damage==4,
              "display hints do not retire pets");
        reuse.appearance(source,504,999,1000,3,"New");
        reuse.damage(source,505,3,999,40,0,true);
        const auto state=reuse.display();
        check(state.rows.size()==2 && state.rows[0].actor==999 && state.rows[0].damage==40 &&
              state.rows[1].actor==1 && state.rows[1].damage==14 && state.rows[1].pet_damage==4 &&
              state.label_capacity==full, "new occupant cannot inherit pet attribution even at capacity");
    }
    TypedMeter scopes;
    for (std::uint64_t i = 1; i <= TypedMeter::maximum_scopes + 1; ++i) {
        auto scope = source;
        scope.connection = i;
        scopes.damage(scope, i, i, 1, 1, 0);
    }
    check(scopes.snapshot().incomplete && scopes.scope().connection==TypedMeter::maximum_scopes+1,
        "do not wedge follow after a full history");
    TypedMeter raid;
    raid.appearance(source,1,101,501,3,"Player");
    raid.summoned(source,2,44,55,201,101);
    raid.clear_objects(source,3);
    for (std::uint64_t i=0;i<2*TypedMeter::maximum_history_keys;++i)
        raid.removed(source,4+i,1000+i);
    raid.appearance(source,4,1000,502,3,"Stale");
    raid.damage(source,3000,1,101,10,0,true);
    raid.damage(source,3001,2,201,3,0,true);
    raid.damage(source,3002,3,1000,1,0,true);
    auto a=raid.display();
    check(!a.incomplete && a.rows.size()==2 && a.rows[0].name=="Player" &&
          a.rows[0].damage==13 && a.rows[0].pet_damage==3 && a.rows[1].name.empty() &&
          a.auto_view==CombatView::output, "unrelated numbers do not steal the known output page");
    raid.removed(source,3003,101);
    raid.damage(source,3004,4,201,8,0,true);
    check(raid.display().rows[0].damage==13,"owner removal still ends pet interval");
    TypedMeter reordered;
    reordered.appearance(source,1,101,501,3,"Gone");
    reordered.clear_objects(source,3);
    reordered.removed(source,2,101);
    reordered.damage(source,4,5,101,20,0,true);
    check(reordered.display().auto_view==CombatView::unknown &&
          reordered.display().rows[0].name.empty(),"late retirements survive cleanup");
    reordered.appearance(source,5,102,502,3,"Second");
    reordered.damage(source,6,10,102,30,0,true);
    check(reordered.display().auto_view==CombatView::output,"follow known raw");
    reordered.damage(source,7,20,104,40,0,true);
    check(reordered.display().auto_view==CombatView::output,"retain known raw while that player is present");
    reordered.automaton(source,8,102,0,6,-1);
    reordered.damage(source,9,30,102,5,0,true);
    check(ranking(reordered.display(),CombatView::output).total==30 &&
          ranking(reordered.display(),CombatView::unknown).total==65,
          "numeric ID reused by a gimmick cannot inherit player score");
}
} // namespace

int main() {
    try {
        totals();
        contexts_and_names();
        continuous_names();
        live_map_change();
        recovery_and_pet_view();
        automatic_pet_credit();
        observed_pet_name();
        directions();
        dungeon_scope();
        battle_context();
        partial_delivery();
        bounds();
        history_and_status();
        std::cout << "MMDD_TYPED_METER_CONTROLS_OK\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "MMDD_TYPED_METER_CONTROL_FAILED " << error.what() << '\n';
        return 1;
    }
}
