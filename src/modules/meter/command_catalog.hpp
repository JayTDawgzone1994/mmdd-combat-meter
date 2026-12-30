#pragma once

#include <vinc/module/command_reply.hpp>
#include <string>
#include <utility>
#include <vector>

namespace combat::commands {
// Paths are relative to the module instance. Publishing metadata does not
// route commands or grant access. The SDK seals this catalog before Ready.
struct Entry {
    std::string name;
    std::string description;
    vinc::CommandArray arguments{};
};

inline vinc::Result<void> describe(vinc::CommandDescriptions& catalog,
                                   std::vector<Entry> entries, bool complete = true) {
    for (auto& entry : entries) {
        auto result = catalog.describe({entry.name}, std::move(entry.description),
                                       std::move(entry.arguments));
        if (!result) return result;
    }
    return catalog.set_complete(complete);
}
} // namespace combat::commands
