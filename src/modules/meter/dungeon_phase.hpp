#pragma once
#include "encounters/altar.hpp"
#include "encounters/cavern.hpp"
#include "encounters/temple.hpp"

namespace combat::meter {

// One coordinator per ordered source. The boss object can come back in the
// same encounter, but damage ownership always uses a fresh actor generation.
class DungeonPhaseTracker {
    DungeonPhaseState committed_;
    DungeonPhaseState view_;
    CavernMechanics cavern_;
    TempleMechanics temple_;
    AltarMechanics altar_;
    std::uint64_t boss_generation_ = 0;
    std::int64_t boss_id_ = 0;

public:
    void appeared(std::uint64_t generation, std::int64_t sheet = cavern::body,
                  std::int64_t object = 0) {
        const auto fight = encounter_for(sheet);
        if (fight == Encounter::None || generation == boss_generation_) return;
        const bool returning = fight == Encounter::Temple && view_.phase == DungeonPhase::Room &&
                               temple_.returning && object == boss_id_ && object > 0;
        const auto rooms = returning ? view_.rooms : 0u;
        *this = {};
        boss_generation_ = generation;
        boss_id_ = object;
        view_.active = true;
        view_.encounter = fight;
        view_.rooms = rooms;
        if (fight != Encounter::Cavern) view_.target(DungeonPhase::Boss, sheet);
        committed_ = view_;
    }

    // The old proxy still exists here. Verify it before the roster retires
    // the old generation; a standalone appearance is never a return signal.
    void before_transfer(std::int64_t from, std::uint64_t previous, std::int64_t to) {
        if (view_.phase == DungeonPhase::Room)
            temple_.transfer(from, previous, to, 0, false);
    }

    void monster(std::int64_t object, std::int64_t sheet, std::uint64_t generation,
                 std::int64_t previous_sheet, std::uint64_t previous_generation) {
        if (!view_.active || view_.partial) return;
        if (view_.encounter == Encounter::Temple && previous_generation) {
            temple_.transfer(previous_sheet, previous_generation, sheet, generation, boss_generation_ != 0);
        } else if (view_.encounter == Encounter::Altar && sheet == altar::shrine) {
            altar_.appeared(view_, generation, object);
        }
    }

    void retired(std::uint64_t generation) {
        if (!view_.active || !generation) return;
        if (generation == boss_generation_) {
            if (view_.encounter == Encounter::Temple && temple_.enter(view_)) {
                boss_generation_ = 0;
                committed_ = view_;
            } else {
                *this = {};
            }
            return;
        }
        if (view_.partial) return;
        if (view_.encounter == Encounter::Temple) temple_.removed(view_, generation);
        if (view_.encounter == Encounter::Altar) altar_.removed(view_, generation);
    }

    void gap() {
        if (!view_.active) return;
        view_.invalidate();
        committed_ = view_;
    }

    void action_gap() {
        // Lost animation data must not erase orb/altar evidence or scoring.
        for (auto* state : {&view_, &committed_}) {
            state->arm_cast = ArmCast::None;
            state->arm_sheet = 0;
            if (state->phase == DungeonPhase::Purgatory || state->phase == DungeonPhase::Collapse)
                state->target(DungeonPhase::Unknown);
        }
    }

    void complete_frame() {
        committed_ = view_;
    }

    void action(std::uint64_t generation, std::int32_t skill, std::string_view name) {
        if (!generation || generation != boss_generation_ || view_.partial) return;
        if (view_.encounter == Encounter::Cavern) cavern_.action(view_, skill, name);
        if (view_.encounter == Encounter::Temple) temple_.action(view_, skill, name);
        if (view_.encounter == Encounter::Altar) altar_.action(view_, skill, name);
    }

    void observe(std::int64_t sheet, std::uint64_t generation, bool zero) {
        if (!boss_generation_ || !generation || view_.partial) return;
        const bool main = generation == boss_generation_;
        switch (view_.encounter) {
        case Encounter::Cavern:
            cavern_.observe(view_, sheet, generation, zero, main && sheet == cavern::body);
            break;
        case Encounter::Temple:
            temple_.observe(view_, sheet, generation, zero);
            break;
        case Encounter::Altar:
            altar_.observe(view_, generation, zero, main && sheet == altar::body);
            break;
        default: break;
        }
    }

    DungeonPhaseState snapshot() const { return committed_; }
};
} // namespace combat::meter
