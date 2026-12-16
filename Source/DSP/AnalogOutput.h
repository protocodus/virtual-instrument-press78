#pragma once
#include <array>
#include <cstddef>
#include "FastMath.h"
#include "ProtocodusDSP/Filters/Biquad.h"

namespace press78 {
// Generated from the frozen Python MNA: PSS480 buffer/preamp, volume-pot top,
// with the 4558DV (NJM4558) 47k/220pF active mixer stage shared by the
// PSS-780 XE422 AM board (Docs/research/target-am-board-2026-10-19.md).
// Six stable SOS implement trapezoidal integration of the linear circuit.
class AnalogOutput {
public:
    void prepare(double sampleRate) noexcept {
        const double ratio=sampleRate/48000.0;
        for(unsigned n=0;n<6;++n) {
            const auto& s=reference_[n];
            std::array<double,6> t{};
            if(sampleRate==48000.0)t=s;
            else for(unsigned j=0;j<2;++j) {
                const unsigned k=j*3;
                const double p=s[k]+s[k+1]+s[k+2];
                const double q=2.0*(s[k]-s[k+2])*ratio;
                const double r=(s[k]-s[k+1]+s[k+2])*ratio*ratio;
                t[k]=p+q+r;t[k+1]=2.0*(p-r);t[k+2]=p-q+r;
            }
            protocodus::dsp::filters::Biquad section{};
            section.b0=t[0]/t[3];
            section.b1=t[1]/t[3];
            section.b2=t[2]/t[3];
            section.a1=t[4]/t[3];
            section.a2=t[5]/t[3];
            stages_[n/2].Set(static_cast<int>(n%2),section);
        }
        reset();
    }
    void reset() noexcept {for(auto& s:stages_)s.Clear();silent_=true;}
    double process(double input) noexcept {
        if(silent_) {
            if(input==0.0)return 0.0;
            silent_=false;
        }
        return processActive(input);
    }
    void processBlock(double* buf,std::size_t count) noexcept {
        if(count==0)return;
        if(silent_) {
            std::size_t first=0;
            while(first<count&&buf[first]==0.0)++first;
            if(first==count)return;
            silent_=false;
            buf+=first;
            count-=first;
        }
        if(count==1) {
            buf[0]=processActive(buf[0]);
            return;
        }
        const bool lastInputZero=buf[count-1]==0.0;
        protocodus::dsp::filters::ProcessCascade(stages_.data(),6,buf,buf,count);
        if(lastInputZero) {
            bool silent=true;
            for(auto& stage:stages_) {
                for(int lane=0;lane<2;++lane) {
                    if(silent&&fast_math::settled(stage.z1.v[lane])&&fast_math::settled(stage.z2.v[lane])) {
                        stage.z1.v[lane]=0.0;
                        stage.z2.v[lane]=0.0;
                    }
                    silent=silent&&stage.z1.v[lane]==0.0&&stage.z2.v[lane]==0.0;
                }
            }
            silent_=silent;
        }
    }
private:
    double processActive(double input) noexcept {
        // A section settles once its input is exactly zero (FastMath.h).
        bool silent=input==0.0;
        for(auto& stage:stages_) {
            for(int lane=0;lane<2;++lane) {
                if(input==0.0&&fast_math::settled(stage.z1.v[lane])&&fast_math::settled(stage.z2.v[lane])) {
                    stage.z1.v[lane]=0.0;
                    stage.z2.v[lane]=0.0;
                }
                silent=silent&&stage.z1.v[lane]==0.0&&stage.z2.v[lane]==0.0;
                input=protocodus::dsp::filters::detail::StepCascadeLane(stage,lane,input);
            }
        }
        silent_=silent;
        return input;
    }
    inline static constexpr std::array<std::array<double,6>,6> reference_{{
        {{-0.15630321445278808,-0.31260760361041695,-0.15630438916646072,1,-0.021595474976414133,0.00011659113454449005}},
        {{1,2,1,1,0.63244408460683266,-0.353671851682403}},
        {{1,1.9901466706493385,0.99014674464605468,1,1.9803083725103126,0.98040531255861096}},
        {{1,-1.9958376186008548,0.99584194995558706,1,-1.9958363777513919,0.99584071168939581}},
        {{1,-1.0087161022968898,0.010774701674926697,1,-1.9958390522814606,0.99584338065338618}},
        {{1,-2.0000000000002078,1.0000000000002078,1,-0.0092480660558986738,-0.98898866376056971}}
    }};
    std::array<protocodus::dsp::filters::BiquadCascade2,3> stages_{};
    bool silent_=true;
};
} // namespace press78
