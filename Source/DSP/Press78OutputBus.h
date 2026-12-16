// Fixed48k output reference, preserving the established modeled instrument.
// This is an engineering timebase choice, not a Yamaha hardware sample rate.
#pragma once
#include "Press78Engine.h"
#include "ProtocodusDSP/Math/Builtins.h"
#include "ProtocodusDSP/Math/Simd.h"
#include "ProtocodusDSP/Oversampling/PolyphaseResampler.h"
#include "ProtocodusDSP/Oversampling/RateBridge.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace press78::output_bus_detail {
using GridPosition = protocodus::dsp::oversampling::GridPosition;
inline double validRate(double fs) noexcept {
    return protocodus::dsp::math::IsFinite(fs) ? std::max(8000., std::min(192000., fs)) : 48000.;
}
inline GridPosition physicalPosition(std::uint64_t frame, double fs) noexcept {
    return protocodus::dsp::oversampling::ComputeGridPosition(frame, validRate(fs), 48000ULL);
}

// Streaming stereo polyphase Kaiser-sinc output resampler (48 kHz -> host rate)
// backed by ProtocodusDSP::PolyphaseResampler (ResamplerQuality::Mastering):
// - MaxTaps = 144 covers untruncated Mastering at 44.1 kHz (140 taps, beta=12.5)
//   and all upsampling rates >= 48 kHz (128 taps, beta=12.5, ~122 dB stopband).
// - Phases = 160 covers exact integer rational stepping (L <= 147) for every
//   standard host rate (8 / 11.025 / 16 / 22.05 / 24 / 32 / 44.1 / 88.2 / 96 /
//   176.4 / 192 kHz), with linear sub-phase interpolation for arbitrary rates.
// - Exact 48 kHz zero-latency bypass; O(1) audio-thread-safe reset(); zero heap
//   allocations; libm-free; alignof <= 8.
class OutputSRC {
public:
    static constexpr std::size_t kMaxTaps = 144u;
    static constexpr std::size_t kPhases = 160u;
    using Resampler = protocodus::dsp::oversampling::PolyphaseResampler<
        protocodus::dsp::math::Double2, kMaxTaps, kPhases>;

    void prepare(double fs) noexcept {
        rate_ = validRate(fs);
        direct_ = (rate_ == 48000.0);
        if (!direct_) {
            resampler_.Prepare(48000.0, rate_,
                               protocodus::dsp::oversampling::ResamplerQuality::Mastering);
        } else {
            resampler_.Reset();
        }
        inputFrames_ = 0u;
    }

    // Strictly O(1) audio-thread-safe reset (lazy horizon in PolyphaseResampler).
    void reset() noexcept {
        resampler_.Reset();
        inputFrames_ = 0u;
    }

    void clearHistory() noexcept {
        resampler_.Reset();
    }

    [[nodiscard]] bool isDirect() const noexcept { return direct_; }
    [[nodiscard]] double rate() const noexcept { return rate_; }
    [[nodiscard]] std::uint64_t inputFrames() const noexcept { return inputFrames_; }
    [[nodiscard]] int halfDelay() const noexcept {
        return direct_ ? 0 : static_cast<int>(resampler_.ActiveTaps() / 2u);
    }
    [[nodiscard]] double groupDelayInputSamples() const noexcept {
        return direct_ ? 0.0 : resampler_.GroupDelayInputSamples();
    }
    [[nodiscard]] double groupDelayOutputSamples() const noexcept {
        return direct_ ? 0.0 : resampler_.GroupDelayOutputSamples();
    }
    [[nodiscard]] std::size_t activeTaps() const noexcept {
        return direct_ ? 0u : resampler_.ActiveTaps();
    }
    [[nodiscard]] bool isExactRational() const noexcept {
        return direct_ ? true : resampler_.IsExactRational();
    }
    [[nodiscard]] bool isSilent() const noexcept {
        return direct_ ? true : resampler_.IsSilent();
    }

