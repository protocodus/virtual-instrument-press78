#pragma once
#include "RecordedChorusProfile.h"
#include "ProtocodusDSP/Filters/DelayLine.h"
#include "ProtocodusDSP/Math/Builtins.h"
#include "ProtocodusDSP/Math/FastMath.h"
#include <cstddef>

namespace press78 {
// Causal v3 effective transfer. The input is a proposed recorded mid, not
// established raw chip voltage. This standalone fixture and the native engine
// use the same delay law. No nonlinearities or noise are attributed to hardware.
class RecordedChorus {
public:
    static constexpr std::size_t kDelaySize = 4096;
    void prepare(double sampleRate, double startSeconds = 0.0) noexcept {
        sampleRate_ = finiteClamp(sampleRate, 8000.0, 192000.0, 48000.0);
        reset(startSeconds);
    }
    void reset(double startSeconds = 0.0) noexcept {
        delay_.Clear(); samples_ = 0;
        // A bounded capture coordinate; ordinary playback starts at0. Changing
        // rate after reset retains phase, matching a continuously running LFO.
        startSeconds = finiteClamp(startSeconds, -1e6, 1e6, 0.0);
        phase_ = wrapPhase(protocodus::dsp::math::kTwoPi * rate_ * startSeconds);
        if (phase_ < 0.0) phase_ += protocodus::dsp::math::kTwoPi;
        if (phase_ >= protocodus::dsp::math::kTwoPi) phase_ -= protocodus::dsp::math::kTwoPi;
    }
    void setParameters(double rateHz, double fundamentalDepthMs) noexcept {
        rate_ = finiteClamp(rateHz, 0.05, 8.0, RecordedChorusProfile::rateHz);
        depth_ = finiteClamp(fundamentalDepthMs, 0.0, 8.0, RecordedChorusProfile::depthMs);
    }
    static double delayMilliseconds(double phase, double fundamentalDepthMs) noexcept {
        return delayMillisecondsFromTrig(protocodus::dsp::math::Sin(phase), protocodus::dsp::math::Cos(phase), fundamentalDepthMs);
    }
    static double delayMillisecondsFromTrig(double s, double c, double fundamentalDepthMs) noexcept {
        using P = RecordedChorusProfile;
        const double scale = fundamentalDepthMs / P::depthMs;
        // Deep settings are a documented creative extension: increase the mean
        // enough to retain the profile's conservative positive-delay bound.
        // At/below reference depth the measured mean remains unchanged.
        const double mean = P::meanMs + protocodus::dsp::math::Max(0.0, scale - 1.0) * P::excursionBoundMs;
        return mean + scale * (P::sin1Ms*s + P::cos1Ms*c
                              + P::sin2Ms*(2.0*s*c) + P::cos2Ms*(c*c-s*s));
    }
    static double side(double mid, double wet) noexcept {
        return RecordedChorusProfile::wetGain * wet + RecordedChorusProfile::midLeakGain * mid;
    }
    void process(double input, double& left, double& right) noexcept {
        if (!protocodus::dsp::math::IsFinite(input)) input = 0.0;
        delay_.Write(input);
        const double samples = delayMilliseconds(phase_, depth_) * 0.001 * sampleRate_;
        const double wet = samples > static_cast<double>(samples_) ? 0.0 : delay_.ReadLinear(samples);
        const double s = side(input, wet);
        left = input + s; right = input - s;
        ++samples_;
        phase_ = wrapPhase(phase_ + protocodus::dsp::math::kTwoPi * rate_ / sampleRate_);
    }
private:
    static double wrapPhase(double x) noexcept {
        constexpr double tau = protocodus::dsp::math::kTwoPi;
        if (x >= 0.0 && x < tau) return x;
        if (x >= tau && x < 2.0 * tau) return x - tau;
        double r = x - tau * protocodus::dsp::math::Trunc(x / tau);
        if (x >= 0.0) {
            if (r < 0.0) r += tau;
            if (r >= tau) r -= tau;
        }
        return r;
    }
    static double finiteClamp(double x, double lo, double hi, double fallback) noexcept {
        return protocodus::dsp::math::IsFinite(x) ? protocodus::dsp::math::Clamp(x, lo, hi) : fallback;
    }
    protocodus::dsp::filters::DelayLine<double, kDelaySize> delay_{};
    std::size_t samples_ = 0;
    double sampleRate_ = 48000.0, phase_ = 0.0;
    double rate_ = RecordedChorusProfile::rateHz, depth_ = RecordedChorusProfile::depthMs;
};
} // namespace press78
