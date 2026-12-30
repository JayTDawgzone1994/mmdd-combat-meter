#pragma once
#include "modules/meter/combat_meter_core.hpp"
#include <functional>
#include <stop_token>
#include <future>

namespace combat::meter {
// Own UI thread: the Module owns all statistics; this view only requests actions.
void run_window(std::stop_token, std::function<Snapshot()> snapshot, std::function<void()> reset,
                bool demo, std::promise<bool> ready,
                std::function<void()> closed);
} // namespace combat::meter