    [[nodiscard]] protocodus::dsp::oversampling::ResampleCounts process(
        const protocodus::dsp::math::Double2* in, std::size_t inFrames,
        protocodus::dsp::math::Double2* out, std::size_t maxOutFrames) noexcept
    {
        if (direct_) {
            protocodus::dsp::oversampling::ResampleCounts counts {};
            if (out == nullptr || maxOutFrames == 0u || in == nullptr || inFrames == 0u)
                return counts;
            const std::size_t n = std::min(inFrames, maxOutFrames);
            for (std::size_t i = 0u; i < n; ++i) {
                const double l = protocodus::dsp::math::IsFinite(in[i].v[0]) ? in[i].v[0] : 0.0;
                const double r = protocodus::dsp::math::IsFinite(in[i].v[1]) ? in[i].v[1] : 0.0;
                out[i] = protocodus::dsp::math::Double2::Of(l, r);
            }
            counts.consumed = n;
            counts.produced = n;
            inputFrames_ += n;
            return counts;
        }
        const auto counts = resampler_.Process(in, inFrames, out, maxOutFrames);
        inputFrames_ += counts.consumed;
        return counts;
    }

private:
    Resampler resampler_ {};
    double rate_ = 48000.0;
    std::uint64_t inputFrames_ = 0u;
    bool direct_ = true;
};

static_assert(alignof(OutputSRC) <= 8, "OutputSRC alignment must stay <= 8 bytes for Rack heap");

class FixedOutputBus {
public:
    FixedOutputBus() noexcept { prepare(48000.); }
    void prepare(double fs) noexcept {
        rate_ = validRate(fs);
        direct_ = (rate_ == 48000.);
        engine_.prepare(48000.);
        src_.prepare(rate_);
        frame_ = 0u;
    }
    void reset() noexcept {
        engine_.reset();
        src_.reset();
        frame_ = 0u;
    }
    void setPatch(const Patch& p, bool live = false) noexcept { engine_.setPatch(p, live); }
    void setControls(const Controls& c) noexcept { engine_.setControls(c); }
    void setChorusTime(double time) noexcept { engine_.setChorusTime(time); }
    void noteOn(int note, int velocity, int source = 0) noexcept { engine_.noteOn(note, velocity, source); }
    void noteOff(int note, int source = 0) noexcept { engine_.noteOff(note, source); }
    void sustainPedal(bool value) noexcept { engine_.sustainPedal(value); }
    void sustainController(int value) noexcept { engine_.sustainController(value); }
    void allNotesOff() noexcept { engine_.allNotesOff(); }
    void allSoundOff() noexcept {
        engine_.allSoundOff();
        src_.clearHistory();
    }
    void process(float* left, float* right, std::size_t count) noexcept {
        if (count == 0u) return;
        if (direct_) {
            engine_.process(left, right, count);
            frame_ += count;
            return;
        }

        constexpr std::size_t kChunk = 64u;
        float engL[kChunk];
        float engR[kChunk];
        protocodus::dsp::math::Double2 inStereo[kChunk];
        protocodus::dsp::math::Double2 outStereo[kChunk];

        std::size_t done = 0u;
        while (done < count) {
            const std::size_t want = std::min(kChunk, count - done);
            std::size_t produced = 0u;

            // Emit any output frames that need zero new 48 kHz engine ticks
            // (common when upsampling at 88.2 / 96 / 176.4 / 192 kHz).
            {
                const auto c = src_.process(nullptr, 0u, outStereo, want);
                produced += c.produced;
            }

            while (produced < want) {
                // Since the previous src_.process() stopped with produced < want,
                // PolyphaseResampler is guaranteed to need >= 1 engine frame for
                // the next output frame. Computing a strict lower bound guarantees
                // every generated engine frame is consumed (exact block-size
                // invariance and exact host-frame event timing).
                const std::size_t rem = want - produced;
                std::size_t batch = 1u;
                if (rem > 1u) {
                    const double est = protocodus::dsp::math::Floor(
                        static_cast<double>(rem - 1u) * (48000.0 / rate_));
                    if (est >= 2.0) {
                        const auto bounded = static_cast<std::size_t>(est);
                        batch = std::min(kChunk, bounded);
                    }
                }

                engine_.process(engL, engR, batch);
                for (std::size_t k = 0u; k < batch; ++k) {
                    inStereo[k] = protocodus::dsp::math::Double2::Of(
                        static_cast<double>(engL[k]), static_cast<double>(engR[k]));
                }

                const auto c = src_.process(inStereo, batch,
                                            outStereo + produced, rem);
                produced += c.produced;

                if (c.consumed == 0u && c.produced == 0u) {
                    // The resampler is stuck: silence the rest of this batch and leave the loop.
                    for (std::size_t k = produced; k < want; ++k)
                        outStereo[k] = protocodus::dsp::math::Double2::Splat(0.0);
                    break;
                }
            }

            for (std::size_t k = 0u; k < want; ++k) {
                const float l = static_cast<float>(outStereo[k].v[0]);
                const float r = static_cast<float>(outStereo[k].v[1]);
                if (left) left[done + k] = l;
                if (right) right[done + k] = r;
            }
            done += want;
            frame_ += want;
        }
    }
    std::size_t activeVoices() const noexcept { return engine_.activeVoices(); }
    double sampleRate() const noexcept { return rate_; }
    double nominalLatencySeconds() const noexcept {
        return (static_cast<double>(Press78Engine::kResamplerDelay)
                + (direct_ ? 0.0 : static_cast<double>(src_.halfDelay())))
               / 48000.0;
    }
    int latencySamples() const noexcept {
        if (direct_) return engine_.latencySamples();
        return protocodus::dsp::oversampling::ExactLatencySamples(
            rate_, 48000ULL, Press78Engine::kResamplerDelay + src_.halfDelay());
    }
    int OutputLatencySamples() const noexcept { return latencySamples(); }
    const Patch& patch() const noexcept { return engine_.patch(); }
    const Controls& controls() const noexcept { return engine_.controls(); }
    int effectivePitchModel() const noexcept { return engine_.effectivePitchModel(); }
    int effectiveSustainMode() const noexcept { return engine_.effectiveSustainMode(); }
    int effectiveKeyLevelModel() const noexcept { return engine_.effectiveKeyLevelModel(); }
    int effectiveAllocationModel() const noexcept { return engine_.effectiveAllocationModel(); }
    // Diagnostic counters: actual generated frames, not intended timestamps.
    std::uint64_t nextPhysicalFrame() const noexcept { return direct_ ? frame_ : src_.inputFrames(); }
    std::uint64_t hostFrame() const noexcept { return frame_; }
private:
    Press78Engine engine_{};
    OutputSRC src_{};
    double rate_ = 48000.;
    std::uint64_t frame_ = 0u;
    bool direct_ = true;
};
static_assert(alignof(FixedOutputBus) <= 8, "FixedOutputBus alignment must stay <= 8 bytes for Rack heap");
static_assert(sizeof(FixedOutputBus) <= 393216, "Output bus exceeds 384 KiB instance budget");
}

