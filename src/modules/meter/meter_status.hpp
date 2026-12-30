#pragma once
#include <atomic>

namespace combat::meter {
class MeterStatus {
    std::atomic<int> result_{10};
public:
    void fail() { result_.store(1); }
    void closed() {
        int pending = 10;
        result_.compare_exchange_strong(pending, 0);
    }
    int result() const { return result_.load(); }
    bool failed() const { return result() == 1; }
};
} // namespace combat::meter
