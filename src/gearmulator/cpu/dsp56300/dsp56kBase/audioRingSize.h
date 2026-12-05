#pragma once

#include <cstdint>

namespace dsp56k
{
	// Xenia processes 128 host frames at a time. The XT hardware path bounds
	// larger requests, and extra device latency uses at most half the ring.
	inline constexpr uint32_t g_audioRingSize = 2048;
	inline constexpr uint32_t g_audioStartupFrames = 64;
}