namespace press78 {
// Software output protection only. This is not Yamaha/DAC distortion.
class Press78OutputBus : public output_bus_detail::FixedOutputBus {
public:
    static constexpr std::size_t kMaxVoices = Press78Engine::kMaxVoices;
    static constexpr double kInternalRate = Press78Engine::kInternalRate;
    static constexpr int kResamplerDelay = Press78Engine::kResamplerDelay;
    void prepare(double rate) noexcept { output_bus_detail::FixedOutputBus::prepare(rate); clearCounts(); }
    void reset() noexcept { output_bus_detail::FixedOutputBus::reset(); clearCounts(); }
    static float protectedSample(float value, bool enabled) noexcept {
        if (!protocodus::dsp::math::IsFinite(value)) return 0;
        return enabled ? std::max(-1.f, std::min(1.f, value)) : value;
    }
    void process(float* left, float* right, std::size_t frames) noexcept {
        if (frames == 0u) return;
        if (sampleRate() == 48000.) {
            output_bus_detail::FixedOutputBus::process(left, right, frames);
            return;
        }
        constexpr std::size_t kChunk = 64u;
        float bufL[kChunk];
        float bufR[kChunk];
        std::size_t done = 0u;
        while (done < frames) {
            const std::size_t n = std::min(kChunk, frames - done);
            output_bus_detail::FixedOutputBus::process(bufL, bufR, n);
            for (std::size_t i = 0u; i < n; ++i) {
                const float l = protect(bufL[i]);
                const float r = protect(bufR[i]);
                if (left) left[done + i] = l;
                if (right) right[done + i] = r;
            }
            done += n;
        }
    }
    std::uint64_t clippedChannels() const noexcept { return clipped_; }
    std::uint64_t nonfiniteFaults() const noexcept { return nonfinite_; }
    double maximumClipDelta() const noexcept { return delta_; }
private:
    std::uint64_t clipped_ = 0u, nonfinite_ = 0u;
    double delta_ = 0.0;
    void clearCounts() noexcept { clipped_ = nonfinite_ = 0u; delta_ = 0.0; }
    float protect(float value) noexcept {
        if (!protocodus::dsp::math::IsFinite(value)) { ++nonfinite_; return 0; }
        const auto result = protectedSample(value, controls().outputLimit);
        if (result != value) {
            ++clipped_;
            delta_ = std::max(delta_, protocodus::dsp::math::Abs(static_cast<double>(value) - result));
        }
        return result;
    }
};
static_assert(alignof(Press78OutputBus) <= 8, "Press78OutputBus alignment must stay <= 8 bytes for Rack heap");
static_assert(sizeof(Press78OutputBus) <= 393216, "Output bus exceeds 384 KiB instance budget");
}
