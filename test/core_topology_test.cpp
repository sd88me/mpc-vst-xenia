#include "core_topology.h"

#include <cstdio>

int main()
{
    std::vector<fastcores::Core> cores = {
        {0, 1800000, true}, {1, 1800000, true}, {2, 1800000, true}, {3, 1800000, true},
        {4, 2400000, true}, {5, 2400000, true}, {6, 2400000, true}, {7, 2400000, true}
    };
    const auto full = fastcores::classify(cores);
    if (full.fast != std::vector<int>{4, 5, 6, 7} || full.efficient != std::vector<int>{0, 1, 2, 3} ||
        !full.canSeparateWorkers()) {
        std::fputs("Use all four allowed fast cores on the One Gen 2\n", stderr);
        return 1;
    }

    cores[0].allowed = false;
    cores[2].allowed = false;
    cores[5].allowed = false;
    const auto constrained = fastcores::classify(cores);
    if (constrained.fast != std::vector<int>{4, 6, 7} || constrained.efficient != std::vector<int>{1, 3} ||
        !constrained.canSeparateWorkers()) {
        std::fputs("Honor the inherited affinity mask\n", stderr);
        return 1;
    }

    cores[6].allowed = false;
    const auto limited = fastcores::classify(cores);
    if (limited.fast != std::vector<int>{4, 7} || limited.canSeparateWorkers()) {
        std::fputs("Keep initial worker placement when fewer than three fast cores are allowed\n", stderr);
        return 1;
    }

    for (auto& core : cores) core.maxFrequency = 2400000;
    const auto homogeneous = fastcores::classify(cores);
    if (!homogeneous.fast.empty() || !homogeneous.efficient.empty() || homogeneous.canSeparateWorkers()) {
        std::fputs("Leave homogeneous CPU placement to the OS\n", stderr);
        return 1;
    }
    return 0;
}
