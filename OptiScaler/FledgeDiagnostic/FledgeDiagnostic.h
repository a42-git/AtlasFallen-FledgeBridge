#pragma once
#include <vulkan/vulkan.h>
// Fledge Bridge for Atlas Fallen (Vulkan): DLSS / OptiScaler bridge, SMAA, sharpening and image fixes. Install() runs outside DllMain.
namespace FledgeDiagnostic {
 bool Install();
 void Report();
 void DrawOverlay();
 void CaptureDevice(VkInstance instance,VkPhysicalDevice physical,VkDevice device,PFN_vkGetDeviceProcAddr getProc);
 void ForgetDevice(VkDevice device);
 // enables the Vulkan device features the fsr4vk FSR 4 INT8 provider needs, on the local VkDeviceCreateInfo copy
 void PrepareDeviceFeatures(VkPhysicalDevice physical,VkDeviceCreateInfo* createInfo);
 // true once PrepareDeviceFeatures ran; enabledFlags bit0 = robustBufferAccess (fsr4vk device snapshot)
 bool DeviceSnapshot(uint32_t* enabledFlags);
 // the FFX upscaler version id in use (fsr4vk ids start with 0xF5A5CA1E); the render-size copy only runs for them
 void NoteFsrProvider(uint64_t versionId);
 // returns a tracking wrapper for image/view create/destroy when the driver inline hooks failed, else nullptr.
 PFN_vkVoidFunction DeviceProcOverride(const char* name);
 void ObserveBarriers(VkCommandBuffer cmd,VkPipelineStageFlags srcStage,VkPipelineStageFlags dstStage,uint32_t count,const VkImageMemoryBarrier* barriers);
 void ObserveBarriers2(VkCommandBuffer cmd,const VkDependencyInfo* info);
}
