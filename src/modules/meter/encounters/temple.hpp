#pragma once
#include "rules.hpp"

namespace combat::meter {
// A local room belongs to this observer, not to every member of the raid.
// Anchor continuity requires a paired proxy transfer and the same boss ID.
struct TempleMechanics {
    std::uint64_t room_generation = 0;
    std::uint64_t crystal_generation = 0;
    std::uint64_t cleared_crystal = 0;
    bool returning = false;

    void transfer(std::int64_t from, std::uint64_t previous,
                  std::int64_t to, std::uint64_t generation, bool boss_present) {
        if (boss_present && temple::outside(from) && to == temple::room) {
            room_generation = generation;
            returning = false;
        } else if (from == temple::room && previous && previous == room_generation &&
                   temple::outside(to)) {
            returning = true;
            room_generation = 0;
        }
    }

    bool enter(DungeonPhaseState& view) {
        if (!room_generation || view.partial || view.rooms == UINT32_MAX || view.phase == DungeonPhase::Origin)
            return false;
        ++view.rooms;
        view.target(DungeonPhase::Room, temple::room);
        crystal_generation = 0;
        return true;
    }

    void removed(DungeonPhaseState& view, std::uint64_t generation) {
        if (generation == room_generation) {
            room_generation = 0;
            if (view.phase == DungeonPhase::Room) view.invalidate();
        }
        if (generation == crystal_generation) {
            crystal_generation = 0;
            if (view.phase == DungeonPhase::Crystal) view.target(DungeonPhase::Boss, temple::body);
        }
    }

    // Local room visits are optional evidence. A late observer can see the
    // first release without any room history. Later releases remain skills.
    void action(DungeonPhaseState& view, std::int32_t skill, std::string_view name) {
        if (skill != temple::origin || !is_action_fire(name) || view.phase == DungeonPhase::Origin) return;
        room_generation = crystal_generation = 0;
        returning = false;
        view.target(DungeonPhase::Origin, temple::body);
    }

    void observe(DungeonPhaseState& view, std::int64_t sheet, std::uint64_t generation, bool zero) {
        if (view.phase == DungeonPhase::Origin || !temple::crystal(sheet)) return;
        if (!zero && generation != cleared_crystal) {
            crystal_generation = generation;
            view.target(DungeonPhase::Crystal, sheet);
        } else if (zero) {
            cleared_crystal = generation;
            removed(view, generation);
        }
    }
};
} // namespace combat::meter
