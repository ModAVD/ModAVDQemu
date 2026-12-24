#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
namespace modavd {
class FsrSwapchain {
public:
 FsrSwapchain();
 ~FsrSwapchain();
 bool open(HWND hwnd,unsigned width,unsigned height,const std::wstring& sdkDir,bool enable=true);
 // CPU RGB888/RGBA8888 source upload; output presentation stays GPU-native.
 bool present(const uint8_t* pixels,size_t stride,float deltaMs,bool reset=false,bool rgb888=false);
 // Cumulative real DXGI present count; retain last successful query on failure.
 uint32_t presentCount() const;
 bool drain();
 const char* error() const;
private:
 struct Impl;
 std::unique_ptr<Impl> impl;
 std::string failure;
};
}
