// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace modavd::fg {

// Queue policy only; caller owns a short state mutex. No GPU calls, sleeping,
// or OS handles here. One producer and one presentation worker.
template<std::size_t Count>
class FrameRing {
public:
    static constexpr auto None=(std::numeric_limits<std::size_t>::max)();
    enum class State : uint8_t { Free, Recording, Ready, Presenting, Retired };
    struct Job {
        uint64_t sequence=0, predecessor=0;
        uint64_t generationFence=0, presentationFence=0;
        float periodMs=0;
        bool interpolated=false;
    };
    struct Slot { State state=State::Free; Job job{}; };
    struct Stats {
        uint64_t ingress=0,accepted=0,generationBusy=0,ringBusy=0,evictedReal=0,
                 deliveredReal=0,deliveredGenerated=0,skippedGenerated=0,
                 droppedReal=0,stoppedReal=0,failedReal=0;
    };

    uint64_t incoming() {return ++stats_.ingress;}
    void rejectGeneration(){++stats_.generationBusy;}
    void reap(uint64_t generationDone,uint64_t presentationDone){
        for(auto& slot:slots_)
            if(slot.state==State::Retired && slot.job.generationFence<=generationDone &&
               slot.job.presentationFence<=presentationDone)slot={};
    }
    std::optional<std::size_t> acquire(uint64_t generationDone,uint64_t presentationDone){
        if(stopped_)return {};
        reap(generationDone,presentationDone);
        for(std::size_t i=0;i<Count;++i)
            if(slots_[i].state==State::Free){slots_[i].state=State::Recording;return i;}
        // Only pending, GPU-complete work can be replaced under real capacity
        // pressure. Never overwrite a presenting or GPU-in-flight surface.
        std::size_t oldest=None;
        for(std::size_t i=0;i<Count;++i){
            const auto& slot=slots_[i];
            if(slot.state==State::Ready && slot.job.generationFence<=generationDone &&
               (oldest==None||slot.job.sequence<slots_[oldest].job.sequence))oldest=i;
        }
        if(oldest==None){++stats_.ringBusy;return {};}
        ++stats_.evictedReal;
        stats_.skippedGenerated+=slots_[oldest].job.interpolated;
        slots_[oldest]={State::Recording,{}};
        return oldest;
    }
    // On a recording failure, GPU work may have been submitted; caller must
    // supply the applicable fence and never release it prematurely.
    void abandon(std::size_t i,uint64_t generationFence){
        auto& slot=slots_[i];slot={State::Retired,{0,0,generationFence,0,0,false}};
        ++stats_.failedReal;
    }
    void publish(std::size_t i,const Job& job){
        auto& slot=slots_[i];
        ++stats_.accepted;
        if(stopped_){
            slot={State::Retired,job};
            ++stats_.stoppedReal;stats_.skippedGenerated+=job.interpolated;
        }else slot={State::Ready,job};
    }
    std::optional<std::size_t> take(){
        if(stopped_)return {};
        std::size_t oldest=None;
        for(std::size_t i=0;i<Count;++i){
            const auto& slot=slots_[i];
            if(slot.state==State::Ready &&
               (oldest==None||slot.job.sequence<slots_[oldest].job.sequence))oldest=i;
        }
        if(oldest==None)return {};
        slots_[oldest].state=State::Presenting;return oldest;
    }
    bool hasReady()const{
        for(const auto& slot:slots_)if(slot.state==State::Ready)return true;
        return false;
    }
    bool active()const{
        for(const auto& slot:slots_)
            if(slot.state==State::Recording||slot.state==State::Ready||slot.state==State::Presenting)return true;
        return false;
    }
    bool shouldInterpolate(std::size_t i)const{
        const auto& slot=slots_[i];
        const auto& job=slot.job;
        // A queued successor does not invalidate this real anchor pair. Keep
        // FIFO generation unless the history is actually missing or stopping.
        return slot.state==State::Presenting&&!stopped_&&job.interpolated&&
               job.predecessor==lastDeliveredReal_;
    }
    void retire(std::size_t i,uint64_t presentationFence,bool generatedDelivered,bool realDelivered){
        auto& slot=slots_[i];const auto job=slot.job;
        if(generatedDelivered)++stats_.deliveredGenerated;
        else stats_.skippedGenerated+=job.interpolated;
        if(realDelivered){++stats_.deliveredReal;lastDeliveredReal_=job.sequence;}
        else if(stopped_)++stats_.stoppedReal;
        else ++stats_.droppedReal;
        slot.job.presentationFence=presentationFence;
        slot.state=State::Retired;
    }
    void stop(){
        stopped_=true;
        for(auto& slot:slots_)if(slot.state==State::Ready){
            ++stats_.stoppedReal;stats_.skippedGenerated+=slot.job.interpolated;
            slot.state=State::Retired;
        }
    }
    bool stopped()const{return stopped_;}
    const Slot& slot(std::size_t i)const{return slots_[i];}
    Stats stats()const{return stats_;}
private:
    std::array<Slot,Count> slots_{};
    Stats stats_{};
    uint64_t lastDeliveredReal_=0;
    bool stopped_=false;
};
}
