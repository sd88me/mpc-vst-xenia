#pragma once

#include "core_topology.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <mutex>
#include <pthread.h>
#include <sched.h>

namespace fastcores {

// Spread DSP workers across the fast cores allowed by the host and leave
// homogeneous systems to Linux.
inline Topology usable()
{
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed) != 0) return {};

    std::vector<Core> cores;
    for (int core = 0; core < CPU_SETSIZE; ++core) {
        char path[96];
        std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", core);
        std::FILE* file = std::fopen(path, "r");
        if (!file) break;
        long freq = 0;
        const bool valid = std::fscanf(file, "%ld", &freq) == 1 && freq > 0;
        std::fclose(file);
        if (!valid) return {};
        cores.push_back({core, freq, CPU_ISSET(core, &allowed) != 0});
    }
    return classify(cores);
}

class Placement {
public:
    Placement()
    {
        if (topology.fast.empty()) return;
        fastMask = makeMask(topology.fast);
        if (sched_setaffinity(0, sizeof fastMask, &fastMask) != 0) topology.fast.clear();
    }

    Placement(const Placement&) = delete;
    Placement& operator=(const Placement&) = delete;

    ~Placement()
    {
        if (dspCore < 0) return;
        const std::lock_guard<std::mutex> lock(mutex);
        --users[dspCore];
    }

    void assign(pthread_t dsp, pthread_t microcontroller)
    {
        const auto& cores = topology.fast;
        if (cores.empty()) return;
        const std::lock_guard<std::mutex> lock(mutex);
        const auto best = std::min_element(cores.begin(), cores.end(), [](int a, int b) {
            return users[a] < users[b];
        });
        if (!pin(dsp, *best)) return;
        dspCore = *best;
        ++users[dspCore];
        // Rotate the other two roles with the DSP slot to spread all three workers.
        const size_t slot = static_cast<size_t>(best - cores.begin());
        pin(pthread_self(), cores[(slot + 1) % cores.size()]);
        pin(microcontroller, cores[(slot + 2) % cores.size()]);
    }

    bool canSeparateWorkers() const
    {
        return dspCore >= 0 && topology.canSeparateWorkers();
    }

    void finishStartup(pthread_t microcontroller) const
    {
        if (!canSeparateWorkers() || microcontroller == pthread_t{} || dspCore != topology.fast[1]) return;
        // This instance would normally put its MCU on the first DSP core.
        // Move only that worker, keeping the producer and the first MCU local.
        const auto efficientMask = makeMask(topology.efficient);
        pthread_setaffinity_np(microcontroller, sizeof efficientMask, &efficientMask);
    }

private:
    static cpu_set_t makeMask(const std::vector<int>& list)
    {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        for (int core : list) CPU_SET(core, &mask);
        return mask;
    }

    static bool pin(pthread_t thread, int core)
    {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(core, &mask);
        return pthread_setaffinity_np(thread, sizeof mask, &mask) == 0;
    }

    inline static std::mutex mutex;
    inline static std::array<unsigned, CPU_SETSIZE> users{};
    Topology topology = usable();
    cpu_set_t fastMask{};
    int dspCore = -1;
};

} // namespace fastcores
