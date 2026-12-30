#pragma once
#include "rules.hpp"
#include <array>
#include <string_view>

namespace combat::meter {
struct AltarMechanics {
    struct Shrine {
        std::uint64_t generation = 0;
        std::int64_t object = 0;
        bool cleared = false;
    };
    std::array<Shrine, altar::count> shrines{};

    void start(DungeonPhaseState& view) {
        shrines = {};
        view.completed = view.total = 0;
        view.target(DungeonPhase::Purgatory);
    }

    void action(DungeonPhaseState& view, std::int32_t skill, std::string_view name) {
        if (skill == altar::purgatory && (name == "Purgatory_Casting" || name == "Purgatory_Channeling")) {
            // A channel can produce many updates, even while altars are being hit.
            if (view.phase == DungeonPhase::Boss || view.phase == DungeonPhase::Collapse ||
                view.phase == DungeonPhase::Unknown) start(view);
        } else if (skill == altar::collapse) {
            if (name == "Flight_Collapse_Casting" || name == "Flight_Collapse_Channeling") {
                if (view.phase == DungeonPhase::Boss || view.phase == DungeonPhase::Unknown)
                    view.target(DungeonPhase::Collapse, altar::body);
            } else if (name == "Flight_Collapse" && view.phase == DungeonPhase::Collapse) {
                view.target(DungeonPhase::Boss, altar::body);
            }
        }
    }

    void appeared(DungeonPhaseState& view, std::uint64_t generation, std::int64_t object) {
        for (const auto& slot : shrines) {
            if (slot.generation == generation) return;
            if (slot.object == object) {
                view.invalidate(); // ID reuse is not proof of a distinct altar.
                return;
            }
        }
        if (view.phase == DungeonPhase::Boss || view.phase == DungeonPhase::Unknown) start(view);
        if (view.total >= shrines.size() ||
            (view.phase != DungeonPhase::Purgatory && view.phase != DungeonPhase::Altars)) {
            view.invalidate();
            return;
        }
        shrines[view.total++] = {generation, object};
        view.target(DungeonPhase::Altars, altar::shrine);
    }

    void removed(DungeonPhaseState& view, std::uint64_t generation) {
        for (const auto& slot : shrines) {
            if (slot.generation == generation && !slot.cleared) {
                view.invalidate(); // Removal alone cannot stand in for a zero sample.
                return;
            }
        }
    }

    void observe(DungeonPhaseState& view, std::uint64_t generation, bool zero, bool main) {
        // Damage can overlap the start of the mechanic. Resume only after all
        // three independent zero samples and a new positive body floater.
        if (main && !zero && view.phase == DungeonPhase::WaitingBoss) {
            view.target(DungeonPhase::Boss, altar::body);
        }
        if (!zero || view.phase != DungeonPhase::Altars) return;
        for (auto& slot : shrines) {
            if (slot.generation != generation || slot.cleared) continue;
            slot.cleared = true;
            if (++view.completed == altar::count) view.target(DungeonPhase::WaitingBoss);
            return;
        }
    }
};
} // namespace combat::meter
