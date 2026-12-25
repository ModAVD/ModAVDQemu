// SPDX-License-Identifier: Apache-2.0
#include "host-optical-flow.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
#include <wrl/client.h>

#include "upsample_clear_cs.h"
#include "upsample_prep_cs.h"
#include "upsample_mvec_cs.h"
#include "of_build_luma_cs.h"
#include "of_downsample_cs.h"
#include "of_match_cs.h"
#include "of_fallback_upsample_cs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace modavd {
namespace {
using Microsoft::WRL::ComPtr;

constexpr auto kSrvState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kUavState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

uint32_t alignUp(uint32_t v, uint32_t a) noexcept {
    return ((v + a - 1u) / a) * a;
}

void addBarrier(ID3D12GraphicsCommandList* list,
                ID3D12Resource* res,
                D3D12_RESOURCE_STATES from,
                D3D12_RESOURCE_STATES to) noexcept {
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &b);
}

void addUavBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* res) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    list->ResourceBarrier(1, &b);
}

struct UniqueNtHandle {
    HANDLE h = nullptr;
    UniqueNtHandle() noexcept = default;
    explicit UniqueNtHandle(HANDLE handle) noexcept : h(handle) {}
    ~UniqueNtHandle() { reset(); }
    UniqueNtHandle(const UniqueNtHandle&) = delete;
    UniqueNtHandle& operator=(const UniqueNtHandle&) = delete;
    void reset() noexcept {
        if (h) {
            CloseHandle(h);
            h = nullptr;
        }
    }
};

struct UpsampleParams {
    uint32_t width;
    uint32_t height;
    uint32_t ofW;
    uint32_t ofH;
    uint32_t gridW;
    uint32_t gridH;
    uint32_t gridSize;
    uint32_t depthReversed;
    uint32_t resetHistory;
    float flowSign;
    float sigmaZ;
    float pad0;
};

struct FallbackParams {
    uint32_t width;
    uint32_t height;
    uint32_t srcW;
    uint32_t srcH;
    uint32_t dstW;
    uint32_t dstH;
    uint32_t gw;
    uint32_t gh;
    uint32_t prevGw;
    uint32_t prevGh;
    uint32_t searchRadius;
    uint32_t doSubpixel;
    uint32_t depthReversed;
    uint32_t resetHistory;
    float sigmaZ;
    float pad0;
};

// Descriptor table layout (20 descriptors per slot? Keep one shared heap with fixed offsets):
// SRVs (0..11):
//   0: currentColor (per-call)
//   1: currentDepth (per-call)
//   2: previousColor
//   3: previousDepth
//   4: vkFlowGrid (R16G16_SINT)
//   5: curL0
//   6: prevL0
//   7: curL1
//   8: prevL1
//   9: curL2
//   10: prevL2
//   11: flowL2
//   12: flowL1
//   13: flowL0
// UAVs (14..26):
//   14: vkStagingLumaIn (R8_UNORM)
//   15..17: mvecSlots[0..2] (R32G32_FLOAT)
//   18: statsBuffer (RWStructuredBuffer<uint>)
//   19: curL0 UAV
//   20: prevL0 UAV
//   21: curL1 UAV
//   22: prevL1 UAV
//   23: curL2 UAV
//   24: prevL2 UAV
//   25: flowL2 UAV
//   26: flowL1 UAV
//   27: flowL0 UAV
enum DescSlot : uint32_t {
    kSrvCurColor = 0,
    kSrvCurDepth = 1,
    kSrvPrevColor = 2,
    kSrvPrevDepth = 3,
    kSrvVkFlowGrid = 4,
    kSrvCurL0 = 5,
    kSrvPrevL0 = 6,
    kSrvCurL1 = 7,
    kSrvPrevL1 = 8,
    kSrvCurL2 = 9,
    kSrvPrevL2 = 10,
    kSrvFlowL2 = 11,
    kSrvFlowL1 = 12,
    kSrvFlowL0 = 13,
    kUavVkLumaIn = 14,
    kUavMvec0 = 15,
    kUavMvec1 = 16,
    kUavMvec2 = 17,
    kUavStats = 18,
    kUavCurL0 = 19,
    kUavPrevL0 = 20,
    kUavCurL1 = 21,
    kUavPrevL1 = 22,
    kUavCurL2 = 23,
    kUavPrevL2 = 24,
    kUavFlowL2 = 25,
    kUavFlowL1 = 26,
    kUavFlowL0 = 27,
    kTotalDescs = 28
};

struct VkOfContext {
    HMODULE lib = nullptr;
    PFN_vkGetInstanceProcAddr gip = nullptr;
    PFN_vkGetDeviceProcAddr gdp = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue transferQueue = VK_NULL_HANDLE;
    VkQueue ofQueue = VK_NULL_HANDLE;
    uint32_t tfFamily = UINT32_MAX;
    uint32_t ofFamily = UINT32_MAX;
    uint32_t gridSize = 4;
    uint32_t ofW = 0, ofH = 0, gridW = 0, gridH = 0;
    bool directD3D12Of = false;

    VkPhysicalDeviceMemoryProperties memProps{};
    VkPhysicalDeviceOpticalFlowPropertiesNV ofProps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_PROPERTIES_NV};

    // Function pointers
#define VK_DECL(fn) PFN_##fn fn = nullptr;
    VK_DECL(vkCreateInstance)
    VK_DECL(vkDestroyInstance)
    VK_DECL(vkEnumeratePhysicalDevices)
    VK_DECL(vkGetPhysicalDeviceProperties2)
    VK_DECL(vkGetPhysicalDeviceFeatures2)
    VK_DECL(vkGetPhysicalDeviceQueueFamilyProperties)
    VK_DECL(vkEnumerateDeviceExtensionProperties)
    VK_DECL(vkGetPhysicalDeviceMemoryProperties)
    VK_DECL(vkGetPhysicalDeviceImageFormatProperties2)
    VK_DECL(vkGetPhysicalDeviceOpticalFlowImageFormatsNV)
    VK_DECL(vkCreateDevice)
    VK_DECL(vkDestroyDevice)
    VK_DECL(vkGetDeviceQueue)
    VK_DECL(vkDeviceWaitIdle)
    VK_DECL(vkAllocateMemory)
    VK_DECL(vkFreeMemory)
    VK_DECL(vkCreateImage)
    VK_DECL(vkDestroyImage)
    VK_DECL(vkGetImageMemoryRequirements)
    VK_DECL(vkBindImageMemory)
    VK_DECL(vkCreateImageView)
    VK_DECL(vkDestroyImageView)
    VK_DECL(vkCreateSemaphore)
    VK_DECL(vkDestroySemaphore)
    VK_DECL(vkImportSemaphoreWin32HandleKHR)
    VK_DECL(vkCreateCommandPool)
    VK_DECL(vkDestroyCommandPool)
    VK_DECL(vkAllocateCommandBuffers)
    VK_DECL(vkBeginCommandBuffer)
    VK_DECL(vkEndCommandBuffer)
    VK_DECL(vkCmdPipelineBarrier2)
    VK_DECL(vkCmdCopyImage)
    VK_DECL(vkQueueSubmit2)
    VK_DECL(vkCreateOpticalFlowSessionNV)
    VK_DECL(vkDestroyOpticalFlowSessionNV)
    VK_DECL(vkBindOpticalFlowSessionImageNV)
    VK_DECL(vkCmdOpticalFlowExecuteNV)
