#pragma once
#include "ProtocodusDSP/Math/Builtins.h"
#include "ProtocodusDSP/Math/FastMath.h"
#include <cmath>

// Inline kernels for the engine's per-tick transcendentals. They replace a
// libm call (out of line, and in the Rack's -fno-builtin build the SDK's own
// software routine) by a few dozen inline operations. Each differs from libm
// by at most a few units in the last place; the maximum error over its domain
// is written beside it (swept against glibc on 2^24 points, 2026-10-29).
// A one-ulp error in every oscillator stays below -180 dB on every shipped
// Rack patch (Docs/benchmarks/cpu-2026-10-29.md).
namespace press78::fast_math {

// Exact: the same IEEE operation as std::, spelled as the compiler builtin.
// Under the Rack's -fno-builtin the SDK's libc++ turns std::abs, isfinite,
// floor and copysign into out-of-line library calls; on the per-sample path
// that call is most of their cost. MSVC has no __builtin_ forms.
inline double abs(double x) noexcept { return protocodus::dsp::math::Abs(x); }
inline bool isfinite(double x) noexcept { return protocodus::dsp::math::IsFinite(x); }
inline double floor(double x) noexcept { return protocodus::dsp::math::Floor(x); }
inline double copysign(double x, double y) noexcept { return protocodus::dsp::math::Copysign(x, y); }

// std::round on finite doubles, bit for bit (150M random and edge values,
// 2026-11-05): half away from zero, -0 for (-0.5, -0]. Under the
// Rack's -fno-builtin, and on x86-64 without SSE4.1 in any build, round is a
// library call. Every double of magnitude 2^52 or more (and NaN and the
// infinities) is already integral and returned as it is; below that the
// conversion truncates and x - t is exact.
inline double round(double x) noexcept {
    if (!(abs(x) < 4503599627370496.0)) return x;
    double t = static_cast<double>(static_cast<long long>(x));
    if (abs(x - t) >= 0.5) t += copysign(1.0, x);
    return copysign(t, x);
}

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
inline bool settled(double state) noexcept { return abs(state) < kSettledState; }

inline double sin(double x) noexcept { return protocodus::dsp::math::Sin(x); }
inline double cos(double x) noexcept { return protocodus::dsp::math::Cos(x); }

// 10^(-db/20): Press78 passes attenuation in dB, whereas DecibelsToGain expects gain in dB.
inline double dbToGain(double db) noexcept { return protocodus::dsp::math::DecibelsToGain(-db); }

inline double exp2(double y) noexcept { return protocodus::dsp::math::Exp2(y); }

} // namespace press78::fast_math
