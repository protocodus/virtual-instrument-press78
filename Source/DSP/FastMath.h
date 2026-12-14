#pragma once
#include "ProtocodusDSP/Math/Builtins.h"

namespace press78::fast_math {

// A filter section whose input is exactly zero and whose states are all
// below this has settled: its states are cleared together, so it outputs
// exact zeros until its input returns, and a cascade settles section by
// section into its silent path. Otherwise IIR tails decay forever into
// denormals, which cost several times the arithmetic without flush-to-zero
// and, by round-to-nearest, can stick there. (Clearing states one at a time
// would not do: a resonant section amplifies each clearing into a floor
// that never settles.) The clearing moves the double signal once, by under
// 1e-60 times the gain from the section's state to the output (under 1e5
// for the slowest poles here) and every later gain (under 600: Volume, the
// amplifier, the Rack's +48 dB trim): far below the smallest float, so the
// float output keeps its value, at most -0 becoming +0.
inline constexpr double kSettledState = 1e-60;
inline bool settled(double state) noexcept { return protocodus::dsp::math::Abs(state) < kSettledState; }

} // namespace press78::fast_math
