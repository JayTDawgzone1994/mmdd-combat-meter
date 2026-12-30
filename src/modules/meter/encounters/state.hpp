#pragma once
#include <cstdint>

namespace combat::meter {

// These values also appear in the headless meter report.
enum class Encounter : std::uint8_t { None, Cavern, Temple, Altar };
enum class ArmCast : std::uint8_t { None, Casting, Released, Interrupted };
enum class DungeonPhase : std::uint8_t {
    Unknown = 0, FirstOrb = 1, FirstArm = 2, SecondOrb = 3, SecondArm = 4, Body = 5,
    Boss = 6, Room = 7, Crystal = 8, Purgatory = 9, Altars = 10, WaitingBoss = 11, Collapse = 12,
    Origin = 13, Defeated = 14
};

struct DungeonPhaseState {
    DungeonPhase phase = DungeonPhase::Unknown;
    std::int64_t target_sheet = 0;
    bool partial = false;
    bool active = false;
    Encounter encounter = Encounter::None;
    std::uint32_t completed = 0, total = 0, rooms = 0;
    ArmCast arm_cast = ArmCast::None;
    std::int64_t arm_sheet = 0;

    void invalidate() {
        const auto owner = encounter;
        *this = {};
        active = partial = true;
        encounter = owner;
    }

    void target(DungeonPhase next, std::int64_t sheet = 0) {
        phase = next;
        target_sheet = sheet;
    }
};

} // namespace combat::meter