#undef VK_DECL

    struct VkImg {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    VkImg stgIn{}, stgOut{};
    std::array<VkImg, 2> ofInputs{};
    VkImg ofOutput{};
    std::array<VkOpticalFlowSessionNV, 2> sessions{};
    VkSemaphore timelineSem = VK_NULL_HANDLE;
    VkCommandPool tfPool = VK_NULL_HANDLE;
    VkCommandPool ofPool = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, 2> copyInCmd{};
    std::array<VkCommandBuffer, 2> execOfCmd{};
    VkCommandBuffer copyOutCmd = VK_NULL_HANDLE;

    ~VkOfContext() { shutdown(); }

    void destroyImg(VkImg& x) noexcept {
        if (!device) return;
        if (x.view) vkDestroyImageView(device, x.view, nullptr);
        if (x.image) vkDestroyImage(device, x.image, nullptr);
        if (x.memory) vkFreeMemory(device, x.memory, nullptr);
        x = {};
    }

    void shutdown() noexcept {
        if (device && vkDeviceWaitIdle) vkDeviceWaitIdle(device);
        for (auto& s : sessions) {
            if (s && vkDestroyOpticalFlowSessionNV) vkDestroyOpticalFlowSessionNV(device, s, nullptr);
            s = VK_NULL_HANDLE;
        }
        if (tfPool && vkDestroyCommandPool) vkDestroyCommandPool(device, tfPool, nullptr);
        if (ofPool && vkDestroyCommandPool) vkDestroyCommandPool(device, ofPool, nullptr);
        tfPool = ofPool = VK_NULL_HANDLE;
        if (timelineSem && vkDestroySemaphore) vkDestroySemaphore(device, timelineSem, nullptr);
        timelineSem = VK_NULL_HANDLE;
        destroyImg(stgIn);
        destroyImg(stgOut);
        destroyImg(ofInputs[0]);
        destroyImg(ofInputs[1]);
        destroyImg(ofOutput);
        if (device && vkDestroyDevice) vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
        if (instance && vkDestroyInstance) vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
        if (lib) {
            FreeLibrary(lib);
            lib = nullptr;
        }
    }

    uint32_t findMemoryType(uint32_t bits, VkMemoryPropertyFlags req) const noexcept {
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && ((memProps.memoryTypes[i].propertyFlags & req) == req)) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool init(LUID adapterLuid,
              uint32_t width,
              uint32_t height,
              HANDLE d3dStgInHandle,
              HANDLE d3dStgOutHandle,
              HANDLE d3dFenceHandle,
              uint32_t& outOfW,
              uint32_t& outOfH,
              uint32_t& outGridSize) noexcept {
        lib = LoadLibraryW(L"vulkan-1.dll");
        if (!lib) return false;
        gip = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
        if (!gip) return false;

        auto enumVer = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            gip(nullptr, "vkEnumerateInstanceVersion"));
        uint32_t apiVer = 0;
        if (!enumVer || enumVer(&apiVer) != VK_SUCCESS || apiVer < VK_API_VERSION_1_3) return false;

        vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(gip(nullptr, "vkCreateInstance"));
        if (!vkCreateInstance) return false;

        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        ai.pApplicationName = "ModAVD Host Optical Flow";
        ai.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &ai;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) return false;

#define LOAD_I(fn) \
    fn = reinterpret_cast<PFN_##fn>(gip(instance, #fn)); \
    if (!fn) return false;
        LOAD_I(vkDestroyInstance)
        LOAD_I(vkEnumeratePhysicalDevices)
        LOAD_I(vkGetPhysicalDeviceProperties2)
        LOAD_I(vkGetPhysicalDeviceFeatures2)
        LOAD_I(vkGetPhysicalDeviceQueueFamilyProperties)
        LOAD_I(vkEnumerateDeviceExtensionProperties)
        LOAD_I(vkGetPhysicalDeviceMemoryProperties)
        LOAD_I(vkGetPhysicalDeviceImageFormatProperties2)
        LOAD_I(vkCreateDevice)
        gdp = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gip(instance, "vkGetDeviceProcAddr"));
        if (!gdp) return false;
