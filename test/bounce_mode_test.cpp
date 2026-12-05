#include "MpcBounce.h"

#include <cstdio>

namespace {

int failures = 0;

void expect(bool result, const char* message)
{
    if (result) return;
    std::fprintf(stderr, "%s\n", message);
    ++failures;
}

} // namespace

int main()
{
    constexpr int64_t period = 2900000;
    constexpr int64_t accelerated = 150000;
    MpcBounce mode;

    for (int i = 0; i < 6; ++i)
        expect(!mode.begin(i * accelerated, period), "A burst without reconfiguration stays live");

    mode.stop();
    mode.setBlockSize();
    mode.start();
    expect(mode.observing(), "Reconfiguration opens the probe");
    expect(!mode.begin(0, period), "The first live callback stays live");
    expect(!mode.begin(accelerated, period), "One short interval stays live");
    expect(!mode.begin(2 * accelerated, period), "A short burst stays live");
    for (int i = 1; i <= 8; ++i)
        expect(!mode.begin(2 * accelerated + i * period, period), "Paced callbacks stay live");
    expect(!mode.observing(), "A paced restart closes the probe");

    mode.stop();
    mode.setBlockSize();
    mode.start();
    for (int i = 0; i < 3; ++i)
        expect(!mode.begin(i * accelerated, period), "Require three accelerated intervals");
    expect(mode.begin(3 * accelerated, period), "The third accelerated interval enables offline rendering");
    expect(mode.begin(100 * period, period), "The confirmed mode survives a preroll pause");

    mode.stop();
    expect(!mode.observing(), "Stopping ends the active render");
    mode.start();
    expect(!mode.begin(101 * period, period), "A restart without a new block size resumes live rendering");
    return failures ? 1 : 0;
}
