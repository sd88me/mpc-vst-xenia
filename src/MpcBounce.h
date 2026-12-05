#pragma once

#include <cstdint>

// Some MPC hosts announce a new render graph through VST lifecycle events
// while leaving the process level at zero. Confirm the accelerated cadence
// after that transition before allowing the callback to wait for audio.
class MpcBounce {
public:
    void stop()
    {
        stopped_ = true;
        resized_ = false;
        phase_ = Idle;
    }

    void setBlockSize() { resized_ = stopped_; }

    void start()
    {
        phase_ = resized_ ? Probe : Idle;
        stopped_ = resized_ = false;
        previousStart_ = previousPeriod_ = 0;
        fast_ = paced_ = 0;
    }

    bool observing() const { return phase_ != Idle; }

    bool begin(int64_t start, int64_t period)
    {
        if (phase_ == Offline) return true;
        if (phase_ != Probe) return false;
        const auto elapsed = start - previousStart_;
        const bool fast = previousPeriod_ > 0 && elapsed >= 0 && elapsed < previousPeriod_ / 2;
        previousStart_ = start;
        previousPeriod_ = period;
        if (fast) {
            paced_ = 0;
            if (++fast_ == 3) phase_ = Offline;
        } else {
            fast_ = 0;
            if (++paced_ == 8) phase_ = Idle;
        }
        return phase_ == Offline;
    }

private:
    enum Phase { Idle, Probe, Offline };
    Phase phase_ = Idle;
    bool stopped_ = false;
    bool resized_ = false;
    int64_t previousStart_ = 0, previousPeriod_ = 0;
    unsigned fast_ = 0, paced_ = 0;
};
