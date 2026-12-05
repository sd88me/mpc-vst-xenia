#pragma once

#include <algorithm>
#include <vector>

namespace fastcores {

struct Core {
    int number;
    long maxFrequency;
    bool allowed;
};

struct Topology {
    std::vector<int> fast;
    std::vector<int> efficient;
    bool canSeparateWorkers() const
    {
        return fast.size() >= 3 && efficient.size() >= 2;
    }
};

inline Topology classify(const std::vector<Core>& cores)
{
    if (cores.empty()) return {};
    const auto byFrequency = [](const Core& a, const Core& b) { return a.maxFrequency < b.maxFrequency; };
    const auto limits = std::minmax_element(cores.begin(), cores.end(), byFrequency);
    const long best = limits.second->maxFrequency;
    if (limits.first->maxFrequency <= 0 || limits.first->maxFrequency == best) return {};

    Topology result;
    for (const Core& core : cores) {
        if (!core.allowed) continue;
        if (core.maxFrequency == best) result.fast.push_back(core.number);
        else result.efficient.push_back(core.number);
    }
    return result;
}

} // namespace fastcores
