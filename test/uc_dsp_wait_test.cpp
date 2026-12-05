#include "wLib/wHardware.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>

namespace
{
class Hardware : public wLib::Hardware
{
public:
    Hardware() : wLib::Hardware(40000) { m_esaiFrameIndex = 1; }

    hwLib::SciMidi& getMidi() override { throw std::logic_error("Unexpected MIDI access"); }
    mc68k::Mc68k& getUc() override { throw std::logic_error("Unexpected UC access"); }
};

template<typename Predicate>
void requireEventually(Predicate condition, const char* message)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while(!condition())
    {
        if(std::chrono::steady_clock::now() >= deadline)
        {
            std::fprintf(stderr, "%s\n", message);
            std::exit(1);
        }
        std::this_thread::yield();
    }
}

void checkWake(bool terminate)
{
    Hardware hardware;
    std::atomic<int> checks{0};
    std::atomic<bool> pending{true}, returned{false};
    std::thread uc([&]{
        hardware.ucYieldLoop([&]{
            ++checks;
            return pending.load();
        });
        returned = true;
    });

    requireEventually([&]{ return checks >= 2; }, "UC never reached the wait predicate");
    if(terminate)
        hardware.requestUcTermination();
    else
    {
        pending = false;
        hardware.notifyUcDspProgress();
    }
    requireEventually([&]{ return returned.load(); }, "UC missed the DSP or shutdown wake-up");
    uc.join();
}
}

int main()
{
    for(int i = 0; i < 50; ++i)
        checkWake(false);
    checkWake(true);
    std::puts("UC/DSP wait and termination: OK");
}
