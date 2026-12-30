#pragma once
#include "rules.hpp"
#include <string_view>

namespace combat::meter {
struct CavernMechanics {
    std::int64_t first_orb = 0;
    std::int64_t first_arm = 0;
    std::int64_t second_orb = 0;
    std::uint64_t orb_generation = 0;

    void positive_orb(DungeonPhaseState& view, std::int64_t sheet, std::uint64_t generation) {
        if (view.phase == DungeonPhase::Unknown) {
            first_orb = sheet;
            orb_generation = generation;
            view.phase = DungeonPhase::FirstOrb;
            view.target_sheet = sheet;
        } else if (view.phase == DungeonPhase::FirstArm && sheet != first_orb && first_arm) {
            view.arm_cast = ArmCast::None;
            view.arm_sheet = 0;
            second_orb = sheet;
            orb_generation = generation;
            view.phase = DungeonPhase::SecondOrb;
            view.target_sheet = sheet;
        }
        // Splash damage and a final floater after a zero cannot settle a ball.
    }

    void positive_arm(DungeonPhaseState& view, std::int64_t sheet) {
        if (view.phase == DungeonPhase::SecondArm && sheet == first_arm) return;
        if (view.arm_sheet && view.arm_sheet != sheet) {
            view.invalidate();
            return;
        }
        if (view.phase == DungeonPhase::FirstArm) {
            if (first_arm && first_arm != sheet) {
                view.invalidate();
                return;
            }
            first_arm = sheet;
            view.target_sheet = sheet;
        } else if (view.phase == DungeonPhase::SecondArm && sheet != first_arm) {
            view.target_sheet = sheet;
        }
    }

    void zero(DungeonPhaseState& view, std::int64_t sheet, std::uint64_t generation) {
        // A numeric zero is direct target evidence, even when the final
        // floater arrives later or belongs to another player.
        if (view.phase == DungeonPhase::Unknown) {
            first_orb = sheet;
            view.phase = DungeonPhase::FirstArm;
            return;
        }
        if (view.phase == DungeonPhase::FirstArm && sheet != first_orb && first_arm) {
            view.arm_cast = ArmCast::None;
            view.arm_sheet = 0;
            second_orb = sheet;
            view.phase = DungeonPhase::SecondArm;
            view.target_sheet = 0;
            return;
        }
        if (view.target_sheet == sheet && generation != orb_generation) {
            view.invalidate();
            return;
        }
        if (sheet == first_orb && view.phase == DungeonPhase::FirstOrb) {
            view.phase = DungeonPhase::FirstArm;
            view.target_sheet = 0;
        } else if (sheet == second_orb && view.phase == DungeonPhase::SecondOrb) {
            view.phase = DungeonPhase::SecondArm;
            view.target_sheet = 0;
        } else if (sheet != first_orb && sheet != second_orb) {
            view.invalidate();
        }
    }

    void observe(DungeonPhaseState& view, std::int64_t sheet, std::uint64_t generation,
                 bool is_zero, bool main) {
        if (view.phase == DungeonPhase::Body) return;
        if (is_zero) {
            if (cavern::orb(sheet)) zero(view, sheet, generation);
        } else if (cavern::orb(sheet)) {
            positive_orb(view, sheet, generation);
        } else if (cavern::arm(sheet)) {
            positive_arm(view, sheet);
        } else if (main) {
            if (view.phase != DungeonPhase::SecondArm || !view.target_sheet) {
                view.invalidate();
                return;
            }
            view.arm_cast = ArmCast::None;
            view.arm_sheet = 0;
            view.target(DungeonPhase::Body, cavern::body);
        }
    }

    // Report the caster's actual action. Neither a timeout nor a missing
    // follow-up proves that the group interrupted a cast or took damage.
    void action(DungeonPhaseState& view, std::int32_t skill, std::string_view name) {
        if (view.phase != DungeonPhase::FirstArm && view.phase != DungeonPhase::SecondArm) return;
        const bool right = name.starts_with("SelfDestruct_Right");
        const auto side = right ? cavern::right : cavern::left;
        if ((view.target_sheet && view.target_sheet != side) ||
            (view.phase == DungeonPhase::SecondArm && side == first_arm)) return;
        if (skill == (right ? cavern::right_cast : cavern::left_cast)) {
            if (name == (right ? "SelfDestruct_Right_Casting" : "SelfDestruct_Left_Casting")) {
                view.arm_sheet = side;
                view.arm_cast = ArmCast::Casting;
            } else if (view.arm_sheet == side && view.arm_cast == ArmCast::Casting &&
                       name == (right ? "SelfDestruct_Right" : "SelfDestruct_Left")) {
                view.arm_cast = ArmCast::Released;
            }
        } else if (!skill && view.arm_sheet == side && view.arm_cast == ArmCast::Casting &&
                   name == (right ? "SelfDestruct_Right_Fail" : "SelfDestruct_Left_Fail")) {
            view.arm_cast = ArmCast::Interrupted;
        }
    }
};
} // namespace combat::meter
