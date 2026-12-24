// SPDX-License-Identifier: Apache-2.0
#pragma once
namespace modavd {
// DLSS operates on the cadence of real anchors actually submitted to its
// proxy, not on how many source images the latest-frame mailbox overwrote.
struct DlssCadenceDecision { float periodMs; bool reset; };
class DlssAcceptedCadence {
public:
    constexpr DlssCadenceDecision evaluate(float arrivalDeltaMs,bool first) const noexcept {
        if(first||!(arrivalDeltaMs>=1.f&&arrivalDeltaMs<=100.f))
            return {16.667f,true};
        return {arrivalDeltaMs,expected>0.f&&
                (arrivalDeltaMs>expected*1.8f||arrivalDeltaMs<expected*.5f)};
    }
    constexpr void accepted(DlssCadenceDecision d) noexcept {
        // A real cadence change resets history once, then establishes a new
        // baseline. Never cling to the old pre-overload 60/120 Hz estimate.
        expected=d.reset||expected==0.f?d.periodMs:.85f*expected+.15f*d.periodMs;
    }
    constexpr void clear() noexcept {expected=0.f;}
private:
    float expected=0.f;
};
constexpr bool dlssCadenceRegression() {
    DlssAcceptedCadence c;
    const auto first=c.evaluate(16.667f,true);
    if(!first.reset)return false;
    c.accepted(first);
    const auto transition=c.evaluate(50.f,false);
    if(!transition.reset)return false;
    c.accepted(transition);
    for(unsigned i=0;i<8;++i){
        const auto stable=c.evaluate(50.f,false);
        if(stable.reset)return false;
        c.accepted(stable);
    }
    // Invalid clock and prolonged interruption still reset.
    if(!c.evaluate(101.f,false).reset||!c.evaluate(0.f,false).reset)return false;
    c.clear();
    return c.evaluate(16.667f,true).reset;
}
static_assert(dlssCadenceRegression());
}
