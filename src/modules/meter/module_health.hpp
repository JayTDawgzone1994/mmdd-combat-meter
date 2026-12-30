#pragma once
#include <vinc/module/health.hpp>

namespace combat {
// Each instance is owned by its module's serialized event loop or guarded
// by its existing mutex. No actor, topic contents or session IDs leave here.
class ModuleHealth {
public:
    enum State { Waiting, Receiving, Gap, Rejected, Failed };
    void set(vinc::HealthReporter& reporter, State next) {
        if (last_ == next) return;
        using H = vinc::Health;
        const auto level = next == Failed ? H::Unhealthy :
            (next == Gap || next == Rejected ? H::Degraded : H::Healthy);
        const char* reason = next == Waiting ? "waiting_for_source" :
            next == Receiving ? "receiving" : next == Gap ? "source_gap" :
            next == Rejected ? "message_rejected" : "processing_failed";
        // Diagnostics must never turn a normal stop into a business failure.
        if (reporter.report(level, reason)) last_ = next;
    }
private:
    int last_ = -1;
};
}
