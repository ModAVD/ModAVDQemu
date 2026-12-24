// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstddef>
namespace modavd {
// Existing source RGB is already in CPU memory for upload; read at most 2304
// scattered samples. No additional GPU readback, texture copy, or allocation.
class HostSrSceneChange {
public:
 struct Decision{bool reset;float changedFraction,meanMaxDelta;};
 Decision observe(const uint8_t* p,size_t stride,unsigned w,unsigned h,bool rgb888){
  const unsigned bpp=rgb888?3:4;
  if(!p||!w||!h||stride<size_t(w)*bpp){valid=false;return {true,1,255};}
  const bool first=!valid||w!=width||h!=height;unsigned count=0,changed=0,sum=0;
  for(unsigned gy=0;gy<36;gy++)for(unsigned gx=0;gx<64;gx++){
   // Stratified, fixed, non-periodic jitter of sample locations. This is
   // only a CPU scene-change statistic, unrelated to DLSS shader jitter.
   unsigned hash=(gx*73856093u)^(gy*19349663u);
   const unsigned x=unsigned((uint64_t(gx*256+(hash&127)+64)*w)/(64u*256u));
   const unsigned y=unsigned((uint64_t(gy*256+((hash>>8)&127)+64)*h)/(36u*256u));
   const uint8_t* src=p+size_t((std::min)(y,h-1))*stride+size_t((std::min)(x,w-1))*bpp;
   auto& old=samples[count++];unsigned delta=0;
   for(unsigned k=0;k<3;k++){unsigned d=unsigned(src[k])>old[k]?unsigned(src[k])-old[k]:old[k]-unsigned(src[k]);delta=(std::max)(delta,d);old[k]=src[k];}
   changed+=delta>=12;sum+=delta;
  }
  valid=true;width=w;height=h;
  const float fraction=float(changed)/count, mean=float(sum)/count;
  // Strong global texture changes must not retain history with zero actual
  // guest motion. Local UI changes still use the GPU per-pixel bias mask.
  return {first||fraction>=.10f||mean>=8.f,fraction,mean};
 }
 void clear(){valid=false;}
private:
 bool valid=false;unsigned width=0,height=0;
 std::array<std::array<uint8_t,3>,64*36> samples{};
};
}