#undef LOAD_I

        uint32_t pdCount = 0;
        if (vkEnumeratePhysicalDevices(instance, &pdCount, nullptr) != VK_SUCCESS || pdCount == 0) {
            return false;
        }
        std::vector<VkPhysicalDevice> pds(pdCount);
        if (vkEnumeratePhysicalDevices(instance, &pdCount, pds.data()) != VK_SUCCESS) return false;

        for (auto p : pds) {
            VkPhysicalDeviceOpticalFlowPropertiesNV flowProps{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_PROPERTIES_NV};
            VkPhysicalDeviceIDProperties idProps{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, &flowProps};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idProps};
            vkGetPhysicalDeviceProperties2(p, &p2);

            if (!idProps.deviceLUIDValid ||
                std::memcmp(idProps.deviceLUID, &adapterLuid, sizeof(LUID)) != 0) {
                continue;
            }
            if (p2.properties.apiVersion < VK_API_VERSION_1_3) continue;

            uint32_t extCount = 0;
            vkEnumerateDeviceExtensionProperties(p, nullptr, &extCount, nullptr);
            std::vector<VkExtensionProperties> exts(extCount);
            vkEnumerateDeviceExtensionProperties(p, nullptr, &extCount, exts.data());
            auto hasExt = [&](const char* name) {
                for (const auto& e : exts) {
                    if (std::strcmp(e.extensionName, name) == 0) return true;
                }
                return false;
            };
            if (!hasExt(VK_NV_OPTICAL_FLOW_EXTENSION_NAME) ||
                !hasExt(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME) ||
                !hasExt(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) ||
                !hasExt(VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME) ||
                !hasExt(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME)) {
                continue;
            }

            VkPhysicalDeviceOpticalFlowFeaturesNV flowFeat{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_FEATURES_NV};
            VkPhysicalDeviceVulkan13Features f13{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &flowFeat};
            VkPhysicalDeviceVulkan12Features f12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
            vkGetPhysicalDeviceFeatures2(p, &f2);
            if (!flowFeat.opticalFlow || !f13.synchronization2 || !f12.timelineSemaphore) continue;

            uint32_t qCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(p, &qCount, nullptr);
            std::vector<VkQueueFamilyProperties> qs(qCount);
            vkGetPhysicalDeviceQueueFamilyProperties(p, &qCount, qs.data());

            uint32_t foundOf = UINT32_MAX, foundTf = UINT32_MAX;
            for (uint32_t qi = 0; qi < qCount; ++qi) {
                if (qs[qi].queueCount == 0) continue;
                if ((qs[qi].queueFlags & VK_QUEUE_OPTICAL_FLOW_BIT_NV) && foundOf == UINT32_MAX) {
                    foundOf = qi;
                }
                if ((qs[qi].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) &&
                    !(qs[qi].queueFlags & VK_QUEUE_OPTICAL_FLOW_BIT_NV) &&
                    foundTf == UINT32_MAX) {
                    foundTf = qi;
                }
            }
            if (foundTf == UINT32_MAX) {
                for (uint32_t qi = 0; qi < qCount; ++qi) {
                    if (qs[qi].queueCount && (qs[qi].queueFlags & VK_QUEUE_TRANSFER_BIT)) {
                        foundTf = qi;
                        break;
                    }
                }
            }
            if (foundOf == UINT32_MAX || foundTf == UINT32_MAX) continue;

            physical = p;
            ofProps = flowProps;
            ofFamily = foundOf;
            tfFamily = foundTf;
            break;
        }
        if (!physical) return false;

        vkGetPhysicalDeviceOpticalFlowImageFormatsNV =
            reinterpret_cast<PFN_vkGetPhysicalDeviceOpticalFlowImageFormatsNV>(
                gip(instance, "vkGetPhysicalDeviceOpticalFlowImageFormatsNV"));
        if (!vkGetPhysicalDeviceOpticalFlowImageFormatsNV) return false;

        vkGetPhysicalDeviceMemoryProperties(physical, &memProps);

        // Prefer 4x4 grid, fallback to supported grid.
        if (ofProps.supportedOutputGridSizes & VK_OPTICAL_FLOW_GRID_SIZE_4X4_BIT_NV) {
            gridSize = 4;
        } else if (ofProps.supportedOutputGridSizes & VK_OPTICAL_FLOW_GRID_SIZE_8X8_BIT_NV) {
            gridSize = 8;
        } else if (ofProps.supportedOutputGridSizes & VK_OPTICAL_FLOW_GRID_SIZE_2X2_BIT_NV) {
            gridSize = 2;
        } else if (ofProps.supportedOutputGridSizes & VK_OPTICAL_FLOW_GRID_SIZE_1X1_BIT_NV) {
            gridSize = 1;
        } else {
            return false;
        }

        auto checkOfFmt = [&](VkOpticalFlowUsageFlagsNV usage, VkFormat target) {
            VkOpticalFlowImageFormatInfoNV fi{VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV};
            fi.usage = usage;
            uint32_t n = 0;
            if (vkGetPhysicalDeviceOpticalFlowImageFormatsNV(physical, &fi, &n, nullptr) != VK_SUCCESS) {
                return false;
            }
            std::vector<VkOpticalFlowImageFormatPropertiesNV> list(
                n, {VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_PROPERTIES_NV});
            if (vkGetPhysicalDeviceOpticalFlowImageFormatsNV(physical, &fi, &n, list.data()) != VK_SUCCESS) {
                return false;
            }
            for (const auto& f : list) {
                if (f.format == target) return true;
            }
            return false;
        };
        if (!checkOfFmt(VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV, VK_FORMAT_R8_UNORM) ||
            !checkOfFmt(VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV, VK_FORMAT_R16G16_SFIXED5_NV)) {
            return false;
        }

        ofW = alignUp((std::max)(width, ofProps.minWidth), (std::max)(gridSize, 8u));
        ofH = alignUp((std::max)(height, ofProps.minHeight), (std::max)(gridSize, 8u));
        if (ofW > ofProps.maxWidth || ofH > ofProps.maxHeight) return false;
        gridW = ofW / gridSize;
        gridH = ofH / gridSize;

        // Probe whether driver supports direct D3D12 sharing on OF images (otherwise use D3D12-shared staging).
        auto probeDirectOf = [&](VkOpticalFlowUsageFlagsNV usage, VkFormat fmt, VkImageUsageFlags imgUsage) {
            VkOpticalFlowImageFormatInfoNV ofi{VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV};
            ofi.usage = usage;
            VkPhysicalDeviceExternalImageFormatInfo efi{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, &ofi};
            efi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
            VkPhysicalDeviceImageFormatInfo2 ifi{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &efi};
            ifi.format = fmt;
            ifi.type = VK_IMAGE_TYPE_2D;
            ifi.tiling = VK_IMAGE_TILING_OPTIMAL;
            ifi.usage = imgUsage;
            VkExternalImageFormatProperties efp{
                VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
            VkImageFormatProperties2 ifp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &efp};
            if (vkGetPhysicalDeviceImageFormatProperties2(physical, &ifi, &ifp) != VK_SUCCESS) {
                return false;
            }
            return (efp.externalMemoryProperties.externalMemoryFeatures &
                    VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
        };
        directD3D12Of = probeDirectOf(VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV, VK_FORMAT_R8_UNORM,
                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
                        probeDirectOf(VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV, VK_FORMAT_R16G16_SFIXED5_NV,
                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        // Note: Staging path works uniformly on all NVIDIA drivers including when direct OF D3D12 sharing is unsupported.
        (void)directD3D12Of;

        float prio = 1.0f;
        std::vector<VkDeviceQueueCreateInfo> qcis;
        auto pushQ = [&](uint32_t fam) {
            VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            q.queueFamilyIndex = fam;
            q.queueCount = 1;
            q.pQueuePriorities = &prio;
            qcis.push_back(q);
        };
        pushQ(tfFamily);
        if (ofFamily != tfFamily) pushQ(ofFamily);

        const char* exts[] = {
            VK_NV_OPTICAL_FLOW_EXTENSION_NAME,
            VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
            VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
        };
        VkPhysicalDeviceOpticalFlowFeaturesNV flowFeat{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPTICAL_FLOW_FEATURES_NV};
        flowFeat.opticalFlow = VK_TRUE;
        VkPhysicalDeviceVulkan13Features f13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &flowFeat};
        f13.synchronization2 = VK_TRUE;
        VkPhysicalDeviceVulkan12Features f12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        f12.timelineSemaphore = VK_TRUE;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12};
        dci.queueCreateInfoCount = static_cast<uint32_t>(qcis.size());
        dci.pQueueCreateInfos = qcis.data();
        dci.enabledExtensionCount = static_cast<uint32_t>(std::size(exts));
        dci.ppEnabledExtensionNames = exts;
        if (vkCreateDevice(physical, &dci, nullptr, &device) != VK_SUCCESS) return false;

#define LOAD_D(fn) \
    fn = reinterpret_cast<PFN_##fn>(gdp(device, #fn)); \
    if (!fn) return false;
        LOAD_D(vkDestroyDevice)
        LOAD_D(vkGetDeviceQueue)
        LOAD_D(vkDeviceWaitIdle)
        LOAD_D(vkAllocateMemory)
        LOAD_D(vkFreeMemory)
        LOAD_D(vkCreateImage)
        LOAD_D(vkDestroyImage)
        LOAD_D(vkGetImageMemoryRequirements)
        LOAD_D(vkBindImageMemory)
        LOAD_D(vkCreateImageView)
        LOAD_D(vkDestroyImageView)
        LOAD_D(vkCreateSemaphore)
        LOAD_D(vkDestroySemaphore)
        LOAD_D(vkImportSemaphoreWin32HandleKHR)
        LOAD_D(vkCreateCommandPool)
        LOAD_D(vkDestroyCommandPool)
        LOAD_D(vkAllocateCommandBuffers)
        LOAD_D(vkBeginCommandBuffer)
        LOAD_D(vkEndCommandBuffer)
        LOAD_D(vkCmdPipelineBarrier2)
        LOAD_D(vkCmdCopyImage)
        LOAD_D(vkQueueSubmit2)
        LOAD_D(vkCreateOpticalFlowSessionNV)
        LOAD_D(vkDestroyOpticalFlowSessionNV)
        LOAD_D(vkBindOpticalFlowSessionImageNV)
        LOAD_D(vkCmdOpticalFlowExecuteNV)
#undef LOAD_D

        vkGetDeviceQueue(device, tfFamily, 0, &transferQueue);
        vkGetDeviceQueue(device, ofFamily, 0, &ofQueue);

        auto importD3DImg = [&](uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                                HANDLE handle, VkImg& out) -> bool {
            VkExternalMemoryImageCreateInfo emi{
                VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
            emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &emi};
            ci.imageType = VK_IMAGE_TYPE_2D;
            ci.format = fmt;
            ci.extent = {w, h, 1};
            ci.mipLevels = 1;
            ci.arrayLayers = 1;
            ci.samples = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling = VK_IMAGE_TILING_OPTIMAL;
            ci.usage = usage;
            ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateImage(device, &ci, nullptr, &out.image) != VK_SUCCESS) return false;
            VkMemoryRequirements mr{};
            vkGetImageMemoryRequirements(device, out.image, &mr);
            const uint32_t mt = findMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (mt == UINT32_MAX) return false;
            VkMemoryDedicatedAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
            dai.image = out.image;
            VkImportMemoryWin32HandleInfoKHR imi{
                VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dai};
            imi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
            imi.handle = handle;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imi};
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = mt;
            if (vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
            return vkBindImageMemory(device, out.image, out.memory, 0) == VK_SUCCESS;
        };

        if (!importD3DImg(ofW, ofH, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          d3dStgInHandle, stgIn) ||
            !importD3DImg(gridW, gridH, VK_FORMAT_R16G16_SINT, VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          d3dStgOutHandle, stgOut)) {
            return false;
        }

        // Import D3D12 shared timeline fence
        VkSemaphoreTypeCreateInfo stci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &stci};
        if (vkCreateSemaphore(device, &sci, nullptr, &timelineSem) != VK_SUCCESS) return false;
        VkImportSemaphoreWin32HandleInfoKHR isw{
            VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        isw.semaphore = timelineSem;
        isw.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
        isw.handle = d3dFenceHandle;
        if (vkImportSemaphoreWin32HandleKHR(device, &isw) != VK_SUCCESS) return false;

        auto makeOfImg = [&](uint32_t w, uint32_t h, VkFormat fmt, VkOpticalFlowUsageFlagsNV ofUsage,
                             VkImageUsageFlags usage, VkImg& out) -> bool {
            VkOpticalFlowImageFormatInfoNV ofi{
                VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV};
            ofi.usage = ofUsage;
            VkPhysicalDeviceImageFormatInfo2 info{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &ofi};
            info.format = fmt;
            info.type = VK_IMAGE_TYPE_2D;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage = usage;
            VkImageFormatProperties2 fp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
            if (vkGetPhysicalDeviceImageFormatProperties2(physical, &info, &fp) != VK_SUCCESS ||
                w > fp.imageFormatProperties.maxExtent.width ||
                h > fp.imageFormatProperties.maxExtent.height) {
                return false;
            }
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ofi};
            ci.imageType = VK_IMAGE_TYPE_2D;
            ci.format = fmt;
            ci.extent = {w, h, 1};
            ci.mipLevels = 1;
            ci.arrayLayers = 1;
            ci.samples = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling = VK_IMAGE_TILING_OPTIMAL;
            ci.usage = usage;
            uint32_t fams[2] = {tfFamily, ofFamily};
            if (tfFamily != ofFamily) {
                ci.sharingMode = VK_SHARING_MODE_CONCURRENT;
                ci.queueFamilyIndexCount = 2;
                ci.pQueueFamilyIndices = fams;
            } else {
                ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            }
            if (vkCreateImage(device, &ci, nullptr, &out.image) != VK_SUCCESS) return false;
            VkMemoryRequirements mr{};
            vkGetImageMemoryRequirements(device, out.image, &mr);
            const uint32_t mt = findMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (mt == UINT32_MAX) return false;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = mt;
            if (vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
            if (vkBindImageMemory(device, out.image, out.memory, 0) != VK_SUCCESS) return false;
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = out.image;
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = fmt;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            return vkCreateImageView(device, &vi, nullptr, &out.view) == VK_SUCCESS;
        };

        if (!makeOfImg(ofW, ofH, VK_FORMAT_R8_UNORM, VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, ofInputs[0]) ||
            !makeOfImg(ofW, ofH, VK_FORMAT_R8_UNORM, VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, ofInputs[1]) ||
            !makeOfImg(gridW, gridH, VK_FORMAT_R16G16_SFIXED5_NV, VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, ofOutput)) {
            return false;
        }

        const VkOpticalFlowGridSizeFlagBitsNV gridBit =
            (gridSize == 4) ? VK_OPTICAL_FLOW_GRID_SIZE_4X4_BIT_NV
          : (gridSize == 8) ? VK_OPTICAL_FLOW_GRID_SIZE_8X8_BIT_NV
          : (gridSize == 2) ? VK_OPTICAL_FLOW_GRID_SIZE_2X2_BIT_NV
                            : VK_OPTICAL_FLOW_GRID_SIZE_1X1_BIT_NV;

        for (uint32_t p = 0; p < 2; ++p) {
            VkOpticalFlowSessionCreateInfoNV sciOf{
                VK_STRUCTURE_TYPE_OPTICAL_FLOW_SESSION_CREATE_INFO_NV};
            sciOf.width = ofW;
            sciOf.height = ofH;
            sciOf.imageFormat = VK_FORMAT_R8_UNORM;
            sciOf.flowVectorFormat = VK_FORMAT_R16G16_SFIXED5_NV;
            sciOf.outputGridSize = gridBit;
            sciOf.performanceLevel = VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_MEDIUM_NV;
            if (vkCreateOpticalFlowSessionNV(device, &sciOf, nullptr, &sessions[p]) != VK_SUCCESS) {
                return false;
            }
            // Bind INPUT = current (ofInputs[p]), REFERENCE = previous (ofInputs[1 - p])
            if (vkBindOpticalFlowSessionImageNV(device, sessions[p],
                    VK_OPTICAL_FLOW_SESSION_BINDING_POINT_INPUT_NV,
                    ofInputs[p].view, VK_IMAGE_LAYOUT_GENERAL) != VK_SUCCESS ||
                vkBindOpticalFlowSessionImageNV(device, sessions[p],
                    VK_OPTICAL_FLOW_SESSION_BINDING_POINT_REFERENCE_NV,
                    ofInputs[1u - p].view, VK_IMAGE_LAYOUT_GENERAL) != VK_SUCCESS ||
                vkBindOpticalFlowSessionImageNV(device, sessions[p],
                    VK_OPTICAL_FLOW_SESSION_BINDING_POINT_FLOW_VECTOR_NV,
                    ofOutput.view, VK_IMAGE_LAYOUT_GENERAL) != VK_SUCCESS) {
                return false;
            }
        }

        VkCommandPoolCreateInfo ptci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ptci.queueFamilyIndex = tfFamily;
        VkCommandPoolCreateInfo poci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poci.queueFamilyIndex = ofFamily;
        if (vkCreateCommandPool(device, &ptci, nullptr, &tfPool) != VK_SUCCESS ||
            vkCreateCommandPool(device, &poci, nullptr, &ofPool) != VK_SUCCESS) {
            return false;
        }

        VkCommandBuffer tfCmds[4]{};
        VkCommandBufferAllocateInfo tfAi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        tfAi.commandPool = tfPool;
        tfAi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        tfAi.commandBufferCount = 4;
        if (vkAllocateCommandBuffers(device, &tfAi, tfCmds) != VK_SUCCESS) return false;
        copyInCmd[0] = tfCmds[0];
        copyInCmd[1] = tfCmds[1];
        copyOutCmd = tfCmds[2];
        VkCommandBuffer initCmd = tfCmds[3];

        VkCommandBufferAllocateInfo ofAi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ofAi.commandPool = ofPool;
        ofAi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ofAi.commandBufferCount = 2;
        if (vkAllocateCommandBuffers(device, &ofAi, execOfCmd.data()) != VK_SUCCESS) return false;

        auto bar = [&](VkCommandBuffer cb, VkImage img, VkImageLayout oldL, VkImageLayout newL) {
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = oldL;
            b.newLayout = newL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.imageMemoryBarrierCount = 1;
            di.pImageMemoryBarriers = &b;
            vkCmdPipelineBarrier2(cb, &di);
        };

        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        // One-time layout initialization: UNDEFINED -> GENERAL for all images.
        // Never use VK_IMAGE_LAYOUT_UNDEFINED in per-frame commands so D3D12
        // shared contents and ping-pong reference frames are always preserved.
        if (vkBeginCommandBuffer(initCmd, &bi) != VK_SUCCESS) return false;
        bar(initCmd, stgIn.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        bar(initCmd, stgOut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        bar(initCmd, ofInputs[0].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        bar(initCmd, ofInputs[1].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        bar(initCmd, ofOutput.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        if (vkEndCommandBuffer(initCmd) != VK_SUCCESS) return false;
        {
            VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            cbi.commandBuffer = initCmd;
            cbi.deviceMask = 1;
            VkSubmitInfo2 s2{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            s2.commandBufferInfoCount = 1;
            s2.pCommandBufferInfos = &cbi;
            if (vkQueueSubmit2(transferQueue, 1, &s2, VK_NULL_HANDLE) != VK_SUCCESS ||
                vkDeviceWaitIdle(device) != VK_SUCCESS) {
                return false;
            }
        }

        for (uint32_t p = 0; p < 2; ++p) {
            if (vkBeginCommandBuffer(copyInCmd[p], &bi) != VK_SUCCESS) return false;
            bar(copyInCmd[p], stgIn.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            bar(copyInCmd[p], ofInputs[p].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkImageCopy ic{};
            ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            ic.extent = {ofW, ofH, 1};
            vkCmdCopyImage(copyInCmd[p], stgIn.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           ofInputs[p].image, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
            bar(copyInCmd[p], stgIn.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
            bar(copyInCmd[p], ofInputs[p].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            if (vkEndCommandBuffer(copyInCmd[p]) != VK_SUCCESS) return false;

            if (vkBeginCommandBuffer(execOfCmd[p], &bi) != VK_SUCCESS) return false;
            VkOpticalFlowExecuteInfoNV execInfo{VK_STRUCTURE_TYPE_OPTICAL_FLOW_EXECUTE_INFO_NV};
            execInfo.flags = VK_OPTICAL_FLOW_EXECUTE_DISABLE_TEMPORAL_HINTS_BIT_NV;
            vkCmdOpticalFlowExecuteNV(execOfCmd[p], sessions[p], &execInfo);
            if (vkEndCommandBuffer(execOfCmd[p]) != VK_SUCCESS) return false;
        }

        if (vkBeginCommandBuffer(copyOutCmd, &bi) != VK_SUCCESS) return false;
        bar(copyOutCmd, ofOutput.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        bar(copyOutCmd, stgOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy icOut{};
        icOut.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        icOut.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        icOut.extent = {gridW, gridH, 1};
        vkCmdCopyImage(copyOutCmd, ofOutput.image, VK_IMAGE_LAYOUT_GENERAL,
                       stgOut.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &icOut);
        bar(copyOutCmd, stgOut.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        if (vkEndCommandBuffer(copyOutCmd) != VK_SUCCESS) return false;

        outOfW = ofW;
        outOfH = ofH;
        outGridSize = gridSize;
        return true;
    }

    bool submitStep(VkQueue q, VkCommandBuffer cb, uint64_t waitVal, uint64_t sigVal) noexcept {
        VkSemaphoreSubmitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wi.semaphore = timelineSem;
        wi.value = waitVal;
        wi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSemaphoreSubmitInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        si.semaphore = timelineSem;
        si.value = sigVal;
        si.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cb;
        cbi.deviceMask = 1;
        VkSubmitInfo2 s2{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        s2.waitSemaphoreInfoCount = 1;
        s2.pWaitSemaphoreInfos = &wi;
        s2.signalSemaphoreInfoCount = 1;
        s2.pSignalSemaphoreInfos = &si;
        s2.commandBufferInfoCount = 1;
        s2.pCommandBufferInfos = &cbi;
        return vkQueueSubmit2(q, 1, &s2, VK_NULL_HANDLE) == VK_SUCCESS;
    }
};

}  // namespace

struct HostOpticalFlowEngine::Impl {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc1, alloc2;
    ComPtr<ID3D12GraphicsCommandList> list1, list2;
    ComPtr<ID3D12Fence> doneFence;
    ComPtr<ID3D12Fence> vkSyncFence;
    HANDLE doneEvent = nullptr;
    uint64_t doneVal = 0;
    uint64_t vkSyncVal = 0;

    ComPtr<ID3D12RootSignature> rootSig;
    ComPtr<ID3D12DescriptorHeap> heap;
    uint32_t descStride = 0;

    // PSOs
    ComPtr<ID3D12PipelineState> psoClearStats;
    ComPtr<ID3D12PipelineState> psoPrepLuma;
    ComPtr<ID3D12PipelineState> psoUpsampleVk;
    ComPtr<ID3D12PipelineState> psoBuildLumaPair;
    ComPtr<ID3D12PipelineState> psoDownsample2x;
    ComPtr<ID3D12PipelineState> psoMatchBlock;
    ComPtr<ID3D12PipelineState> psoFallbackUpsample;

    // Shared resources & history
    ComPtr<ID3D12Resource> prevColor, prevDepth;
    ComPtr<ID3D12Resource> vkStgIn, vkStgOut;
    std::array<ComPtr<ID3D12Resource>, kMaxOutputSlots> mvecSlots;
    ComPtr<ID3D12Resource> statsGpu, statsReadback;

    // Fallback pyramid resources
    ComPtr<ID3D12Resource> curL0, prevL0, curL1, prevL1, curL2, prevL2;
    ComPtr<ID3D12Resource> flowL2, flowL1, flowL0;

    std::unique_ptr<VkOfContext> vkOf;

    OpticalFlowBackend backendKind = OpticalFlowBackend::None;
    uint32_t W = 0, H = 0;
    uint32_t ofW = 0, ofH = 0, gridSize = 4, gridW = 0, gridH = 0;
    uint32_t w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    uint32_t gw2 = 0, gh2 = 0, gw1 = 0, gh1 = 0, gw0 = 0, gh0 = 0;
    uint32_t parity = 0;
    bool hasHistory = false;

    ~Impl() { close(); }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu(uint32_t idx) const noexcept {
        auto h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t(idx) * descStride;
        return h;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE gpu(uint32_t idx) const noexcept {
        auto h = heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += uint64_t(idx) * descStride;
        return h;
    }

    bool createTex(uint32_t w,
                   uint32_t h,
                   DXGI_FORMAT fmt,
                   D3D12_RESOURCE_FLAGS flags,
                   D3D12_HEAP_FLAGS heapFlags,
                   D3D12_RESOURCE_STATES initState,
                   ComPtr<ID3D12Resource>& out) noexcept {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w;
        d.Height = h;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Flags = flags;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        hp.CreationNodeMask = 1;
        hp.VisibleNodeMask = 1;
        return SUCCEEDED(device->CreateCommittedResource(&hp, heapFlags, &d, initState,
                                                         nullptr, IID_PPV_ARGS(&out)));
    }

    void makeSrv(ID3D12Resource* r, uint32_t slot) noexcept {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = r->GetDesc().Format;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(r, &d, cpu(slot));
    }

    void makeUav(ID3D12Resource* r, uint32_t slot) noexcept {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = r->GetDesc().Format;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(r, nullptr, &d, cpu(slot));
    }

    bool waitFence(ID3D12Fence* f, uint64_t val) noexcept {
        if (f->GetCompletedValue() >= val) return true;
        if (FAILED(f->SetEventOnCompletion(val, doneEvent))) return false;
        const ULONGLONG deadline = GetTickCount64() + 5000;
        while (f->GetCompletedValue() < val) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline ||
                WaitForSingleObject(doneEvent, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
                return false;
            }
        }
        return f->GetCompletedValue() != UINT64_MAX;
    }

    void close() noexcept {
        if (queue && doneFence && doneEvent && device &&
            SUCCEEDED(device->GetDeviceRemovedReason())) {
            if (SUCCEEDED(queue->Signal(doneFence.Get(), ++doneVal))) {
                waitFence(doneFence.Get(), doneVal);
            }
        }
        vkOf.reset();
        vkSyncFence.Reset();
        vkStgIn.Reset();
        vkStgOut.Reset();
        for (auto& m : mvecSlots) m.Reset();
        prevColor.Reset();
        prevDepth.Reset();
        statsGpu.Reset();
        statsReadback.Reset();
        curL0.Reset(); prevL0.Reset();
        curL1.Reset(); prevL1.Reset();
        curL2.Reset(); prevL2.Reset();
        flowL2.Reset(); flowL1.Reset(); flowL0.Reset();
        psoClearStats.Reset(); psoPrepLuma.Reset(); psoUpsampleVk.Reset();
        psoBuildLumaPair.Reset(); psoDownsample2x.Reset(); psoMatchBlock.Reset();
        psoFallbackUpsample.Reset();
        rootSig.Reset();
        heap.Reset();
        list1.Reset(); list2.Reset();
        alloc1.Reset(); alloc2.Reset();
        doneFence.Reset();
        queue.Reset();
        device.Reset();
        if (doneEvent) {
            CloseHandle(doneEvent);
            doneEvent = nullptr;
        }
        backendKind = OpticalFlowBackend::None;
        W = H = 0;
        hasHistory = false;
        parity = 0;
    }

    bool initFallbackResources() noexcept {
        if (curL0) return true;
        w1 = (std::max)(1u, (W + 1u) / 2u);
        h1 = (std::max)(1u, (H + 1u) / 2u);
        w2 = (std::max)(1u, (w1 + 1u) / 2u);
        h2 = (std::max)(1u, (h1 + 1u) / 2u);
        gw2 = (std::max)(1u, (w2 + 3u) / 4u);
        gh2 = (std::max)(1u, (h2 + 3u) / 4u);
        gw1 = (std::max)(1u, (w1 + 3u) / 4u);
        gh1 = (std::max)(1u, (h1 + 3u) / 4u);
        gw0 = (std::max)(1u, (W + 3u) / 4u);
        gh0 = (std::max)(1u, (H + 3u) / 4u);

        if (!createTex(W, H, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, curL0) ||
            !createTex(W, H, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, prevL0) ||
            !createTex(w1, h1, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, curL1) ||
            !createTex(w1, h1, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, prevL1) ||
            !createTex(w2, h2, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, curL2) ||
            !createTex(w2, h2, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, prevL2) ||
            !createTex(gw2, gh2, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, flowL2) ||
            !createTex(gw1, gh1, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, flowL1) ||
            !createTex(gw0, gh0, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, kSrvState, flowL0)) {
            return false;
        }
        makeSrv(curL0.Get(), kSrvCurL0);
        makeSrv(prevL0.Get(), kSrvPrevL0);
        makeSrv(curL1.Get(), kSrvCurL1);
        makeSrv(prevL1.Get(), kSrvPrevL1);
        makeSrv(curL2.Get(), kSrvCurL2);
        makeSrv(prevL2.Get(), kSrvPrevL2);
        makeSrv(flowL2.Get(), kSrvFlowL2);
        makeSrv(flowL1.Get(), kSrvFlowL1);
        makeSrv(flowL0.Get(), kSrvFlowL0);

        makeUav(curL0.Get(), kUavCurL0);
        makeUav(prevL0.Get(), kUavPrevL0);
        makeUav(curL1.Get(), kUavCurL1);
        makeUav(prevL1.Get(), kUavPrevL1);
        makeUav(curL2.Get(), kUavCurL2);
        makeUav(prevL2.Get(), kUavPrevL2);
        makeUav(flowL2.Get(), kUavFlowL2);
        makeUav(flowL1.Get(), kUavFlowL1);
        makeUav(flowL0.Get(), kUavFlowL0);
        return true;
    }

    bool open(ID3D12Device* dev,
              ID3D12CommandQueue* q,
              uint32_t width,
              uint32_t height,
              bool forceFallback) noexcept {
        close();
        if (!dev || !q || !width || !height) return false;
        device = dev;
        queue = q;
        W = width;
        H = height;

        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc1))) ||
            FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc2))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc1.Get(), nullptr, IID_PPV_ARGS(&list1))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc2.Get(), nullptr, IID_PPV_ARGS(&list2))) ||
            FAILED(list1->Close()) || FAILED(list2->Close()) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&doneFence)))) {
            close();
            return false;
        }
        doneEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!doneEvent) {
            close();
            return false;
        }

        // Root signature: 4 params so both upsample_mvec and of_fallback shaders work cleanly:
        //   0: CBV (b0, 16x 32-bit root constants)
        //   1: DescriptorTable SRV t0..t6 (7 descriptors)
        //   2: DescriptorTable UAV u0..u5 (6 descriptors)
        //   3: Wait - let's bind individual 1-descriptor tables or contiguous tables!
        // Actually, 1 root constants + 7 single-SRV/UAV tables? Even simpler:
        //   param 0: 32-bit constants (b0, count 16)
        //   param 1: SRV table (t0..t6, 7 descriptors) -> or individual tables!
        // Using 1 CBV (16 constants) + 7 SRV tables (t0..t6) + 6 UAV tables (u0..u5) = 14 root params (<= 64 DWORD limit)!
        // Let's check DWORD cost: constants = 16 DWORDs, 13 descriptor tables = 13 DWORDs -> total 29 DWORDs!
        // That lets us bind ANY descriptor slot to ANY t0..t6 or u0..u5 dynamically without copying descriptors!
        D3D12_DESCRIPTOR_RANGE srvRanges[7]{};
        D3D12_DESCRIPTOR_RANGE uavRanges[6]{};
        D3D12_ROOT_PARAMETER params[14]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 16};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        for (uint32_t i = 0; i < 7; ++i) {
            srvRanges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvRanges[i].NumDescriptors = 1;
            srvRanges[i].BaseShaderRegister = i;
            params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1 + i].DescriptorTable = {1, &srvRanges[i]};
            params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        for (uint32_t i = 0; i < 6; ++i) {
            uavRanges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uavRanges[i].NumDescriptors = 1;
            uavRanges[i].BaseShaderRegister = i;
            params[8 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[8 + i].DescriptorTable = {1, &uavRanges[i]};
            params[8 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }

        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 14;
        rd.pParameters = params;

        auto d3dMod = GetModuleHandleW(L"d3d12.dll");
        if (!d3dMod) d3dMod = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto serializeFn = d3dMod ? reinterpret_cast<decltype(&D3D12SerializeRootSignature)>(
                                        GetProcAddress(d3dMod, "D3D12SerializeRootSignature"))
                                  : nullptr;
        if (!serializeFn) {
            close();
            return false;
        }
        ComPtr<ID3DBlob> sigBlob, errBlob;
        if (FAILED(serializeFn(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob)) ||
            FAILED(device->CreateRootSignature(0, sigBlob->GetBufferPointer(),
                                               sigBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig)))) {
            close();
            return false;
        }

        auto makePso = [&](const void* bc, size_t sz, ComPtr<ID3D12PipelineState>& out) -> bool {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = rootSig.Get();
            pd.CS = {bc, sz};
            return SUCCEEDED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&out)));
        };
        if (!makePso(kUpsampleClearCs, sizeof(kUpsampleClearCs), psoClearStats) ||
            !makePso(kUpsamplePrepCs, sizeof(kUpsamplePrepCs), psoPrepLuma) ||
            !makePso(kUpsampleMvecCs, sizeof(kUpsampleMvecCs), psoUpsampleVk) ||
            !makePso(kOfBuildLumaCs, sizeof(kOfBuildLumaCs), psoBuildLumaPair) ||
            !makePso(kOfDownsampleCs, sizeof(kOfDownsampleCs), psoDownsample2x) ||
            !makePso(kOfMatchCs, sizeof(kOfMatchCs), psoMatchBlock) ||
            !makePso(kOfFallbackUpsampleCs, sizeof(kOfFallbackUpsampleCs), psoFallbackUpsample)) {
            close();
            return false;
        }

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kTotalDescs;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
            close();
            return false;
        }
        descStride = device->GetDescriptorHandleIncrementSize(hd.Type);

        if (!createTex(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_HEAP_FLAG_NONE, kSrvState, prevColor) ||
            !createTex(W, H, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_HEAP_FLAG_NONE, kSrvState, prevDepth)) {
            close();
            return false;
        }
        makeSrv(prevColor.Get(), kSrvPrevColor);
        makeSrv(prevDepth.Get(), kSrvPrevDepth);

        for (uint32_t s = 0; s < kMaxOutputSlots; ++s) {
            if (!createTex(W, H, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_HEAP_FLAG_NONE, kSrvState, mvecSlots[s])) {
                close();
                return false;
            }
            makeUav(mvecSlots[s].Get(), kUavMvec0 + s);
        }

        // Stats UAV buffer (4 uints = 16 bytes) + READBACK buffer (16 bytes)
        {
            D3D12_RESOURCE_DESC bd{};
            bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bd.Width = 16;
            bd.Height = 1;
            bd.DepthOrArraySize = 1;
            bd.MipLevels = 1;
            bd.SampleDesc.Count = 1;
            bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            hp.CreationNodeMask = hp.VisibleNodeMask = 1;
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd,
                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                       nullptr, IID_PPV_ARGS(&statsGpu)))) {
                close();
                return false;
            }
            bd.Flags = D3D12_RESOURCE_FLAG_NONE;
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd,
                                                       D3D12_RESOURCE_STATE_COPY_DEST,
                                                       nullptr, IID_PPV_ARGS(&statsReadback)))) {
                close();
                return false;
            }
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavd{};
            uavd.Format = DXGI_FORMAT_UNKNOWN;
            uavd.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uavd.Buffer.NumElements = 4;
            uavd.Buffer.StructureByteStride = 4;
            device->CreateUnorderedAccessView(statsGpu.Get(), nullptr, &uavd, cpu(kUavStats));
        }

        // Attempt primary VK_NV_optical_flow path unless forced fallback
        if (!forceFallback) {
            const uint32_t probeOfW = alignUp((std::max)(W, 32u), 8u);
            const uint32_t probeOfH = alignUp((std::max)(H, 32u), 8u);
            const uint32_t probeGridW = probeOfW / 4u;
            const uint32_t probeGridH = probeOfH / 4u;

            // Create shared fence + staging textures tentatively; destroy if VK init fails.
            ComPtr<ID3D12Fence> syncFence;
            ComPtr<ID3D12Resource> stgInRes, stgOutRes;
            if (SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&syncFence))) &&
                createTex(probeOfW, probeOfH, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_HEAP_FLAG_SHARED, D3D12_RESOURCE_STATE_COMMON, stgInRes) &&
                createTex(probeGridW, probeGridH, DXGI_FORMAT_R16G16_SINT, D3D12_RESOURCE_FLAG_NONE,
                          D3D12_HEAP_FLAG_SHARED, D3D12_RESOURCE_STATE_COMMON, stgOutRes)) {
                HANDLE hIn = nullptr, hOut = nullptr, hSem = nullptr;
                if (SUCCEEDED(device->CreateSharedHandle(stgInRes.Get(), nullptr, GENERIC_ALL, nullptr, &hIn)) &&
                    SUCCEEDED(device->CreateSharedHandle(stgOutRes.Get(), nullptr, GENERIC_ALL, nullptr, &hOut)) &&
                    SUCCEEDED(device->CreateSharedHandle(syncFence.Get(), nullptr, GENERIC_ALL, nullptr, &hSem))) {
                    UniqueNtHandle uhIn(hIn), uhOut(hOut), uhSem(hSem);
                    auto ctx = std::make_unique<VkOfContext>();
                    uint32_t actualOfW = 0, actualOfH = 0, actualGrid = 0;
                    if (ctx->init(device->GetAdapterLuid(), W, H, uhIn.h, uhOut.h, uhSem.h,
                                  actualOfW, actualOfH, actualGrid) &&
                        actualOfW == probeOfW && actualOfH == probeOfH && actualGrid == 4) {
                        vkOf = std::move(ctx);
                        vkSyncFence = std::move(syncFence);
                        vkStgIn = std::move(stgInRes);
                        vkStgOut = std::move(stgOutRes);
                        ofW = actualOfW;
                        ofH = actualOfH;
                        gridSize = actualGrid;
                        gridW = ofW / gridSize;
                        gridH = ofH / gridSize;
                        makeSrv(vkStgOut.Get(), kSrvVkFlowGrid);
                        makeUav(vkStgIn.Get(), kUavVkLumaIn);
                        backendKind = OpticalFlowBackend::VkNvOpticalFlow;
                        std::fprintf(stderr,
                                     "HOST_OF_INIT backend=VK_NV_optical_flow extent=%ux%u of=%ux%u grid=%ux%u(%ux%u)\n",
                                     W, H, ofW, ofH, gridSize, gridSize, gridW, gridH);
                        std::fflush(stderr);
                        return true;
                    }
                    // If grid/ofW differed (e.g. non-4x4 grid or larger minWidth), retry with exact queried sizes.
                    if (actualGrid != 0 && (actualOfW != probeOfW || actualOfH != probeOfH || actualGrid != 4)) {
                        ctx.reset();
                        uhIn.reset(); uhOut.reset(); uhSem.reset();
                        stgInRes.Reset(); stgOutRes.Reset(); syncFence.Reset();
                        const uint32_t gW = actualOfW / actualGrid;
                        const uint32_t gH = actualOfH / actualGrid;
                        if (SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&syncFence))) &&
                            createTex(actualOfW, actualOfH, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                      D3D12_HEAP_FLAG_SHARED, D3D12_RESOURCE_STATE_COMMON, stgInRes) &&
                            createTex(gW, gH, DXGI_FORMAT_R16G16_SINT, D3D12_RESOURCE_FLAG_NONE,
                                      D3D12_HEAP_FLAG_SHARED, D3D12_RESOURCE_STATE_COMMON, stgOutRes)) {
                            HANDLE hIn2 = nullptr, hOut2 = nullptr, hSem2 = nullptr;
                            if (SUCCEEDED(device->CreateSharedHandle(stgInRes.Get(), nullptr, GENERIC_ALL, nullptr, &hIn2)) &&
                                SUCCEEDED(device->CreateSharedHandle(stgOutRes.Get(), nullptr, GENERIC_ALL, nullptr, &hOut2)) &&
                                SUCCEEDED(device->CreateSharedHandle(syncFence.Get(), nullptr, GENERIC_ALL, nullptr, &hSem2))) {
                                UniqueNtHandle u2a(hIn2), u2b(hOut2), u2c(hSem2);
                                auto ctx2 = std::make_unique<VkOfContext>();
                                uint32_t ow2 = 0, oh2 = 0, gs2 = 0;
                                if (ctx2->init(device->GetAdapterLuid(), W, H, u2a.h, u2b.h, u2c.h, ow2, oh2, gs2)) {
                                    vkOf = std::move(ctx2);
                                    vkSyncFence = std::move(syncFence);
                                    vkStgIn = std::move(stgInRes);
                                    vkStgOut = std::move(stgOutRes);
                                    ofW = ow2; ofH = oh2; gridSize = gs2;
                                    gridW = ofW / gridSize; gridH = ofH / gridSize;
                                    makeSrv(vkStgOut.Get(), kSrvVkFlowGrid);
                                    makeUav(vkStgIn.Get(), kUavVkLumaIn);
                                    backendKind = OpticalFlowBackend::VkNvOpticalFlow;
                                    std::fprintf(stderr,
                                                 "HOST_OF_INIT backend=VK_NV_optical_flow extent=%ux%u of=%ux%u grid=%ux%u(%ux%u)\n",
                                                 W, H, ofW, ofH, gridSize, gridSize, gridW, gridH);
                                    std::fflush(stderr);
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Pure D3D12 HLSL hierarchical block-matching fallback
        if (!initFallbackResources()) {
            close();
            return false;
        }
        gridSize = 4;
        backendKind = OpticalFlowBackend::D3D12Fallback;
        std::fprintf(stderr, "HOST_OF_INIT backend=D3D12_HLSL_Fallback extent=%ux%u grid=4x4\n", W, H);
        std::fflush(stderr);
        return true;
    }

    bool compute(uint32_t slotIndex,
                 ID3D12Resource* currentColor,
                 ID3D12Resource* currentDepth,
                 bool depthReversed,
                 bool resetHistory,
                 OpticalFlowOutput& out,
                 D3D12_RESOURCE_STATES inputState) noexcept {
        out = {};
        if (backendKind == OpticalFlowBackend::None || !currentColor || !currentDepth) return false;
        const uint32_t slot = slotIndex % kMaxOutputSlots;
        ID3D12Resource* outMv = mvecSlots[slot].Get();

        makeSrv(currentColor, kSrvCurColor);
        makeSrv(currentDepth, kSrvCurDepth);

        const bool effectiveReset = !hasHistory || resetHistory;
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};

        if (backendKind == OpticalFlowBackend::VkNvOpticalFlow && vkOf) {
            // Step 1: PrepLuma + ClearStats on D3D12
            if (FAILED(alloc1->Reset()) || FAILED(list1->Reset(alloc1.Get(), nullptr))) return false;
            list1->SetDescriptorHeaps(1, heaps);
            list1->SetComputeRootSignature(rootSig.Get());

            UpsampleParams up{};
            up.width = W;
            up.height = H;
            up.ofW = ofW;
            up.ofH = ofH;
            up.gridW = gridW;
            up.gridH = gridH;
            up.gridSize = gridSize;
            up.depthReversed = depthReversed ? 1u : 0u;
            up.resetHistory = effectiveReset ? 1u : 0u;
            up.flowSign = 1.0f;
            up.sigmaZ = 0.02f;

            addBarrier(list1.Get(), vkStgIn.Get(), D3D12_RESOURCE_STATE_COMMON, kUavState);
            addBarrier(list1.Get(), currentColor, inputState, kSrvState);
            list1->SetComputeRoot32BitConstants(0, 12, &up, 0);
            list1->SetComputeRootDescriptorTable(1 + 3, gpu(kSrvCurColor));  // t3: currentColor
            list1->SetComputeRootDescriptorTable(8 + 0, gpu(kUavVkLumaIn));  // u0: outLuma
            list1->SetComputeRootDescriptorTable(8 + 2, gpu(kUavStats));     // u2: outStats

            list1->SetPipelineState(psoClearStats.Get());
            list1->Dispatch(1, 1, 1);

            list1->SetPipelineState(psoPrepLuma.Get());
            list1->Dispatch((ofW + 15u) / 16u, (ofH + 15u) / 16u, 1);
            addBarrier(list1.Get(), currentColor, kSrvState, inputState);
            addBarrier(list1.Get(), vkStgIn.Get(), kUavState, D3D12_RESOURCE_STATE_COMMON);

            if (FAILED(list1->Close())) return false;
            ID3D12CommandList* l1[] = {list1.Get()};
            queue->ExecuteCommandLists(1, l1);
            const uint64_t readyForVk = ++vkSyncVal;
            if (FAILED(queue->Signal(vkSyncFence.Get(), readyForVk))) return false;

            // Step 2: Vulkan optical flow (or luma prime on reset)
            bool vkOk = vkOf->submitStep(vkOf->transferQueue, vkOf->copyInCmd[parity], readyForVk, readyForVk + 1);
            uint64_t vkDone = readyForVk + 1;
            if (vkOk && !effectiveReset) {
                vkOk = vkOf->submitStep(vkOf->ofQueue, vkOf->execOfCmd[parity], vkDone, vkDone + 1);
                vkDone += 1;
                if (vkOk) {
                    vkOk = vkOf->submitStep(vkOf->transferQueue, vkOf->copyOutCmd, vkDone, vkDone + 1);
                    vkDone += 1;
                }
            }
            vkSyncVal = vkDone;

            if (!vkOk) {
                // Clean fallback to pure D3D12 HLSL optical flow if Vulkan fails mid-run
                std::fprintf(stderr, "HOST_OF_FALLBACK switching to D3D12 HLSL after VK failure\n");
                vkOf.reset();
                if (!initFallbackResources()) return false;
                backendKind = OpticalFlowBackend::D3D12Fallback;
            } else {
                if (FAILED(queue->Wait(vkSyncFence.Get(), vkDone))) return false;

                // Step 3: Depth-guided bilateral upsample + scene-cut reduction + history copy
                if (FAILED(alloc2->Reset()) || FAILED(list2->Reset(alloc2.Get(), nullptr))) return false;
                list2->SetDescriptorHeaps(1, heaps);
                list2->SetComputeRootSignature(rootSig.Get());

                addBarrier(list2.Get(), vkStgOut.Get(), D3D12_RESOURCE_STATE_COMMON, kSrvState);
                addBarrier(list2.Get(), currentColor, inputState, kSrvState);
                addBarrier(list2.Get(), currentDepth, inputState, kSrvState);
                addBarrier(list2.Get(), outMv, kSrvState, kUavState);

                list2->SetPipelineState(psoUpsampleVk.Get());
                list2->SetComputeRoot32BitConstants(0, 12, &up, 0);
                list2->SetComputeRootDescriptorTable(1 + 0, gpu(kSrvVkFlowGrid));
                list2->SetComputeRootDescriptorTable(1 + 1, gpu(kSrvCurDepth));
                list2->SetComputeRootDescriptorTable(1 + 2, gpu(effectiveReset ? kSrvCurDepth : kSrvPrevDepth));
                list2->SetComputeRootDescriptorTable(1 + 3, gpu(kSrvCurColor));
                list2->SetComputeRootDescriptorTable(1 + 4, gpu(effectiveReset ? kSrvCurColor : kSrvPrevColor));
                list2->SetComputeRootDescriptorTable(8 + 1, gpu(kUavMvec0 + slot));
                list2->SetComputeRootDescriptorTable(8 + 2, gpu(kUavStats));
                list2->Dispatch((W + 15u) / 16u, (H + 15u) / 16u, 1);

                addBarrier(list2.Get(), vkStgOut.Get(), kSrvState, D3D12_RESOURCE_STATE_COMMON);
                addBarrier(list2.Get(), outMv, kUavState, kSrvState);
            }
        }

        if (backendKind == OpticalFlowBackend::D3D12Fallback) {
            if (FAILED(alloc2->Reset()) || FAILED(list2->Reset(alloc2.Get(), nullptr))) return false;
            list2->SetDescriptorHeaps(1, heaps);
            list2->SetComputeRootSignature(rootSig.Get());

            addBarrier(list2.Get(), currentColor, inputState, kSrvState);
            addBarrier(list2.Get(), currentDepth, inputState, kSrvState);

            FallbackParams fp{};
            fp.width = W;
            fp.height = H;
            fp.depthReversed = depthReversed ? 1u : 0u;
            fp.resetHistory = effectiveReset ? 1u : 0u;
            fp.sigmaZ = 0.02f;

            // ClearStats (u2)
            list2->SetPipelineState(psoClearStats.Get());
            list2->SetComputeRootDescriptorTable(8 + 2, gpu(kUavStats));
            list2->Dispatch(1, 1, 1);
            addUavBarrier(list2.Get(), statsGpu.Get());

            if (!effectiveReset) {
                // BuildLumaPair: t0=curColor, t1=prevColor -> u0=curL0, u1=prevL0
                addBarrier(list2.Get(), curL0.Get(), kSrvState, kUavState);
                addBarrier(list2.Get(), prevL0.Get(), kSrvState, kUavState);
                list2->SetPipelineState(psoBuildLumaPair.Get());
                list2->SetComputeRoot32BitConstants(0, 16, &fp, 0);
                list2->SetComputeRootDescriptorTable(1 + 0, gpu(kSrvCurColor));
                list2->SetComputeRootDescriptorTable(1 + 1, gpu(kSrvPrevColor));
                list2->SetComputeRootDescriptorTable(8 + 0, gpu(kUavCurL0));
                list2->SetComputeRootDescriptorTable(8 + 1, gpu(kUavPrevL0));
                list2->Dispatch((W + 15u) / 16u, (H + 15u) / 16u, 1);
                addBarrier(list2.Get(), curL0.Get(), kUavState, kSrvState);
                addBarrier(list2.Get(), prevL0.Get(), kUavState, kSrvState);

                auto dispatchDown = [&](ID3D12Resource* dstRes, uint32_t srvSrc, uint32_t uavDst,
                                        uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
                    FallbackParams dp = fp;
                    dp.srcW = sw; dp.srcH = sh; dp.dstW = dw; dp.dstH = dh;
                    addBarrier(list2.Get(), dstRes, kSrvState, kUavState);
                    list2->SetPipelineState(psoDownsample2x.Get());
                    list2->SetComputeRoot32BitConstants(0, 16, &dp, 0);
                    list2->SetComputeRootDescriptorTable(1 + 4, gpu(srvSrc));
                    list2->SetComputeRootDescriptorTable(8 + 2, gpu(uavDst));
                    list2->Dispatch((dw + 15u) / 16u, (dh + 15u) / 16u, 1);
                    addBarrier(list2.Get(), dstRes, kUavState, kSrvState);
                };
                dispatchDown(curL1.Get(), kSrvCurL0, kUavCurL1, W, H, w1, h1);
                dispatchDown(prevL1.Get(), kSrvPrevL0, kUavPrevL1, W, H, w1, h1);
                dispatchDown(curL2.Get(), kSrvCurL1, kUavCurL2, w1, h1, w2, h2);
                dispatchDown(prevL2.Get(), kSrvPrevL1, kUavPrevL2, w1, h1, w2, h2);

                auto dispatchMatch = [&](ID3D12Resource* outRes, uint32_t srvCur, uint32_t srvPrev,
                                         uint32_t srvCoarse, uint32_t uavOut,
                                         uint32_t sw, uint32_t sh, uint32_t gw, uint32_t gh,
                                         uint32_t pgw, uint32_t pgh, uint32_t rad, uint32_t sub) {
                    FallbackParams mp = fp;
                    mp.srcW = sw; mp.srcH = sh; mp.gw = gw; mp.gh = gh;
                    mp.prevGw = pgw; mp.prevGh = pgh; mp.searchRadius = rad; mp.doSubpixel = sub;
                    addBarrier(list2.Get(), outRes, kSrvState, kUavState);
                    list2->SetPipelineState(psoMatchBlock.Get());
                    list2->SetComputeRoot32BitConstants(0, 16, &mp, 0);
                    list2->SetComputeRootDescriptorTable(1 + 4, gpu(srvCur));
                    list2->SetComputeRootDescriptorTable(1 + 5, gpu(srvPrev));
                    list2->SetComputeRootDescriptorTable(1 + 6, gpu(srvCoarse));
                    list2->SetComputeRootDescriptorTable(8 + 3, gpu(uavOut));
                    list2->Dispatch((gw + 7u) / 8u, (gh + 7u) / 8u, 1);
                    addBarrier(list2.Get(), outRes, kUavState, kSrvState);
                };
                dispatchMatch(flowL2.Get(), kSrvCurL2, kSrvPrevL2, kSrvFlowL2, kUavFlowL2, w2, h2, gw2, gh2, 0, 0, 8, 0);
                dispatchMatch(flowL1.Get(), kSrvCurL1, kSrvPrevL1, kSrvFlowL2, kUavFlowL1, w1, h1, gw1, gh1, gw2, gh2, 3, 0);
                dispatchMatch(flowL0.Get(), kSrvCurL0, kSrvPrevL0, kSrvFlowL1, kUavFlowL0, W, H, gw0, gh0, gw1, gh1, 2, 1);
            }

            // FallbackUpsample: t0=curColor, t1=prevColor, t2=curDepth, t3=prevDepth, t6=flowL0 -> u4=mvec, u5=stats
            fp.gw = gw0; fp.gh = gh0;
            addBarrier(list2.Get(), outMv, kSrvState, kUavState);
            list2->SetPipelineState(psoFallbackUpsample.Get());
            list2->SetComputeRoot32BitConstants(0, 16, &fp, 0);
            list2->SetComputeRootDescriptorTable(1 + 0, gpu(kSrvCurColor));
            list2->SetComputeRootDescriptorTable(1 + 1, gpu(effectiveReset ? kSrvCurColor : kSrvPrevColor));
            list2->SetComputeRootDescriptorTable(1 + 2, gpu(kSrvCurDepth));
            list2->SetComputeRootDescriptorTable(1 + 3, gpu(effectiveReset ? kSrvCurDepth : kSrvPrevDepth));
            list2->SetComputeRootDescriptorTable(1 + 6, gpu(kSrvFlowL0));
            list2->SetComputeRootDescriptorTable(8 + 4, gpu(kUavMvec0 + slot));
            list2->SetComputeRootDescriptorTable(8 + 5, gpu(kUavStats));
            list2->Dispatch((W + 15u) / 16u, (H + 15u) / 16u, 1);
            addBarrier(list2.Get(), outMv, kUavState, kSrvState);
        }

        // Copy currentColor -> prevColor and currentDepth -> prevDepth for next frame, plus 16-byte stats readback
        addBarrier(list2.Get(), currentColor, kSrvState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        addBarrier(list2.Get(), currentDepth, kSrvState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        addBarrier(list2.Get(), prevColor.Get(), kSrvState, D3D12_RESOURCE_STATE_COPY_DEST);
        addBarrier(list2.Get(), prevDepth.Get(), kSrvState, D3D12_RESOURCE_STATE_COPY_DEST);
        list2->CopyResource(prevColor.Get(), currentColor);
        list2->CopyResource(prevDepth.Get(), currentDepth);
        addBarrier(list2.Get(), currentColor, D3D12_RESOURCE_STATE_COPY_SOURCE, inputState);
        addBarrier(list2.Get(), currentDepth, D3D12_RESOURCE_STATE_COPY_SOURCE, inputState);
        addBarrier(list2.Get(), prevColor.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kSrvState);
        addBarrier(list2.Get(), prevDepth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kSrvState);

        addBarrier(list2.Get(), statsGpu.Get(), kUavState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list2->CopyBufferRegion(statsReadback.Get(), 0, statsGpu.Get(), 0, 16);
        addBarrier(list2.Get(), statsGpu.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kUavState);

        if (FAILED(list2->Close())) return false;
        ID3D12CommandList* l2[] = {list2.Get()};
        queue->ExecuteCommandLists(1, l2);

        const uint64_t doneTarget = ++doneVal;
        if (FAILED(queue->Signal(doneFence.Get(), doneTarget)) || !waitFence(doneFence.Get(), doneTarget)) {
            return false;
        }

        uint32_t stats[4]{};
        void* mapped = nullptr;
        D3D12_RANGE readRange{0, 16};
        if (SUCCEEDED(statsReadback->Map(0, &readRange, &mapped)) && mapped) {
            std::memcpy(stats, mapped, sizeof(stats));
            D3D12_RANGE emptyRange{0, 0};
            statsReadback->Unmap(0, &emptyRange);
        }

        const uint32_t count = (std::max)(stats[0], 1u);
        const float meanLumaDiff = static_cast<float>(stats[1]) / (1024.0f * static_cast<float>(count));
        const float depthJumpFrac = static_cast<float>(stats[2]) / static_cast<float>(count);
        const bool sceneCut = effectiveReset || (meanLumaDiff > 0.28f) || (depthJumpFrac > 0.60f);

        hasHistory = true;
        parity ^= 1u;

        out.motionVectors = outMv;
        out.sceneCut = sceneCut;
        out.meanLumaDiff = meanLumaDiff;
        out.depthJumpFraction = depthJumpFrac;
        out.backend = backendKind;
        return true;
    }
};

HostOpticalFlowEngine::HostOpticalFlowEngine() : impl_(std::make_unique<Impl>()) {}
HostOpticalFlowEngine::~HostOpticalFlowEngine() = default;

bool HostOpticalFlowEngine::open(ID3D12Device* device,
                                 ID3D12CommandQueue* queue,
                                 uint32_t width,
                                 uint32_t height,
                                 bool forceFallback) {
    return impl_->open(device, queue, width, height, forceFallback);
}

void HostOpticalFlowEngine::close() {
    if (impl_) impl_->close();
}

OpticalFlowBackend HostOpticalFlowEngine::backend() const noexcept {
    return impl_ ? impl_->backendKind : OpticalFlowBackend::None;
}

uint32_t HostOpticalFlowEngine::width() const noexcept {
    return impl_ ? impl_->W : 0;
}

uint32_t HostOpticalFlowEngine::height() const noexcept {
    return impl_ ? impl_->H : 0;
}

uint32_t HostOpticalFlowEngine::gridSize() const noexcept {
    return impl_ ? impl_->gridSize : 0;
}

bool HostOpticalFlowEngine::compute(uint32_t slotIndex,
                                    ID3D12Resource* currentColor,
                                    ID3D12Resource* currentDepth,
                                    bool depthReversed,
                                    bool resetHistory,
                                    OpticalFlowOutput& out,
                                    D3D12_RESOURCE_STATES inputState) {
    return impl_ && impl_->compute(slotIndex, currentColor, currentDepth, depthReversed, resetHistory, out, inputState);
}

}  // namespace modavd
