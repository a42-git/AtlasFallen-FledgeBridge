#include "pch.h"
#include "FledgeDiagnostic.h"
#include <Windows.h>
#include <detours/detours.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <atomic>
#include <cstdint>
#include <intrin.h>
#include <array>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <algorithm>
#include <initializer_list>
#include <string>
#include <thread>
#include <vulkan/vulkan.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <State.h>
#include <Util.h>
#include <resource.h>
#include <proxies/NVNGX_Proxy.h>
#include <fsr2/ffx_fsr2.h>
#include <cstddef>
#include <imgui/imgui.h>
#include "SmaaData.h"
#include "CropData.h"
extern "C" {
    alignas(8) void* FledgeOriginal[11] = {};
    alignas(8) volatile LONG64 FledgeHits[11] = {};
    void FledgeProbe0(); void FledgeProbe1(); void FledgeProbe2();
    void FledgeProbe3(); void FledgeProbe4(); void FledgeProbe5();
}
namespace {
struct Target { const char* name; unsigned rva; unsigned char sig[20]; };
constexpr unsigned kTargetCount = 9;
const Target targets[] = {
 {"EXE RenderTask",0xAAB430,{0x48,0x8b,0xc4,0x48,0x89,0x58,0x08,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x8d}},
 {"EXE PublicDispatch",0xF17CC0,{0x48,0x85,0xc9,0x74,0x36,0x48,0x85,0xd2,0x74,0x31,0x8b,0x41,0x04,0x39,0x82,0x20,0x05,0,0,0x77}},
 {"EXE InternalDispatch",0xF168A0,{0x40,0x55,0x41,0x55,0x41,0x57,0x48,0x8d,0xac,0x24,0x20,0xe2,0xff,0xff,0xb8,0xe0,0x1e,0,0,0xe8}},
 {"CORE RenderTask",0x26AACA0,{0x48,0x8b,0xc4,0x48,0x89,0x58,0x08,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x8d}},
 {"CORE PublicDispatch",0x2A02B60,{0x48,0x85,0xc9,0x74,0x36,0x48,0x85,0xd2,0x74,0x31,0x8b,0x41,0x04,0x39,0x82,0x20,0x05,0,0,0x77}},
 {"CORE InternalDispatch",0x2A01740,{0x40,0x55,0x41,0x55,0x41,0x57,0x48,0x8d,0xac,0x24,0x20,0xe2,0xff,0xff,0xb8,0xe0,0x1e,0,0,0xe8}},
 {"CORE Create",0x2A029A0,{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xda,0x41,0xb8,0x60,0x02,0x01,0x00,0x33}},
 {"CORE Destroy",0x2A02A30,{0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x48,0x85,0xc9,0x75,0x0b,0xb8,0x00,0x00,0x00,0x80,0x48}},
 {"CORE GetTextureResourceVK",0x2A07F00,{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x49,0x8b,0xd8,0x33,0xd2}}
};
using DispatchFn = uint32_t (*)(void*, const void*);
using DestroyFn = uint32_t (*)(void*);
uint32_t ObserveDispatch(void*, const void*);
uint32_t ObserveCreate(void*, const void*);
uint32_t ObserveDestroy(void*);
// Explicit MS x64 lowering of the 184-byte by-value FfxResource return.
using TextureFn = void* (*)(void*, void*, VkImage, VkImageView, uint32_t, uint32_t, VkFormat, const wchar_t*, uint32_t);
void* ObserveTexture(void*, void*, VkImage, VkImageView, uint32_t, uint32_t, VkFormat, const wchar_t*, uint32_t);
void* const probes[] = {reinterpret_cast<void*>(FledgeProbe0),reinterpret_cast<void*>(FledgeProbe1),reinterpret_cast<void*>(FledgeProbe2),reinterpret_cast<void*>(FledgeProbe3),reinterpret_cast<void*>(ObserveDispatch),reinterpret_cast<void*>(FledgeProbe5),reinterpret_cast<void*>(ObserveCreate),reinterpret_cast<void*>(ObserveDestroy),reinterpret_cast<void*>(ObserveTexture)};
std::atomic<ULONGLONG> sampleTick{0};
std::atomic<unsigned> generation{0};
std::atomic<unsigned> sampledGeneration{~0u};
uintptr_t coreBase=0;
std::atomic<bool> installed{false};
std::atomic<bool> attempted{false};
std::atomic<ULONGLONG> last{0};
std::atomic<bool> verboseLog{false};
// FledgeBridge.log keeps start-up information and anything that went wrong; VerboseLog=1 in the INI adds the per-event detail.
void Log(const char* msg) {
 if(!verboseLog.load()){
  static const char* const keep[]={"failed","FAILED","unavailable","NOT ","not loaded","mismatch","exception","missing","error","blocked","install","settings:","FSR provider","not available","ACTIVE","ModelPreset","rejected","released at"};
  bool important=false;for(const char* k:keep)if(strstr(msg,k)){important=true;break;}
  if(!important)return;
 }
 wchar_t path[MAX_PATH]{};
 DWORD n=GetModuleFileNameW(nullptr,path,MAX_PATH);
 if (!n || n>=MAX_PATH) return;
 auto slash=wcsrchr(path,L'\\'); if(!slash) return;
 constexpr wchar_t filename[]=L"FledgeBridge.log";
 if ((slash-path)+1+_countof(filename)>MAX_PATH) return;
 wcscpy_s(slash+1,MAX_PATH-(slash+1-path),filename);
 static volatile LONG started=0;const bool first=InterlockedExchange(&started,1)==0; // a new file for every game start
 FILE* f=nullptr; if(!_wfopen_s(&f,path,first?L"w":L"a") && f){fprintf(f,"%s\n",msg); fclose(f);}
}
// Only copy the common prefix shared by the bundled 2.1.2 and 2.2.1 headers.
// The observed wrapper checks renderSize at 0x520/0x524. No resource pointer is dereferenced.
template<class T> T ReadField(const unsigned char* bytes, size_t offset) {
 T value{}; std::memcpy(&value,bytes+offset,sizeof(value)); return value;
}
bool Snapshot(const void* src, void* dst, size_t size) {
 SIZE_T copied=0;
 return src && ReadProcessMemory(GetCurrentProcess(),src,dst,size,&copied) && copied==size;
}

// Only these prefixes are read; no dependency on the 2.2-only trailing fields.
static_assert(sizeof(void*) == 8);
static_assert(sizeof(FfxResource) == 0xb8);
static_assert(offsetof(FfxResource, descriptorData) == 0xb0);
static_assert(offsetof(FfxFsr2DispatchDescription, renderSize) == 0x520);
static_assert(offsetof(FfxFsr2DispatchDescription, jitterOffset) == 0x510); // native FSR2 jitter strength writes here
static_assert(offsetof(FfxFsr2DispatchDescription, reset) == 0x538);
static_assert(offsetof(FfxFsr2DispatchDescription, cameraFovAngleVertical) == 0x544);
static_assert(offsetof(FfxFsr2ContextDescription, device) == 0x88);
constexpr unsigned kResources = 7;
constexpr unsigned kColor = 0, kDepth = 1, kMotion = 2, kExposure = 3, kReactive = 4, kTransparency = 5, kOutput = 6;

// NGXExposure=Game: pass the engine FSR2 exposure texture instead of DLSS auto exposure.
std::atomic<bool> ngxGameExposure{false};
std::atomic<int> ngxPath{0};
std::atomic<bool> fsrIsFsr4Vk{false};
namespace mb{std::atomic<bool> active{false};std::atomic<float> scale{1.f},protect{0.f},lo{0.3f},hi{1.5f};std::atomic<unsigned> patched{0},failed{0};} // motion blur
// Vulkan device features the fsr4vk INT8 provider needs; they must be on at vkCreateDevice.
namespace devfeat {
 std::atomic<bool> enabled{true};
 struct Snapshot{bool valid{};bool robust{};};
 Snapshot snap;
} // 0 = direct NGX (default), 1 = OptiScaler's own NGX layer (its menu picks DLSS / XeSS / FSR 3.1)
// JitterCorrection=1 sends k*J(previous frame), k=-0.5*engineJitterScale (measured on raw captures).
std::atomic<bool> jitterCorrection{true};
std::atomic<float> jitterStrength{1.f}; // 0..1 multiplier on the jitter the engine applies and the correction we send (lower = sharper, less AA)
std::atomic<float> engineJitterScale{1.f}; // 1 = engine untouched; set only after the code cave verified
void* jitterCave=nullptr;
// HairPrevPositions: give the hair vertex shader last frame's vertex positions (see hp namespace). It needs the draw
// hooks (hf namespace, "hairFinderEnabled" for historical reasons) and the shader hooks.
std::atomic<bool> hairFinderEnabled{false};
std::atomic<bool> hairPrevRequested{false},hairPrevActive{false},shaderAuditHooked{false};
std::mutex hfModuleMutex;std::unordered_map<VkShaderModule,bool> hfModuleWritesMV; // fragment module writes motion vectors
// Exact return addresses of the calls to ffxGetTextureResourceVK in the verified RenderTask.
constexpr uintptr_t textureCallers[kResources] = {0x26AB21B, 0x26AB36E, 0x26AB4C4, 0x26AB85C, 0x26AB655, 0x26AB70D, 0x26AB9AB};
struct TextureCapture {
 void* context{}; VkImage image{}; VkImageView view{};
 uint32_t width{}, height{}, state{}; VkFormat format{VK_FORMAT_UNDEFINED}; bool present{};
};
struct BarrierCapture {
 VkCommandBuffer command{}; VkImageLayout oldLayout{VK_IMAGE_LAYOUT_UNDEFINED}, newLayout{VK_IMAGE_LAYOUT_UNDEFINED};
 VkImageSubresourceRange range{}; uint32_t srcQueue{}, dstQueue{};
 uint64_t srcStage{}, dstStage{}, srcAccess{}, dstAccess{}; unsigned count{};
};
struct FrameCapture {
 std::array<TextureCapture,kResources> textures{};
 std::array<BarrierCapture,kResources> before{}, inside{};
 bool sample{}, inNative{};
};
thread_local FrameCapture frame{};
struct ImageMeta {
 VkDevice device{}; VkFormat format{VK_FORMAT_UNDEFINED}; VkImageType type{};
 VkExtent3D extent{}; uint32_t mips{}, layers{}; VkSampleCountFlagBits samples{};
 VkImageUsageFlags usage{}; VkImageCreateFlags flags{}; std::array<char,96> name{};
};
struct ViewMeta {
 VkDevice device{}; VkImage image{}; VkFormat format{VK_FORMAT_UNDEFINED};
 VkImageViewType type{}; VkImageSubresourceRange range{}; VkComponentMapping components{};
};
struct DeviceMeta { VkInstance instance{}; VkPhysicalDevice physical{}; VkDevice device{}; };
struct ContextMeta { uint32_t flags{}, maxW{}, maxH{}, outW{}, outH{}; VkDevice device{}; unsigned epoch{}; };
std::mutex resourceMutex;
std::unordered_map<VkImage,ImageMeta> images;
std::unordered_map<VkImageView,ViewMeta> views;
std::unordered_map<void*,ContextMeta> contexts;
DeviceMeta deviceInfo{};
std::atomic<bool> resourceHooks{false}, resourceAttempted{false}, resourceFault{false}, ngxAttempted{false};
std::atomic<bool> ngxReady{false};
std::atomic<unsigned long long> imageCreates{0}, viewCreates{0}, imageDestroys{0}, viewDestroys{0};
PFN_vkCreateSampler originalCreateSampler=nullptr;
// MaterialSamplerBias / MaterialAnisotropy: applied to the two startup material samplers (call sites proven by stacks).
std::atomic<float> materialStartupBias{0.f}, deviceMaxBias{0.f}, deviceMaxAniso{0.f};
std::atomic<float> materialAnisotropy{0.f}; // 0 = engine (8x)
// Shader-side settings: film grain scale (post-combine) and the engine CAS shader used for sharpening after DLSS.
namespace rp {
 std::atomic<int> flagTAAAllowed{-1},flagTAA{-1},flagSMAA{-1};
 std::atomic<float> grainScale{1.f};std::atomic<bool> grainActive{false};std::atomic<unsigned> grainModules{0};
 bool Has(const unsigned char* b,size_t n,const char* k){const size_t l=strlen(k);return std::search(b,b+n,k,k+l)!=b+n;}
}
namespace cas {
 std::mutex codeMutex;std::vector<uint32_t> spirv;std::atomic<float> strength{0.f};std::atomic<int> state{0}; // 0 not tried, 1 ready, 2 failed
 std::atomic<unsigned long long> frames{0};
}
// FoliageMipBias: alpha-tested scene shaders end at this total bias (material sampler bias included).
std::atomic<bool> foliageBiasRequested{false},foliageBiasActive{false};std::atomic<float> foliageMipBias{-3.f};
std::atomic<unsigned> foliageModules{0},foliageFailed{0};
// HairReactive: fragment modules that write the engine's FSR2 reactive mask get a twin that writes this value instead;
// hair pipelines are created with the twin.
namespace hb {
 std::mutex mutex;PFN_vkDestroyShaderModule destroyModule=nullptr;
 std::unordered_map<VkShaderModule,VkShaderModule> reactTwin;std::unordered_map<VkShaderModule,uint32_t> reactLoc;std::atomic<float> hairReactive{0.f};std::atomic<bool> reactOn{false};
 std::atomic<unsigned> rFailures{0};
}
// LodDistanceFactor: engine mesh LOD distance factor (above 1 moves LOD switches farther: less pop-in, more GPU).
std::atomic<bool> lodAvailable{false};
std::atomic<float> geometryFactor{0.f}, geometryObserved{1.f};
VKAPI_ATTR VkResult VKAPI_CALL TrackCreateSampler(VkDevice device,const VkSamplerCreateInfo* info,const VkAllocationCallbacks* allocator,VkSampler* sampler) {
 VkSamplerCreateInfo adjusted{};bool modified=false;
 const float requested=materialStartupBias.load(), limit=deviceMaxBias.load();
 const float anisoReq=materialAnisotropy.load(),anisoMax=deviceMaxAniso.load();
 if(info && coreBase && ((requested!=0.f && limit>0.f)||(anisoReq>0.f&&anisoMax>0.f)) && info->pNext==nullptr && info->anisotropyEnable && !info->compareEnable && !info->unnormalizedCoordinates && info->mipmapMode==VK_SAMPLER_MIPMAP_MODE_LINEAR && info->maxLod>1.f) {
  void* stack[12]{};const auto count=CaptureStackBackTrace(0,12,stack,nullptr);
  bool match=false;for(unsigned i=1;i<count;++i) {const auto addr=reinterpret_cast<uintptr_t>(stack[i]);if(addr==coreBase+0x26333D6 || addr==coreBase+0x2633514) {match=true;break;}}
  if(match) {adjusted=*info;if(requested!=0.f&&limit>0.f){float target=info->mipLodBias+requested;if(target>limit)target=limit;if(target<-limit)target=-limit;adjusted.mipLodBias=target;}
   if(anisoReq>0.f&&anisoMax>0.f)adjusted.maxAnisotropy=anisoReq<anisoMax?anisoReq:anisoMax;modified=true;}
 }
 const auto result=originalCreateSampler(device,modified?&adjusted:info,allocator,sampler);
 if(modified && result==VK_SUCCESS) {char msg[224];sprintf_s(msg,"[Fledge] material sampler bias %.3f -> %.3f (limit %.3f), anisotropy %.1f -> %.1f",info->mipLodBias,adjusted.mipLodBias,limit,info->maxAnisotropy,adjusted.maxAnisotropy);Log(msg);}
 return result;
}
// MotionVectorFormat=Float: the engine renders motion vectors to R16G16_SNORM normalized to the screen,
// which quantizes them to 0.117 px (x) / 0.066 px (y) at 4K. Create such color attachments as R16G16_SFLOAT
// instead (same values, much finer near zero), with matching views and render-pass attachments. No shader change.
std::atomic<bool> mvFloatRequested{false},mvFloatActive{false};
std::atomic<unsigned> mvImagesConverted{0},mvViewsConverted{0},mvPassAttachmentsConverted{0},mvImagesSkipped{0};
std::mutex mvMutex;std::unordered_set<VkImage> mvConvertedImages;
bool MvFloatCandidate(const VkImageCreateInfo* info){return info&&info->format==VK_FORMAT_R16G16_SNORM&&(info->usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);}
bool MvFloatConvertible(const VkImageCreateInfo* info){return MvFloatCandidate(info)&&!(info->usage&VK_IMAGE_USAGE_STORAGE_BIT)&&!(info->flags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)&&info->pNext==nullptr;}
// Returns the create info to pass on; fills 'copy' when converting.
const VkImageCreateInfo* MvFloatImageInfo(const VkImageCreateInfo* info,VkImageCreateInfo& copy,bool& converted){
 converted=false;if(!mvFloatActive.load()||!MvFloatCandidate(info))return info;
 if(!MvFloatConvertible(info)){if(mvImagesSkipped.fetch_add(1)<8){char m[200];sprintf_s(m,"[Fledge] mv-float WARNING: R16G16_SNORM attachment %ux%u not converted (usage=0x%X flags=0x%X pNext=%u)",info->extent.width,info->extent.height,unsigned(info->usage),unsigned(info->flags),unsigned(info->pNext!=nullptr));Log(m);}return info;}
 copy=*info;copy.format=VK_FORMAT_R16G16_SFLOAT;converted=true;return &copy;
}
void MvFloatRememberImage(VkImage image,const VkImageCreateInfo* info){
 try{std::lock_guard<std::mutex> l(mvMutex);mvConvertedImages.insert(image);}catch(...){}
 const unsigned n=++mvImagesConverted;if(n<=8){char m[160];sprintf_s(m,"[Fledge] mv-float image %p %ux%u created as R16G16_SFLOAT (#%u)",(void*)image,info->extent.width,info->extent.height,n);Log(m);}
}
const VkImageViewCreateInfo* MvFloatViewInfo(const VkImageViewCreateInfo* info,VkImageViewCreateInfo& copy){
 if(!mvFloatActive.load()||!info||info->format!=VK_FORMAT_R16G16_SNORM)return info;
 bool hit=false;try{std::lock_guard<std::mutex> l(mvMutex);hit=mvConvertedImages.count(info->image)!=0;}catch(...){}
 if(!hit)return info;copy=*info;copy.format=VK_FORMAT_R16G16_SFLOAT;++mvViewsConverted;return &copy;
}
// the engine (FSR2 resource description) still reports R16G16_SNORM for the motion vectors after we
// created the image as R16G16_SFLOAT. Accept exactly that pair; DLSS gets the real (view) format.
bool MvFloatViewMatches(unsigned i,VkFormat reported,VkFormat image,VkFormat view){return i==kMotion&&mvFloatActive.load()&&reported==VK_FORMAT_R16G16_SNORM&&image==VK_FORMAT_R16G16_SFLOAT&&view==VK_FORMAT_R16G16_SFLOAT;}
void MvFloatForgetImage(VkImage image){if(!mvFloatActive.load())return;try{std::lock_guard<std::mutex> l(mvMutex);mvConvertedImages.erase(image);}catch(...){}}
PFN_vkCreateImage originalCreateImage=nullptr;
PFN_vkDestroyImage originalDestroyImage=nullptr;
PFN_vkCreateImageView originalCreateView=nullptr;
PFN_vkDestroyImageView originalDestroyView=nullptr;

VKAPI_ATTR VkResult VKAPI_CALL TrackCreateImage(VkDevice device,const VkImageCreateInfo* info,const VkAllocationCallbacks* allocator,VkImage* image) {
 VkImageCreateInfo mvCopy{};bool mvConverted=false;const VkImageCreateInfo* passed=MvFloatImageInfo(info,mvCopy,mvConverted);
 auto result=originalCreateImage(device,passed,allocator,image);
 if(result==VK_SUCCESS && mvConverted && image && *image) MvFloatRememberImage(*image,info);
 info=passed;
 if(result==VK_SUCCESS && info && image && *image) {
  try { std::lock_guard<std::mutex> lock(resourceMutex);
   if(device==deviceInfo.device) { images[*image]={device,info->format,info->imageType,info->extent,info->mipLevels,info->arrayLayers,info->samples,info->usage,info->flags}; ++imageCreates; }
  } catch(...) { resourceFault.store(true); }
 }
 return result;
}
VKAPI_ATTR void VKAPI_CALL TrackDestroyImage(VkDevice device,VkImage image,const VkAllocationCallbacks* allocator) {
 MvFloatForgetImage(image);
 try { std::lock_guard<std::mutex> lock(resourceMutex); if(device==deviceInfo.device) { images.erase(image); ++imageDestroys; } }
 catch(...) { resourceFault.store(true); }
 originalDestroyImage(device,image,allocator);
}
VKAPI_ATTR VkResult VKAPI_CALL TrackCreateView(VkDevice device,const VkImageViewCreateInfo* info,const VkAllocationCallbacks* allocator,VkImageView* view) {
 VkImageViewCreateInfo mvCopy{};info=MvFloatViewInfo(info,mvCopy);
 auto result=originalCreateView(device,info,allocator,view);
 if(result==VK_SUCCESS && info && view && *view) {
  try { std::lock_guard<std::mutex> lock(resourceMutex);
   if(device==deviceInfo.device) { views[*view]={device,info->image,info->format,info->viewType,info->subresourceRange,info->components}; ++viewCreates; }
  } catch(...) { resourceFault.store(true); }
 }
 return result;
}
VKAPI_ATTR void VKAPI_CALL TrackDestroyView(VkDevice device,VkImageView view,const VkAllocationCallbacks* allocator) {
 try { std::lock_guard<std::mutex> lock(resourceMutex); if(device==deviceInfo.device) { views.erase(view); ++viewDestroys; } }
 catch(...) { resourceFault.store(true); }
 originalDestroyView(device,view,allocator);
}
// fallback image tracking when inline hooks on the driver entry points cannot be installed
// (Detours error 8: no free memory for a trampoline near the driver). Two non-driver paths:
//  1) vkGetDeviceProcAddr override: OptiScaler's hkvkGetDeviceProcAddr asks DeviceProcOverride() and hands
//     the engine the Track* wrappers above (they call the real driver functions directly).
//  2) Inline hooks on vulkan-1.dll's exported trampolines, for engines that call the loader exports.
// Each create/destroy reaches exactly one wrapper because the driver functions themselves stay unhooked.
std::atomic<bool> procAddrTracking{false};
PFN_vkCreateImage loaderCreateImage=nullptr;
PFN_vkDestroyImage loaderDestroyImage=nullptr;
PFN_vkCreateImageView loaderCreateView=nullptr;
PFN_vkDestroyImageView loaderDestroyView=nullptr;
VKAPI_ATTR VkResult VKAPI_CALL LoaderCreateImage(VkDevice device,const VkImageCreateInfo* info,const VkAllocationCallbacks* allocator,VkImage* image) {
 VkImageCreateInfo mvCopy{};bool mvConverted=false;const VkImageCreateInfo* passed=MvFloatImageInfo(info,mvCopy,mvConverted);
 auto result=loaderCreateImage(device,passed,allocator,image);
 if(result==VK_SUCCESS && mvConverted && image && *image) MvFloatRememberImage(*image,info);
 info=passed;
 if(result==VK_SUCCESS && info && image && *image) {
  try { std::lock_guard<std::mutex> lock(resourceMutex);
   if(device==deviceInfo.device) { images[*image]={device,info->format,info->imageType,info->extent,info->mipLevels,info->arrayLayers,info->samples,info->usage,info->flags}; ++imageCreates; }
  } catch(...) { resourceFault.store(true); }
 }
 return result;
}
VKAPI_ATTR void VKAPI_CALL LoaderDestroyImage(VkDevice device,VkImage image,const VkAllocationCallbacks* allocator) {
 MvFloatForgetImage(image);
 try { std::lock_guard<std::mutex> lock(resourceMutex); if(device==deviceInfo.device) { images.erase(image); ++imageDestroys; } }
 catch(...) { resourceFault.store(true); }
 loaderDestroyImage(device,image,allocator);
}
VKAPI_ATTR VkResult VKAPI_CALL LoaderCreateView(VkDevice device,const VkImageViewCreateInfo* info,const VkAllocationCallbacks* allocator,VkImageView* view) {
 VkImageViewCreateInfo mvCopy{};info=MvFloatViewInfo(info,mvCopy);
 auto result=loaderCreateView(device,info,allocator,view);
 if(result==VK_SUCCESS && info && view && *view) {
  try { std::lock_guard<std::mutex> lock(resourceMutex);
   if(device==deviceInfo.device) { views[*view]={device,info->image,info->format,info->viewType,info->subresourceRange,info->components}; ++viewCreates; }
  } catch(...) { resourceFault.store(true); }
 }
 return result;
}
VKAPI_ATTR void VKAPI_CALL LoaderDestroyView(VkDevice device,VkImageView view,const VkAllocationCallbacks* allocator) {
 try { std::lock_guard<std::mutex> lock(resourceMutex); if(device==deviceInfo.device) { views.erase(view); ++viewDestroys; } }
 catch(...) { resourceFault.store(true); }
 loaderDestroyView(device,view,allocator);
}
PFN_vkCreateRenderPass rpDriver=nullptr,rpLoader=nullptr;std::atomic<bool> rpViaOverride{false};
const VkRenderPassCreateInfo* MvFloatPassInfo(const VkRenderPassCreateInfo* ci,VkRenderPassCreateInfo& copy,std::vector<VkAttachmentDescription>& att){
 if(!mvFloatActive.load()||!ci||!ci->pAttachments||!ci->attachmentCount)return ci;
 bool any=false;for(uint32_t i=0;i<ci->attachmentCount;++i)if(ci->pAttachments[i].format==VK_FORMAT_R16G16_SNORM)any=true;
 if(!any)return ci;att.assign(ci->pAttachments,ci->pAttachments+ci->attachmentCount);
 for(auto& a:att)if(a.format==VK_FORMAT_R16G16_SNORM){a.format=VK_FORMAT_R16G16_SFLOAT;const unsigned n=++mvPassAttachmentsConverted;if(n<=8){char m[120];sprintf_s(m,"[Fledge] mv-float render-pass attachment converted (#%u)",n);Log(m);}}
 copy=*ci;copy.pAttachments=att.data();return &copy;
}
VKAPI_ATTR VkResult VKAPI_CALL RpCreate(VkDevice d,const VkRenderPassCreateInfo* ci,const VkAllocationCallbacks* a,VkRenderPass* out){VkRenderPassCreateInfo copy{};std::vector<VkAttachmentDescription> att;return rpDriver(d,MvFloatPassInfo(ci,copy,att),a,out);}
VKAPI_ATTR VkResult VKAPI_CALL RpLoaderCreate(VkDevice d,const VkRenderPassCreateInfo* ci,const VkAllocationCallbacks* a,VkRenderPass* out){VkRenderPassCreateInfo copy{};std::vector<VkAttachmentDescription> att;return rpLoader(d,MvFloatPassInfo(ci,copy,att),a,out);}
// Image conversion is enabled only if render passes are covered on every call path, so formats always match.
void InitMvFloat(VkDevice device,PFN_vkGetDeviceProcAddr getProc,bool imagesCovered){
 if(!mvFloatRequested.load())return;
 rpDriver=reinterpret_cast<PFN_vkCreateRenderPass>(getProc(device,"vkCreateRenderPass"));
 bool driverOk=false,loaderOk=false;
 if(rpDriver&&DetourTransactionBegin()==NO_ERROR){LONG e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&rpDriver),reinterpret_cast<PVOID>(RpCreate));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();driverOk=e==NO_ERROR;}
 if(!driverOk&&rpDriver){
  rpViaOverride.store(true);
  rpLoader=reinterpret_cast<PFN_vkCreateRenderPass>(DetourFindFunction("vulkan-1.dll","vkCreateRenderPass"));
  if(rpLoader&&reinterpret_cast<void*>(rpLoader)!=reinterpret_cast<void*>(rpDriver)&&DetourTransactionBegin()==NO_ERROR){LONG e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&rpLoader),reinterpret_cast<PVOID>(RpLoaderCreate));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();loaderOk=e==NO_ERROR;}
 }
 const bool passesCovered=driverOk||loaderOk;
 mvFloatActive.store(imagesCovered&&passesCovered);
 char m[220];sprintf_s(m,"[Fledge] MotionVectorFormat=Float %s (imagesCovered=%u renderPassDriverHook=%u loaderHook=%u procAddrOverride=%u)",mvFloatActive.load()?"ACTIVE":"NOT active this launch: hooks unavailable, engine format kept",unsigned(imagesCovered),unsigned(driverOk),unsigned(loaderOk),unsigned(rpViaOverride.load()));Log(m);
 if(!mvFloatActive.load())rpViaOverride.store(false);
}
bool AttachLoaderTracking() {
 loaderCreateImage=reinterpret_cast<PFN_vkCreateImage>(DetourFindFunction("vulkan-1.dll","vkCreateImage"));
 loaderDestroyImage=reinterpret_cast<PFN_vkDestroyImage>(DetourFindFunction("vulkan-1.dll","vkDestroyImage"));
 loaderCreateView=reinterpret_cast<PFN_vkCreateImageView>(DetourFindFunction("vulkan-1.dll","vkCreateImageView"));
 loaderDestroyView=reinterpret_cast<PFN_vkDestroyImageView>(DetourFindFunction("vulkan-1.dll","vkDestroyImageView"));
 if(!loaderCreateImage || !loaderDestroyImage || !loaderCreateView || !loaderDestroyView) return false;
 if(DetourTransactionBegin()!=NO_ERROR) return false;
 LONG e=DetourUpdateThread(GetCurrentThread());
 if(e==NO_ERROR) e=DetourAttach(reinterpret_cast<PVOID*>(&loaderCreateImage),reinterpret_cast<PVOID>(LoaderCreateImage));
 if(e==NO_ERROR) e=DetourAttach(reinterpret_cast<PVOID*>(&loaderDestroyImage),reinterpret_cast<PVOID>(LoaderDestroyImage));
 if(e==NO_ERROR) e=DetourAttach(reinterpret_cast<PVOID*>(&loaderCreateView),reinterpret_cast<PVOID>(LoaderCreateView));
 if(e==NO_ERROR) e=DetourAttach(reinterpret_cast<PVOID*>(&loaderDestroyView),reinterpret_cast<PVOID>(LoaderDestroyView));
 if(e!=NO_ERROR) {DetourTransactionAbort();char m[128];sprintf_s(m,"[Fledge] loader-export image tracking attach failed: %ld",e);Log(m);return false;}
 e=DetourTransactionCommit();
 if(e!=NO_ERROR) {char m[128];sprintf_s(m,"[Fledge] loader-export image tracking commit failed: %ld",e);Log(m);return false;}
 return true;
}

bool ReplacementEnabled();
void* ObserveTexture(void* resultBuffer,void* context,VkImage image,VkImageView view,uint32_t width,uint32_t height,VkFormat format,const wchar_t* name,uint32_t state) {
 InterlockedIncrement64(&FledgeHits[8]);
 const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
 const auto rva=caller>=coreBase?caller-coreBase:0;
 unsigned slot=kResources;
 for(unsigned i=0;i<kResources;++i) if(rva==textureCallers[i]) {slot=i;break;}
 if(slot==kColor) {
  frame=FrameCapture{};
  frame.sample=ReplacementEnabled() || (GetTickCount64()-sampleTick.load()>=1000 || sampledGeneration.load()!=generation.load());
 }
 auto result=reinterpret_cast<TextureFn>(FledgeOriginal[8])(resultBuffer,context,image,view,width,height,format,name,state);
 if(slot<kResources) frame.textures[slot]={context,image,view,width,height,state,format,true};
 return result;
}

// Record only the last matching barrier for each resource during the sampled task.
// This is a diagnostic observation, not a complete Vulkan layout/ownership tracker.
void RecordBarrier(VkCommandBuffer cmd,VkImage image,VkImageLayout oldLayout,VkImageLayout newLayout,
                   const VkImageSubresourceRange& range,uint32_t srcQueue,uint32_t dstQueue,
                   uint64_t srcStage,uint64_t dstStage,uint64_t srcAccess,uint64_t dstAccess) {
 if(!frame.sample || image==VK_NULL_HANDLE) return;
 for(unsigned i=0;i<kResources;++i) {
  if(!frame.textures[i].present || frame.textures[i].image!=image) continue;
  auto& target=frame.inNative?frame.inside[i]:frame.before[i];
  auto count=target.count+1;
  target={cmd,oldLayout,newLayout,range,srcQueue,dstQueue,srcStage,dstStage,srcAccess,dstAccess,count};
 }
}

bool IdentitySwizzle(VkComponentSwizzle swizzle,VkComponentSwizzle expected) {
 return swizzle==VK_COMPONENT_SWIZZLE_IDENTITY || swizzle==expected;
}
struct BridgeSample {
 std::array<NVSDK_NGX_Resource_VK,kResources> ngxResources{};
 std::array<bool,kResources> valid{};
 ContextMeta context{}; DeviceMeta device{};
 bool contextFound{}, ready{};
 uint32_t outW{}, outH{};
};

BridgeSample BuildResourceBridge(void* context,const unsigned char* bytes) {
 BridgeSample bridge{};
 const auto renderW=ReadField<uint32_t>(bytes,0x520), renderH=ReadField<uint32_t>(bytes,0x524);
 const auto cmd=reinterpret_cast<VkCommandBuffer>(ReadField<uint64_t>(bytes,0));
 // Hold the lock only for copying metadata; logging and SDK calls stay outside.
 std::array<ImageMeta,kResources> imageMeta{};
 std::array<ViewMeta,kResources> viewMeta{};
 std::array<bool,kResources> imageFound{},viewFound{};
 {
  std::lock_guard<std::mutex> lock(resourceMutex);
  bridge.device=deviceInfo;
  if(auto it=contexts.find(context);it!=contexts.end()) {bridge.context=it->second;bridge.contextFound=true;}
  for(unsigned i=0;i<kResources;++i) {
   const auto* r=bytes+8+i*0xb8;
   auto image=reinterpret_cast<VkImage>(ReadField<uint64_t>(r,0));
   auto view=reinterpret_cast<VkImageView>(ReadField<uint64_t>(r,0xb0));
   if(auto it=images.find(image);it!=images.end()) {imageMeta[i]=it->second;imageFound[i]=true;}
   if(auto it=views.find(view);it!=views.end()) {viewMeta[i]=it->second;viewFound[i]=true;}
  }
 }
 for(unsigned i=0;i<kResources;++i) {
  const auto* r=bytes+8+i*0xb8;
  auto image=reinterpret_cast<VkImage>(ReadField<uint64_t>(r,0));
  auto view=reinterpret_cast<VkImageView>(ReadField<uint64_t>(r,0xb0));
  auto width=ReadField<uint32_t>(r,0x90),height=ReadField<uint32_t>(r,0x94),state=ReadField<uint32_t>(r,0xa4);
  const auto& t=frame.textures[i]; const auto& im=imageMeta[i]; const auto& vm=viewMeta[i];
  const bool match=t.present && t.context==context && t.image==image && t.view==view && t.width==width && t.height==height && t.state==state;
  const bool imageOK=imageFound[i] && im.device==bridge.device.device && im.type==VK_IMAGE_TYPE_2D && im.samples==VK_SAMPLE_COUNT_1_BIT && im.extent.width==width && im.extent.height==height && im.extent.depth==1;
  const bool rangeOK=viewFound[i] && vm.range.baseMipLevel==0 && (vm.range.levelCount==1 || (vm.range.levelCount==VK_REMAINING_MIP_LEVELS && im.mips==1)) && vm.range.baseArrayLayer==0 && (vm.range.layerCount==1 || (vm.range.layerCount==VK_REMAINING_ARRAY_LAYERS && im.layers==1));
  const bool viewOK=rangeOK && vm.device==bridge.device.device && vm.image==image && vm.type==VK_IMAGE_VIEW_TYPE_2D && (vm.format==t.format || MvFloatViewMatches(i,t.format,im.format,vm.format)) &&
    IdentitySwizzle(vm.components.r,VK_COMPONENT_SWIZZLE_R) && IdentitySwizzle(vm.components.g,VK_COMPONENT_SWIZZLE_G) && IdentitySwizzle(vm.components.b,VK_COMPONENT_SWIZZLE_B) && IdentitySwizzle(vm.components.a,VK_COMPONENT_SWIZZLE_A);
  const bool aspectOK=viewFound[i] && (i==kDepth ? vm.range.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT : vm.range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT);
  const bool usageOK=imageFound[i] && (i==kOutput ? (im.usage&VK_IMAGE_USAGE_STORAGE_BIT)!=0 : (im.usage&VK_IMAGE_USAGE_SAMPLED_BIT)!=0);
  const bool sizeOK=i==kOutput ? bridge.contextFound && width>=renderW && height>=renderH && width!=0 && height!=0 : (i==kExposure ? ((width==1 && height==1) || (ngxGameExposure.load() && width*height==2)) : width>=renderW && height>=renderH);
  const bool stateOK=state==(i==kOutput?1u:2u);
  bridge.valid[i]=image && view && match && imageOK && viewOK && aspectOK && usageOK && sizeOK && stateOK && t.format!=VK_FORMAT_UNDEFINED && !resourceFault.load();
  if(bridge.valid[i]) {
   if(i==kOutput) {bridge.outW=width;bridge.outH=height;}
   VkImageSubresourceRange range=vm.range;range.levelCount=1;range.layerCount=1;
   bridge.ngxResources[i]=NVSDK_NGX_Create_ImageView_Resource_VK(view,image,range,vm.format,width,height,i==kOutput);
  }
 }
 const float jitterX=ReadField<float>(bytes,0x510),jitterY=ReadField<float>(bytes,0x514),mvX=ReadField<float>(bytes,0x518),mvY=ReadField<float>(bytes,0x51c),preExposure=ReadField<float>(bytes,0x534);
 const bool scalars=renderW && renderH && std::isfinite(jitterX) && std::isfinite(jitterY) && std::isfinite(mvX) && std::isfinite(mvY) && std::isfinite(preExposure) && preExposure>0;
 bridge.ready=bridge.contextFound && bridge.device.device && bridge.context.device==bridge.device.device && bridge.context.epoch==generation.load() && bridge.device.instance && bridge.device.physical && scalars && cmd && resourceHooks.load() && bridge.valid[kColor] && bridge.valid[kDepth] && bridge.valid[kMotion] && bridge.valid[kOutput];
 if(bridge.ready) {
  for(unsigned i:{kColor,kDepth,kMotion}) {
   if(frame.textures[i].width!=bridge.outW || frame.textures[i].height!=bridge.outH) bridge.ready=false;
  }
 }
 return bridge;
}

std::string lastGoodBackend="dlss"; // OptiScaler layer backend that last created a feature (moved up, the no-DLSS fallback sets it)
// without DLSS support (AMD, Intel, GTX, old driver) the Direct path cannot run. Unless UpscalerPath is set in the INI, the mod
// starts on OptiScaler's own layer (XeSS / FSR via its menu); SMAA, No AA and the in-engine FSR2 never needed DLSS.
void NoDlssFallback(const wchar_t* ini,const char* why) {
 wchar_t up[24]{};GetPrivateProfileStringW(L"FledgeBridge",L"UpscalerPath",L"",up,_countof(up),ini);
 char m[200];
 if(!up[0]){ngxPath.store(1);sprintf_s(m,"[Fledge] DLSS not available (%s): using the OptiScaler path",why);}
 else sprintf_s(m,"[Fledge] DLSS not available (%s); UpscalerPath is set in the INI and stays as configured",why);
 Log(m);
 // the fallback backend is fsr22, OptiScaler's own Vulkan default and the FSR 2.2.1 that is compiled into OptiScaler (no extra DLL,
 // runs on any GPU with typed UAV loads). fsr31 is not forced: it loads whatever amd_fidelityfx DLL is installed, which may be the
 // FSR 4 INT8 provider. FSR 3.1 / FSR 4 / XeSS stay one click away in the OptiScaler menu, and a VulkanUpscaler set in the INI is kept.
 if(ngxPath.load()==1){auto& u=Config::Instance()->VulkanUpscaler;if(!u.has_value()||u.value()=="dlss"){u=std::string("fsr22");Log("[Fledge] OptiScaler Vulkan upscaler set to fsr22 (DLSS is not available)");}
  if(lastGoodBackend=="dlss")lastGoodBackend="fsr22";} // a failed menu choice reverts to fsr22, never to the unavailable DLSS
}
void ProbeNgx(const DeviceMeta& device,VkDevice contextDevice) {
 if(!device.device || device.device!=contextDevice || !device.instance || !device.physical) return;
 if(ngxAttempted.exchange(true)) return;
 // Optional driver-only probe; no feature creation or command recording.
 wchar_t ini[MAX_PATH]{};DWORD n=GetModuleFileNameW(nullptr,ini,MAX_PATH);
 if(!n || n>=MAX_PATH) return;
 auto slash=wcsrchr(ini,L'\\');if(!slash || (slash-ini)+1+_countof(L"OptiScaler.ini")>MAX_PATH) return;
 wcscpy_s(slash+1,MAX_PATH-(slash+1-ini),L"OptiScaler.ini");
 const bool probeWanted=GetPrivateProfileIntW(L"FledgeBridge",L"ProbeNGX",1,ini)!=0;
 const bool dlssWanted=Config::Instance()->DLSSEnabled.value_or_default();
 char msg[512];
 try {
  auto path=Util::ExePath().remove_filename();
  auto& state=State::Instance();
  NVSDK_NGX_FeatureCommonInfo info{};
  const auto result=NVSDK_NGX_VULKAN_Init_ProjectID_Ext(OPTI_GUID,state.NVNGX_Engine,OPTI_VERSION,path.c_str(),device.instance,device.physical,device.device,vkGetInstanceProcAddr,vkGetDeviceProcAddr,NVSDK_NGX_Version_API,&info);
  const bool nativeReady=NVNGXProxy::IsVulkanInited();
  sprintf_s(msg,"[Fledge] ngx-init wrapperResult=0x%08X nativeReady=%u device=%p",unsigned(result),unsigned(nativeReady),(void*)device.device);Log(msg);
  // the init above also prepares OptiScaler's own Vulkan layer, so it always runs; only the DLSS capability query is optional.
  if(!probeWanted){NoDlssFallback(ini,"probe disabled by ProbeNGX=0");return;}
  if(!dlssWanted){NoDlssFallback(ini,"disabled by OptiScaler config");return;}
  if(!nativeReady || !NVNGXProxy::VULKAN_GetCapabilityParameters() || !NVNGXProxy::VULKAN_DestroyParameters()) {NoDlssFallback(ini,"no NVIDIA NGX in the driver");return;}
  NVSDK_NGX_Parameter* params=nullptr;
  const auto caps=NVNGXProxy::VULKAN_GetCapabilityParameters()(&params);
  int available=-1,needsDriver=-1,featureInit=-1;unsigned a=0,b=0,c=0;
  if(caps==NVSDK_NGX_Result_Success && params) {
   a=unsigned(params->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available));
   b=unsigned(params->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver,&needsDriver));
   c=unsigned(params->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult,&featureInit));
  }
  sprintf_s(msg,"[Fledge] ngx-capability result=0x%08X dlssAvailable=%d availableResult=0x%08X needsDriver=%d driverResult=0x%08X featureInit=0x%08X featureResult=0x%08X",unsigned(caps),available,a,needsDriver,b,unsigned(featureInit),c);Log(msg);
  ngxReady.store(caps==NVSDK_NGX_Result_Success && a==unsigned(NVSDK_NGX_Result_Success) && available==1 && b==unsigned(NVSDK_NGX_Result_Success) && needsDriver==0 && c==unsigned(NVSDK_NGX_Result_Success) && featureInit==int(NVSDK_NGX_Result_Success));
  if(!ngxReady.load())NoDlssFallback(ini,"driver reports no DLSS support");
  if(params && caps==NVSDK_NGX_Result_Success) {auto released=NVNGXProxy::VULKAN_DestroyParameters()(params);sprintf_s(msg,"[Fledge] ngx-capability-release result=0x%08X",unsigned(released));Log(msg);}
 } catch(...) {NoDlssFallback(ini,"NGX probe exception");}
}


// Single-device experiment with SDK-validated dynamic ranges.
bool ReplacementEnabled() {
 static const bool enabled=[] {
  wchar_t ini[MAX_PATH]{}; DWORD n=GetModuleFileNameW(nullptr,ini,MAX_PATH);
  if(!n || n>=MAX_PATH) return false;
  auto slash=wcsrchr(ini,L'\\'); if(!slash || (slash-ini)+1+_countof(L"OptiScaler.ini")>MAX_PATH) return false;
  wcscpy_s(slash+1,MAX_PATH-(slash+1-ini),L"OptiScaler.ini");
  return GetPrivateProfileIntW(L"FledgeBridge",L"EnableDLSS",0,ini)==1;
 }(); return enabled;
}

// Build 1027, Vulkan Core only. Patches are applied once, before the render
// threads start, in the existing early vkCreateInstance install path.
// Do not write the live engine's scale globals from the present thread.
volatile LONG* liveScaleBits=nullptr;
float CurrentScale() {
 if(!liveScaleBits) return 0.f;
 LONG bits=InterlockedCompareExchange(liveScaleBits,0,0);float value;std::memcpy(&value,&bits,4);return value;
}
void SetScale(float value) {LONG bits;std::memcpy(&bits,&value,4);InterlockedExchange(liveScaleBits,bits);}
void* AllocateScalePage(uintptr_t origin) {
 SYSTEM_INFO si{};GetSystemInfo(&si);const uintptr_t gran=si.dwAllocationGranularity;
 const uintptr_t base=origin & ~(gran-1);
 for(uintptr_t d=gran;d<0x40000000;d+=gran) {
  for(uintptr_t addr:{base+d,base>d?base-d:uintptr_t(0)}) {
   if(!addr) continue;MEMORY_BASIC_INFORMATION m{};
   if(VirtualQuery(reinterpret_cast<void*>(addr),&m,sizeof(m)) && m.State==MEM_FREE) {
    if(auto page=VirtualAlloc(reinterpret_cast<void*>(addr),4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)) return page;
   }
  }
 }return nullptr;
}
// one place that turns the engine's reported jitter into the jitter we send.
// JitterCorrection=1 (default) sends the previous frame's jitter scaled by -0.5*EngineJitterScale; 0 sends raw jitter.
struct SentJitter {float x,y;};
SentJitter NextSentJitter(float rawJx,float rawJy) {
 static float prevX=0.f,prevY=0.f;static bool havePrev=false;
 const float px=havePrev?prevX:rawJx,py=havePrev?prevY:rawJy;
 SentJitter s{rawJx,rawJy};
 if(jitterCorrection.load()){const float k=-0.5f*engineJitterScale.load()*jitterStrength.load();s={k*px,k*py};}
 prevX=rawJx;prevY=rawJy;havePrev=true;return s;
}
// engine jitter scale. At 0x26ABADD the engine converts pixel jitter to the projection
// offset by dividing by render size; as an NDC offset that is half a pixel, which matches the
// measured -0.5x content shift. The cave keeps the original two divides and multiplies both
// results by EngineJitterScale before the code at 0x26ABAF1 stores them (per-view offset array
// 0x4878900 and current/previous globals 0x5671530/0x5671538). The FSR2 descriptor jitter
// (rbp+0x5E0, raw pixels) is read separately and stays unchanged.
void InstallEngineJitterScale(float scale) {
 // installed at 1.0 too, so no-AA can zero the projection jitter live (x1.0 leaves the engine values unchanged).
 constexpr uintptr_t kSite=0x26ABADD,kResume=0x26ABAF1;
 const unsigned char before[]={0xf3,0x0f,0x10,0x7d,0x94,0xf3,0x41,0x0f,0x5e,0xfa,0xf3,0x0f,0x10,0x75,0x90,0xf3,0x41,0x0f,0x5e,0xf1};
 const unsigned char resume[]={0xf3,0x0f,0x11,0x75,0xd0,0xf3,0x0f,0x11,0x7d,0xd4};
 auto site=reinterpret_cast<unsigned char*>(coreBase+kSite);
 if(std::memcmp(site,before,sizeof(before))||std::memcmp(site+sizeof(before),resume,sizeof(resume))) {Log("[Fledge] engine jitter scale refused: signature mismatch");return;}
 MEMORY_BASIC_INFORMATION mbi{};auto page=reinterpret_cast<unsigned char*>((coreBase+kSite)&~uintptr_t(0xfff));
 if(((coreBase+kSite+5-1)&~uintptr_t(0xfff))!=reinterpret_cast<uintptr_t>(page) || !VirtualQuery(page,&mbi,sizeof(mbi)) || mbi.State!=MEM_COMMIT || mbi.Type!=MEM_IMAGE || (mbi.Protect&PAGE_GUARD) || !(mbi.Protect&(PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) {Log("[Fledge] engine jitter scale refused: executable page validation failed");return;}
 auto cave=static_cast<unsigned char*>(AllocateScalePage(coreBase+kSite));
 if(!cave) {Log("[Fledge] engine jitter scale refused: no memory near Core");return;}
 const int64_t toCave=int64_t(reinterpret_cast<uintptr_t>(cave))-int64_t(coreBase+kSite+5);
 const int64_t back=int64_t(coreBase+kResume)-int64_t(reinterpret_cast<uintptr_t>(cave)+41);
 if(toCave<INT32_MIN||toCave>INT32_MAX||back<INT32_MIN||back>INT32_MAX) {VirtualFree(cave,0,MEM_RELEASE);Log("[Fledge] engine jitter scale refused: cave out of rel32 range");return;}
 // movss xmm7,[rbp-0x6c]; divss xmm7,xmm10; mulss xmm7,[rip+k]
 // movss xmm6,[rbp-0x70]; divss xmm6,xmm9;  mulss xmm6,[rip+k]; jmp core+0x26ABAF1; k at +0x40
 unsigned char code[]={0xf3,0x0f,0x10,0x7d,0x94, 0xf3,0x41,0x0f,0x5e,0xfa, 0xf3,0x0f,0x59,0x3d,0x2e,0,0,0,
                       0xf3,0x0f,0x10,0x75,0x90, 0xf3,0x41,0x0f,0x5e,0xf1, 0xf3,0x0f,0x59,0x35,0x1c,0,0,0,
                       0xe9,0,0,0,0};
 static_assert(sizeof(code)==41);
 const int32_t b32=int32_t(back);std::memcpy(code+37,&b32,4);
 std::memcpy(cave,code,sizeof(code));std::memcpy(cave+0x40,&scale,4);
 DWORD caveOld=0;
 if(!VirtualProtect(cave,0x1000,PAGE_EXECUTE_READ,&caveOld)) {VirtualFree(cave,0,MEM_RELEASE);Log("[Fledge] engine jitter scale refused: cave protection failed");return;}
 FlushInstructionCache(GetCurrentProcess(),cave,0x1000);
 // Only the first 5 bytes change (jmp rel32). The remaining 15 original bytes stay in place
 // and become unreachable, so a thread already past the first instruction still finishes the original code.
 unsigned char jmp[5]={0xe9};const int32_t t32=int32_t(toCave);std::memcpy(jmp+1,&t32,4);
 DWORD protect=0;
 if(!VirtualProtect(page,0x1000,PAGE_EXECUTE_READWRITE,&protect)) {VirtualFree(cave,0,MEM_RELEASE);Log("[Fledge] engine jitter scale refused: VirtualProtect failed");return;}
 std::memcpy(site,jmp,5);
 const bool ok=!std::memcmp(site,jmp,5);
 if(!ok) std::memcpy(site,before,5);
 FlushInstructionCache(GetCurrentProcess(),page,0x1000);
 DWORD unused=0;if(!VirtualProtect(page,0x1000,protect,&unused)) Log("[Fledge] WARNING: executable page protection restore failed");
 if(!ok) {VirtualFree(cave,0,MEM_RELEASE);Log("[Fledge] engine jitter scale verification failed; reverted");return;}
 jitterCave=cave;engineJitterScale.store(scale);
 char m[160];sprintf_s(m,"[Fledge] engine jitter scale installed: %.3f (cave=%p)",scale,(void*)cave);Log(m);
}
// Fledge build 1027: debug UI exposes Enable Texture Mip Bias and Global Mip Bias.
// 0x24F726B..0x24F7288 computes enable * global bias and publishes renderer data.
// This is an experimental engine setting, not proof of shader consumption.

bool WritableMipData(uintptr_t rva,size_t size) {
 MEMORY_BASIC_INFORMATION m{};auto p=coreBase+rva;
 return VirtualQuery(reinterpret_cast<void*>(p),&m,sizeof(m)) && m.State==MEM_COMMIT && m.Type==MEM_IMAGE && reinterpret_cast<uintptr_t>(m.AllocationBase)==coreBase && !(m.Protect&PAGE_GUARD) && (m.Protect&(PAGE_READWRITE|PAGE_WRITECOPY)) && p+size<=reinterpret_cast<uintptr_t>(m.BaseAddress)+m.RegionSize;
}
// Independent engine debug settings. Zero factor/rate and -1 bias mean no override.
constexpr uintptr_t kGeometryFactor=0x48BD870,kGeometryBias=0x56768E4;
void ValidateLODControls() {
 const unsigned char gUI[]={0x48,0x8d,0x15,0xad,0x88,0x2d,0x02},gRead[]={0xf3,0x0f,0x10,0x05,0xfe,0x3b,0x2e,0x02,0xf3,0x44,0x0f,0x59,0xc0},bUI[]={0x48,0x8d,0x15,0x4b,0x19,0x09,0x03,0x48,0x8d,0x0d,0x80,0x25,0x1f,0x01},bRead[]={0x8b,0x05,0x7d,0xc9,0x09,0x03,0x89,0x85,0x2c,0x01,0x00,0x00};
 auto match=[](uintptr_t r,const unsigned char* p,size_t n){return coreBase && !std::memcmp(reinterpret_cast<void*>(coreBase+r),p,n);};
 bool g=match(0x25E4FBC,gUI,sizeof(gUI)) && match(0x25D9C6A,gRead,sizeof(gRead)) && match(0x25E4F92,bUI,sizeof(bUI)) && match(0x25D9F61,bRead,sizeof(bRead)) && WritableMipData(kGeometryFactor,4) && WritableMipData(kGeometryBias,4);
 lodAvailable.store(g);Log(g?"[Fledge] geometry controls validated":"[Fledge] geometry controls unavailable");
}
void UpdateLODControls() {
 // Present-side write of one aligned 32-bit word; the original value is captured on the first override and restored
 // when the override is turned off.
 if(!lodAvailable.load())return;
 static bool active=false;static LONG original=0;static float lastLogged=-1.f;
 auto p=reinterpret_cast<volatile LONG*>(coreBase+kGeometryFactor);LONG bits=InterlockedCompareExchange(p,0,0);float v;std::memcpy(&v,&bits,4);
 if(!std::isfinite(v))return;
 const float request=geometryFactor.load();
 if(request>=0.1f && request<=4.f) {if(!active){original=bits;active=true;}std::memcpy(&bits,&request,4);InterlockedExchange(p,bits);v=request;}
 else if(active){InterlockedExchange(p,original);std::memcpy(&v,&original,4);active=false;}
 geometryObserved.store(v);
 if(v!=lastLogged){lastLogged=v;char m[120];sprintf_s(m,"[Fledge] LOD distance factor %.3f%s",v,active?" (override)":" (engine)");Log(m);}
}
const wchar_t* fixedName=L"Engine";
bool fixedApplied=false;

std::atomic<int> modelHint{5}; // preset E


std::atomic<bool> shaderAudit{false};



// CPU-side creation snapshots, not GPU execution evidence. Overwrite reused handles.
std::mutex identityMutex;
std::unordered_map<VkShaderModule,uint64_t> shaderIdentity; // module -> FNV-1a hash of its SPIR-V



PFN_vkCreateShaderModule auditCreateShader=nullptr;

PFN_vkCreateGraphicsPipelines auditCreateGraphics=nullptr;
// ---------------- SPIR-V patches (foliage bias, film grain, hair reactive) ----------------
namespace sp {
 struct Ins{size_t at;uint32_t op,len;};
 struct Mod{
  const uint32_t* w=nullptr;size_t n=0;std::vector<Ins> ins;std::unordered_map<uint32_t,size_t> def;
  std::unordered_map<uint32_t,std::string> name;std::unordered_map<uint64_t,std::string> member;
  uint32_t model=~0u;size_t entryIdx=~size_t(0),firstFunction=~size_t(0);
  uint32_t W(size_t i,size_t k)const{return w[ins[i].at+k];}
 };
 inline int ResultPos(uint32_t op){
  if(op==11||op==7||op==248||(op>=19&&op<=39)||op==322)return 1;
  switch(op){case 3:case 4:case 5:case 6:case 8:case 10:case 14:case 15:case 16:case 17:case 56:case 62:case 63:case 71:case 72:case 99:case 224:case 225:case 246:case 247:case 249:case 250:case 251:case 252:case 253:case 254:case 255:case 317:case 330:case 4416:case 5632:case 5633:case 332:case 331:return 0;default:return 2;}
 }
 inline bool Parse(const uint32_t* w,size_t n,Mod& m){
  if(n<6||w[0]!=0x07230203)return false;m.w=w;m.n=n;
  for(size_t i=5;i<n;){const uint32_t op=w[i]&0xffff,len=w[i]>>16;if(!len||i+len>n)return false;m.ins.push_back({i,op,len});const size_t idx=m.ins.size()-1;
   const int rp=ResultPos(op);if(rp&&len>uint32_t(rp))m.def[w[i+rp]]=idx;
   if(op==5&&len>=3){const char* c=reinterpret_cast<const char*>(w+i+2);m.name[w[i+1]]=std::string(c,strnlen(c,(len-2)*4));}
   else if(op==6&&len>=4){const char* c=reinterpret_cast<const char*>(w+i+3);m.member[(uint64_t(w[i+1])<<32)|w[i+2]]=std::string(c,strnlen(c,(len-3)*4));}
   else if(op==15&&m.entryIdx==~size_t(0)){m.entryIdx=idx;m.model=w[i+1];}
   else if(op==54&&m.firstFunction==~size_t(0))m.firstFunction=idx;
   i+=len;}
  return m.entryIdx!=~size_t(0)&&m.firstFunction!=~size_t(0);
 }
 // Edits applied on emit: replacement words per instruction, words inserted after an instruction, global
 // declarations inserted before the first OpFunction, extra entry-point interface ids.
 struct Edit{
  std::unordered_map<size_t,std::vector<uint32_t>> replace,after;std::vector<uint32_t> globals,annotations;std::vector<uint32_t> iface;uint32_t bound=0;
  uint32_t New(){return bound++;}
 };
 inline void Emit(const Mod& m,Edit& e,std::vector<uint32_t>& out){
  out.assign(m.w,m.w+5);out[3]=e.bound;
  size_t lastAnnotation=~size_t(0);for(size_t i=0;i<m.ins.size();++i)if(m.ins[i].op==71||m.ins[i].op==72)lastAnnotation=i;
  for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];
   if(i==m.firstFunction)out.insert(out.end(),e.globals.begin(),e.globals.end());
   auto r=e.replace.find(i);
   if(r!=e.replace.end())out.insert(out.end(),r->second.begin(),r->second.end());
   else if(i==m.entryIdx&&!e.iface.empty()){out.push_back(((x.len+uint32_t(e.iface.size()))<<16)|15);out.insert(out.end(),m.w+x.at+1,m.w+x.at+x.len);out.insert(out.end(),e.iface.begin(),e.iface.end());}
   else out.insert(out.end(),m.w+x.at,m.w+x.at+x.len);
   if(i==lastAnnotation)out.insert(out.end(),e.annotations.begin(),e.annotations.end());
   auto a=e.after.find(i);if(a!=e.after.end())out.insert(out.end(),a->second.begin(),a->second.end());}
 }
 inline void Ins1(std::vector<uint32_t>& v,std::initializer_list<uint32_t> words){v.push_back(uint32_t(words.size()+0)<<16|*words.begin());v.insert(v.end(),words.begin()+1,words.end());}
 // helpers
 inline const Ins* Def(const Mod& m,uint32_t id){auto it=m.def.find(id);return it==m.def.end()?nullptr:&m.ins[it->second];}
 inline uint32_t FindType(const Mod& m,uint32_t op,std::initializer_list<uint32_t> operands){
  for(const auto& x:m.ins){if(x.op!=op||x.len!=operands.size()+2)continue;bool eq=true;size_t k=2;for(auto o:operands){if(m.w[x.at+k]!=o){eq=false;break;}++k;}if(eq)return m.w[x.at+1];}return 0;}
 inline bool InInterface(const Mod& m,uint32_t id){const auto& x=m.ins[m.entryIdx];// skip name string
  size_t k=3;while(k<x.len){const uint32_t word=m.w[x.at+k];++k;if((word&0xff000000u)==0||(word&0xff0000u)==0||(word&0xff00u)==0||(word&0xffu)==0)break;}
  for(;k<x.len;++k)if(m.w[x.at+k]==id)return true;return false;}
 struct PerFrameRef{uint32_t var=0,structType=0,storage=0,memberIndex=0,memberType=0;};
 inline bool FindPerFrameMember(const Mod& m,const char* memberName,PerFrameRef& r){
  uint32_t s=0;for(auto& kv:m.name)if(kv.second=="PerFrame"){const Ins* d=Def(m,kv.first);if(d&&d->op==30){s=kv.first;break;}}
  if(!s)return false;const Ins* sd=Def(m,s);bool found=false;
  for(uint32_t k=0;k+2<sd->len;++k){auto it=m.member.find((uint64_t(s)<<32)|k);if(it!=m.member.end()&&it->second==memberName){r.memberIndex=k;r.memberType=m.w[sd->at+2+k];found=true;break;}}
  if(!found)return false;r.structType=s;
  for(const auto& x:m.ins)if(x.op==59&&x.len>=4){const Ins* pt=Def(m,m.w[x.at+1]);if(pt&&pt->op==32&&m.w[pt->at+3]==s){r.var=m.w[x.at+2];r.storage=m.w[pt->at+2];return true;}}
  return false;
 }
 // Pointer type, int type and member-index constant for an access chain into PerFrame (created when missing).
 inline bool ChainTypes(const Mod& m,Edit& e,const PerFrameRef& r,uint32_t& ptr,uint32_t& idx){
  ptr=FindType(m,32,{r.storage,r.memberType});if(!ptr){ptr=e.New();Ins1(e.globals,{32,ptr,r.storage,r.memberType});}
  uint32_t it=FindType(m,21,{32,1});if(!it)it=FindType(m,21,{32,0});if(!it){it=e.New();Ins1(e.globals,{21,it,32,1});}
  idx=0;for(const auto& x:m.ins)if(x.op==43&&x.len==4&&m.w[x.at+1]==it&&m.w[x.at+3]==r.memberIndex){idx=m.w[x.at+2];break;}
  if(!idx){idx=e.New();Ins1(e.globals,{43,it,idx,r.memberIndex});}
  return true;
 }
 // Insertion point of every function: after OpFunction/OpFunctionParameter/OpLabel/leading OpVariable (and OpLine).
 inline void Functions(const Mod& m,std::vector<std::pair<size_t,size_t>>& fn /* (insertAfter, endIdx) */,std::vector<int>& owner){
  owner.assign(m.ins.size(),-1);
  for(size_t i=0;i<m.ins.size();++i){if(m.ins[i].op!=54)continue;size_t j=i+1;while(j<m.ins.size()&&(m.ins[j].op==55||m.ins[j].op==8||m.ins[j].op==317))++j;
   if(j>=m.ins.size()||m.ins[j].op!=248)continue;size_t k=j;while(k+1<m.ins.size()&&(m.ins[k+1].op==59||m.ins[k+1].op==8||m.ins[k+1].op==317))++k;
   size_t end=k;while(end<m.ins.size()&&m.ins[end].op!=56)++end;fn.push_back({k,end});for(size_t q=i;q<=end&&q<m.ins.size();++q)owner[q]=int(fn.size()-1);i=end;}
 }
 inline std::string ImageName(const Mod& m,uint32_t sampledImage){
  const Ins* d=Def(m,sampledImage);if(!d)return "";
  if(d->op==86){d=Def(m,m.w[d->at+3]);if(!d)return "";}
  if(d->op==61){auto it=m.name.find(m.w[d->at+3]);if(it!=m.name.end())return it->second;const Ins* v=Def(m,m.w[d->at+3]);if(v&&(v->op==65||v->op==66)){auto nt=m.name.find(m.w[v->at+3]);if(nt!=m.name.end())return nt->second;}}
  return "";
 }
 inline bool IsConstant(const Mod& m,uint32_t id){const Ins* d=Def(m,id);return d&&d->op>=41&&d->op<=52;}
 inline uint32_t TypeOf(const Mod& m,uint32_t id){const Ins* d=Def(m,id);if(!d)return 0;const int rp=ResultPos(d->op);return rp==2?m.w[d->at+1]:0;}
 // True when id is PerFrame.frameParameters1.x or a sum that contains it (the engine's own per-material bias
 // expressions: frameParameters1.x + materialBias).
 inline bool UsesGlobalBias(const Mod& m,uint32_t id,const PerFrameRef& r,int depth=0){
  if(depth>4)return false;const Ins* d=Def(m,id);if(!d)return false;
  if(d->op==129)return UsesGlobalBias(m,m.w[d->at+3],r,depth+1)||UsesGlobalBias(m,m.w[d->at+4],r,depth+1);
  if(d->op==81&&d->len==5&&m.w[d->at+4]==0){const Ins* l=Def(m,m.w[d->at+3]);if(!l||l->op!=61)return false;const Ins* c=Def(m,m.w[l->at+3]);
   if(!c||c->op!=65||c->len!=5||m.w[c->at+3]!=r.var)return false;const Ins* k=Def(m,m.w[c->at+4]);return k&&k->op==43&&m.w[k->at+3]==r.memberIndex;}
  if(d->op==61){const Ins* c=Def(m,m.w[d->at+3]);// direct load of a float pointer chain PerFrame.frameParameters1.x
   if(!c||c->op!=65||c->len!=6||m.w[c->at+3]!=r.var)return false;const Ins* k=Def(m,m.w[c->at+4]);const Ins* k2=Def(m,m.w[c->at+5]);return k&&k2&&k->op==43&&k2->op==43&&m.w[k->at+3]==r.memberIndex&&m.w[k2->at+3]==0;}
  return false;
 }
 inline bool Has(const std::string& s,const char* t){return s.find(t)!=std::string::npos;}
 inline bool Excluded(const std::string& nm){return Has(nm,"Dither")||Has(nm,"LUT")||Has(nm,"Lut")||Has(nm,"Noise");}
 // True when the fragment shader has an alpha test "kill if x < 0.5" (grass, leaves, hair cards, fences).
 inline bool HasHalfAlphaTest(const Mod& m){
  uint32_t F=0;for(const auto& x:m.ins)if(x.op==22&&x.len==3&&m.w[x.at+2]==32){F=m.w[x.at+1];break;}if(!F)return false;
  std::unordered_set<uint32_t> killBlocks;uint32_t label=0;for(const auto& x:m.ins){if(x.op==248)label=m.w[x.at+1];if(x.op==252||x.op==4416)killBlocks.insert(label);}
  if(killBlocks.empty())return false;
  std::unordered_set<uint32_t> half;for(const auto& x:m.ins)if(x.op==43&&x.len==4&&m.w[x.at+1]==F&&m.w[x.at+3]==0x3f000000u)half.insert(m.w[x.at+2]);
  for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op!=250||x.len<4||!killBlocks.count(m.W(i,2)))continue;
   const Ins* c=Def(m,m.W(i,1));if(c&&(c->op==184||c->op==185)&&c->len==5&&half.count(m.w[c->at+4]))return true;}
  return false;
 }
 // foliage bias: in alpha-tested fragment shaders every texture read ends at a fixed total bias.
 // K = FoliageMipBias - material sampler bias (the sampler bias still applies on top, so the total is FoliageMipBias):
 //  - implicit samples without a bias get Bias = K;
 //  - engine bias expressions that contain frameParameters1.x become expression - frameParameters1.x + K
 //    (the material's own offset stays, the engine global is replaced);
 //  - explicit samples with a computed Lod get Lod + K.
 // Dither, LUT and noise textures are left alone.
 inline bool FoliageBiasPatch(const uint32_t* w,size_t n,float K,std::vector<uint32_t>& out,unsigned& count,char* why,size_t wl){
  count=0;auto fail=[&](const char* t){strncpy_s(why,wl,t,_TRUNCATE);return false;};
  Mod m;if(!Parse(w,n,m))return fail("parse");if(m.model!=4)return fail("not a fragment shader");
  if(!HasHalfAlphaTest(m))return fail("no alpha test");
  uint32_t F=0;for(const auto& x:m.ins)if(x.op==22&&x.len==3&&m.w[x.at+2]==32){F=m.w[x.at+1];break;}if(!F)return fail("no float32");
  PerFrameRef r;const bool haveFp=FindPerFrameMember(m,"frameParameters1",r);
  if(haveFp){const Ins* vt=Def(m,r.memberType);if(!vt||vt->op!=23||m.w[vt->at+2]!=F)return fail("frameParameters1 type");}
  std::vector<std::pair<size_t,size_t>> fn;std::vector<int> owner;Functions(m,fn,owner);
  Edit e;e.bound=m.w[3];uint32_t ptr=0,idx=0;bool chained=false;std::vector<uint32_t> biasId(fn.size(),0);
  uint32_t kK=0;{uint32_t bits;memcpy(&bits,&K,4);kK=e.New();Ins1(e.globals,{43,F,kK,bits});}
  auto global=[&](int f)->uint32_t{if(!chained){ChainTypes(m,e,r,ptr,idx);chained=true;}
   if(!biasId[f]){const uint32_t a=e.New(),l=e.New(),b=e.New();auto& v=e.after[fn[f].first];Ins1(v,{65,ptr,a,r.var,idx});Ins1(v,{61,r.memberType,l,a});Ins1(v,{81,F,b,l,0});biasId[f]=b;}return biasId[f];};
  struct Pending{size_t i;uint32_t opnd;uint32_t sub;};std::vector<Pending> pend;
  for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];if((x.op!=87&&x.op!=88)||x.len<5||owner[i]<0)continue;
   const uint32_t mask=x.len>5?m.W(i,5):0;if(Excluded(ImageName(m,m.W(i,3))))continue;const int f=owner[i];
   if(x.op==87&&!(mask&7u)){std::vector<uint32_t> nw;nw.push_back(((x.len+(x.len>5?1u:2u))<<16)|87);for(int k=1;k<5;++k)nw.push_back(m.W(i,k));nw.push_back(mask|1u);nw.push_back(kK);for(uint32_t k=6;k<x.len;++k)nw.push_back(m.W(i,k));e.replace[i]=nw;++count;}
   else if(x.op==87&&(mask&1u)&&haveFp&&x.len>=7){const uint32_t ob=m.W(i,6);if(TypeOf(m,ob)!=F||!UsesGlobalBias(m,ob,r))continue;pend.push_back({i,ob,global(f)});}
   else if(x.op==88&&(mask&2u)&&!(mask&5u)&&x.len>=7){const uint32_t lod=m.W(i,6);if(IsConstant(m,lod)||TypeOf(m,lod)!=F)continue;pend.push_back({i,lod,0});}
  }
  for(const auto& p:pend){uint32_t s=e.New();auto& v=e.after[p.i-1];Ins1(v,{129,F,s,p.opnd,kK});if(p.sub){const uint32_t t=e.New();Ins1(v,{131,F,t,s,p.sub});s=t;}
   std::vector<uint32_t> nw(m.w+m.ins[p.i].at,m.w+m.ins[p.i].at+m.ins[p.i].len);nw[6]=s;e.replace[p.i]=nw;++count;}
  if(!count)return fail("no texture reads to bias");
  if(chained&&m.w[1]>=0x10400&&!InInterface(m,r.var))e.iface.push_back(r.var);
  Emit(m,e,out);return true;
 }
 // film grain: the post-combine shader computes grain amount = postCombineParams0.x * 0.00785852
 // (2/255). Multiplying that constant by scale changes the grain strength (0 = no grain).
 inline bool FilmGrainPatch(const uint32_t* w,size_t n,float scale,std::vector<uint32_t>& out,unsigned& count,char* why,size_t wl){
  count=0;auto fail=[&](const char* t){strncpy_s(why,wl,t,_TRUNCATE);return false;};
  Mod m;if(!Parse(w,n,m))return fail("parse");if(m.model!=4)return fail("not a fragment shader");
  bool named=false;for(auto& kv:m.name)if(kv.second=="filmgrainNoiseTex"){named=true;break;}if(!named)return fail("no film grain");
  uint32_t F=0;for(const auto& x:m.ins)if(x.op==22&&x.len==3&&m.w[x.at+2]==32){F=m.w[x.at+1];break;}if(!F)return fail("no float32");
  uint32_t K=0;for(const auto& x:m.ins)if(x.op==43&&x.len==4&&m.w[x.at+1]==F&&m.w[x.at+3]==0x3c00c101u){K=m.w[x.at+2];break;}if(!K)return fail("grain constant not found");
  Edit e;e.bound=m.w[3];const float v=0.007858515717089176f*scale;uint32_t bits;memcpy(&bits,&v,4);const uint32_t nk=e.New();Ins1(e.globals,{43,F,nk,bits});
  for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op!=133||x.len!=5)continue;if(m.W(i,3)!=K&&m.W(i,4)!=K)continue;
   std::vector<uint32_t> nw(m.w+x.at,m.w+x.at+5);if(nw[3]==K)nw[3]=nk;if(nw[4]==K)nw[4]=nk;e.replace[i]=nw;++count;}
  if(count!=1)return fail(count?"grain constant used more than once":"grain multiply not found");
  Emit(m,e,out);return true;
 }
 // the value stored to the FSR2 reactive-mask output becomes a constant (hair shaders wrote 0 there).
 inline bool ReactiveConstPatch(const uint32_t* w,size_t n,float value,std::vector<uint32_t>& out,unsigned& count,char* why,size_t wl,uint32_t* location=nullptr){
  count=0;auto fail=[&](const char* t){strncpy_s(why,wl,t,_TRUNCATE);return false;};
  Mod m;if(!Parse(w,n,m))return fail("parse");if(m.model!=4)return fail("not a fragment shader");
  uint32_t var=0;for(auto& kv:m.name)if(kv.second=="outFSR2ReactiveMask"){var=kv.first;break;}if(!var)return fail("no reactive output");
  const Ins* vd=Def(m,var);if(!vd||vd->op!=59||vd->len<4||m.w[vd->at+3]!=3)return fail("reactive output is not an Output variable");
  if(location){*location=~0u;for(const auto& x:m.ins)if(x.op==71&&x.len>=4&&m.w[x.at+1]==var&&m.w[x.at+2]==30){*location=m.w[x.at+3];break;}}
  uint32_t F=0;for(const auto& x:m.ins)if(x.op==22&&x.len==3&&m.w[x.at+2]==32){F=m.w[x.at+1];break;}if(!F)return fail("no float32");
  Edit e;e.bound=m.w[3];uint32_t bits;memcpy(&bits,&value,4);const uint32_t k=e.New();Ins1(e.globals,{43,F,k,bits});
  for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op!=62||x.len<3||m.W(i,1)!=var)continue;
   if(TypeOf(m,m.W(i,2))!=F)return fail("stored value is not a float32 scalar");
   std::vector<uint32_t> nw(m.w+x.at,m.w+x.at+x.len);nw[2]=k;e.replace[i]=nw;++count;}
  if(!count)return fail("no store to the reactive output");
  Emit(m,e,out);return true;
 }
 // Hashed alpha test: "kill if x < 0.5" becomes "kill if x < 0.5 + (h - 0.5) * width", h = interleaved gradient
 // noise of gl_FragCoord offset by the frame index (PerFrame.frameIndexMod_2_4_8_16.w), so each pixel gets a
 // different cutoff each frame and the upscaler averages thin alpha-tested edges into partial coverage.
 // motion blur: the engine's gather blur (compute, reads sceneSampler / randomSampler / neighborMaxSampler /
 // encodedVelocitySampler) blurs every pixel along the largest velocity around it, so bright particles that carry no
 // motion vector of their own are smeared. Two optional changes: the blur strength (motionblur_parameters.y) is
 // multiplied by scale, and bright pixels are blended back toward their unblurred colour:
 //   w = protect * clamp((luma(centre) - lo) / (hi - lo), 0, 1);  result.rgb = mix(blurred.rgb, centre.rgb, w).
 inline bool MotionBlurPatch(const uint32_t* w,size_t n,float scale,float protect,float lo,float hi,std::vector<uint32_t>& out,char* why,size_t wl){
  auto fail=[&](const char* t){strncpy_s(why,wl,t,_TRUNCATE);return false;};
  Mod m;if(!Parse(w,n,m))return fail("parse");if(m.model!=5)return fail("not a compute shader");
  uint32_t sceneVar=0;bool hasVel=false,hasNeighbor=false,hasParams=false;
  for(auto& kv:m.name){if(kv.second=="sceneSampler")sceneVar=kv.first;else if(kv.second=="encodedVelocitySampler")hasVel=true;else if(kv.second=="neighborMaxSampler")hasNeighbor=true;}
  for(auto& kv:m.member)if(kv.second=="motionblur_parameters")hasParams=true;
  if(!sceneVar||!hasVel||!hasNeighbor||!hasParams)return fail("not the blur gather pass");
  uint32_t F=0;for(const auto& x:m.ins)if(x.op==22&&x.len==3&&m.w[x.at+2]==32){F=m.w[x.at+1];break;}if(!F)return fail("no float32");
  const uint32_t V3=FindType(m,23,{F,3}),V4=FindType(m,23,{F,4});if(!V3||!V4)return fail("no float vectors");
  uint32_t ext=0;for(const auto& x:m.ins)if(x.op==11&&x.len>=3&&std::strcmp(reinterpret_cast<const char*>(m.w+x.at+2),"GLSL.std.450")==0){ext=m.w[x.at+1];break;}if(!ext)return fail("no GLSL.std.450");
  auto constInt=[&](uint32_t id,uint32_t& v){const Ins* d=Def(m,id);if(!d||d->op!=43||d->len!=4)return false;v=m.w[d->at+3];return true;};
  Edit e;e.bound=m.w[3];
  if(scale!=1.f){
   size_t loadIdx=~size_t(0);uint32_t Lid=0;
   for(size_t i=0;i<m.ins.size()&&loadIdx==~size_t(0);++i){const auto& x=m.ins[i];if(x.op!=65||x.len!=6)continue;
    const Ins* b=Def(m,m.w[x.at+3]);if(!b||b->op!=59||b->len<4||m.w[b->at+3]!=2)continue;
    uint32_t i0=0,i1=0;if(!constInt(m.w[x.at+4],i0)||!constInt(m.w[x.at+5],i1)||i0!=0||i1!=1)continue;
    const uint32_t ptr=m.w[x.at+2];
    for(size_t j=i+1;j<m.ins.size();++j){const auto& y=m.ins[j];if(y.op==61&&y.len>=4&&m.w[y.at+3]==ptr&&m.w[y.at+1]==F){loadIdx=j;Lid=m.w[y.at+2];break;}}}
   if(loadIdx==~size_t(0))return fail("strength load not found");
   const uint32_t raw=e.New(),ks=e.New();uint32_t bits;memcpy(&bits,&scale,4);Ins1(e.globals,{43,F,ks,bits});
   const auto& l=m.ins[loadIdx];std::vector<uint32_t> nw(m.w+l.at,m.w+l.at+l.len);nw[2]=raw;
   std::vector<uint32_t> mul={(5u<<16)|133,F,Lid,raw,ks};nw.insert(nw.end(),mul.begin(),mul.end());e.replace[loadIdx]=nw;
  }
  if(protect>0.f){
   uint32_t centre=0;
   for(const auto& x:m.ins){if(x.op!=88||x.len<7)continue;const Ins* im=Def(m,m.w[x.at+3]);if(im&&im->op==61&&im->len>=4&&m.w[im->at+3]==sceneVar){centre=m.w[x.at+2];break;}}
   if(!centre)return fail("centre scene sample not found");
   size_t writeIdx=~size_t(0);for(size_t i=0;i<m.ins.size();++i)if(m.ins[i].op==99)writeIdx=i;
   if(writeIdx==~size_t(0)||m.ins[writeIdx].len<4)return fail("image write not found");
   const uint32_t texel=m.W(writeIdx,3);const Ins* td=Def(m,texel);
   if(!td||td->op!=80||td->len!=7||m.w[td->at+1]!=V4)return fail("final texel is not a vec4 construct");
   const size_t tIdx=m.def.at(texel);
   const uint32_t c0=m.w[td->at+3],c1=m.w[td->at+4],c2=m.w[td->at+5],c3=m.w[td->at+6];
   const float range=hi>lo+0.001f?hi-lo:0.001f,inv=1.f/range,zero=0.f,one=1.f,wr=0.2126f,wg=0.7152f,wb=0.0722f;
   auto fconst=[&](float v){const uint32_t id=e.New();uint32_t b;memcpy(&b,&v,4);Ins1(e.globals,{43,F,id,b});return id;};
   const uint32_t kLo=fconst(lo),kInv=fconst(inv),kP=fconst(protect),k0=fconst(zero),k1=fconst(one),kr=fconst(wr),kg=fconst(wg),kb=fconst(wb);
   const uint32_t lumW=e.New();Ins1(e.globals,{44,V3,lumW,kr,kg,kb});
   const uint32_t cc=e.New(),lum=e.New(),t0=e.New(),t1=e.New(),t2=e.New(),wv=e.New(),w3=e.New(),b3=e.New(),mx=e.New(),rx=e.New(),ry=e.New(),rz=e.New();
   std::vector<uint32_t> r;
   Ins1(r,{79,V3,cc,centre,centre,0,1,2});
   Ins1(r,{148,F,lum,cc,lumW});
   Ins1(r,{131,F,t0,lum,kLo});
   Ins1(r,{133,F,t1,t0,kInv});
   Ins1(r,{12,F,t2,ext,43,t1,k0,k1});
   Ins1(r,{133,F,wv,t2,kP});
   Ins1(r,{80,V3,w3,wv,wv,wv});
   Ins1(r,{80,V3,b3,c0,c1,c2});
   Ins1(r,{12,V3,mx,ext,46,b3,cc,w3});
   Ins1(r,{81,F,rx,mx,0});Ins1(r,{81,F,ry,mx,1});Ins1(r,{81,F,rz,mx,2});
   Ins1(r,{80,V4,texel,rx,ry,rz,c3});
   e.replace[tIdx]=r;
   // the smear is bright pixels being gathered into their dark neighbours, so each gathered sample's weight is
   // also reduced by its own brightness: weight *= 1 - protect * clamp((luma(sample) - lo) / (hi - lo), 0, 1).
   {size_t s2=~size_t(0);unsigned seen=0;
    for(size_t i=0;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op!=88||x.len<7)continue;const Ins* im=Def(m,m.w[x.at+3]);if(im&&im->op==61&&im->len>=4&&m.w[im->at+3]==sceneVar){if(++seen==2){s2=i;break;}}}
    if(s2==~size_t(0))return fail("gathered scene sample not found");
    const uint32_t sample=m.W(s2,2);uint32_t s3=0;size_t sh=~size_t(0);
    for(size_t i=s2+1;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op==79&&x.len==8&&m.w[x.at+3]==sample&&m.w[x.at+4]==sample&&m.w[x.at+1]==V3){s3=m.w[x.at+2];sh=i;break;}}
    if(!s3)return fail("gathered rgb not found");
    size_t mulIdx=~size_t(0),addIdx=~size_t(0);uint32_t wt=0,mulRes=0;
    for(size_t i=sh+1;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op==142&&x.len==5&&m.w[x.at+3]==s3){mulIdx=i;wt=m.w[x.at+4];mulRes=m.w[x.at+2];break;}}
    if(mulIdx==~size_t(0))return fail("gather weight multiply not found");
    for(size_t i=mulIdx+1;i<m.ins.size();++i){const auto& x=m.ins[i];if(x.op==129&&x.len==5&&m.w[x.at+1]==F&&(m.w[x.at+3]==wt||m.w[x.at+4]==wt)){addIdx=i;break;}}
    if(addIdx==~size_t(0))return fail("gather weight sum not found");
    const uint32_t sl=e.New(),a0=e.New(),a1=e.New(),a2=e.New(),a3=e.New(),fk=e.New(),w2=e.New();
    std::vector<uint32_t> g;
    Ins1(g,{148,F,sl,s3,lumW});Ins1(g,{131,F,a0,sl,kLo});Ins1(g,{133,F,a1,a0,kInv});Ins1(g,{12,F,a2,ext,43,a1,k0,k1});
    Ins1(g,{133,F,a3,a2,kP});Ins1(g,{131,F,fk,k1,a3});Ins1(g,{133,F,w2,wt,fk});Ins1(g,{142,V3,mulRes,s3,w2});
    e.replace[mulIdx]=g;
    const auto& ad=m.ins[addIdx];std::vector<uint32_t> na(m.w+ad.at,m.w+ad.at+ad.len);if(na[3]==wt)na[3]=w2;if(na[4]==wt)na[4]=w2;e.replace[addIdx]=na;}
  }
  Emit(m,e,out);return true;
 }
}
constexpr uint64_t hf_hairVsHash=0xF0B3418AF9EA3F5Eull;
// ---------------- hair previous positions ----------------
// The hair vertex shader computes outPrevPosition from the current vertex position, but the engine rewrites the
// hair vertices in place every frame (physics), so hair motion never reaches the motion vectors. The shader gets one
// extra input (location 10, inPrevPosition) used only in the prevWorldMatrix multiply; the pipeline gets binding 10;
// each hair draw binds a copy of that mesh's positions taken after the previous frame's motion-vector pass.
namespace hp {
 constexpr uint32_t kLocation=10,kBinding=10;
 constexpr VkDeviceSize kPoolSize=8ull*1024*1024,kReserved=4096;
 struct Pipe{uint32_t posB{},nrmB{},tanB{},stride{};};
 // four regions per mesh (copy of frame f goes to region f&3; draws read the copy from frame f-lag, lag 1..3).
 // Two regions per mesh: frame f copies into region f&1 and draws read region (f-1)&1, so the order of passes
 // inside a frame never matters. A region is used only if it holds exactly the previous frame.
 struct Slot{VkBuffer src{};VkDeviceSize srcOff{},bytes{},poolOff[4]{};unsigned long long copiedFrame[4]{~0ull,~0ull,~0ull,~0ull};};
 std::mutex moduleMutex;std::unordered_set<VkShaderModule> patchedModules;
 std::mutex mutex; // guards pipes, slots, pending, poolUsed
 std::unordered_map<VkPipeline,Pipe> pipes;
 std::unordered_map<uint64_t,Slot> slots;
 // meshes drawn by a motion-vector hair pipeline in frame pendingFrame; copied at the upscaler dispatch.
 unsigned long long pendingFrame=~0ull;std::vector<uint64_t> pendingKeys;
 PFN_vkCreateBuffer loaderCreateBuffer=nullptr;
 VkDeviceSize poolUsed=kReserved;
 VkDevice device{};VkBuffer pool{};VkDeviceMemory poolMemory{};
 PFN_vkCmdCopyBuffer copyBuffer=nullptr;PFN_vkCmdFillBuffer fillBuffer=nullptr;
 PFN_vkCmdPipelineBarrier barrier=nullptr;PFN_vkCreateBuffer createBuffer=nullptr;
 std::unordered_set<VkBuffer> copyable; // vertex buffers created while active (TRANSFER_SRC added); guarded by mutex
 std::atomic<bool> poolCleared{false};
 std::atomic<unsigned> pipelinesPatched{0},pipelinesRefused{0};
 std::atomic<unsigned long long> drawsPrev{0},drawsFallback{0},drawsNoPos{0},copies{0},unflushed{0},slotRefused{0},flushes{0};
  std::atomic<int> lag{1};std::atomic<unsigned long long> lagDraws[4]{};
 std::atomic<unsigned> lines{0};
 void Note(const char* m){if(lines.fetch_add(1)<80)Log(m);}
 // Rewrites the hair vertex shader. Pattern (checked exactly, else no patch):
 //   L=load(inPosition loc0); p=construct(L.x,L.y,L.z,c); q=p*prevWorld (OpVectorTimesMatrix);
 //   r=construct(q.x,q.y,q.z,..) or q; store outPrevPosition = prevViewProj * r (OpMatrixTimesVector).
 // Result: q=construct(P.x,P.y,P.z,c)*prevWorld with P=load(new input location 10). Nothing else changes.
 bool PatchSpirv(const uint32_t* w,size_t n,std::vector<uint32_t>& out,char* why,size_t whyLen){
  auto fail=[&](const char* t){strncpy_s(why,whyLen,t,_TRUNCATE);return false;};
  if(n<6||w[0]!=0x07230203)return fail("not SPIR-V");
  struct I{size_t at;uint32_t op,len;};std::vector<I> ins;std::unordered_map<uint32_t,size_t> def;
  std::unordered_map<uint32_t,uint32_t> loc;std::unordered_map<uint32_t,uint32_t> storage;std::unordered_map<uint32_t,std::string> name;
  for(size_t i=5;i<n;){const uint32_t op=w[i]&0xffff,len=w[i]>>16;if(!len||i+len>n)return fail("bad instruction stream");ins.push_back({i,op,len});
   if(op==5&&len>=3){const char* c=reinterpret_cast<const char*>(w+i+2);name[w[i+1]]=std::string(c,strnlen(c,(len-2)*4));}
   else if(op==71&&len>=4&&w[i+2]==30)loc[w[i+1]]=w[i+3];
   else if(op==59&&len>=4){storage[w[i+2]]=w[i+3];def[w[i+2]]=ins.size()-1;}
   else if((op==61||op==80||op==81||op==144||op==145)&&len>=3)def[w[i+2]]=ins.size()-1;
   i+=len;}
  uint32_t P=0,prevOut=0;for(auto& kv:storage){if(kv.second==1){auto l=loc.find(kv.first);if(l!=loc.end()&&l->second==0)P=kv.first;if(l!=loc.end()&&l->second==kLocation)return fail("location 10 already used");}
   if(kv.second==3){auto nm=name.find(kv.first);if(nm!=name.end()&&nm->second=="outPrevPosition")prevOut=kv.first;}}
  if(!P||!prevOut)return fail("inPosition or outPrevPosition not found");
  const I* store=nullptr;unsigned stores=0;for(auto& x:ins)if(x.op==62&&x.len>=3&&w[x.at+1]==prevOut){store=&x;++stores;}
  if(stores!=1)return fail("outPrevPosition store count != 1");
  auto D=[&](uint32_t id)->const I*{auto it=def.find(id);return it==def.end()?nullptr:&ins[it->second];};
  const I* m1=D(w[store->at+2]);if(!m1||m1->op!=145||m1->len!=5)return fail("prev: no MatrixTimesVector");
  uint32_t v3=w[m1->at+4];const I* x2=D(v3);
  if(x2&&x2->op==80){const I* e=D(w[x2->at+3]);if(!e||e->op!=81)return fail("prev: construct not from extract");v3=w[e->at+3];x2=D(v3);}
  if(!x2||x2->op!=144||x2->len!=5)return fail("prev: no VectorTimesMatrix");
  const I* q=x2;const uint32_t v4=w[q->at+3];const I* c4=D(v4);if(!c4)return fail("prev: vector source unknown");
  uint32_t vecType=w[c4->at+1],floatType=0,constW=0;bool direct=false;
  auto isLoadP=[&](uint32_t id){const I* l=D(id);return l&&l->op==61&&l->len>=4&&w[l->at+3]==P;};
  if(c4->op==61&&isLoadP(v4))direct=true;
  else if(c4->op==80&&c4->len==7){for(int k=0;k<3;++k){const I* e=D(w[c4->at+3+k]);if(!e||e->op!=81||e->len!=5||w[e->at+4]!=uint32_t(k)||!isLoadP(w[e->at+3]))return fail("prev: construct is not (inPosition.xyz,c)");floatType=w[e->at+1];}constW=w[c4->at+6];}
  else return fail("prev: vector is not built from inPosition");
  const I* pv=D(P);const uint32_t ptrType=w[pv->at+1];
  uint32_t bound=w[3];const uint32_t Pp=bound,Lp=bound+1,ex=bound+2,ey=bound+3,ez=bound+4,nv=bound+5;bound+=6;
  out.clear();out.reserve(n+40);out.insert(out.end(),w,w+5);out[3]=bound;
  bool doneEntry=false,doneDeco=false,doneVar=false,doneLoad=false,doneUse=false;
  for(auto& x:ins){const size_t at=out.size();out.insert(out.end(),w+x.at,w+x.at+x.len);
   if(x.op==15&&!doneEntry){out[at]=((x.len+1)<<16)|15;out.push_back(Pp);doneEntry=true;}
   else if(x.op==71&&x.len>=4&&w[x.at+1]==P&&w[x.at+2]==30&&!doneDeco){out.insert(out.end(),{(4u<<16)|71,Pp,30u,kLocation});doneDeco=true;}
   else if(x.op==59&&w[x.at+2]==P&&!doneVar){out.insert(out.end(),{(4u<<16)|59,ptrType,Pp,1u});doneVar=true;}
   if(&x==c4&&!doneLoad){out.insert(out.end(),{(4u<<16)|61,vecType,Lp,Pp});
    if(!direct){out.insert(out.end(),{(5u<<16)|81,floatType,ex,Lp,0u,(5u<<16)|81,floatType,ey,Lp,1u,(5u<<16)|81,floatType,ez,Lp,2u,(7u<<16)|80,vecType,nv,ex,ey,ez,constW});}
    doneLoad=true;}
   if(&x==q){if(!doneLoad)return fail("prev: vector defined after use");out[at+3]=direct?Lp:nv;doneUse=true;}}
  if(!doneEntry||!doneDeco||!doneVar||!doneLoad||!doneUse)return fail("prev: insertion point missing");
  return true;
 }
}
VKAPI_ATTR VkResult VKAPI_CALL AuditShader(VkDevice d,const VkShaderModuleCreateInfo* ci,const VkAllocationCallbacks* a,VkShaderModule* out){
 const bool spirv=ci&&ci->pCode&&ci->codeSize>=20&&ci->codeSize<=2*1024*1024&&ci->codeSize%4==0&&ci->pCode[0]==0x07230203;
 uint64_t hash=0;
 if(spirv){hash=14695981039346656037ull;const auto* data=reinterpret_cast<const unsigned char*>(ci->pCode);for(size_t i=0;i<ci->codeSize;++i){hash^=data[i];hash*=1099511628211ull;}}
 // Hair previous positions: the hair vertex shader gets inPrevPosition (binding 10).
 VkShaderModuleCreateInfo hpInfo{};std::vector<uint32_t> hpCode;bool hpPatched=false;
 if(hairPrevActive.load()&&spirv&&hash==hf_hairVsHash){char why[120]{};try{hpPatched=hp::PatchSpirv(ci->pCode,ci->codeSize/4,hpCode,why,sizeof(why));}catch(...){hpPatched=false;strcpy_s(why,"exception");}
  if(hpPatched){hpInfo=*ci;hpInfo.pCode=hpCode.data();hpInfo.codeSize=hpCode.size()*4;}
  else{char m[200];sprintf_s(m,"[Fledge] hair-prev: hair shader NOT patched (%s); hair keeps engine motion vectors",why);Log(m);}}
 // Fragment patches on the original code: film grain scale (post-combine) and foliage mip bias (alpha-tested scene shaders).
 std::vector<uint32_t> fsCode;bool fsPatched=false;
 if((foliageBiasActive.load()||rp::grainActive.load())&&!hpPatched&&spirv){
  try{std::vector<uint32_t> cur(ci->pCode,ci->pCode+ci->codeSize/4),next;char why[120]{};unsigned cnt=0;
   if(rp::grainActive.load()){cnt=0;if(sp::FilmGrainPatch(cur.data(),cur.size(),rp::grainScale.load(),next,cnt,why,sizeof(why))){cur.swap(next);fsPatched=true;const unsigned k=++rp::grainModules;char m[120];sprintf_s(m,"[Fledge] film grain x%.2f patched into post-combine shader #%u",rp::grainScale.load(),k);Log(m);}
    else if(strcmp(why,"no film grain")&&strcmp(why,"not a fragment shader")){char m[160];sprintf_s(m,"[Fledge] film grain: post-combine shader not patched (%s)",why);Log(m);}}
   if(foliageBiasActive.load()&&rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"outMotionVector")){const float K=foliageMipBias.load()-materialStartupBias.load();
    if(sp::FoliageBiasPatch(cur.data(),cur.size(),K,next,cnt,why,sizeof(why))){cur.swap(next);fsPatched=true;++foliageModules;}
    else if(strcmp(why,"no alpha test")&&strcmp(why,"not a fragment shader")&&strcmp(why,"no texture reads to bias")){const unsigned k=++foliageFailed;if(k<=6){char m[200];sprintf_s(m,"[Fledge] foliage bias: shader not patched (%s)",why);Log(m);}}}
   if(fsPatched){fsCode.swap(cur);hpInfo=*ci;hpInfo.pCode=fsCode.data();hpInfo.codeSize=fsCode.size()*4;}
  }catch(...){fsPatched=false;}
 }
 // motion blur: the engine's gather blur compute pass gets a strength multiplier and bright-pixel protection.
 if(mb::active.load()&&spirv&&!hpPatched&&!fsPatched&&rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"encodedVelocitySampler")&&rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"motionblur_parameters")){
  try{std::vector<uint32_t> next;char why[120]{};
   if(sp::MotionBlurPatch(ci->pCode,ci->codeSize/4,mb::scale.load(),mb::protect.load(),mb::lo.load(),mb::hi.load(),next,why,sizeof(why))){
    fsCode.swap(next);fsPatched=true;hpInfo=*ci;hpInfo.pCode=fsCode.data();hpInfo.codeSize=fsCode.size()*4;++mb::patched;
    char m[220];sprintf_s(m,"[Fledge] motion blur: gather pass patched (scale=%.2f protect=%.2f lo=%.2f hi=%.2f) hash=%016llX",mb::scale.load(),mb::protect.load(),mb::lo.load(),mb::hi.load(),static_cast<unsigned long long>(hash));Log(m);}
   else{++mb::failed;char m[200];sprintf_s(m,"[Fledge] motion blur: gather pass found but NOT patched (%s) hash=%016llX",why,static_cast<unsigned long long>(hash));Log(m);}
  }catch(...){++mb::failed;Log("[Fledge] motion blur: exception while patching");}}
 const auto r=auditCreateShader(d,(hpPatched||fsPatched)?&hpInfo:ci,a,out);
 if(r!=VK_SUCCESS||!out||!*out)return r;
 // HairReactive: modules that write the FSR2 reactive mask get a twin (built from the submitted code) that writes the
 // configured value; hair pipelines are created with the twin. A reused module handle drops its old twin.
 if(hb::reactOn.load()){VkShaderModule stale=VK_NULL_HANDLE;
  try{std::lock_guard<std::mutex> l(hb::mutex);auto it=hb::reactTwin.find(*out);if(it!=hb::reactTwin.end()){stale=it->second;hb::reactTwin.erase(it);hb::reactLoc.erase(*out);}}catch(...){}
  if(stale&&hb::destroyModule)hb::destroyModule(d,stale,a);
  if(spirv&&!hpPatched&&rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"outFSR2ReactiveMask"))try{
   std::vector<uint32_t> base,patched;
   if(!fsPatched)base.assign(ci->pCode,ci->pCode+ci->codeSize/4);else base=fsCode;
   char why[120]{};unsigned cnt=0;uint32_t rloc=~0u;
   if(sp::ReactiveConstPatch(base.data(),base.size(),hb::hairReactive.load(),patched,cnt,why,sizeof(why),&rloc)){
    VkShaderModuleCreateInfo ri=*ci;ri.pCode=patched.data();ri.codeSize=patched.size()*4;VkShaderModule twin=VK_NULL_HANDLE;
    if(auditCreateShader(d,&ri,a,&twin)==VK_SUCCESS&&twin){try{std::lock_guard<std::mutex> l(hb::mutex);hb::reactTwin[*out]=twin;hb::reactLoc[*out]=rloc;}catch(...){if(hb::destroyModule)hb::destroyModule(d,twin,a);}}
    else{const unsigned k=++hb::rFailures;if(k<=4)Log("[Fledge] HairReactive: twin module could not be created");}}
   else{const unsigned k=++hb::rFailures;if(k<=4){char m[200];sprintf_s(m,"[Fledge] HairReactive: shader not patched (%s)",why);Log(m);}}
  }catch(...){++hb::rFailures;}}
 try{std::lock_guard<std::mutex> l(hp::moduleMutex);if(hpPatched)hp::patchedModules.insert(*out);else hp::patchedModules.erase(*out);}catch(...){}
 if(hpPatched){char m[160];sprintf_s(m,"[Fledge] hair-prev: hair shader module %p patched with inPrevPosition",(void*)*out);Log(m);}
 if(!spirv)return r;
 // The engine's own CAS compute shader is kept for the sharpening pass after DLSS.
 if(rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"sharpenParams")&&rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"gl_GlobalInvocationID"))try{
  std::lock_guard<std::mutex> l(cas::codeMutex);if(cas::spirv.empty()){cas::spirv.assign(ci->pCode,ci->pCode+ci->codeSize/4);Log("[Fledge] engine CAS sharpening shader captured");}}catch(...){}
 try{std::lock_guard<std::mutex> l(identityMutex);if(shaderIdentity.size()<65536||shaderIdentity.count(*out))shaderIdentity[*out]=hash;}catch(...){}
 if(hairFinderEnabled.load())try{const bool mv=rp::Has(reinterpret_cast<const unsigned char*>(ci->pCode),ci->codeSize,"outMotionVector");std::lock_guard<std::mutex> l(hfModuleMutex);if(hfModuleWritesMV.size()<65536||hfModuleWritesMV.count(*out))hfModuleWritesMV[*out]=mv;}catch(...){}
 return r;
}
// pipelines whose vertex shader module was patched get binding/attribute 10 (same format and stride as
// inPosition). Returns false (pipeline left unchanged) when that is not possible; logged.
bool HpPipelineInput(const VkGraphicsPipelineCreateInfo& ci,VkPipelineVertexInputStateCreateInfo& vi,std::vector<VkVertexInputBindingDescription>& b,std::vector<VkVertexInputAttributeDescription>& at,hp::Pipe& pipe,const char*& why){
 const auto* src=ci.pVertexInputState;if(!src){why="no vertex input state";return false;}
 if(ci.pDynamicState)for(uint32_t i=0;i<ci.pDynamicState->dynamicStateCount;++i){const auto ds=ci.pDynamicState->pDynamicStates[i];if(int(ds)==1000352000/*VERTEX_INPUT_EXT*/||int(ds)==1000267005/*VERTEX_INPUT_BINDING_STRIDE*/){why="dynamic vertex input";return false;}}
 const VkVertexInputAttributeDescription* pos=nullptr;int nrmB=-1,tanB=-1;
 for(uint32_t i=0;i<src->vertexAttributeDescriptionCount;++i){const auto& x=src->pVertexAttributeDescriptions[i];if(x.location==hp::kLocation){why="location 10 in use";return false;}if(x.location==0)pos=&x;if(x.location==2)nrmB=int(x.binding);if(x.location==3)tanB=int(x.binding);}
 if(!pos||pos->offset!=0){why="inPosition attribute missing or not at offset 0";return false;}
 const VkVertexInputBindingDescription* pb=nullptr;
 for(uint32_t i=0;i<src->vertexBindingDescriptionCount;++i){const auto& x=src->pVertexBindingDescriptions[i];if(x.binding==hp::kBinding){why="binding 10 in use";return false;}if(x.binding==pos->binding)pb=&x;}
 if(!pb||pb->inputRate!=VK_VERTEX_INPUT_RATE_VERTEX||!pb->stride||pos->binding>=8){why="inPosition binding unusable";return false;}
 b.assign(src->pVertexBindingDescriptions,src->pVertexBindingDescriptions+src->vertexBindingDescriptionCount);
 at.assign(src->pVertexAttributeDescriptions,src->pVertexAttributeDescriptions+src->vertexAttributeDescriptionCount);
 b.push_back({hp::kBinding,pb->stride,VK_VERTEX_INPUT_RATE_VERTEX});at.push_back({hp::kLocation,hp::kBinding,pos->format,0});
 vi=*src;vi.vertexBindingDescriptionCount=uint32_t(b.size());vi.pVertexBindingDescriptions=b.data();vi.vertexAttributeDescriptionCount=uint32_t(at.size());vi.pVertexAttributeDescriptions=at.data();
 pipe.posB=pos->binding;pipe.nrmB=nrmB>=0&&nrmB<8?uint32_t(nrmB):~0u;pipe.tanB=tanB>=0&&tanB<8?uint32_t(tanB):~0u;pipe.stride=pb->stride;return true;
}
void HairFinderClassify(VkPipeline pipeline,const VkGraphicsPipelineCreateInfo& ci);
VKAPI_ATTR VkResult VKAPI_CALL AuditGraphics(VkDevice d,VkPipelineCache cache,uint32_t count,const VkGraphicsPipelineCreateInfo* ci,const VkAllocationCallbacks* a,VkPipeline* out){
 std::vector<VkGraphicsPipelineCreateInfo> hpCi;std::vector<VkPipelineVertexInputStateCreateInfo> hpVi;std::vector<std::vector<VkVertexInputBindingDescription>> hpB;std::vector<std::vector<VkVertexInputAttributeDescription>> hpA;std::vector<int> hpPipe;std::vector<hp::Pipe> hpInfo;
 if(hairPrevActive.load()&&ci&&count&&count<4096){
  try{std::vector<char> patched(count,0);bool any=false;
   {std::lock_guard<std::mutex> l(hp::moduleMutex);if(!hp::patchedModules.empty())for(uint32_t i=0;i<count;++i)if(ci[i].pStages)for(uint32_t j=0;j<ci[i].stageCount;++j)if(ci[i].pStages[j].stage==VK_SHADER_STAGE_VERTEX_BIT&&hp::patchedModules.count(ci[i].pStages[j].module)){patched[i]=1;any=true;}}
   if(any){hpCi.assign(ci,ci+count);hpVi.resize(count);hpB.resize(count);hpA.resize(count);hpPipe.assign(count,0);hpInfo.resize(count);
    for(uint32_t i=0;i<count;++i)if(patched[i]){const char* why="";if(HpPipelineInput(ci[i],hpVi[i],hpB[i],hpA[i],hpInfo[i],why)){hpCi[i].pVertexInputState=&hpVi[i];hpPipe[i]=1;}
     else{++hp::pipelinesRefused;char m[200];sprintf_s(m,"[Fledge] hair-prev ERROR: pipeline with patched hair shader could not get binding 10 (%s); set HairPrevPositions=0 if hair looks wrong",why);hp::Note(m);}}
    ci=hpCi.data();}
  }catch(...){hpCi.clear();hpPipe.clear();}
 }
 // HairReactive: hair pipelines (hair vertex shader) are created with the reactive twin of their fragment shader, and
 // their reactive attachment is written (write mask R on, blend off).
 std::vector<VkGraphicsPipelineCreateInfo> hbCi;std::vector<std::vector<VkPipelineShaderStageCreateInfo>> hbSt;std::vector<VkPipelineColorBlendStateCreateInfo> hbCb;std::vector<std::vector<VkPipelineColorBlendAttachmentState>> hbAtt;
 if(hb::reactOn.load()&&ci&&count&&count<4096)try{std::vector<char> hair(count,0);bool anyHair=false;
  {std::lock_guard<std::mutex> l(identityMutex);for(uint32_t i=0;i<count;++i)if(ci[i].pStages)for(uint32_t j=0;j<ci[i].stageCount;++j)if(ci[i].pStages[j].stage==VK_SHADER_STAGE_VERTEX_BIT){auto it=shaderIdentity.find(ci[i].pStages[j].module);if(it!=shaderIdentity.end()&&it->second==hf_hairVsHash){hair[i]=1;anyHair=true;}}}
  if(anyHair){hbCi.assign(ci,ci+count);hbSt.resize(count);hbCb.resize(count);hbAtt.resize(count);bool any=false;
   std::lock_guard<std::mutex> l(hb::mutex);
   for(uint32_t i=0;i<count;++i)if(hair[i]){bool sw=false;hbSt[i].assign(ci[i].pStages,ci[i].pStages+ci[i].stageCount);
    for(auto& s:hbSt[i])if(s.stage==VK_SHADER_STAGE_FRAGMENT_BIT){auto rt=hb::reactTwin.find(s.module);if(rt==hb::reactTwin.end())continue;
     const uint32_t rl=hb::reactLoc.count(rt->first)?hb::reactLoc[rt->first]:~0u;s.module=rt->second;sw=true;
     const auto* cb=ci[i].pColorBlendState;
     if(cb&&rl<cb->attachmentCount&&cb->pAttachments){hbCb[i]=*cb;hbAtt[i].assign(cb->pAttachments,cb->pAttachments+cb->attachmentCount);hbAtt[i][rl].colorWriteMask|=VK_COLOR_COMPONENT_R_BIT;hbAtt[i][rl].blendEnable=VK_FALSE;hbCb[i].pAttachments=hbAtt[i].data();hbCi[i].pColorBlendState=&hbCb[i];}}
    if(sw){hbCi[i].pStages=hbSt[i].data();any=true;}}
   if(any)ci=hbCi.data();}
 }catch(...){}
 const auto r=auditCreateGraphics(d,cache,count,ci,a,out);
 if(r==VK_SUCCESS&&out&&hairPrevActive.load())try{std::lock_guard<std::mutex> l(hp::mutex);for(uint32_t i=0;i<count;++i){if(!hpPipe.empty()&&hpPipe[i]&&out[i]){hp::pipes[out[i]]=hpInfo[i];const unsigned k=++hp::pipelinesPatched;char m[200];sprintf_s(m,"[Fledge] hair-prev: pipeline %p gets inPrevPosition on binding 10 (posBinding=%u stride=%u nrm=%d tan=%d) #%u",(void*)out[i],hpInfo[i].posB,hpInfo[i].stride,int(hpInfo[i].nrmB),int(hpInfo[i].tanB),k);hp::Note(m);}else if(out[i])hp::pipes.erase(out[i]);}}catch(...){}
 if(r==VK_SUCCESS&&ci&&out)for(uint32_t i=0;i<count;++i)HairFinderClassify(out[i],ci[i]);
 return r;
}
void InitShaderHooks(VkDevice d,PFN_vkGetDeviceProcAddr gp){
 if(!shaderAudit.load())return;
 auditCreateShader=reinterpret_cast<PFN_vkCreateShaderModule>(gp(d,"vkCreateShaderModule"));auditCreateGraphics=reinterpret_cast<PFN_vkCreateGraphicsPipelines>(gp(d,"vkCreateGraphicsPipelines"));
 if(!auditCreateShader||!auditCreateGraphics||DetourTransactionBegin()!=NO_ERROR){Log("[Fledge] shader hooks unavailable");return;}
 LONG e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&auditCreateShader),reinterpret_cast<PVOID>(AuditShader));if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&auditCreateGraphics),reinterpret_cast<PVOID>(AuditGraphics));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();
 shaderAuditHooked.store(e==NO_ERROR);Log(e==NO_ERROR?"[Fledge] shader hooks attached":"[Fledge] shader hooks attach failed");
 if(foliageBiasRequested.load()){foliageBiasActive.store(e==NO_ERROR);char m[200];sprintf_s(m,e==NO_ERROR?"[Fledge] FoliageMipBias ACTIVE: alpha-tested shaders end at %.2f (material sampler bias %.2f)":"[Fledge] FoliageMipBias NOT active (shader hook unavailable), requested %.2f, sampler bias %.2f",foliageMipBias.load(),materialStartupBias.load());Log(m);}
 if(hb::reactOn.load()){if(e==NO_ERROR){hb::destroyModule=reinterpret_cast<PFN_vkDestroyShaderModule>(gp(d,"vkDestroyShaderModule"));Log("[Fledge] HairReactive ACTIVE: hair pipelines use a fragment shader that writes the reactive value");}
  else{hb::reactOn.store(false);Log("[Fledge] HairReactive NOT active (shader hook unavailable)");}}
}

void ReadModelHint(const wchar_t* ini) {
 wchar_t model[32]{};GetPrivateProfileStringW(L"FledgeBridge",L"ModelPreset",L"E",model,_countof(model),ini);
 // Legacy numeric hints are intentional: recent headers remove some CNN enum names.
 const wchar_t* names[]={L"Default",L"C",L"E",L"F",L"J",L"K",L"L",L"M"};
 const int hints[]={0,3,5,6,10,11,12,13};
 for(int i=0;i<8;++i) if(!_wcsicmp(model,names[i])) {modelHint.store(hints[i]);break;}
 char msg[128];sprintf_s(msg,"[Fledge] ModelPreset=%ls (hint %d)",model,modelHint.load());Log(msg);
}
void InstallFixedController() {
 if(!ReplacementEnabled()) return;
 wchar_t ini[MAX_PATH]{}; DWORD n=GetModuleFileNameW(nullptr,ini,MAX_PATH);
 if(!n || n>=MAX_PATH) return;
 auto slash=wcsrchr(ini,L'\\'); if(!slash || (slash-ini)+1+_countof(L"OptiScaler.ini")>MAX_PATH) return;
 wcscpy_s(slash+1,MAX_PATH-(slash+1-ini),L"OptiScaler.ini");
 verboseLog.store(GetPrivateProfileIntW(L"FledgeBridge",L"VerboseLog",0,ini)!=0);
 ReadModelHint(ini);
 // defaults are the tuned settings; every key can still be overridden in the INI.
 auto readFloat=[&](const wchar_t* key,float fallback,float lo,float hi){wchar_t text[32]{};GetPrivateProfileStringW(L"FledgeBridge",key,L"",text,_countof(text),ini);wchar_t* end=nullptr;float v=static_cast<float>(wcstod(text,&end));return end!=text && *end==0 && std::isfinite(v) && v>=lo && v<=hi?v:fallback;};
 {wchar_t expo[16]{};GetPrivateProfileStringW(L"FledgeBridge",L"NGXExposure",L"Auto",expo,_countof(expo),ini);ngxGameExposure.store(!_wcsicmp(expo,L"Game"));}
 jitterCorrection.store(GetPrivateProfileIntW(L"FledgeBridge",L"JitterCorrection",1,ini)!=0);
 {wchar_t mvf[16]{};GetPrivateProfileStringW(L"FledgeBridge",L"MotionVectorFormat",L"Float",mvf,_countof(mvf),ini);mvFloatRequested.store(!_wcsicmp(mvf,L"Float"));}
 InstallEngineJitterScale(readFloat(L"EngineJitterScale",2.f,0.5f,4.f));
 jitterStrength.store(readFloat(L"JitterStrength",1.f,0.f,1.f));
 hairPrevRequested.store(GetPrivateProfileIntW(L"FledgeBridge",L"HairPrevPositions",1,ini)!=0);
 // the shader hook carries every shader patch and the CAS shader capture; the draw hooks carry the hair previous positions.
 shaderAudit.store(true);hairFinderEnabled.store(hairPrevRequested.load());
 materialStartupBias.store(readFloat(L"MaterialSamplerBias",-1.f,-3.f,1.f));
 materialAnisotropy.store(readFloat(L"MaterialAnisotropy",16.f,0.f,16.f));
 {const float fb=readFloat(L"FoliageMipBias",-3.f,-4.f,1.f);foliageMipBias.store(fb);foliageBiasRequested.store(fb!=materialStartupBias.load());}
 {const float hv=readFloat(L"HairReactive",1.f,0.f,1.f);hb::hairReactive.store(hv);hb::reactOn.store(hv>0.f);}
 devfeat::enabled.store(GetPrivateProfileIntW(L"FledgeBridge",L"Fsr4VkDeviceFeatures",1,ini)!=0);
 {wchar_t up[24]{};GetPrivateProfileStringW(L"FledgeBridge",L"UpscalerPath",L"Direct",up,_countof(up),ini);ngxPath.store(!_wcsicmp(up,L"OptiScaler")?1:0);}
 cas::strength.store(readFloat(L"DLSSSharpness",0.f,0.f,1.f));
 {const float g=readFloat(L"FilmGrainScale",0.f,0.f,1.f);rp::grainScale.store(g);rp::grainActive.store(g<0.999f);}
 {mb::scale.store(readFloat(L"MotionBlurScale",1.f,0.f,2.f));mb::protect.store(readFloat(L"MotionBlurBrightProtect",1.f,0.f,1.f));mb::lo.store(readFloat(L"MotionBlurProtectLow",0.3f,0.f,100.f));mb::hi.store(readFloat(L"MotionBlurProtectHigh",1.5f,0.01f,1000.f));
  mb::active.store(mb::scale.load()!=1.f||mb::protect.load()>0.f);{char m[200];sprintf_s(m,"[Fledge] settings: MotionBlurScale=%.2f MotionBlurBrightProtect=%.2f MotionBlurProtectLow=%.2f MotionBlurProtectHigh=%.2f (%s)",mb::scale.load(),mb::protect.load(),mb::lo.load(),mb::hi.load(),mb::active.load()?"active":"off");Log(m);}}
 {const float lf=readFloat(L"LodDistanceFactor",readFloat(L"GeometryDistanceFactor",2.f,0.1f,4.f),0.1f,4.f);geometryFactor.store(lf>0.f&&lf<1.f?1.f:lf);}
 {char m[400];sprintf_s(m,"[Fledge] settings: NGXExposure=%s JitterCorrection=%u EngineJitterScale=%.2f MotionVectorFormat=%s HairPrevPositions=%u MaterialSamplerBias=%.2f MaterialAnisotropy=%.0f FoliageMipBias=%.2f HairReactive=%.2f DLSSSharpness=%.2f FilmGrainScale=%.2f LodDistanceFactor=%.2f UpscalerPath=%s",
  ngxGameExposure.load()?"Game":"Auto",unsigned(jitterCorrection.load()),engineJitterScale.load(),mvFloatRequested.load()?"Float":"Engine",unsigned(hairPrevRequested.load()),materialStartupBias.load(),materialAnisotropy.load(),foliageMipBias.load(),hb::hairReactive.load(),cas::strength.load(),rp::grainScale.load(),geometryFactor.load(),ngxPath.load()?"OptiScaler":"Direct");Log(m);}
 wchar_t name[64]{};GetPrivateProfileStringW(L"FledgeBridge",L"FixedPreset",L"Engine",name,_countof(name),ini);
 struct Preset {const wchar_t* name;float scale;};
 const Preset presets[]={{L"NativeAA",1.f},{L"UltraQuality",0.77f},{L"Quality",2.f/3.f},{L"Balanced",0.58f},{L"Scale60",0.60f},{L"Scale55",0.55f},{L"Performance",0.5f},{L"UltraPerformance",1.f/3.f}};
 // FixedPreset=Custom takes FixedScalePercent (33..100); Scale60/Scale55 stay valid INI names but are no longer in the overlay list.
 Preset customPreset{L"Custom",0.f};{const float pc=readFloat(L"FixedScalePercent",0.f,0.f,100.f);if(pc>=33.f)customPreset.scale=std::floor(pc+0.5f)/100.f;}
 // FixedPreset=DLAA was renamed NativeAA (render scale 100%; DLAA is only NVIDIA's name for DLSS at 100%, and this preset is used by every upscaler).
 // Old INIs with FixedPreset=DLAA keep working: the old name is read as NativeAA.
 if(!_wcsicmp(name,L"DLAA")){wcscpy_s(name,_countof(name),L"NativeAA");Log("[Fledge] settings: FixedPreset=DLAA is the old name of NativeAA, using NativeAA (update the INI)");}
 float scale=0;const wchar_t* selected=L"Engine";
 for(const auto& p:presets) if(!_wcsicmp(name,p.name)) {scale=p.scale;selected=p.name;break;}
 if(!scale&&!_wcsicmp(name,customPreset.name)&&customPreset.scale>0.f){scale=customPreset.scale;selected=customPreset.name;}
 // one bias, no stacking. Terrain shaders sample without a shader-side bias, so only the sampler
 // bias reaches them; most other materials add the engine global bias (frameParameters1.x) on top.
 // Auto puts log2(render/output) on the material samplers and returns the engine global to its own value.
 if(!scale) {Log(!_wcsicmp(name,L"Engine")?"[Fledge] fixed controller disabled; engine dynamic mode":"[Fledge] unknown FixedPreset; engine dynamic mode");return;}
 // 0x26CD36E: replace the timing gate and start of the performance calculation.
 // mov eax, float bits; movd xmm0,eax; movaps xmm11,xmm0; jmp 0x26CD573.
 // Existing code converts both scales into actual pixel dimensions and publishes
 // them at the original point under the engine's original synchronization.
 // Load an aligned mutable float from a nearby non-executable data page.
 // Code bytes never change after startup; overlay writes only the data word.
 unsigned char fixedCode[]={0xf3,0x0f,0x10,0x05,0,0,0,0,0x44,0x0f,0x28,0xd8,0xe9,0,0,0,0,0x90};
 static_assert(sizeof(fixedCode)==18);
 const int32_t rel=0x26CD573-(0x26CD36E + 17);
 std::memcpy(fixedCode+13,&rel,4);
 const unsigned char oldScale[]={0xe8,0x1d,0xe8,0xd4,0xff,0x0f,0x2f,0x05,0xfe,0xf9,0xe6,0x00,0x0f,0x86,0xc2,0x02,0x00,0x00};
 const unsigned char oldDisable[]={0x76,0x2c},newDisable[]={0xeb,0x2c};
 // On the already-authorized FSR2 path, bypass the timed disable and activate
 // immediately through the original engine function if currently inactive.
 const unsigned char oldEnable[]={0xf3,0x0f,0x10,0x05,0xe2,0x47,0x11,0x01};
 const unsigned char newEnable[]={0xeb,0x29,0x90,0x90,0x90,0x90,0x90,0x90};
 const unsigned char gate[]={0xe8,0x7b,0xe6,0xd4,0xff,0x80,0x38,0x00,0x0f,0x84,0xd4,0x02,0x00,0x00};
 const unsigned char publish[]={0xf3,0x44,0x0f,0x11,0x9c,0x24,0xe8,0,0,0};
 const unsigned char activate[]={0xb1,0x01,0xe8,0xdc,0x16,0xd5,0xff};
 struct Edit {uintptr_t rva;const unsigned char* before;const unsigned char* after;size_t size;};
 const Edit edits[]={{0x26CD36E,oldScale,fixedCode,sizeof(oldScale)},{0x26CD6E8,oldDisable,newDisable,sizeof(oldDisable)},{0x26CD722,oldEnable,newEnable,sizeof(oldEnable)}};
 auto ptr=[](uintptr_t rva){return reinterpret_cast<unsigned char*>(coreBase+rva);};
 if(std::memcmp(ptr(0x26CD360),gate,sizeof(gate)) || std::memcmp(ptr(0x26CD573),publish,sizeof(publish)) || std::memcmp(ptr(0x26CD74D),activate,sizeof(activate))) {Log("[Fledge] fixed controller refused: control-flow signature mismatch");return;}
 for(const auto& e:edits) if(std::memcmp(ptr(e.rva),e.before,e.size)) {Log("[Fledge] fixed controller refused: patch signature mismatch");return;}
 // All sites are on a single verified executable image page.
 MEMORY_BASIC_INFORMATION mbi{};auto page=ptr(0x26CD000);
 if(!VirtualQuery(page,&mbi,sizeof(mbi)) || mbi.State!=MEM_COMMIT || mbi.Type!=MEM_IMAGE || (mbi.Protect&PAGE_GUARD) || !(mbi.Protect&(PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) {Log("[Fledge] fixed controller refused: executable page validation failed");return;}
 auto data=AllocateScalePage(coreBase+0x26CD36E);
 if(!data) {Log("[Fledge] live scale allocation failed");return;}
 const int64_t delta=int64_t(reinterpret_cast<uintptr_t>(data))-int64_t(coreBase+0x26CD36E + 8);
 if(delta<INT32_MIN || delta>INT32_MAX) {VirtualFree(data,0,MEM_RELEASE);return;}
 const int32_t disp=int32_t(delta);std::memcpy(fixedCode+4,&disp,4);
 liveScaleBits=static_cast<volatile LONG*>(data);SetScale(scale);
 DWORD protect=0;
 if(!VirtualProtect(page,0x1000,PAGE_EXECUTE_READWRITE,&protect)) {Log("[Fledge] fixed controller refused: VirtualProtect failed");VirtualFree(data,0,MEM_RELEASE);liveScaleBits=nullptr;return;}
 for(const auto& e:edits) std::memcpy(ptr(e.rva),e.after,e.size);
 bool ok=true;for(const auto& e:edits) if(std::memcmp(ptr(e.rva),e.after,e.size)) ok=false;
 if(!ok) for(const auto& e:edits) std::memcpy(ptr(e.rva),e.before,e.size);
 FlushInstructionCache(GetCurrentProcess(),page,0x1000);
 DWORD unused=0;if(!VirtualProtect(page,0x1000,protect,&unused)) Log("[Fledge] WARNING: executable page protection restore failed");
 if(!ok) {Log("[Fledge] fixed controller verification failed; reverted");VirtualFree(data,0,MEM_RELEASE);liveScaleBits=nullptr;return;}
 fixedName=selected;fixedApplied=true;ValidateLODControls();

 char msg[256];sprintf_s(msg,"[Fledge] fixed-controller installed preset=%ls scale=%.8f; engine mode and FSR2 permission gates retained",fixedName,CurrentScale());Log(msg);
}




std::mutex dlssMutex;
std::atomic<bool> manualReset{false};
std::atomic<bool> nativeReset{false}; // one FSR2 history reset for the native mode after the Jitter strength slider moved
std::atomic<unsigned> historyAge{0};
std::atomic<ULONGLONG> latestDLSS{0},latestNative{0};
// ---------------- draw hooks ----------------
// Draw hooks used by HairPrevPositions: the bound pipeline and vertex buffers per command buffer, and which pipelines
// write motion vectors (their hair positions are copied for the next frame).
namespace hf {
 std::mutex mutex;
 std::unordered_map<VkPipeline,int> pipelineClass; // 1 writes MV, 0 known not, missing = unknown
 std::unordered_map<VkCommandBuffer,VkPipeline> bound;
 PFN_vkCmdBindPipeline bindPipeline=nullptr; PFN_vkCmdDraw draw=nullptr; PFN_vkCmdDrawIndexed drawIndexed=nullptr;
 PFN_vkCmdDrawIndirect drawIndirect=nullptr; PFN_vkCmdDrawIndexedIndirect drawIndexedIndirect=nullptr;
 PFN_vkCmdDrawIndirectCount drawIndirectCount=nullptr; PFN_vkCmdDrawIndexedIndirectCount drawIndexedIndirectCount=nullptr;
 std::atomic<unsigned> overrideMask{0};
 std::unordered_map<VkCommandBuffer,std::array<std::pair<VkBuffer,VkDeviceSize>,8>> vertexBuffers;
 std::atomic<unsigned long long> frame{0};
 PFN_vkCmdBindVertexBuffers bindVertexBuffers=nullptr;
 uint64_t Mix(std::initializer_list<uint64_t> v){uint64_t h=1469598103934665603ull;for(auto x:v){h^=x;h*=1099511628211ull;}return h|1;}
}
void HairFinderClassify(VkPipeline pipeline,const VkGraphicsPipelineCreateInfo& ci){
 if(!hairFinderEnabled.load()||!pipeline||!ci.pStages)return;int cls=-1;
 try{std::lock_guard<std::mutex> l(hfModuleMutex);for(uint32_t j=0;j<ci.stageCount;++j)if(ci.pStages[j].stage==VK_SHADER_STAGE_FRAGMENT_BIT){auto it=hfModuleWritesMV.find(ci.pStages[j].module);if(it!=hfModuleWritesMV.end())cls=it->second?1:0;}}catch(...){}
 if(cls<0)return;try{std::lock_guard<std::mutex> l(hf::mutex);if(hf::pipelineClass.size()<65536)hf::pipelineClass[pipeline]=cls;}catch(...){}
}
VKAPI_ATTR void VKAPI_CALL HfBindVertexBuffers(VkCommandBuffer c,uint32_t first,uint32_t n,const VkBuffer* b,const VkDeviceSize* o){
 if(b&&o)try{std::lock_guard<std::mutex> l(hf::mutex);if(hf::vertexBuffers.size()<16384||hf::vertexBuffers.count(c)){auto& v=hf::vertexBuffers[c];for(uint32_t i=0;i<n&&first+i<8;++i)v[first+i]={b[i],o[i]};}}catch(...){}
 hf::bindVertexBuffers(c,first,n,b,o);}
// binds inPrevPosition (binding 10) right before each draw that uses a patched hair pipeline.
// Fallback (engine behaviour) = the current positions themselves.
void HpBeforeDraw(VkCommandBuffer c,int32_t vertexOffset){
 if(!hairPrevActive.load())return;
 VkPipeline p{};std::array<std::pair<VkBuffer,VkDeviceSize>,8> vb{};int cls=-1;
 try{std::lock_guard<std::mutex> l(hf::mutex);auto b=hf::bound.find(c);if(b==hf::bound.end()||!b->second)return;p=b->second;auto v=hf::vertexBuffers.find(c);if(v!=hf::vertexBuffers.end())vb=v->second;auto cl=hf::pipelineClass.find(p);if(cl!=hf::pipelineClass.end())cls=cl->second;}catch(...){return;}
 VkBuffer buf{};VkDeviceSize off=0;const char* note=nullptr;char slotMsg[220]{};
 try{std::lock_guard<std::mutex> l(hp::mutex);auto it=hp::pipes.find(p);if(it==hp::pipes.end())return;const hp::Pipe pp=it->second;
  const auto pos=vb[pp.posB];
  if(!pos.first){buf=hp::pool;off=0;++hp::drawsNoPos;note="no position buffer bound (zeros used)";}
  else{buf=pos.first;off=pos.second;VkDeviceSize count=0;
   // Position, normal and tangent streams of a hair mesh are contiguous and equally sized (seen in game captures), which gives
   // the vertex count. Anything else falls back.
   if(pp.nrmB<8&&pp.tanB<8){const auto n=vb[pp.nrmB],t=vb[pp.tanB];if(n.first==pos.first&&t.first==pos.first&&n.second>pos.second&&t.second>n.second){const VkDeviceSize d1=n.second-pos.second,d2=t.second-n.second;if(d1%pp.stride==0&&d1==d2&&d1/pp.stride<=(1u<<20))count=d1/pp.stride;}}
   if(!count){++hp::drawsFallback;note="mesh size unknown";}
   else if(vertexOffset!=0){++hp::drawsFallback;note="vertexOffset != 0";}
   else{const uint64_t key=hf::Mix({reinterpret_cast<uint64_t>(pos.first),pos.second,count});auto s=hp::slots.find(key);
    if(s==hp::slots.end()){const VkDeviceSize bytes=count*pp.stride,region=(bytes+255)&~VkDeviceSize(255),at=(hp::poolUsed+255)&~VkDeviceSize(255);
     if(at+4*region<=hp::kPoolSize&&hp::slots.size()<256){hp::poolUsed=at+4*region;hp::Slot sl{};sl.src=pos.first;sl.srcOff=pos.second;sl.bytes=bytes;for(unsigned k=0;k<4;++k)sl.poolOff[k]=at+k*region;s=hp::slots.emplace(key,sl).first;
      sprintf_s(slotMsg,"[Fledge] hair-prev: mesh %p+%llu vertices=%llu gets previous-position slot at %llu (source buffer copy-enabled=%u)",(void*)pos.first,(unsigned long long)pos.second,(unsigned long long)count,(unsigned long long)at,unsigned(hp::copyable.count(pos.first)!=0));}
     else{++hp::slotRefused;note="previous-position pool full";}}
    if(s!=hp::slots.end()){const auto f=hf::frame.load();const int lg=std::clamp(hp::lag.load(),1,3);const unsigned r=unsigned((f-unsigned(lg))&3);
     if(f>=unsigned(lg)&&s->second.copiedFrame[r]==f-unsigned(lg)){buf=hp::pool;off=s->second.poolOff[r];++hp::drawsPrev;++hp::lagDraws[lg];}else ++hp::drawsFallback;
     if(cls==1){if(hp::pendingFrame!=f){if(hp::pendingFrame!=~0ull)hp::unflushed+=hp::pendingKeys.size();hp::pendingFrame=f;hp::pendingKeys.clear();}if(std::find(hp::pendingKeys.begin(),hp::pendingKeys.end(),key)==hp::pendingKeys.end()&&hp::pendingKeys.size()<64)hp::pendingKeys.push_back(key);}}
   }
  }
 }catch(...){if(!buf)return;}
 if(slotMsg[0])hp::Note(slotMsg);
 static std::atomic<unsigned> fallbackNotes{0};
 if(note&&fallbackNotes.fetch_add(1)<12){char m[200];sprintf_s(m,"[Fledge] hair-prev fallback for pipeline %p: %s",(void*)p,note);hp::Note(m);}
 hf::bindVertexBuffers(c,hp::kBinding,1,&buf,&off);
}
// called from the upscaler dispatch (outside any render pass, after the G-buffer in the same frame), before
// the frame counter advances. Copies this frame's hair positions into region (frame&1). An earlier version did this at
// vkCmdEndRenderPass, which the game never called through a hooked path (copies=0).
// Barriers: everything earlier (engine writes, our earlier reads) before the copy; the copy before everything later
// (next frame's vertex reads and the engine's next rewrite of the positions).
void HpFlushAtDispatch(VkCommandBuffer c){
 if(!hairPrevActive.load()||!c)return;
 struct Copy{VkBuffer src;VkDeviceSize srcOff,dstOff,bytes;};Copy list[64];unsigned nl=0;
 try{std::lock_guard<std::mutex> l(hp::mutex);const auto f=hf::frame.load();if(hp::pendingFrame!=f||hp::pendingKeys.empty())return;const unsigned r=unsigned(f&3);
  for(auto key:hp::pendingKeys){auto s=hp::slots.find(key);if(s==hp::slots.end()||nl>=64)continue;auto& sl=s->second;list[nl++]={sl.src,sl.srcOff,sl.poolOff[r],sl.bytes};sl.copiedFrame[r]=f;}
  hp::pendingKeys.clear();hp::pendingFrame=~0ull;}catch(...){return;}
 if(!nl)return;
 VkMemoryBarrier mb{};mb.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER;mb.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT;mb.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
 hp::barrier(c,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&mb,0,nullptr,0,nullptr);
 if(!hp::poolCleared.exchange(true))hp::fillBuffer(c,hp::pool,0,hp::kReserved,0);
 for(unsigned i=0;i<nl;++i){VkBufferCopy rg{};rg.srcOffset=list[i].srcOff;rg.dstOffset=list[i].dstOff;rg.size=list[i].bytes;hp::copyBuffer(c,list[i].src,hp::pool,1,&rg);}
 mb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 hp::barrier(c,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&mb,0,nullptr,0,nullptr);
 hp::copies+=nl;++hp::flushes;
}
VKAPI_ATTR VkResult VKAPI_CALL HpCreateBuffer(VkDevice d,const VkBufferCreateInfo* ci,const VkAllocationCallbacks* a,VkBuffer* out){
 VkBufferCreateInfo c2{};const VkBufferCreateInfo* use=ci;const bool vertex=hairPrevActive.load()&&ci&&(ci->usage&VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
 if(vertex&&!(ci->usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT)){c2=*ci;c2.usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;use=&c2;}
 const auto r=(hp::loaderCreateBuffer?hp::loaderCreateBuffer:hp::createBuffer)(d,use,a,out);
 if(r==VK_SUCCESS&&vertex&&out&&*out)try{std::lock_guard<std::mutex> l(hp::mutex);if(hp::copyable.size()<65536)hp::copyable.insert(*out);}catch(...){}
 return r;
}
bool HpAllocatePool(VkDevice d); // defined after InitCapture (uses the capture allocation functions)
VKAPI_ATTR void VKAPI_CALL HfBindPipeline(VkCommandBuffer c,VkPipelineBindPoint bp,VkPipeline p){
 if(bp==VK_PIPELINE_BIND_POINT_GRAPHICS){try{std::lock_guard<std::mutex> l(hf::mutex);if(hf::bound.size()<16384||hf::bound.count(c))hf::bound[c]=p;}catch(...){}}
 hf::bindPipeline(c,bp,p);}
VKAPI_ATTR void VKAPI_CALL HfDraw(VkCommandBuffer c,uint32_t n,uint32_t inst,uint32_t first,uint32_t fi){HpBeforeDraw(c,0);hf::draw(c,n,inst,first,fi);}
VKAPI_ATTR void VKAPI_CALL HfDrawIndexed(VkCommandBuffer c,uint32_t n,uint32_t inst,uint32_t first,int32_t vo,uint32_t fi){HpBeforeDraw(c,vo);hf::drawIndexed(c,n,inst,first,vo,fi);}
VKAPI_ATTR void VKAPI_CALL HfDrawIndirect(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,uint32_t n,uint32_t s){HpBeforeDraw(c,0);hf::drawIndirect(c,b,o,n,s);}
VKAPI_ATTR void VKAPI_CALL HfDrawIndexedIndirect(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,uint32_t n,uint32_t s){HpBeforeDraw(c,0);hf::drawIndexedIndirect(c,b,o,n,s);}
VKAPI_ATTR void VKAPI_CALL HfDrawIndirectCount(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t mx,uint32_t s){HpBeforeDraw(c,0);hf::drawIndirectCount(c,b,o,cb,co,mx,s);}
VKAPI_ATTR void VKAPI_CALL HfDrawIndexedIndirectCount(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t mx,uint32_t s){HpBeforeDraw(c,0);hf::drawIndexedIndirectCount(c,b,o,cb,co,mx,s);}
void InitHairFinder(VkDevice d,PFN_vkGetDeviceProcAddr gp){
 if(!hairFinderEnabled.load())return;
#define HFGET(v,f) hf::v=reinterpret_cast<PFN_##f>(gp(d,#f))
 HFGET(bindPipeline,vkCmdBindPipeline);HFGET(draw,vkCmdDraw);HFGET(drawIndexed,vkCmdDrawIndexed);HFGET(drawIndirect,vkCmdDrawIndirect);HFGET(drawIndexedIndirect,vkCmdDrawIndexedIndirect);HFGET(drawIndirectCount,vkCmdDrawIndirectCount);HFGET(drawIndexedIndirectCount,vkCmdDrawIndexedIndirectCount);HFGET(bindVertexBuffers,vkCmdBindVertexBuffers);
#undef HFGET
 if(!hf::bindPipeline||!hf::draw||!hf::drawIndexed){hairFinderEnabled.store(false);Log("[Fledge] hair-finder unavailable: entry points missing");return;}
 // fix: one Detours transaction per entry point. On this machine some driver entry points refuse
 // trampolines (error 8, as with image tracking). Those are handed to the game through the
 // vkGetDeviceProcAddr override instead (HairFinderProcOverride), never both, so a hook never calls itself.
 int detoured=0,viaOverride=0,viaLoader=0;unsigned hookedMask=0;char m[600];std::string failed;
 if(hairPrevRequested.load()){hp::copyBuffer=reinterpret_cast<PFN_vkCmdCopyBuffer>(gp(d,"vkCmdCopyBuffer"));hp::fillBuffer=reinterpret_cast<PFN_vkCmdFillBuffer>(gp(d,"vkCmdFillBuffer"));hp::barrier=reinterpret_cast<PFN_vkCmdPipelineBarrier>(gp(d,"vkCmdPipelineBarrier"));hp::createBuffer=reinterpret_cast<PFN_vkCreateBuffer>(gp(d,"vkCreateBuffer"));}
 auto att=[&](int idx,const char* name,auto& orig,auto hook){if(!orig)return;LONG e=DetourTransactionBegin();if(e==NO_ERROR){e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&orig),reinterpret_cast<PVOID>(hook));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();}
  if(e==NO_ERROR){++detoured;hookedMask|=1u<<idx;return;}
  hf::overrideMask|=1u<<idx;++viaOverride;failed+=" ";failed+=name;failed+="=";failed+=std::to_string(e);
  // the engine fetches the draw entry points through the loader, not vkGetDeviceProcAddr
  // (only vkCmdBindPipeline was requested there). Also detour the vulkan-1.dll export, which is the
  // loader trampoline those pointers lead to. The hook still calls the device-level pointer, so no loop.
  static PVOID loaderTargets[8]{};auto vk=GetModuleHandleW(L"vulkan-1.dll");PVOID lp=vk?reinterpret_cast<PVOID>(GetProcAddress(vk,name)):nullptr;
  if(lp&&lp!=reinterpret_cast<PVOID>(orig)){loaderTargets[idx]=lp;LONG le=DetourTransactionBegin();if(le==NO_ERROR){le=DetourUpdateThread(GetCurrentThread());if(le==NO_ERROR)le=DetourAttach(&loaderTargets[idx],reinterpret_cast<PVOID>(hook));if(le==NO_ERROR)le=DetourTransactionCommit();else DetourTransactionAbort();}
   if(le==NO_ERROR){++viaLoader;hookedMask|=1u<<idx;failed+="(loader ok)";}else{failed+="(loader=";failed+=std::to_string(le);failed+=")";}}};
 att(0,"vkCmdBindPipeline",hf::bindPipeline,HfBindPipeline);att(1,"vkCmdDraw",hf::draw,HfDraw);att(2,"vkCmdDrawIndexed",hf::drawIndexed,HfDrawIndexed);att(3,"vkCmdDrawIndirect",hf::drawIndirect,HfDrawIndirect);att(4,"vkCmdDrawIndexedIndirect",hf::drawIndexedIndirect,HfDrawIndexedIndirect);att(5,"vkCmdDrawIndirectCount",hf::drawIndirectCount,HfDrawIndirectCount);att(6,"vkCmdDrawIndexedIndirectCount",hf::drawIndexedIndirectCount,HfDrawIndexedIndirectCount);att(7,"vkCmdBindVertexBuffers",hf::bindVertexBuffers,HfBindVertexBuffers);
 sprintf_s(m,"[Fledge] draw hooks: detoured=%d via-procaddr-override=%d via-loader-export=%d%s%.400s",detoured,viaOverride,viaLoader,viaOverride?" failed:":"",failed.c_str());Log(m);
 if(hairPrevRequested.load()){
  // Every draw entry point the game has must be hooked on a path the game really calls (driver detour or loader
  // export), plus vkCmdBindVertexBuffers and vkCmdEndRenderPass; otherwise a patched pipeline could draw without
  // binding 10. The shader hook must be attached, and the device must allow 11 vertex bindings.
  unsigned need=(1u<<0)|(1u<<1)|(1u<<2)|(1u<<7);if(hf::drawIndirect)need|=1u<<3;if(hf::drawIndexedIndirect)need|=1u<<4;if(hf::drawIndirectCount)need|=1u<<5;if(hf::drawIndexedIndirectCount)need|=1u<<6;
  bool limitsOk=false;if(auto vk=GetModuleHandleW(L"vulkan-1.dll"))if(auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(GetProcAddress(vk,"vkGetPhysicalDeviceProperties"))){VkPhysicalDeviceProperties pr{};props(deviceInfo.physical,&pr);limitsOk=pr.limits.maxVertexInputBindings>hp::kBinding&&pr.limits.maxVertexInputAttributes>hp::kLocation;}
  const bool hooksOk=(hookedMask&need)==need&&hf::bindVertexBuffers;
  const bool fnOk=hp::copyBuffer&&hp::fillBuffer&&hp::barrier;
  bool poolOk=false,bufHook=false;
  if(hooksOk&&fnOk&&limitsOk&&shaderAuditHooked.load()){poolOk=HpAllocatePool(d);
   if(poolOk&&hp::createBuffer&&DetourTransactionBegin()==NO_ERROR){LONG e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&hp::createBuffer),reinterpret_cast<PVOID>(HpCreateBuffer));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();bufHook=e==NO_ERROR;}
   // driver detour can fail here (error 8 was seen in testing); fall back to the loader export.
   if(poolOk&&!bufHook){auto vk=GetModuleHandleW(L"vulkan-1.dll");PVOID lp=vk?reinterpret_cast<PVOID>(GetProcAddress(vk,"vkCreateBuffer")):nullptr;
    if(lp&&lp!=reinterpret_cast<PVOID>(hp::createBuffer)&&DetourTransactionBegin()==NO_ERROR){hp::loaderCreateBuffer=reinterpret_cast<PFN_vkCreateBuffer>(lp);LONG e=DetourUpdateThread(GetCurrentThread());if(e==NO_ERROR)e=DetourAttach(reinterpret_cast<PVOID*>(&hp::loaderCreateBuffer),reinterpret_cast<PVOID>(HpCreateBuffer));if(e==NO_ERROR)e=DetourTransactionCommit();else DetourTransactionAbort();if(e==NO_ERROR)bufHook=true;else hp::loaderCreateBuffer=nullptr;}}}
  hairPrevActive.store(hooksOk&&fnOk&&limitsOk&&shaderAuditHooked.load()&&poolOk);
  sprintf_s(m,"[Fledge] HairPrevPositions %s (shaderHook=%u drawHooks=%u needMask=0x%X hookedMask=0x%X functions=%u limits=%u pool=%u copyEnableHook=%u)",hairPrevActive.load()?"ACTIVE":"NOT active this launch: hair keeps engine motion vectors",unsigned(shaderAuditHooked.load()),unsigned(hooksOk),need,hookedMask,unsigned(fnOk),unsigned(limitsOk),unsigned(poolOk),unsigned(bufHook));Log(m);
 }
}
PFN_vkVoidFunction HairFinderProcOverride(const char* name){
 if(!hairFinderEnabled.load()||!name||!hf::overrideMask.load())return nullptr;
 struct E{const char* n;int i;PFN_vkVoidFunction f;};
 const E table[]={{"vkCmdBindPipeline",0,reinterpret_cast<PFN_vkVoidFunction>(HfBindPipeline)},{"vkCmdDraw",1,reinterpret_cast<PFN_vkVoidFunction>(HfDraw)},{"vkCmdDrawIndexed",2,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndexed)},{"vkCmdDrawIndirect",3,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndirect)},{"vkCmdDrawIndexedIndirect",4,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndexedIndirect)},{"vkCmdDrawIndirectCount",5,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndirectCount)},{"vkCmdDrawIndexedIndirectCount",6,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndexedIndirectCount)},{"vkCmdDrawIndirectCountKHR",5,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndirectCount)},{"vkCmdDrawIndexedIndirectCountKHR",6,reinterpret_cast<PFN_vkVoidFunction>(HfDrawIndexedIndirectCount)},{"vkCmdBindVertexBuffers",7,reinterpret_cast<PFN_vkVoidFunction>(HfBindVertexBuffers)}};
 for(const auto& e:table)if(!std::strcmp(name,e.n)&&(hf::overrideMask.load()&(1u<<e.i))){
  const bool present=(e.i==0&&hf::bindPipeline)||(e.i==1&&hf::draw)||(e.i==2&&hf::drawIndexed)||(e.i==3&&hf::drawIndirect)||(e.i==4&&hf::drawIndexedIndirect)||(e.i==5&&hf::drawIndirectCount)||(e.i==6&&hf::drawIndexedIndirectCount)||(e.i==7&&hf::bindVertexBuffers);
  if(!present)return nullptr;return e.f;}
 return nullptr;
}


// Keep old features alive until device teardown: device idle alone cannot prove
// that an executable but not yet submitted command buffer has stopped referencing them.
struct CachedFeature {
 NVSDK_NGX_Handle* handle{};
 NVSDK_NGX_Parameter* params{};
 VkDevice device{};
 uint32_t w{},h{},outW{},outH{},minW{},minH{},maxW{},maxH{};
 bool occupied{};
 int model{};
 float requestedScale{};
 bool gameExposure{}; // created without AutoExposure; must receive an exposure texture every evaluation
 bool layer{}; // created through OptiScaler's in-process NVSDK_NGX_VULKAN_* layer instead of the driver's NGX
 uint64_t lastUsed{}; // dlssFrames value at the last evaluate or create, for safe purging
 char backend[24]{}; // layer path only, the OptiScaler upscaler currently behind this handle
};
// 0 = direct NGX (default), 1 = OptiScaler's own NGX layer (lets its menu choose DLSS / XeSS / FSR 3.1)
std::string LayerBackendTag(){auto& u=Config::Instance()->VulkanUpscaler;return u.has_value()?u.value():std::string("dlss");}
bool LayerSwitching(const NVSDK_NGX_Handle* h){if(!h)return false;auto& m=State::Instance().changeBackend;auto it=m.find(h->Id);return it!=m.end()&&it->second;}
constexpr unsigned kFeatureLimit=12;
struct RenderRange {
 uint32_t w{},h{},minW{},minH{},maxW{},maxH{};
 bool contains(uint32_t x,uint32_t y) const {return x>=minW && x<=maxW && y>=minH && y<=maxH;}
};
// Query the real driver capability object, not OptiScaler's emulated settings.
RenderRange QueryRange(uint32_t ow,uint32_t oh,NVSDK_NGX_PerfQuality_Value mode) {
 RenderRange r{};
 auto get=NVNGXProxy::VULKAN_GetCapabilityParameters(); auto destroy=NVNGXProxy::VULKAN_DestroyParameters();
 if(!get || !destroy) return r;
 NVSDK_NGX_Parameter* p=nullptr;
 if(get(&p)!=NVSDK_NGX_Result_Success || !p) return r;
 void* cb=nullptr;
 p->Set(NVSDK_NGX_Parameter_Width,ow);p->Set(NVSDK_NGX_Parameter_Height,oh);
 p->Set(NVSDK_NGX_Parameter_PerfQualityValue,int(mode));p->Set(NVSDK_NGX_Parameter_RTXValue,0);
 using Callback=NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*);
 if(p->Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback,&cb)==NVSDK_NGX_Result_Success && cb &&
    reinterpret_cast<Callback>(cb)(p)==NVSDK_NGX_Result_Success &&
    p->Get(NVSDK_NGX_Parameter_OutWidth,&r.w)==NVSDK_NGX_Result_Success &&
    p->Get(NVSDK_NGX_Parameter_OutHeight,&r.h)==NVSDK_NGX_Result_Success) {
  if(p->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width,&r.minW)!=NVSDK_NGX_Result_Success ||
     p->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height,&r.minH)!=NVSDK_NGX_Result_Success ||
     p->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width,&r.maxW)!=NVSDK_NGX_Result_Success ||
     p->Get(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height,&r.maxH)!=NVSDK_NGX_Result_Success) {
   r.minW=r.maxW=r.w;r.minH=r.maxH=r.h;
  }
 }
 destroy(p);
 if(!r.w || !r.h || !r.minW || !r.minH || !r.contains(r.w,r.h) || r.maxW>ow || r.maxH>oh) r={};
 char msg[256];sprintf_s(msg,"[Fledge] ngx-range output=%ux%u mode=%d optimal=%ux%u min=%ux%u max=%ux%u",ow,oh,int(mode),r.w,r.h,r.minW,r.minH,r.maxW,r.maxH);Log(msg);
 return r;
}
std::array<CachedFeature,kFeatureLimit> features{};
CachedFeature* lastFeature=nullptr;
unsigned lastEpoch=0;

unsigned long long lastSerial=0;
ULONGLONG lastEvalTick=0;
bool dlssFailed=false;
unsigned createFailures=0; // file level so a path or backend change can clear the failure latch
void ClearFailureLatch(const char* why){if(dlssFailed||createFailures){char t[160];sprintf_s(t,"[Fledge] failure latch cleared (%s)",why);Log(t);}dlssFailed=false;createFailures=0;}
PFN_vkCmdPipelineBarrier bridgeBarrier=nullptr;
// no-AA test mode: the upscaler dispatch blits the game's colour input straight to the output (no temporal AA).
PFN_vkCmdBlitImage noaaBlit=nullptr;// Anti-aliasing mode: 0 DLSS, 1 No AA (raw frame copy), 2 SMAA (our own SMAA 1x compute passes on the raw frame).
std::atomic<int> aaMode{0};
inline bool CopyPath(){const int m=aaMode.load();return m==1||m==2;} // 3 = native FSR2, not a copy path
inline bool EngineAAOff(){const int m=aaMode.load();return m==1||m==2;} // modes that switch the engine AA off and drop the engine jitter
std::atomic<unsigned long long> noaaFrames{0};std::atomic<int> noaaState{0}; // 0 unknown, 1 ok, 2 unavailable
PFN_vkDeviceWaitIdle bridgeWaitIdle=nullptr;
std::atomic<unsigned long long> dlssFrames{0};
std::atomic<uint64_t> lastRenderSize{0},lastOutputSize{0};
std::atomic<unsigned> usedSlots{0};
// Projection jitter scale lives in the jitter code cave (see InstallEngineJitterScale); no-AA sets it to 0.
void SetJitterCaveScale(float v){
 if(!jitterCave)return;static std::mutex caveMutex;std::lock_guard<std::mutex> caveLock(caveMutex); // overlay and present thread both call it
 auto* k=static_cast<unsigned char*>(jitterCave)+0x40;float cur;std::memcpy(&cur,k,4);if(cur==v)return;
 DWORD old=0;if(!VirtualProtect(jitterCave,0x1000,PAGE_EXECUTE_READWRITE,&old)){Log("[Fledge] jitter change refused: VirtualProtect failed");return;}
 std::memcpy(k,&v,4);DWORD unused=0;VirtualProtect(jitterCave,0x1000,old,&unused);FlushInstructionCache(GetCurrentProcess(),jitterCave,0x1000);
 char m[100];sprintf_s(m,"[Fledge] projection jitter scale %.2f",v);Log(m);
}
// No-AA mode: while it is on, engine TAA/SMAA (if the engine has them on) is switched off through the exported
// setRendererAntiAliasingMode (the call the game's settings make) and restored afterwards, and the projection jitter
// is zeroed (jitter cave scale 0). Engine flags are read from the getters the renderer debug UI uses (validated bytes):
// 0x54A171C TAA allowed, 0x54A171D TAA enabled, 0x54A171E SMAA.
void ApplyRenderer(unsigned long long now){
 static unsigned long long last=0;if(now-last<250||!coreBase)return;last=now;
 static int validated=0;
 if(!validated){const unsigned char gTAA[]={0x0f,0xb6,0x05,0x96,0x5b,0x08,0x03,0xc3},gAllowed[]={0x3a,0x0d,0x76,0x12,0x08,0x03},gSMAA[]={0x0f,0xb6,0x05,0x67,0x5c,0x08,0x03,0xc3},gSharp[]={0xf3,0x0f,0x10,0x05,0xdc,0x5b,0x08,0x03,0xc3};
  const bool ok=!std::memcmp(reinterpret_cast<void*>(coreBase+0x241BB80),gTAA,sizeof(gTAA))&&!std::memcmp(reinterpret_cast<void*>(coreBase+0x24204A0),gAllowed,sizeof(gAllowed))&&!std::memcmp(reinterpret_cast<void*>(coreBase+0x241BAB0),gSMAA,sizeof(gSMAA))&&!std::memcmp(reinterpret_cast<void*>(coreBase+0x241BB40),gSharp,sizeof(gSharp));
  validated=ok?1:-1;Log(ok?"[Fledge] engine AA flags validated":"[Fledge] engine AA flags unavailable: signature mismatch");}
 if(validated>0){unsigned char f[3]{};if(Snapshot(reinterpret_cast<void*>(coreBase+0x54A171C),f,3)){rp::flagTAAAllowed.store(f[0]);rp::flagTAA.store(f[1]);rp::flagSMAA.store(f[2]);}}
 using AppFn=void*(*)();using GetB=unsigned char(*)(const void*);using SetB=void(*)(void*,unsigned char);
 static AppFn app=nullptr;static GetB getAA=nullptr;static SetB setAA=nullptr;static int resolved=0;
 if(!resolved){auto mod=reinterpret_cast<HMODULE>(coreBase);
  app=reinterpret_cast<AppFn>(GetProcAddress(mod,"?getInstancePtr@?$Singleton@VApplication@Core@Fledge@@@Core@Fledge@@SAPEAVApplication@23@XZ"));
  getAA=reinterpret_cast<GetB>(GetProcAddress(mod,"?getRendererAntiAliasingMode@Application@Core@Fledge@@QEBAEXZ"));
  setAA=reinterpret_cast<SetB>(GetProcAddress(mod,"?setRendererAntiAliasingMode@Application@Core@Fledge@@QEAAXE@Z"));
  resolved=app&&getAA&&setAA?1:-1;Log(resolved>0?"[Fledge] AA mode controls resolved":"[Fledge] AA mode controls unavailable: Core exports not found");}
 if(resolved>0){void* a=app();if(a){const int aa=getAA(a);
   // savedAA holds the mode to restore once the copy path (No AA / SMAA) ends.
   static int savedAA=-1;
   int want=-1;
   if(EngineAAOff()&&(savedAA>=0||(rp::flagTAA.load()==1&&rp::flagTAAAllowed.load()==1)||rp::flagSMAA.load()==1))want=0;
   if(want==0&&aa!=0){if(savedAA<0)savedAA=aa;setAA(a,0);char m[120];sprintf_s(m,"[Fledge] engine AA mode %d -> 0 (copy path)",aa);Log(m);}
   else if(want<0&&savedAA>=0){if(aa!=savedAA){setAA(a,static_cast<unsigned char>(savedAA));char m[120];sprintf_s(m,"[Fledge] engine AA mode restored to %d",savedAA);Log(m);}savedAA=-1;}}}
 SetJitterCaveScale(EngineAAOff()?0.f:engineJitterScale.load()*jitterStrength.load()); // Native FSR2 (mode 3) keeps the same jitter correction as DLSS
}
constexpr int kAAModes=4;
const char* const kAANames[kAAModes]={"DLSS","No AA","SMAA","Native in-engine FSR2"};
inline bool JitterSliderMode(){const int m=aaMode.load();return m==0||m==3;} // DLSS / OptiScaler path and native FSR2; No AA and SMAA have no jitter
void SetAAMode(int m,const char* from){if(m<0||m>=kAAModes)return;if(aaMode.exchange(m)==m)return;char t[120];sprintf_s(t,"[Fledge] anti-aliasing: %s (%s)",kAANames[m],from);Log(t);}
void PollTriggers(unsigned long long now){
 static std::mutex pollMutex;std::unique_lock<std::mutex> pl(pollMutex,std::try_to_lock);if(!pl.owns_lock())return; // dispatch and present threads both call this
 ApplyRenderer(now);
}
VkPhysicalDeviceMemoryProperties allocMemoryProps{};

PFN_vkCreateBuffer allocCreateBuffer{}; PFN_vkDestroyBuffer allocDestroyBuffer{};
PFN_vkGetBufferMemoryRequirements allocGetRequirements{}; PFN_vkAllocateMemory allocAllocateMemory{};
PFN_vkFreeMemory allocFreeMemory{}; PFN_vkBindBufferMemory allocBindBufferMemory{}; PFN_vkMapMemory allocMapMemory{};

void InitAlloc(VkPhysicalDevice physical,VkDevice device,PFN_vkGetDeviceProcAddr getProc) {
#define GET_ALLOC(var,fn) var=reinterpret_cast<PFN_##fn>(getProc(device,#fn))
 GET_ALLOC(allocCreateBuffer,vkCreateBuffer); GET_ALLOC(allocDestroyBuffer,vkDestroyBuffer);
 GET_ALLOC(allocGetRequirements,vkGetBufferMemoryRequirements); GET_ALLOC(allocAllocateMemory,vkAllocateMemory);
 GET_ALLOC(allocFreeMemory,vkFreeMemory); GET_ALLOC(allocBindBufferMemory,vkBindBufferMemory); GET_ALLOC(allocMapMemory,vkMapMemory);
#undef GET_ALLOC
 auto vk=GetModuleHandleW(L"vulkan-1.dll");auto mp=vk?reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(GetProcAddress(vk,"vkGetPhysicalDeviceMemoryProperties")):nullptr;
 if(mp)mp(physical,&allocMemoryProps);
}
bool HpAllocatePool(VkDevice d){
 if(!allocCreateBuffer||!allocGetRequirements||!allocAllocateMemory||!allocBindBufferMemory||!allocMemoryProps.memoryTypeCount)return false;
 VkBufferCreateInfo bi{};bi.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;bi.size=hp::kPoolSize;bi.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
 if(allocCreateBuffer(d,&bi,nullptr,&hp::pool)!=VK_SUCCESS){hp::pool=VK_NULL_HANDLE;return false;}
 VkMemoryRequirements req{};allocGetRequirements(d,hp::pool,&req);uint32_t type=~0u;
 for(unsigned pass=0;pass<2&&type==~0u;++pass)for(uint32_t i=0;i<allocMemoryProps.memoryTypeCount;++i)if((req.memoryTypeBits&(1u<<i))&&(pass||(allocMemoryProps.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))){type=i;break;}
 VkMemoryAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;ai.allocationSize=req.size;ai.memoryTypeIndex=type;
 if(type==~0u||allocAllocateMemory(d,&ai,nullptr,&hp::poolMemory)!=VK_SUCCESS||allocBindBufferMemory(d,hp::pool,hp::poolMemory,0)!=VK_SUCCESS){if(hp::poolMemory&&allocFreeMemory)allocFreeMemory(d,hp::poolMemory,nullptr);if(allocDestroyBuffer)allocDestroyBuffer(d,hp::pool,nullptr);hp::pool=VK_NULL_HANDLE;hp::poolMemory=VK_NULL_HANDLE;return false;}
 hp::device=d;return true;
}
void ImageBarrier(VkCommandBuffer cmd,VkImage image,VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst,VkPipelineStageFlags ss,VkPipelineStageFlags ds){
 VkImageMemoryBarrier im{};im.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;im.srcAccessMask=src;im.dstAccessMask=dst;im.oldLayout=from;im.newLayout=to;im.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;im.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;im.image=image;im.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
 bridgeBarrier(cmd,ss,ds,0,0,nullptr,0,nullptr,1,&im);
}
// raw colour -> output. Same size (Native AA, 100%): exact copy (nearest). Smaller render: plain bilinear stretch.
// Returns 1 when recorded, 0 when not possible (logged once; the caller then runs its normal fallback).
int NoAABlit(const BridgeSample& b,VkCommandBuffer cmd,uint32_t w,uint32_t h,bool sample){
 const VkImage src=frame.textures[kColor].image,dst=frame.textures[kOutput].image;
 VkImageUsageFlags su=0,du=0;bool fs=false,fd=false;
 try{std::lock_guard<std::mutex> l(resourceMutex);auto a=images.find(src);if(a!=images.end()){su=a->second.usage;fs=true;}auto c=images.find(dst);if(c!=images.end()){du=c->second.usage;fd=true;}}catch(...){}
 const char* why=!noaaBlit?"vkCmdBlitImage missing":!fs||!fd?"images not tracked":!(su&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)?"colour image has no TRANSFER_SRC usage":!(du&VK_IMAGE_USAGE_TRANSFER_DST_BIT)?"output image has no TRANSFER_DST usage":!src||!dst||!b.outW||!b.outH?"no images":nullptr;
 if(why){if(noaaState.exchange(2)!=2){char m[200];sprintf_s(m,"[Fledge] no-AA unavailable: %s; DLSS stays on",why);Log(m);}return 0;}
 if(noaaState.exchange(1)!=1)Log("[Fledge] no-AA active: raw colour copied to output, no temporal AA");
 ImageBarrier(cmd,src,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
 ImageBarrier(cmd,dst,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
 VkImageBlit r{};r.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
 r.srcOffsets[1]={int32_t(w),int32_t(h),1};r.dstOffsets[1]={int32_t(b.outW),int32_t(b.outH),1};
 noaaBlit(cmd,src,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,dst,VK_IMAGE_LAYOUT_GENERAL,1,&r,(w==b.outW&&h==b.outH)?VK_FILTER_NEAREST:VK_FILTER_LINEAR);
 ImageBarrier(cmd,src,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
 ImageBarrier(cmd,dst,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
 ++noaaFrames;if(sample){char m[160];sprintf_s(m,"[Fledge] no-AA frame render=%ux%u output=%ux%u frames=%llu",w,h,b.outW,b.outH,noaaFrames.load());Log(m);}
 manualReset.store(true); // DLSS history is stale after raw frames
 return 1;
}
// sharpening after DLSS with the engine's own CAS compute shader (post_sharpen_cas.comp, captured at module
// creation). Its interface: set 0 binding 0 storage image outputTex, 1 combined sampler inputSampler,
// 10 UBO PerInstance{vec4 ouput_dims, vec4 sharpenParams(x = strength)}, 11 UBO PerView{vec4 dynamicResolutionParameters
// (xy = uv scale)}, local size 8x8. The DLSS output is copied to a private image, CAS reads it and writes the output.
namespace cas {
 PFN_vkCreateImage createImage{};PFN_vkDestroyImage destroyImage{};PFN_vkGetImageMemoryRequirements imageReq{};PFN_vkBindImageMemory bindImage{};
 PFN_vkCreateImageView createView{};PFN_vkDestroyImageView destroyView{};PFN_vkCreateSampler createSampler{};PFN_vkCreateDescriptorSetLayout createDSL{};
 PFN_vkCreatePipelineLayout createLayout{};PFN_vkCreateDescriptorPool createPool{};PFN_vkResetDescriptorPool resetPool{};PFN_vkAllocateDescriptorSets allocSets{};
 PFN_vkUpdateDescriptorSets updateSets{};PFN_vkCmdBindDescriptorSets bindSets{};PFN_vkCmdDispatch dispatch{};PFN_vkCmdCopyImage copyImage{};PFN_vkCmdBindPipeline bindPipe{};
 PFN_vkCreateShaderModule createModule{};PFN_vkDestroyShaderModule destroyModule{};PFN_vkCreateComputePipelines createCompute{};
 VkDevice dev{};VkImage temp{};VkDeviceMemory tempMem{};VkImageView tempView{};uint32_t tempW=0,tempH=0;VkSampler sampler{};VkDescriptorSetLayout dsl{};VkPipelineLayout layout{};
 VkPipeline pipe{};VkDescriptorPool pool{};VkBuffer ubo{};VkDeviceMemory uboMem{};unsigned char* uboMap=nullptr;std::unordered_map<VkImageView,VkDescriptorSet> sets;bool tempFresh=true;
 float lastStrength=-1.f;uint32_t lastW=0,lastH=0;
 void Init(VkDevice d,PFN_vkGetDeviceProcAddr gp){
#define CGET(v,f) v=reinterpret_cast<PFN_##f>(gp(d,#f))
  CGET(createImage,vkCreateImage);CGET(destroyImage,vkDestroyImage);CGET(imageReq,vkGetImageMemoryRequirements);CGET(bindImage,vkBindImageMemory);CGET(createView,vkCreateImageView);CGET(destroyView,vkDestroyImageView);
  CGET(createSampler,vkCreateSampler);CGET(createDSL,vkCreateDescriptorSetLayout);CGET(createLayout,vkCreatePipelineLayout);CGET(createPool,vkCreateDescriptorPool);CGET(resetPool,vkResetDescriptorPool);
  CGET(allocSets,vkAllocateDescriptorSets);CGET(updateSets,vkUpdateDescriptorSets);CGET(bindSets,vkCmdBindDescriptorSets);CGET(dispatch,vkCmdDispatch);CGET(copyImage,vkCmdCopyImage);CGET(bindPipe,vkCmdBindPipeline);
  CGET(createModule,vkCreateShaderModule);CGET(destroyModule,vkDestroyShaderModule);CGET(createCompute,vkCreateComputePipelines);
#undef CGET
  dev=d;
 }
 bool Fail(const char* why){state.store(2);char m[200];sprintf_s(m,"[Fledge] CAS sharpening unavailable: %s",why);Log(m);return false;}
 uint32_t MemType(uint32_t bits,VkMemoryPropertyFlags want){for(uint32_t i=0;i<allocMemoryProps.memoryTypeCount;++i)if((bits&(1u<<i))&&(allocMemoryProps.memoryTypes[i].propertyFlags&want)==want)return i;return ~0u;}
 bool Setup(){
  if(state.load()==1)return true;if(state.load()==2)return false;
  if(!createImage||!imageReq||!bindImage||!createView||!createSampler||!createDSL||!createLayout||!createPool||!allocSets||!updateSets||!bindSets||!dispatch||!copyImage||!bindPipe||!createModule||!createCompute||!allocCreateBuffer||!allocAllocateMemory||!allocMapMemory||!allocMemoryProps.memoryTypeCount||!bridgeBarrier)return Fail("Vulkan entry points missing");
  std::vector<uint32_t> code;{std::lock_guard<std::mutex> l(codeMutex);code=spirv;}if(code.empty())return Fail("engine CAS shader was not created by the game (shader audit off?)");
  VkSamplerCreateInfo si{};si.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;si.maxLod=0.f;
  if(createSampler(dev,&si,nullptr,&sampler)!=VK_SUCCESS)return Fail("sampler");
  VkDescriptorSetLayoutBinding b[4]{};b[0]={0,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};b[1]={1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  b[2]={10,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};b[3]={11,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  VkDescriptorSetLayoutCreateInfo li{};li.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;li.bindingCount=4;li.pBindings=b;if(createDSL(dev,&li,nullptr,&dsl)!=VK_SUCCESS)return Fail("descriptor set layout");
  VkPipelineLayoutCreateInfo pl{};pl.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;pl.setLayoutCount=1;pl.pSetLayouts=&dsl;if(createLayout(dev,&pl,nullptr,&layout)!=VK_SUCCESS)return Fail("pipeline layout");
  VkShaderModuleCreateInfo mi{};mi.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;mi.codeSize=code.size()*4;mi.pCode=code.data();VkShaderModule mod{};
  if((auditCreateShader?auditCreateShader:createModule)(dev,&mi,nullptr,&mod)!=VK_SUCCESS)return Fail("shader module");
  VkComputePipelineCreateInfo ci{};ci.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=mod;ci.stage.pName="main";ci.layout=layout;ci.basePipelineIndex=-1;
  const VkResult pr=createCompute(dev,VK_NULL_HANDLE,1,&ci,nullptr,&pipe);if(destroyModule)destroyModule(dev,mod,nullptr);if(pr!=VK_SUCCESS)return Fail("compute pipeline");
  VkDescriptorPoolSize ps[3]={{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,32},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,32},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,64}};
  VkDescriptorPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;pi.maxSets=32;pi.poolSizeCount=3;pi.pPoolSizes=ps;if(createPool(dev,&pi,nullptr,&pool)!=VK_SUCCESS)return Fail("descriptor pool");
  VkBufferCreateInfo bi{};bi.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;bi.size=512;bi.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;if(allocCreateBuffer(dev,&bi,nullptr,&ubo)!=VK_SUCCESS)return Fail("uniform buffer");
  VkMemoryRequirements rq{};allocGetRequirements(dev,ubo,&rq);const uint32_t t=MemType(rq.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;ai.allocationSize=rq.size;ai.memoryTypeIndex=t;void* map=nullptr;
  if(t==~0u||allocAllocateMemory(dev,&ai,nullptr,&uboMem)!=VK_SUCCESS||allocBindBufferMemory(dev,ubo,uboMem,0)!=VK_SUCCESS||allocMapMemory(dev,uboMem,0,VK_WHOLE_SIZE,0,&map)!=VK_SUCCESS||!map)return Fail("uniform memory");
  uboMap=static_cast<unsigned char*>(map);std::memset(uboMap,0,512);
  state.store(1);Log("[Fledge] CAS sharpening ready (engine shader, runs after DLSS)");return true;
 }
 bool EnsureTemp(uint32_t w,uint32_t h){
  if(temp&&tempW==w&&tempH==h)return true;
  if(temp){if(bridgeWaitIdle)bridgeWaitIdle(dev);if(resetPool)resetPool(dev,pool,0);sets.clear();if(destroyView)destroyView(dev,tempView,nullptr);if(destroyImage)destroyImage(dev,temp,nullptr);if(allocFreeMemory)allocFreeMemory(dev,tempMem,nullptr);temp=VK_NULL_HANDLE;tempView=VK_NULL_HANDLE;tempMem=VK_NULL_HANDLE;}
  VkImageCreateInfo ii{};ii.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;ii.imageType=VK_IMAGE_TYPE_2D;ii.format=VK_FORMAT_B10G11R11_UFLOAT_PACK32;ii.extent={w,h,1};ii.mipLevels=1;ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.tiling=VK_IMAGE_TILING_OPTIMAL;
  ii.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;ii.sharingMode=VK_SHARING_MODE_EXCLUSIVE;ii.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
  if(createImage(dev,&ii,nullptr,&temp)!=VK_SUCCESS){temp=VK_NULL_HANDLE;return Fail("temporary image");}
  VkMemoryRequirements rq{};imageReq(dev,temp,&rq);const uint32_t t=MemType(rq.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);VkMemoryAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;ai.allocationSize=rq.size;ai.memoryTypeIndex=t;
  if(t==~0u||allocAllocateMemory(dev,&ai,nullptr,&tempMem)!=VK_SUCCESS||bindImage(dev,temp,tempMem,0)!=VK_SUCCESS)return Fail("temporary image memory");
  VkImageViewCreateInfo vi{};vi.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;vi.image=temp;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ii.format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
  if(createView(dev,&vi,nullptr,&tempView)!=VK_SUCCESS)return Fail("temporary view");
  tempW=w;tempH=h;tempFresh=true;return true;
 }
 VkDescriptorSet SetFor(VkImageView out){
  auto it=sets.find(out);if(it!=sets.end())return it->second;
  if(sets.size()>=30){if(bridgeWaitIdle)bridgeWaitIdle(dev);resetPool(dev,pool,0);sets.clear();}
  VkDescriptorSetAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&dsl;VkDescriptorSet set{};
  if(allocSets(dev,&ai,&set)!=VK_SUCCESS)return VK_NULL_HANDLE;
  VkDescriptorImageInfo oi{VK_NULL_HANDLE,out,VK_IMAGE_LAYOUT_GENERAL},ti{sampler,tempView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};VkDescriptorBufferInfo b0{ubo,0,32},b1{ubo,256,16};
  VkWriteDescriptorSet wr[4]{};for(auto& x:wr){x.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;x.dstSet=set;x.descriptorCount=1;}
  wr[0].dstBinding=0;wr[0].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;wr[0].pImageInfo=&oi;wr[1].dstBinding=1;wr[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;wr[1].pImageInfo=&ti;
  wr[2].dstBinding=10;wr[2].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;wr[2].pBufferInfo=&b0;wr[3].dstBinding=11;wr[3].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;wr[3].pBufferInfo=&b1;
  updateSets(dev,4,wr,0,nullptr);sets[out]=set;return set;
 }
 // Records copy + CAS after DLSS wrote the output (GENERAL, writes made visible by the caller's barrier).
 void Record(VkCommandBuffer cmd,VkImage outImage,VkImageView outView,uint32_t w,uint32_t h){
  const float s=strength.load();if(!(s>0.f)||!outImage||!outView||!w||!h)return;
  VkImageUsageFlags u=0;bool found=false;try{std::lock_guard<std::mutex> l(resourceMutex);auto it=images.find(outImage);if(it!=images.end()){u=it->second.usage;found=true;}}catch(...){}
  if(!found||!(u&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)||!(u&VK_IMAGE_USAGE_STORAGE_BIT)){if(state.load()!=2)Fail("output image lacks TRANSFER_SRC or STORAGE usage");return;}
  if(!Setup()||!EnsureTemp(w,h))return;const VkDescriptorSet set=SetFor(outView);if(!set)return;
  if(s!=lastStrength||w!=lastW||h!=lastH){float pi[8]={float(w),float(h),1.f/w,1.f/h,s,0.f,0.f,0.f},pv[4]={1.f,1.f,1.f,1.f};std::memcpy(uboMap,pi,32);std::memcpy(uboMap+256,pv,16);lastStrength=s;lastW=w;lastH=h;}
  VkImageMemoryBarrier ib[2]{};for(auto& x:ib){x.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;x.srcQueueFamilyIndex=x.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;x.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};}
  ib[0].image=outImage;ib[0].oldLayout=ib[0].newLayout=VK_IMAGE_LAYOUT_GENERAL;ib[0].srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;ib[0].dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
  ib[1].image=temp;ib[1].oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;ib[1].newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib[1].srcAccessMask=0;ib[1].dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
  bridgeBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,ib);
  VkImageCopy rg{};rg.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};rg.dstSubresource=rg.srcSubresource;rg.extent={w,h,1};
  copyImage(cmd,outImage,VK_IMAGE_LAYOUT_GENERAL,temp,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&rg);
  ib[0].srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;ib[0].dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
  ib[1].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib[1].newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;ib[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib[1].dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
  bridgeBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,2,ib);
  bindPipe(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);bindSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);dispatch(cmd,(w+7)/8,(h+7)/8,1);
  ib[0].srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;ib[0].dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  bridgeBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,ib);
  if(++frames==1){char m[120];sprintf_s(m,"[Fledge] CAS sharpening running: strength %.2f at %ux%u",s,w,h);Log(m);}
 }
}
// ---------------- own SMAA 1x (aaMode 2) ----------------
// The engine's SMAA passes never draw in this build (seen in logs), so the bridge runs SMAA itself: the raw colour is
// blitted to a private RGBA16F image at output size, three compute passes (luma edges, blend weights, neighbourhood
// blend; reference shaders of Jimenez et al., see SmaaData.h) write a private result, which is blitted to the output.
// All private images stay in GENERAL layout. Any failure falls back to the plain copy of No AA.
namespace smaa {
 std::atomic<int> state{0};      // 0 not tried, 1 ready, 2 failed
 std::atomic<int> viewMode{0};   // 0 result, 1 edges, 2 weights (debug)
 struct Img{VkImage image{};VkDeviceMemory mem{};VkImageView view{};};
 PFN_vkCmdCopyBufferToImage copyBufToImage{};PFN_vkDestroyShaderModule destroyMod{};
 VkSampler sLinear{},sPoint{};VkDescriptorSetLayout dsl{};VkPipelineLayout layout{};VkPipeline pipes[3]{};VkDescriptorPool pool{};VkDescriptorSet set{};
 Img src,edges,weights,dst,area,search;uint32_t curW=0,curH=0;bool imagesFresh=true,lookupUploaded=false;
 VkBuffer stage{};VkDeviceMemory stageMem{};unsigned long long frames=0;
 void Init(VkDevice d,PFN_vkGetDeviceProcAddr gp){copyBufToImage=reinterpret_cast<PFN_vkCmdCopyBufferToImage>(gp(d,"vkCmdCopyBufferToImage"));destroyMod=reinterpret_cast<PFN_vkDestroyShaderModule>(gp(d,"vkDestroyShaderModule"));}
 bool Fail(const char* why){state.store(2);char m[200];sprintf_s(m,"[Fledge] SMAA unavailable: %s; falling back to No AA copy",why);Log(m);return false;}
 bool MakeImage(Img& im,VkFormat fmt,uint32_t w,uint32_t h,VkImageUsageFlags usage){
  VkImageCreateInfo ii{};ii.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;ii.imageType=VK_IMAGE_TYPE_2D;ii.format=fmt;ii.extent={w,h,1};ii.mipLevels=1;ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;
  ii.tiling=VK_IMAGE_TILING_OPTIMAL;ii.usage=usage;ii.sharingMode=VK_SHARING_MODE_EXCLUSIVE;ii.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
  if(cas::createImage(cas::dev,&ii,nullptr,&im.image)!=VK_SUCCESS){im.image=VK_NULL_HANDLE;return false;}
  VkMemoryRequirements rq{};cas::imageReq(cas::dev,im.image,&rq);const uint32_t t=cas::MemType(rq.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkMemoryAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;ai.allocationSize=rq.size;ai.memoryTypeIndex=t;
  if(t==~0u||allocAllocateMemory(cas::dev,&ai,nullptr,&im.mem)!=VK_SUCCESS){im.mem=VK_NULL_HANDLE;return false;}
  if(cas::bindImage(cas::dev,im.image,im.mem,0)!=VK_SUCCESS)return false;
  VkImageViewCreateInfo vi{};vi.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;vi.image=im.image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=fmt;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
  return cas::createView(cas::dev,&vi,nullptr,&im.view)==VK_SUCCESS;
 }
 void FreeImg(Img& im){if(im.view&&cas::destroyView)cas::destroyView(cas::dev,im.view,nullptr);if(im.image&&cas::destroyImage)cas::destroyImage(cas::dev,im.image,nullptr);if(im.mem&&allocFreeMemory)allocFreeMemory(cas::dev,im.mem,nullptr);im=Img{};}
 void FreeSized(){FreeImg(src);FreeImg(edges);FreeImg(weights);FreeImg(dst);curW=curH=0;}
 bool Setup(){
  if(state.load()==1)return true;if(state.load()==2)return false;
  if(!cas::dev||!cas::createImage||!cas::imageReq||!cas::bindImage||!cas::createView||!cas::createSampler||!cas::createDSL||!cas::createLayout||!cas::createPool||!cas::allocSets||!cas::updateSets||!cas::bindSets||!cas::dispatch||!cas::bindPipe||!cas::createModule||!cas::createCompute||!copyBufToImage||!noaaBlit||!bridgeBarrier||!allocCreateBuffer||!allocAllocateMemory||!allocBindBufferMemory||!allocMapMemory||!allocGetRequirements)return Fail("entry points missing");
  VkSamplerCreateInfo si{};si.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;si.maxLod=0.f;
  si.magFilter=si.minFilter=VK_FILTER_LINEAR;if(cas::createSampler(cas::dev,&si,nullptr,&sLinear)!=VK_SUCCESS)return Fail("linear sampler");
  si.magFilter=si.minFilter=VK_FILTER_NEAREST;if(cas::createSampler(cas::dev,&si,nullptr,&sPoint)!=VK_SUCCESS)return Fail("point sampler");
  VkDescriptorSetLayoutBinding b[10]{};b[0]={0,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&sLinear};b[1]={1,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&sPoint};
  for(uint32_t i=2;i<=6;++i)b[i]={i,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  for(uint32_t i=7;i<=9;++i)b[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  VkDescriptorSetLayoutCreateInfo li{};li.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;li.bindingCount=10;li.pBindings=b;if(cas::createDSL(cas::dev,&li,nullptr,&dsl)!=VK_SUCCESS)return Fail("descriptor set layout");
  VkPipelineLayoutCreateInfo pl{};pl.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;pl.setLayoutCount=1;pl.pSetLayouts=&dsl;if(cas::createLayout(cas::dev,&pl,nullptr,&layout)!=VK_SUCCESS)return Fail("pipeline layout");
  const uint32_t* code[3]={smaadata::kPass0,smaadata::kPass1,smaadata::kPass2};const size_t sizes[3]={sizeof(smaadata::kPass0),sizeof(smaadata::kPass1),sizeof(smaadata::kPass2)};
  for(int i=0;i<3;++i){
   VkShaderModuleCreateInfo mi{};mi.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;mi.codeSize=sizes[i];mi.pCode=code[i];VkShaderModule mod{};
   if((auditCreateShader?auditCreateShader:cas::createModule)(cas::dev,&mi,nullptr,&mod)!=VK_SUCCESS)return Fail("shader module");
   VkComputePipelineCreateInfo ci{};ci.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=mod;ci.stage.pName="main";ci.layout=layout;
   const VkResult pr=cas::createCompute(cas::dev,VK_NULL_HANDLE,1,&ci,nullptr,&pipes[i]);if(destroyMod)destroyMod(cas::dev,mod,nullptr);if(pr!=VK_SUCCESS)return Fail("compute pipeline");}
  VkDescriptorPoolSize ps[3]={{VK_DESCRIPTOR_TYPE_SAMPLER,2},{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,5},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,3}};
  VkDescriptorPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;pi.maxSets=1;pi.poolSizeCount=3;pi.pPoolSizes=ps;if(cas::createPool(cas::dev,&pi,nullptr,&pool)!=VK_SUCCESS)return Fail("descriptor pool");
  VkDescriptorSetAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&dsl;if(cas::allocSets(cas::dev,&ai,&set)!=VK_SUCCESS)return Fail("descriptor set");
  if(!MakeImage(area,VK_FORMAT_R8G8_UNORM,smaadata::kAreaW,smaadata::kAreaH,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT))return Fail("area texture");
  if(!MakeImage(search,VK_FORMAT_R8_UNORM,smaadata::kSearchW,smaadata::kSearchH,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT))return Fail("search texture");
  VkBufferCreateInfo bi{};bi.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;bi.size=sizeof(smaadata::kArea)+sizeof(smaadata::kSearch);bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
  if(allocCreateBuffer(cas::dev,&bi,nullptr,&stage)!=VK_SUCCESS)return Fail("staging buffer");
  VkMemoryRequirements rq{};allocGetRequirements(cas::dev,stage,&rq);const uint32_t t=cas::MemType(rq.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo ma{};ma.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;ma.allocationSize=rq.size;ma.memoryTypeIndex=t;void* map=nullptr;
  if(t==~0u||allocAllocateMemory(cas::dev,&ma,nullptr,&stageMem)!=VK_SUCCESS||allocBindBufferMemory(cas::dev,stage,stageMem,0)!=VK_SUCCESS||allocMapMemory(cas::dev,stageMem,0,VK_WHOLE_SIZE,0,&map)!=VK_SUCCESS||!map)return Fail("staging memory");
  std::memcpy(map,smaadata::kArea,sizeof(smaadata::kArea));std::memcpy(static_cast<unsigned char*>(map)+sizeof(smaadata::kArea),smaadata::kSearch,sizeof(smaadata::kSearch));
  state.store(1);Log("[Fledge] SMAA ready (own compute passes)");return true;
 }
 bool EnsureImages(uint32_t w,uint32_t h){
  if(curW==w&&curH==h&&src.image)return true;
  if(src.image){if(bridgeWaitIdle)bridgeWaitIdle(cas::dev);FreeSized();}
  const VkImageUsageFlags io=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if(!MakeImage(src,VK_FORMAT_R16G16B16A16_SFLOAT,w,h,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT)||!MakeImage(edges,VK_FORMAT_R8G8B8A8_UNORM,w,h,io)||!MakeImage(weights,VK_FORMAT_R8G8B8A8_UNORM,w,h,io)||!MakeImage(dst,VK_FORMAT_R16G16B16A16_SFLOAT,w,h,VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT)){FreeSized();return Fail("working images");}
  VkDescriptorImageInfo ii[8]{};ii[0]={VK_NULL_HANDLE,src.view,VK_IMAGE_LAYOUT_GENERAL};ii[1]={VK_NULL_HANDLE,edges.view,VK_IMAGE_LAYOUT_GENERAL};ii[2]={VK_NULL_HANDLE,area.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  ii[3]={VK_NULL_HANDLE,search.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};ii[4]={VK_NULL_HANDLE,weights.view,VK_IMAGE_LAYOUT_GENERAL};
  ii[5]={VK_NULL_HANDLE,edges.view,VK_IMAGE_LAYOUT_GENERAL};ii[6]={VK_NULL_HANDLE,weights.view,VK_IMAGE_LAYOUT_GENERAL};ii[7]={VK_NULL_HANDLE,dst.view,VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet wr[8]{};for(int i=0;i<8;++i){wr[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;wr[i].dstSet=set;wr[i].dstBinding=2+i;wr[i].descriptorCount=1;wr[i].descriptorType=i<5?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;wr[i].pImageInfo=&ii[i];}
  cas::updateSets(cas::dev,8,wr,0,nullptr);curW=w;curH=h;imagesFresh=true;
  char m[120];sprintf_s(m,"[Fledge] SMAA working images %ux%u",w,h);Log(m);return true;
 }
 void MemBar(VkCommandBuffer cmd,VkPipelineStageFlags from,VkPipelineStageFlags to){
  VkMemoryBarrier mb{};mb.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER;mb.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  bridgeBarrier(cmd,from,to,0,1,&mb,0,nullptr,0,nullptr);
 }
 // Returns true when the SMAA frame was recorded into cmd (output written), false to fall back to the plain copy.
 bool Record(const BridgeSample& b,VkCommandBuffer cmd,uint32_t w,uint32_t h,bool sample){
  const VkImage colour=frame.textures[kColor].image,out=frame.textures[kOutput].image;const uint32_t ow=b.outW,oh=b.outH;
  VkImageUsageFlags su=0,du=0;bool fs=false,fd=false;
  try{std::lock_guard<std::mutex> l(resourceMutex);auto a=images.find(colour);if(a!=images.end()){su=a->second.usage;fs=true;}auto c=images.find(out);if(c!=images.end()){du=c->second.usage;fd=true;}}catch(...){}
  if(!colour||!out||!ow||!oh||!fs||!fd||!(su&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)||!(du&VK_IMAGE_USAGE_TRANSFER_DST_BIT)){if(state.load()!=2)Fail("colour/output image usage or tracking");return false;}
  if(!Setup()||!EnsureImages(ow,oh))return false;
  const VkPipelineStageFlags ALL=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,CS=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,TR=VK_PIPELINE_STAGE_TRANSFER_BIT;
  if(imagesFresh){const VkAccessFlags rw=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
   for(VkImage im:{src.image,edges.image,weights.image,dst.image})ImageBarrier(cmd,im,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,0,rw,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,ALL);imagesFresh=false;}
  if(!lookupUploaded){
   ImageBarrier(cmd,area.image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,TR);
   ImageBarrier(cmd,search.image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,TR);
   VkBufferImageCopy ra{};ra.bufferOffset=0;ra.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};ra.imageExtent={smaadata::kAreaW,smaadata::kAreaH,1};
   VkBufferImageCopy rs{};rs.bufferOffset=sizeof(smaadata::kArea);rs.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};rs.imageExtent={smaadata::kSearchW,smaadata::kSearchH,1};
   copyBufToImage(cmd,stage,area.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&ra);copyBufToImage(cmd,stage,search.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&rs);
   ImageBarrier(cmd,area.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,TR,CS);
   ImageBarrier(cmd,search.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,TR,CS);
   lookupUploaded=true;}
  // 1. raw colour -> src (same size: exact; smaller render: bilinear stretch first)
  ImageBarrier(cmd,colour,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,ALL,TR);
  MemBar(cmd,ALL,TR);
  VkImageBlit r{};r.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r.srcOffsets[1]={int32_t(w),int32_t(h),1};r.dstOffsets[1]={int32_t(ow),int32_t(oh),1};
  noaaBlit(cmd,colour,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,src.image,VK_IMAGE_LAYOUT_GENERAL,1,&r,(w==ow&&h==oh)?VK_FILTER_NEAREST:VK_FILTER_LINEAR);
  ImageBarrier(cmd,colour,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_MEMORY_READ_BIT,TR,ALL);
  MemBar(cmd,TR,CS);
  // 2-4. edges, weights, blend
  const uint32_t gx=(ow+7)/8,gy=(oh+7)/8;
  cas::bindSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
  for(int i=0;i<3;++i){cas::bindPipe(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipes[i]);cas::dispatch(cmd,gx,gy,1);MemBar(cmd,CS,i<2?CS:TR);}
  // 5. result (or a debug image) -> output
  const int vm=viewMode.load();const VkImage result=vm==1?edges.image:vm==2?weights.image:dst.image;
  ImageBarrier(cmd,out,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,ALL,TR);
  VkImageBlit r2{};r2.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r2.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};r2.srcOffsets[1]={int32_t(ow),int32_t(oh),1};r2.dstOffsets[1]={int32_t(ow),int32_t(oh),1};
  noaaBlit(cmd,result,VK_IMAGE_LAYOUT_GENERAL,out,VK_IMAGE_LAYOUT_GENERAL,1,&r2,VK_FILTER_NEAREST);
  ImageBarrier(cmd,out,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_GENERAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,TR,ALL);
  ++frames;if(frames==1||sample){char m[160];sprintf_s(m,"[Fledge] SMAA frame render=%ux%u output=%ux%u view=%d frames=%llu",w,h,ow,oh,vm,frames);Log(m);}
  manualReset.store(true); // DLSS history is stale after SMAA frames
  return true;
 }
}

// the fsr4vk FSR 4 provider only accepts colour / depth / motion images whose size equals the render size,
// but the engine renders into the top-left part of larger images. One compute pass copies that region into private
// render-size images (RGBA16F colour, R32F depth, RG16F motion) and the layer is handed those instead.
namespace crop {
 std::atomic<int> state{0}; // 0 not tried, 1 ready, 2 failed
 VkDescriptorSetLayout dsl{};VkPipelineLayout layout{};VkPipeline pipe{};VkDescriptorPool pool{};VkDescriptorSet sets[8]{};unsigned ring=0;
 smaa::Img col,dep,mv;uint32_t curW=0,curH=0;NVSDK_NGX_Resource_VK res[3]{};unsigned long long frames=0;
 bool Fail(const char* why){state.store(2);char m[200];sprintf_s(m,"[Fledge] render-size input copy unavailable: %s; the layer gets the engine images",why);Log(m);return false;}
 bool Setup(){
  if(state.load()==1)return true;if(state.load()==2)return false;
  if(!cas::dev||!cas::createImage||!cas::imageReq||!cas::bindImage||!cas::createView||!cas::createDSL||!cas::createLayout||!cas::createPool||!cas::allocSets||!cas::updateSets||!cas::bindSets||!cas::dispatch||!cas::bindPipe||!cas::createCompute||!cas::createModule)return Fail("compute entry points");
  VkDescriptorSetLayoutBinding b[6]{};for(uint32_t i=0;i<6;++i)b[i]={i,i<3?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
  VkDescriptorSetLayoutCreateInfo li{};li.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;li.bindingCount=6;li.pBindings=b;if(cas::createDSL(cas::dev,&li,nullptr,&dsl)!=VK_SUCCESS)return Fail("descriptor set layout");
  VkPipelineLayoutCreateInfo pl{};pl.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;pl.setLayoutCount=1;pl.pSetLayouts=&dsl;if(cas::createLayout(cas::dev,&pl,nullptr,&layout)!=VK_SUCCESS)return Fail("pipeline layout");
  VkShaderModuleCreateInfo mi{};mi.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;mi.codeSize=sizeof(cropdata::kCrop);mi.pCode=cropdata::kCrop;VkShaderModule mod{};
  if((auditCreateShader?auditCreateShader:cas::createModule)(cas::dev,&mi,nullptr,&mod)!=VK_SUCCESS)return Fail("shader module");
  VkComputePipelineCreateInfo ci{};ci.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=mod;ci.stage.pName="main";ci.layout=layout;
  const VkResult pr=cas::createCompute(cas::dev,VK_NULL_HANDLE,1,&ci,nullptr,&pipe);if(smaa::destroyMod)smaa::destroyMod(cas::dev,mod,nullptr);if(pr!=VK_SUCCESS)return Fail("compute pipeline");
  VkDescriptorPoolSize ps[2]={{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,24},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,24}};
  VkDescriptorPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;pi.maxSets=8;pi.poolSizeCount=2;pi.pPoolSizes=ps;if(cas::createPool(cas::dev,&pi,nullptr,&pool)!=VK_SUCCESS)return Fail("descriptor pool");
  VkDescriptorSetLayout ls[8];for(auto& l:ls)l=dsl;
  VkDescriptorSetAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;ai.descriptorPool=pool;ai.descriptorSetCount=8;ai.pSetLayouts=ls;if(cas::allocSets(cas::dev,&ai,sets)!=VK_SUCCESS)return Fail("descriptor sets");
  state.store(1);Log("[Fledge] render-size input copy ready (own compute pass)");return true;
 }
 bool Ensure(uint32_t w,uint32_t h){
  if(curW==w&&curH==h&&col.image)return true;
  if(col.image){if(bridgeWaitIdle)bridgeWaitIdle(cas::dev);smaa::FreeImg(col);smaa::FreeImg(dep);smaa::FreeImg(mv);curW=curH=0;}
  const VkImageUsageFlags io=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
  if(!smaa::MakeImage(col,VK_FORMAT_R16G16B16A16_SFLOAT,w,h,io)||!smaa::MakeImage(dep,VK_FORMAT_R32_SFLOAT,w,h,io)||!smaa::MakeImage(mv,VK_FORMAT_R16G16_SFLOAT,w,h,io)){smaa::FreeImg(col);smaa::FreeImg(dep);smaa::FreeImg(mv);return Fail("scratch images");}
  const VkImageSubresourceRange rg{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
  res[0]=NVSDK_NGX_Create_ImageView_Resource_VK(col.view,col.image,rg,VK_FORMAT_R16G16B16A16_SFLOAT,w,h,false);
  res[1]=NVSDK_NGX_Create_ImageView_Resource_VK(dep.view,dep.image,rg,VK_FORMAT_R32_SFLOAT,w,h,false);
  res[2]=NVSDK_NGX_Create_ImageView_Resource_VK(mv.view,mv.image,rg,VK_FORMAT_R16G16_SFLOAT,w,h,false);
  curW=w;curH=h;char m[120];sprintf_s(m,"[Fledge] render-size input images %ux%u",w,h);Log(m);return true;
 }
 VkImageLayout InLayout(unsigned i,VkCommandBuffer cmd){return frame.before[i].count&&frame.before[i].command==cmd&&frame.before[i].newLayout!=VK_IMAGE_LAYOUT_UNDEFINED?frame.before[i].newLayout:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;}
 // true: res[0..2] hold the render-size inputs for this frame (recorded into cmd)
 bool Record(const BridgeSample& b,VkCommandBuffer cmd,uint32_t w,uint32_t h,bool sample){
  if(!Setup()||!Ensure(w,h))return false;
  const VkPipelineStageFlags ALL=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,CS=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  VkDescriptorSet set=sets[ring++%8];
  const VkImageView inViews[3]={b.ngxResources[kColor].Resource.ImageViewInfo.ImageView,b.ngxResources[kDepth].Resource.ImageViewInfo.ImageView,b.ngxResources[kMotion].Resource.ImageViewInfo.ImageView};
  const unsigned inIdx[3]={kColor,kDepth,kMotion};
  VkDescriptorImageInfo ii[6]{};for(int i=0;i<3;++i)ii[i]={VK_NULL_HANDLE,inViews[i],InLayout(inIdx[i],cmd)};
  ii[3]={VK_NULL_HANDLE,col.view,VK_IMAGE_LAYOUT_GENERAL};ii[4]={VK_NULL_HANDLE,dep.view,VK_IMAGE_LAYOUT_GENERAL};ii[5]={VK_NULL_HANDLE,mv.view,VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet wr[6]{};for(int i=0;i<6;++i){wr[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;wr[i].dstSet=set;wr[i].dstBinding=i;wr[i].descriptorCount=1;wr[i].descriptorType=i<3?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;wr[i].pImageInfo=&ii[i];}
  cas::updateSets(cas::dev,6,wr,0,nullptr);
  const VkAccessFlags rw=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
  for(VkImage im:{col.image,dep.image,mv.image})ImageBarrier(cmd,im,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,0,rw,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,CS);
  smaa::MemBar(cmd,ALL,CS);
  cas::bindPipe(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);cas::bindSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
  cas::dispatch(cmd,(w+7)/8,(h+7)/8,1);
  for(VkImage im:{col.image,dep.image,mv.image})ImageBarrier(cmd,im,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,CS,ALL);
  ++frames;if(frames==1||sample){char m[200];sprintf_s(m,"[Fledge] render-size input copy: %ux%u -> %ux%u frames=%llu",b.ngxResources[kColor].Resource.ImageViewInfo.Width,b.ngxResources[kColor].Resource.ImageViewInfo.Height,w,h,frames);Log(m);}
  return true;
 }
}
// Return 0 for no commands recorded (native fallback), 1 for success, -1 for failure after SDK command recording begins.
int EvaluateBridge(BridgeSample& b,const unsigned char* bytes,bool sample,unsigned long long serial) {
 std::lock_guard<std::mutex> guard(dlssMutex);
 if(aaMode.load()==3){lastFeature=nullptr;return 0;} // native FSR2 mode, the engine dispatch runs
 const auto w=ReadField<uint32_t>(bytes,0x520),h=ReadField<uint32_t>(bytes,0x524);
 const auto cmd=reinterpret_cast<VkCommandBuffer>(ReadField<uint64_t>(bytes,0));
 if((dlssFailed&&!CopyPath()) || !b.ready || (!ngxReady.load() && ngxPath.load()==0 && !CopyPath()) || !bridgeBarrier || !bridgeWaitIdle ||
    frame.textures[kColor].format!=VK_FORMAT_B10G11R11_UFLOAT_PACK32 || frame.textures[kOutput].format!=VK_FORMAT_B10G11R11_UFLOAT_PACK32 ||
    frame.textures[kDepth].format!=VK_FORMAT_D32_SFLOAT || (frame.textures[kMotion].format!=VK_FORMAT_R16G16_SNORM&&frame.textures[kMotion].format!=VK_FORMAT_R16G16_SFLOAT) ||
    !w || !h || w>b.outW || h>b.outH || b.context.flags!=0x9) {
  lastFeature=nullptr;
  if(sample) Log("[Fledge] dlss bypass: precondition not met or SDK failure latched");
  return 0;
 }
 // The native trace showed read-only inputs and GENERAL output.
 if(!frame.before[kOutput].count || frame.before[kOutput].command!=cmd || frame.before[kOutput].newLayout!=VK_IMAGE_LAYOUT_GENERAL) {
  lastFeature=nullptr;
  if(sample) Log("[Fledge] dlss bypass: output layout not observed");return 0;
 }
 if(aaMode.load()==2&&smaa::Record(b,cmd,w,h,sample))return 1;
 if(CopyPath()){const int nr=NoAABlit(b,cmd,w,h,sample);if(nr)return nr;}
 const bool useLayer=ngxPath.load()==1;
 auto alloc=NVNGXProxy::VULKAN_AllocateParameters(); auto create=NVNGXProxy::VULKAN_CreateFeature();
 auto evaluate=NVNGXProxy::VULKAN_EvaluateFeature(); auto release=NVNGXProxy::VULKAN_ReleaseFeature();
 auto destroy=NVNGXProxy::VULKAN_DestroyParameters();
 if(useLayer){
  alloc=reinterpret_cast<decltype(alloc)>(&NVSDK_NGX_VULKAN_AllocateParameters);create=reinterpret_cast<decltype(create)>(&NVSDK_NGX_VULKAN_CreateFeature);
  evaluate=reinterpret_cast<decltype(evaluate)>(&NVSDK_NGX_VULKAN_EvaluateFeature);release=reinterpret_cast<decltype(release)>(&NVSDK_NGX_VULKAN_ReleaseFeature);
  destroy=reinterpret_cast<decltype(destroy)>(&NVSDK_NGX_VULKAN_DestroyParameters);
 }
 if(!alloc || !create || !evaluate || !release || !destroy) {lastFeature=nullptr;return 0;}
 char msg[384];
 const int requestedModel=modelHint.load();
 CachedFeature* f=nullptr; CachedFeature* freeSlot=nullptr;
 const bool wantGameExposure=ngxGameExposure.load() && b.valid[kExposure];
 for(auto& item:features) {
  if(!item.occupied) {if(!freeSlot) freeSlot=&item;continue;}
  if(item.handle && item.layer==useLayer && item.model==requestedModel && item.gameExposure==wantGameExposure && item.device==b.device.device && item.outW==b.outW && item.outH==b.outH && w>=item.minW && w<=item.maxW && h>=item.minH && h<=item.maxH && ((w==b.outW && h==b.outH)==(item.w==item.outW && item.h==item.outH))) {f=&item;break;}
 }
 if(lastFeature && lastFeature->handle && lastFeature->layer==useLayer && lastFeature->model==requestedModel && lastFeature->gameExposure==wantGameExposure && lastFeature->device==b.device.device && lastFeature->outW==b.outW && lastFeature->outH==b.outH && w>=lastFeature->minW && w<=lastFeature->maxW && h>=lastFeature->minH && h<=lastFeature->maxH && ((w==b.outW && h==b.outH)==(lastFeature->w==lastFeature->outW && lastFeature->h==lastFeature->outH))) f=lastFeature;
 // OptiScaler's own in-place backend switch (ChangeFeature across 3 evaluates, creating the new upscaler
 // inside our recording command buffer) hung the game with a DLSS preset change. We never let it run: when its menu
 // requests a switch we drain the GPU, release the layer feature and create a fresh one through the normal create path
 // below, which is the same path that works when switching to the layer.
 if(f&&useLayer&&LayerSwitching(f->handle)){
  auto& st=State::Instance();
  const std::string target=st.newBackend.empty()?LayerBackendTag():st.newBackend;
  ClearFailureLatch("backend change");
  sprintf_s(msg,"[Fledge] optiscaler-layer backend change requested (%s -> %s): releasing and recreating",f->backend,target.c_str());Log(msg);
  if(bridgeWaitIdle)bridgeWaitIdle(b.device.device);
  st.changeBackend[f->handle->Id]=false;st.newBackend="";
  Config::Instance()->VulkanUpscaler=target;
  NVSDK_NGX_VULKAN_ReleaseFeature(f->handle);
  if(f->params)NVSDK_NGX_VULKAN_DestroyParameters(f->params);
  *f=CachedFeature{};--usedSlots;freeSlot=f;f=nullptr;lastFeature=nullptr;manualReset.store(true);
 }
 // unlimited switching. When the cache is getting full, wait for the GPU and release features that have not been used
 // for 30 evaluations (anything recorded that long ago has been submitted and finished after the idle wait).
 if(!f && (usedSlots.load()>=8 || !freeSlot)){
  const uint64_t nowFrames=dlssFrames.load();bool any=false;
  for(auto& item:features) if(item.occupied&&&item!=lastFeature&&item.device==b.device.device&&item.lastUsed+30<nowFrames) any=true;
  if(any){
   if(bridgeWaitIdle)bridgeWaitIdle(b.device.device);
   unsigned released=0;
   for(auto& item:features){
    if(!item.occupied||&item==lastFeature||item.device!=b.device.device||item.lastUsed+30>=nowFrames)continue;
    if(item.layer){if(item.handle)NVSDK_NGX_VULKAN_ReleaseFeature(item.handle);if(item.params)NVSDK_NGX_VULKAN_DestroyParameters(item.params);}
    else{if(item.handle&&NVNGXProxy::VULKAN_ReleaseFeature())NVNGXProxy::VULKAN_ReleaseFeature()(item.handle);if(item.params&&NVNGXProxy::VULKAN_DestroyParameters())NVNGXProxy::VULKAN_DestroyParameters()(item.params);}
    item=CachedFeature{};--usedSlots;++released;
   }
   sprintf_s(msg,"[Fledge] feature cache purge: released %u unused feature(s), %u in use",released,unsigned(usedSlots.load()));Log(msg);
   freeSlot=nullptr;for(auto& item:features) if(!item.occupied){freeSlot=&item;break;}
  }
 }
 if(!f) {
  if(!freeSlot) {lastFeature=nullptr;if(sample) Log("[Fledge] dlss bypass: feature cache full; restart to clear");return 0;}
  // with OptiScaler's output scaling the feature is created at output*multiplier, so the quality mode must follow
  // render / scaled output (3840 into 5760 is Quality, not 100%); the NGX DLAA mode with a larger output made evaluate fail (BAD00005).
  double osMul=1.0;
  if(useLayer&&Config::Instance()->OutputScalingEnabled.value_or_default()){osMul=double(Config::Instance()->OutputScalingMultiplier.value_or_default());if(osMul<0.5)osMul=0.5;if(osMul>3.0)osMul=3.0;}
  const double ratio=double(w)/(double(b.outW)*osMul);
  const bool native=w==b.outW && h==b.outH;
  const bool nativeScaleMode=ratio>=0.99; // 100% render scale: NGX calls this quality mode DLAA
  if(osMul!=1.0){sprintf_s(msg,"[Fledge] output scaling x%.2f: quality mode chosen from render/scaled-output ratio %.3f",osMul,ratio);Log(msg);}
  auto quality=nativeScaleMode?NVSDK_NGX_PerfQuality_Value_DLAA:
    ratio>=0.65?NVSDK_NGX_PerfQuality_Value_MaxQuality:ratio>=0.55?NVSDK_NGX_PerfQuality_Value_Balanced:
    ratio>=0.45?NVSDK_NGX_PerfQuality_Value_MaxPerf:NVSDK_NGX_PerfQuality_Value_UltraPerformance;
  // with output scaling the driver must be asked about the scaled output, and a mode whose range contains the render size is chosen.
  const uint32_t qW=osMul!=1.0?uint32_t(std::lround(double(b.outW)*osMul)):b.outW,qH=osMul!=1.0?uint32_t(std::lround(double(b.outH)*osMul)):b.outH;
  RenderRange range=QueryRange(qW,qH,quality);
  if(!range.w || !range.contains(w,h)) {
   if((!native && !fixedApplied)||osMul!=1.0) for(auto mode:{NVSDK_NGX_PerfQuality_Value_MaxQuality,NVSDK_NGX_PerfQuality_Value_Balanced,NVSDK_NGX_PerfQuality_Value_MaxPerf,NVSDK_NGX_PerfQuality_Value_UltraPerformance}) {
    if(mode==quality) continue;
    auto candidate=QueryRange(qW,qH,mode);
    if(candidate.w && candidate.contains(w,h)) {range=candidate;quality=mode;break;}
   }
  }
  // Preserve the working exact-size path if the driver supplies no usable range.
  if(!range.w || !range.contains(w,h) || native || fixedApplied) range={w,h,w,h,w,h};
  f=freeSlot;
  auto r=alloc(&f->params);
  if(r!=NVSDK_NGX_Result_Success || !f->params) {
   if(f->params) destroy(f->params); f->params=nullptr;lastFeature=nullptr;
   if(sample) Log("[Fledge] allocate failed; native fallback");return 0;
  }
  f->occupied=true;++usedSlots;f->lastUsed=dlssFrames.load();f->layer=useLayer;{const std::string t=useLayer?LayerBackendTag():std::string();strncpy_s(f->backend,t.c_str(),_TRUNCATE);}f->model=requestedModel;f->requestedScale=CurrentScale();f->device=b.device.device;f->w=range.w;f->h=range.h;f->outW=b.outW;f->outH=b.outH;f->minW=range.minW;f->minH=range.minH;f->maxW=range.maxW;f->maxH=range.maxH;
  auto* p=f->params;
  p->Set(NVSDK_NGX_Parameter_CreationNodeMask,1u);p->Set(NVSDK_NGX_Parameter_VisibilityNodeMask,1u);
  p->Set(NVSDK_NGX_Parameter_Width,f->w);p->Set(NVSDK_NGX_Parameter_Height,f->h);
  p->Set(NVSDK_NGX_Parameter_OutWidth,b.outW);p->Set(NVSDK_NGX_Parameter_OutHeight,b.outH);
  p->Set(NVSDK_NGX_Parameter_PerfQualityValue,int(quality));
  static unsigned presetRejectedQualities=0; // bit per quality value whose create failed with a preset hint
  const bool hintPreset=requestedModel&&!(presetRejectedQualities&(1u<<(unsigned(int(quality))&31u)));
  if(hintPreset) {
   for(auto key:{NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance}) p->Set(key,unsigned(requestedModel));
  }
  f->gameExposure=wantGameExposure;
  const int createFlags=int(NVSDK_NGX_DLSS_Feature_Flags_IsHDR|NVSDK_NGX_DLSS_Feature_Flags_MVLowRes|NVSDK_NGX_DLSS_Feature_Flags_DepthInverted)|(f->gameExposure?0:int(NVSDK_NGX_DLSS_Feature_Flags_AutoExposure));
  p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,createFlags);
  sprintf_s(msg,"[Fledge] actual-create-flags=0x%X contextFlags=0x%X gameExposure=%u",unsigned(createFlags),unsigned(b.context.flags),unsigned(f->gameExposure));Log(msg);
  p->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects,0);
  sprintf_s(msg,"[Fledge] dlss-create begin slot=%u render=%ux%u output=%ux%u contextOutput=%ux%u mode=%d epoch=%u",unsigned(f-features.data()),w,h,b.outW,b.outH,b.context.outW,b.context.outH,int(quality),b.context.epoch);Log(msg);
  sprintf_s(msg,"[Fledge] feature-range create=%ux%u min=%ux%u max=%ux%u",f->w,f->h,f->minW,f->minH,f->maxW,f->maxH);Log(msg);
  r=create(cmd,NVSDK_NGX_Feature_SuperSampling,p,&f->handle);
  sprintf_s(msg,"[Fledge] dlss-create result=0x%08X handle=%p",unsigned(r),(void*)f->handle);Log(msg);
  if((r!=NVSDK_NGX_Result_Success || !f->handle) && hintPreset && !(useLayer&&LayerBackendTag()!="dlss")) {
   // some presets are not valid for some modes (preset M at DLAA failed with 0xBAD00002 and the engine then
   // crashed on the error). Retry once with the driver's default preset for this mode and remember the rejection.
   presetRejectedQualities|=1u<<(unsigned(int(quality))&31u);f->handle=nullptr;
   for(auto key:{NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance}) p->Set(key,0u);
   sprintf_s(msg,"[Fledge] DLSS create failed with preset %u in mode %d (0x%08X); retrying with the default preset for this mode",unsigned(requestedModel),int(quality),unsigned(r));Log(msg);
   r=create(cmd,NVSDK_NGX_Feature_SuperSampling,p,&f->handle);
   sprintf_s(msg,"[Fledge] DLSS create retry result=0x%08X handle=%p",unsigned(r),(void*)f->handle);Log(msg);
  }
  if(r!=NVSDK_NGX_Result_Success || !f->handle) {
   // Never hand the engine an error (it crashed): free the slot, let the native upscaler run this frame, latch after 3 failures.
   if(f->params)destroy(f->params);*f=CachedFeature{};--usedSlots;lastFeature=nullptr;
   // a layer backend that cannot be created (for example FSR 3.X on a provider that rejects the context) is
   // reverted to the last backend that worked instead of counting towards the latch.
   if(useLayer){
    const std::string tag=LayerBackendTag();
    if(tag!=lastGoodBackend){
     sprintf_s(msg,"[Fledge] OptiScaler layer backend %s could not be created (0x%08X): reverting to %s",tag.c_str(),unsigned(r),lastGoodBackend.c_str());Log(msg);
     Config::Instance()->VulkanUpscaler=lastGoodBackend;State::Instance().newBackend="";createFailures=0;return 0;
    }
   }
   ++createFailures;
   sprintf_s(msg,"[Fledge] DLSS create failed (0x%08X), native upscaler for this frame (failure %u of 3)",unsigned(r),createFailures);Log(msg);
   if(createFailures>=3){dlssFailed=true;Log("[Fledge] DLSS create failed 3 times: upscaling disabled until the path or backend is changed in the overlay (or restart)");}
   return 0;
  }
 }
 if(useLayer)lastGoodBackend=LayerBackendTag();
 createFailures=0;
 const auto now=GetTickCount64();
 const bool userReset=manualReset.exchange(false);
 const unsigned reason=(lastFeature!=f?1u:0u)|(lastEpoch!=b.context.epoch?2u:0u)|(lastSerial+1!=serial?4u:0u)|(now-lastEvalTick>500?8u:0u)|(bytes[0x538]?16u:0u)|(userReset?32u:0u);
 const bool reset=reason!=0;
 const unsigned age=reset?1u:historyAge.load()+1u;
 if(lastFeature!=f || lastEpoch!=b.context.epoch) {
  sprintf_s(msg,"[Fledge] dlss-select slot=%u epoch=%u render=%ux%u output=%ux%u reset=%u",unsigned(f-features.data()),b.context.epoch,w,h,b.outW,b.outH,unsigned(reset));Log(msg);
 }
 auto* p=f->params;
 // FSR 3.X / fsr4vk needs render-size inputs; (only when the fsr4vk provider is active) copy the render region when the engine images are larger.
 NVSDK_NGX_Resource_VK* inColor=&b.ngxResources[kColor];NVSDK_NGX_Resource_VK* inDepth=&b.ngxResources[kDepth];NVSDK_NGX_Resource_VK* inMotion=&b.ngxResources[kMotion];
 if(useLayer&&fsrIsFsr4Vk.load()&&LayerBackendTag()=="fsr31"&&(b.ngxResources[kColor].Resource.ImageViewInfo.Width>w||b.ngxResources[kColor].Resource.ImageViewInfo.Height>h)&&crop::Record(b,cmd,w,h,sample)){
  inColor=&crop::res[0];inDepth=&crop::res[1];inMotion=&crop::res[2];
 }
 p->Set(NVSDK_NGX_Parameter_Color,(void*)inColor);
 p->Set(NVSDK_NGX_Parameter_Output,(void*)&b.ngxResources[kOutput]);
 p->Set(NVSDK_NGX_Parameter_Depth,(void*)inDepth);
 p->Set(NVSDK_NGX_Parameter_MotionVectors,(void*)inMotion);
 p->Set(NVSDK_NGX_Parameter_ExposureTexture,f->gameExposure?(void*)&b.ngxResources[kExposure]:(void*)nullptr);
 p->Set(NVSDK_NGX_Parameter_TransparencyMask,(void*)nullptr);
 p->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask,(void*)nullptr);
 const float rawJx=ReadField<float>(bytes,0x510),rawJy=ReadField<float>(bytes,0x514),rawMx=ReadField<float>(bytes,0x518),rawMy=ReadField<float>(bytes,0x51c);
 // /e: raw captures show the rendered image matches the PREVIOUS frame's reported jitter,
 // moved by -0.5x (engine scale 1) on both axes. See NextSentJitter.
 const auto sent=NextSentJitter(rawJx,rawJy);const float jx=sent.x,jy=sent.y;
 const float mx=rawMx,my=rawMy;
 p->Set(NVSDK_NGX_Parameter_Jitter_Offset_X,jx);p->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y,jy);
 p->Set(NVSDK_NGX_Parameter_MV_Scale_X,mx);p->Set(NVSDK_NGX_Parameter_MV_Scale_Y,my);
 p->Set(NVSDK_NGX_Parameter_Reset,int(reset));
 p->Set(NVSDK_NGX_Parameter_Sharpness,0.0f);
 const float rawPre=ReadField<float>(bytes,0x534);const float sentPre=rawPre;
 p->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure,sentPre);p->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale,1.0f);
 p->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec,0.f);
 p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,w);p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,h);
 for(auto key:{NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X,NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y,NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X,NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y,NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X,NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y,NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X,NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y}) p->Set(key,0u);
 // Conservative same-layout memory dependency; native image layouts are assumed from game traces.
 VkMemoryBarrier barrier{};barrier.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER;
 barrier.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
 bridgeBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);

 if(reset) Log("[Fledge] dlss-evaluate reset");
 auto r=evaluate(cmd,f->handle,p,nullptr);
 if(r!=NVSDK_NGX_Result_Success) {sprintf_s(msg,"[Fledge] dlss-evaluate FAILED result=0x%08X; no same-frame fallback",unsigned(r));Log(msg);dlssFailed=true;return -1;}
 barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
 bridgeBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&barrier,0,nullptr,0,nullptr);
 cas::Record(cmd,frame.textures[kOutput].image,frame.textures[kOutput].view,b.outW,b.outH);
 f->lastUsed=dlssFrames.load()+1;historyAge.store(age);latestDLSS.store(now);lastFeature=f;lastEpoch=b.context.epoch;lastSerial=serial;lastEvalTick=now;auto count=++dlssFrames;lastRenderSize.store((uint64_t(w)<<32)|h);lastOutputSize.store((uint64_t(b.outW)<<32)|b.outH);
 if(sample || count==1) {sprintf_s(msg,"[Fledge] dlss-evaluate result=0x%08X frames=%llu nativeSkipped=1 slot=%u render=%ux%u output=%ux%u",unsigned(r),count,unsigned(f-features.data()),w,h,b.outW,b.outH);Log(msg);}
 return 1;
}
void ReleaseBridge(VkDevice device) {
 std::lock_guard<std::mutex> guard(dlssMutex);
 if(!device) return;
 bool found=false;for(const auto& f:features) if(f.occupied && f.device==device) found=true;
 if(!found) return;
 if(!bridgeWaitIdle || bridgeWaitIdle(device)!=VK_SUCCESS) {Log("[Fledge] dlss release skipped: device idle failed");return;}
 for(auto& f:features) {
  if(!f.occupied || f.device!=device) continue;
  if(f.layer){
   if(f.handle) NVSDK_NGX_VULKAN_ReleaseFeature(f.handle);
   if(f.params) NVSDK_NGX_VULKAN_DestroyParameters(f.params);
  } else {
  if(f.handle && NVNGXProxy::VULKAN_ReleaseFeature()) NVNGXProxy::VULKAN_ReleaseFeature()(f.handle);
  if(f.params && NVNGXProxy::VULKAN_DestroyParameters()) NVNGXProxy::VULKAN_DestroyParameters()(f.params);
  }
  f=CachedFeature{};
  --usedSlots;
 }
 lastFeature=nullptr;Log("[Fledge] dlss cache released at device teardown");
}


// Search only the current command recording in the bounded audit. No inference of
// ownership or visibility from missing records, implicit transitions or other queues.
uint32_t ObserveDispatch(void* context,const void* desc) {
 const auto serial=static_cast<unsigned long long>(InterlockedIncrement64(&FledgeHits[4]));
 const auto now=GetTickCount64(); auto prior=sampleTick.load();
 PollTriggers(now);
 if(hairPrevActive.load()){uint64_t hpCmd=0;if(desc&&Snapshot(desc,&hpCmd,sizeof(hpCmd)))HpFlushAtDispatch(reinterpret_cast<VkCommandBuffer>(hpCmd));}
 if(hairFinderEnabled.load())++hf::frame; // hair previous-position frame counter (after this frame's copy)
 const auto epoch=generation.load();
 const bool due=(now-prior>=1000 || sampledGeneration.load()!=epoch);
 const bool sample=due && sampleTick.compare_exchange_strong(prior,now);
 unsigned char bytes[0x548]{};
 const bool replacement=ReplacementEnabled();
 const bool copied=replacement && Snapshot(desc,bytes,sizeof(bytes));
 const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
 if(copied) {
  try {
   auto bridge=BuildResourceBridge(context,bytes);
   if(bridge.contextFound) ProbeNgx(bridge.device,bridge.context.device);
   if(caller==coreBase+0x26ABEC2) {
    int status=EvaluateBridge(bridge,bytes,sample,serial);
    if(status!=0) {frame.sample=false;if(sample) sampledGeneration.store(epoch);return status>0?0u:static_cast<uint32_t>(FFX_ERROR_BACKEND_API_ERROR);}
    // Native FSR2 is not valid for a different output extent. Never dispatch it
    // against a known mismatched context; the engine may show a missing frame.
    const auto* output=bytes+8+kOutput*0xb8;
    const auto ow=ReadField<uint32_t>(output,0x90),oh=ReadField<uint32_t>(output,0x94);
    if(bridge.contextFound && (ow!=bridge.context.outW || oh!=bridge.context.outH || ReadField<uint32_t>(bytes,0x520)>bridge.context.maxW || ReadField<uint32_t>(bytes,0x524)>bridge.context.maxH)) {
     if(sample) Log("[Fledge] native fallback blocked: incompatible context dimensions");
     frame.sample=false;if(sample) sampledGeneration.store(epoch);return static_cast<uint32_t>(FFX_ERROR_BACKEND_API_ERROR);
    }
   }
  } catch(...) {Log("[Fledge] bridge exception; stopping DLSS dispatch");frame.sample=false;return static_cast<uint32_t>(FFX_ERROR_BACKEND_API_ERROR);}
 }
 // native FSR2 dispatch (mode 3, or the native fallback in mode 0) with Jitter strength below 1. The jitter cave already scales the projection jitter by the strength
 // (ApplyRenderer); the FSR2 SDK requires the jitterOffset in the dispatch description to match the jitter applied to the projection,
 // so the descriptor jitter gets the same factor. Both scale linearly, so at strength 1 nothing changes. The engine's descriptor is
 // written in place for this call only (guarded write) and restored afterwards.
 float origJitter[2]{};unsigned char origReset=0;bool jitterPatched=false,resetPatched=false;
 if(copied && caller==coreBase+0x26ABEC2 && JitterSliderMode()) { // mode 3, or mode 0 when the DLSS / OptiScaler dispatch fell back to native
  auto* d=static_cast<unsigned char*>(const_cast<void*>(desc));
  const float s=jitterStrength.load();
  std::memcpy(origJitter,bytes+0x510,sizeof(origJitter));
  if(s<1.f && std::isfinite(origJitter[0]) && std::isfinite(origJitter[1])) {
   const float scaled[2]={origJitter[0]*s,origJitter[1]*s};SIZE_T w=0;
   jitterPatched=WriteProcessMemory(GetCurrentProcess(),d+0x510,scaled,sizeof(scaled),&w)&&w==sizeof(scaled);
  }
  origReset=bytes[0x538];
  if(nativeReset.exchange(false) && !origReset) {const unsigned char one=1;SIZE_T w=0;resetPatched=WriteProcessMemory(GetCurrentProcess(),d+0x538,&one,1,&w)&&w==1;}
 }
 frame.inNative=true;
 const uint32_t result=reinterpret_cast<DispatchFn>(FledgeOriginal[4])(context,desc);
 frame.inNative=false;
 if(jitterPatched||resetPatched) {
  auto* d=static_cast<unsigned char*>(const_cast<void*>(desc));SIZE_T w=0;
  if(jitterPatched)WriteProcessMemory(GetCurrentProcess(),d+0x510,origJitter,sizeof(origJitter),&w);
  if(resetPatched)WriteProcessMemory(GetCurrentProcess(),d+0x538,&origReset,1,&w);
 }
 if(result==0){latestNative.store(GetTickCount64());historyAge.store(0);}
 // our Sharpening slider also applies to the game's own FSR2 (Native in-engine FSR2, or the native fallback). The CAS pass that
 // follows DLSS is recorded right after the engine's FSR2 dispatch into the same command buffer. The engine's FSR2 leaves its output in the
 // UNORDERED_ACCESS state (descriptor state 1, image layout GENERAL, the same state the DLSS path relies on), so the same barrier is used.
 // It is skipped when the output is not in that state, is not the tracked image, or the pass is unavailable (see log).
 if(result==0 && copied && caller==coreBase+0x26ABEC2 && JitterSliderMode() && bridgeBarrier && cas::strength.load()>0.f) {
  const auto* out=bytes+8+kOutput*0xb8;
  const auto ow=ReadField<uint32_t>(out,0x90),oh=ReadField<uint32_t>(out,0x94),ostate=ReadField<uint32_t>(out,0xa4);
  const auto oimage=reinterpret_cast<VkImage>(ReadField<uint64_t>(out,0));
  const auto cmd=reinterpret_cast<VkCommandBuffer>(ReadField<uint64_t>(bytes,0));
  const auto& ot=frame.textures[kOutput];
  if(cmd && ostate==1u && ot.present && ot.context==context && ot.image==oimage && ot.width==ow && ot.height==oh && ow && oh) {
   VkMemoryBarrier barrier{};barrier.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
   bridgeBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&barrier,0,nullptr,0,nullptr);
   cas::Record(cmd,ot.image,ot.view,ow,oh);
   static bool noted=false;if(!noted&&cas::state.load()==1){noted=true;Log("[Fledge] sharpening applied after the native FSR2 dispatch");}
  } else {static bool skipNoted=false;if(!skipNoted){skipNoted=true;char m[160];sprintf_s(m,"[Fledge] sharpening after native FSR2 skipped: output state=%u tracked=%u size=%ux%u",unsigned(ostate),unsigned(ot.present&&ot.image==oimage),ow,oh);Log(m);}}
 }
 frame.sample=false;
 if(sample) sampledGeneration.store(epoch);
 return result;
}
uint32_t ObserveCreate(void* context,const void* desc) {
 InterlockedIncrement64(&FledgeHits[6]);
 unsigned char bytes[0x90]{}; bool copied=Snapshot(desc,bytes,sizeof(bytes));
 const uint32_t result=reinterpret_cast<DispatchFn>(FledgeOriginal[6])(context,desc);
 if(result==0) {
  auto epoch=generation.fetch_add(1)+1;
  try {std::lock_guard<std::mutex> lock(resourceMutex); contexts.erase(context); if(copied) contexts[context]={ReadField<uint32_t>(bytes,0),ReadField<uint32_t>(bytes,4),ReadField<uint32_t>(bytes,8),ReadField<uint32_t>(bytes,12),ReadField<uint32_t>(bytes,16),reinterpret_cast<VkDevice>(ReadField<uint64_t>(bytes,0x88)),epoch};}
  catch(...) {resourceFault.store(true);}
 }
 char msg[512];
 sprintf_s(msg,"[Fledge] create tick=%llu ctx=%p desc=%p copied=%u flags=0x%X maxRender=%ux%u display=%ux%u device=0x%llX result=0x%08X",GetTickCount64(),context,desc,static_cast<unsigned>(copied),ReadField<uint32_t>(bytes,0),ReadField<uint32_t>(bytes,4),ReadField<uint32_t>(bytes,8),ReadField<uint32_t>(bytes,12),ReadField<uint32_t>(bytes,16),(unsigned long long)ReadField<uint64_t>(bytes,0x88),result);Log(msg);return result;
}
uint32_t ObserveDestroy(void* context) {
 InterlockedIncrement64(&FledgeHits[7]);
 const uint32_t result=reinterpret_cast<DestroyFn>(FledgeOriginal[7])(context);
 if(result==0) {generation.fetch_add(1);try {std::lock_guard<std::mutex> lock(resourceMutex);contexts.erase(context);}catch(...) {resourceFault.store(true);}}
 char msg[256];sprintf_s(msg,"[Fledge] destroy tick=%llu ctx=%p result=0x%08X",GetTickCount64(),context,result);Log(msg);return result;
}
bool Validate(HMODULE m,unsigned size,const Target& t){
 if(!m) return false;
 auto base=reinterpret_cast<unsigned char*>(m);
 auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
 if(dos->e_magic!=IMAGE_DOS_SIGNATURE) return false;
 auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
 if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage!=size || t.rva>size-sizeof(t.sig)) return false;
 MEMORY_BASIC_INFORMATION mbi{}; if(!VirtualQuery(base+t.rva,&mbi,sizeof(mbi)) || mbi.State!=MEM_COMMIT || (mbi.Protect&PAGE_GUARD) || !(mbi.Protect&(PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) return false;
 return std::memcmp(base+t.rva,t.sig,sizeof(t.sig))==0;
}
}
bool FledgeDiagnostic::Install(){
 if(installed.load()) return true;
 wchar_t path[MAX_PATH]{}; DWORD n=GetModuleFileNameW(nullptr,path,MAX_PATH); if(!n||n>=MAX_PATH) return false;
 auto slash=wcsrchr(path,L'\\'); if(!slash || _wcsicmp(slash+1,L"AtlasFallen (VK).exe")) return false;
 if(attempted.exchange(true)) return installed.load();
 HMODULE modules[]={GetModuleHandleW(nullptr),GetModuleHandleW(L"FledgeCore_x64_vk.dll")};
 Log("[Fledge] Fledge Bridge 1.0 install requested");
 coreBase=reinterpret_cast<uintptr_t>(modules[1]);
 if(!modules[1]) {Log("[Fledge] Core module not loaded");return false;}
 const char* exports[]={"ffxFsr2ContextDispatch","ffxFsr2ContextCreate","ffxFsr2ContextDestroy","ffxGetTextureResourceVK"};
 const unsigned indices[]={4,6,7,8};
 for(unsigned i=0;i<4;++i) if(reinterpret_cast<uintptr_t>(GetProcAddress(modules[1],exports[i]))!=coreBase+targets[indices[i]].rva) {Log("[Fledge] Core export RVA mismatch; no hooks installed");return false;}
 for(unsigned i=0;i<kTargetCount;i++){
  if(!Validate(modules[i<3?0:1],i<3?0x221d000:0x58b1000,targets[i])){char msg[160]; sprintf_s(msg,"[Fledge] validation failed: %s; no hooks installed",targets[i].name); Log(msg);return false;}
  FledgeOriginal[i]=reinterpret_cast<unsigned char*>(modules[i<3?0:1])+targets[i].rva;
 }
 LONG err=DetourTransactionBegin(); if(err!=NO_ERROR){Log("[Fledge] transaction begin failed");return false;}
 err=DetourUpdateThread(GetCurrentThread());
 for(unsigned i=0;i<kTargetCount && err==NO_ERROR;i++) err=DetourAttach(&FledgeOriginal[i],probes[i]);
 if(err!=NO_ERROR){DetourTransactionAbort();char msg[128];sprintf_s(msg,"[Fledge] attach failed: %ld",err);Log(msg);return false;}
 err=DetourTransactionCommit();if(err!=NO_ERROR){char msg[128];sprintf_s(msg,"[Fledge] commit failed: %ld",err);Log(msg);return false;}
 InstallFixedController();
 installed.store(true); Log("[Fledge] hooks installed");return true;
}


// enable what the fsr4vk FSR 4 INT8 provider (amd_fidelityfx_upscaler_vk.dll) needs on the game's VkDevice.
// Called from the vkCreateDevice hook after OptiScaler's extension spoofing, on the local copy of the create info.
// Only features the GPU reports are enabled. Existing structs in the app chain are edited in place (bits only);
// anything missing is added as new structs in front of the chain, so nothing of the app's is replaced.
namespace devfeatImpl {
 template<class T> T* Find(const void* chain,VkStructureType t){for(auto* n=static_cast<const VkBaseInStructure*>(chain);n;n=n->pNext)if(n->sType==t)return const_cast<T*>(reinterpret_cast<const T*>(n));return nullptr;}
 void Prepare(VkPhysicalDevice pd,VkDeviceCreateInfo* ci) {
  if(!::devfeat::enabled.load()||!pd||!ci)return;
  uint32_t n=0;vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr);std::vector<VkExtensionProperties> props(n);if(n)vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,props.data());
  std::unordered_set<std::string> have;for(auto& p:props)have.insert(p.extensionName);
  std::unordered_set<std::string> on;for(uint32_t i=0;i<ci->enabledExtensionCount;++i)on.insert(ci->ppEnabledExtensionNames[i]);
  VkPhysicalDeviceProperties dp{};vkGetPhysicalDeviceProperties(pd,&dp);
  // what the GPU supports
  VkPhysicalDeviceShaderFloat16Int8Features qF{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
  VkPhysicalDevice8BitStorageFeatures q8{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES};
  VkPhysicalDeviceDescriptorIndexingFeatures qI{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
  VkPhysicalDeviceBufferDeviceAddressFeatures qB{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
  VkPhysicalDeviceSynchronization2Features qS{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
  VkPhysicalDeviceShaderIntegerDotProductFeatures qD{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES};
  VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT qM{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};
  VkPhysicalDeviceDescriptorBufferFeaturesEXT qU{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
  VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR qV{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
  VkPhysicalDeviceFeatures2 sup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  void** tail=&sup.pNext;
  auto link=[&](void* st){*tail=st;tail=reinterpret_cast<void**>(&reinterpret_cast<VkBaseOutStructure*>(st)->pNext);};
  const bool has12=dp.apiVersion>=VK_API_VERSION_1_2,has13=dp.apiVersion>=VK_API_VERSION_1_3;
  if(has12||have.count("VK_KHR_shader_float16_int8"))link(&qF);
  if(has12||have.count("VK_KHR_8bit_storage"))link(&q8);
  if(has12||have.count("VK_EXT_descriptor_indexing"))link(&qI);
  if(has12||have.count("VK_KHR_buffer_device_address"))link(&qB);
  if(has13||have.count("VK_KHR_synchronization2"))link(&qS);
  if(has13||have.count("VK_KHR_shader_integer_dot_product"))link(&qD);
  if(have.count("VK_EXT_mutable_descriptor_type"))link(&qM);
  if(have.count("VK_EXT_descriptor_buffer"))link(&qU);
  if(have.count("VK_KHR_compute_shader_derivatives"))link(&qV);
  vkGetPhysicalDeviceFeatures2(pd,&sup);
  const bool okMut=qM.mutableDescriptorType,okDesc=qU.descriptorBuffer,okDer=qV.computeDerivativeGroupLinear;
  const bool okF16=qF.shaderFloat16&&qF.shaderInt8,ok8=q8.storageBuffer8BitAccess,okIdx=qI.runtimeDescriptorArray&&qI.descriptorBindingVariableDescriptorCount;
  const bool okBda=qB.bufferDeviceAddress,okSync=qS.synchronization2,okDot=qD.shaderIntegerDotProduct;
  const bool okCore=sup.features.shaderInt16&&sup.features.shaderStorageImageReadWithoutFormat&&sup.features.shaderStorageImageWriteWithoutFormat;
  // the app's own structs
  auto* f2=Find<VkPhysicalDeviceFeatures2>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
  auto* a12=Find<VkPhysicalDeviceVulkan12Features>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
  auto* a13=Find<VkPhysicalDeviceVulkan13Features>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
  static std::vector<const char*> exts;exts.assign(ci->ppEnabledExtensionNames,ci->ppEnabledExtensionNames+ci->enabledExtensionCount);
  std::string added;
  auto addExt=[&](const char* e){if(!on.count(e)&&have.count(e)){exts.push_back(e);on.insert(e);added+=std::string(" +")+e;}};
  void* head=const_cast<void*>(ci->pNext);
  auto push=[&](void* st){reinterpret_cast<VkBaseOutStructure*>(st)->pNext=static_cast<VkBaseOutStructure*>(head);head=st;};
  static VkPhysicalDeviceShaderFloat16Int8Features oF;static VkPhysicalDevice8BitStorageFeatures o8;static VkPhysicalDeviceDescriptorIndexingFeatures oI;
  static VkPhysicalDeviceBufferDeviceAddressFeatures oB;static VkPhysicalDeviceBufferDeviceAddressFeaturesEXT oBE;static VkPhysicalDeviceSynchronization2Features oS;
  static VkPhysicalDeviceShaderIntegerDotProductFeatures oD;static VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT oM;static VkPhysicalDeviceDescriptorBufferFeaturesEXT oU;
  static VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR oV;static VkPhysicalDeviceFeatures2 oFeat;static VkPhysicalDeviceFeatures oCore;
  oF={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};o8={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES};oI={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
  oB={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};oBE={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT};oS={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
  oD={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES};oM={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};oU={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
  oV={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};oFeat={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};oCore={};
  std::string res;auto note=[&](const char* what,bool ok,const char* how){res+=std::string(" ")+what+"="+(ok?how:"UNSUPPORTED");};
  // core features
  if(okCore){
   VkPhysicalDeviceFeatures* cf=f2?&f2->features:ci->pEnabledFeatures?&oCore:&oFeat.features;
   if(!f2&&ci->pEnabledFeatures){oCore=*ci->pEnabledFeatures;ci->pEnabledFeatures=&oCore;}
   cf->shaderInt16=cf->shaderStorageImageReadWithoutFormat=cf->shaderStorageImageWriteWithoutFormat=VK_TRUE;
   if(!f2&&!ci->pEnabledFeatures)push(&oFeat);
   ::devfeat::snap.robust=cf->robustBufferAccess!=0;
  } else if(f2)::devfeat::snap.robust=f2->features.robustBufferAccess!=0;else if(ci->pEnabledFeatures)::devfeat::snap.robust=ci->pEnabledFeatures->robustBufferAccess!=0;
  note("core",okCore,"on");
  // float16 / int8
  if(okF16){if(a12){a12->shaderFloat16=a12->shaderInt8=VK_TRUE;note("float16_int8",true,"app-v12");}
   else if(auto* e=Find<VkPhysicalDeviceShaderFloat16Int8Features>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES)){e->shaderFloat16=e->shaderInt8=VK_TRUE;note("float16_int8",true,"app-struct");}
   else{oF.shaderFloat16=oF.shaderInt8=VK_TRUE;push(&oF);addExt("VK_KHR_shader_float16_int8");note("float16_int8",true,"added");}}
  else note("float16_int8",false,"");
  if(ok8){if(a12){a12->storageBuffer8BitAccess=VK_TRUE;note("8bit",true,"app-v12");}
   else if(auto* e=Find<VkPhysicalDevice8BitStorageFeatures>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES)){e->storageBuffer8BitAccess=VK_TRUE;note("8bit",true,"app-struct");}
   else{o8.storageBuffer8BitAccess=VK_TRUE;push(&o8);addExt("VK_KHR_8bit_storage");note("8bit",true,"added");}}
  else note("8bit",false,"");
  if(okIdx){if(a12){a12->runtimeDescriptorArray=a12->descriptorBindingVariableDescriptorCount=VK_TRUE;note("descriptor_indexing",true,"app-v12");}
   else if(auto* e=Find<VkPhysicalDeviceDescriptorIndexingFeatures>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES)){e->runtimeDescriptorArray=e->descriptorBindingVariableDescriptorCount=VK_TRUE;note("descriptor_indexing",true,"app-struct");}
   else{oI.runtimeDescriptorArray=oI.descriptorBindingVariableDescriptorCount=VK_TRUE;push(&oI);addExt("VK_EXT_descriptor_indexing");note("descriptor_indexing",true,"added");}}
  else note("descriptor_indexing",false,"");
  // buffer device address: keep an already enabled EXT variant (OptiScaler adds it for NGX), never enable both
  if(okBda){
   if(a12){a12->bufferDeviceAddress=VK_TRUE;note("bda",true,"app-v12");}
   else if(auto* e=Find<VkPhysicalDeviceBufferDeviceAddressFeatures>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)){e->bufferDeviceAddress=VK_TRUE;note("bda",true,"app-struct");}
   else if(on.count("VK_EXT_buffer_device_address")){if(auto* e=Find<VkPhysicalDeviceBufferDeviceAddressFeaturesEXT>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT))e->bufferDeviceAddress=VK_TRUE;else{oBE.bufferDeviceAddress=VK_TRUE;push(&oBE);}note("bda",true,"EXT");}
   else{oB.bufferDeviceAddress=VK_TRUE;push(&oB);addExt("VK_KHR_buffer_device_address");note("bda",true,"added");}}
  else note("bda",false,"");
  // synchronization2, integer dot product
  if(okSync){if(a13){a13->synchronization2=VK_TRUE;note("sync2",true,"app-v13");}
   else if(auto* e=Find<VkPhysicalDeviceSynchronization2Features>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES)){e->synchronization2=VK_TRUE;note("sync2",true,"app-struct");}
   else{oS.synchronization2=VK_TRUE;push(&oS);addExt("VK_KHR_synchronization2");note("sync2",true,"added");}}
  else note("sync2",false,"");
  if(okDot){if(a13){a13->shaderIntegerDotProduct=VK_TRUE;note("int_dot",true,"app-v13");}
   else if(auto* e=Find<VkPhysicalDeviceShaderIntegerDotProductFeatures>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES)){e->shaderIntegerDotProduct=VK_TRUE;note("int_dot",true,"app-struct");}
   else{oD.shaderIntegerDotProduct=VK_TRUE;push(&oD);addExt("VK_KHR_shader_integer_dot_product");note("int_dot",true,"added");}}
  else note("int_dot",false,"");
  // extension-only features
  if(okMut){if(auto* e=Find<VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT)){e->mutableDescriptorType=VK_TRUE;note("mutable_descriptor",true,"app-struct");}
   else{oM.mutableDescriptorType=VK_TRUE;push(&oM);note("mutable_descriptor",true,"added");}addExt("VK_EXT_mutable_descriptor_type");}else note("mutable_descriptor",false,"");
  if(okDesc){if(auto* e=Find<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT)){e->descriptorBuffer=VK_TRUE;note("descriptor_buffer",true,"app-struct");}
   else{oU.descriptorBuffer=VK_TRUE;push(&oU);note("descriptor_buffer",true,"added");}addExt("VK_EXT_descriptor_buffer");}else note("descriptor_buffer",false,"");
  if(okDer){if(auto* e=Find<VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR>(ci->pNext,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR)){e->computeDerivativeGroupLinear=VK_TRUE;note("compute_derivatives",true,"app-struct");}
   else{oV.computeDerivativeGroupLinear=VK_TRUE;push(&oV);note("compute_derivatives",true,"added");}addExt("VK_KHR_compute_shader_derivatives");}else note("compute_derivatives",false,"");
  ci->pNext=head;ci->enabledExtensionCount=uint32_t(exts.size());ci->ppEnabledExtensionNames=exts.data();
  ::devfeat::snap.valid=true;
  char m[1400];sprintf_s(m,"[Fledge] fsr4vk device features (api %u.%u.%u, robustBufferAccess=%u):%s | extensions%s",VK_VERSION_MAJOR(dp.apiVersion),VK_VERSION_MINOR(dp.apiVersion),VK_VERSION_PATCH(dp.apiVersion),unsigned(::devfeat::snap.robust),res.c_str(),added.empty()?" none added":added.c_str());Log(m);
 }
}
void FledgeDiagnostic::PrepareDeviceFeatures(VkPhysicalDevice physical,VkDeviceCreateInfo* createInfo) {
 try{devfeatImpl::Prepare(physical,createInfo);}catch(...){Log("[Fledge] fsr4vk device features: exception, device create info left as is");}
}
void FledgeDiagnostic::NoteFsrProvider(uint64_t versionId) {
 const bool v=(versionId>>32)==0xF5A5CA1Eull&&((versionId&0xFFFFFFFFull)>>22)>=4; /* FSR 4 INT8 only (major 4 and up); the original FSR 3.x DLL shares the 0xF5A5CA1E prefix */ if(fsrIsFsr4Vk.exchange(v)!=v){char m[120];sprintf_s(m,"[Fledge] FSR provider id %llX: %s",static_cast<unsigned long long>(versionId),v?"fsr4vk (render-size copy active)":"not fsr4vk (render-size copy off)");Log(m);}
}
bool FledgeDiagnostic::DeviceSnapshot(uint32_t* enabledFlags) {
 if(!devfeat::snap.valid)return false;if(enabledFlags)*enabledFlags=devfeat::snap.robust?1u:0u;return true;
}


void FledgeDiagnostic::CaptureDevice(VkInstance instance,VkPhysicalDevice physical,VkDevice device,PFN_vkGetDeviceProcAddr getProc) {
 if(!installed.load() || !instance || !physical || !device || !getProc) return;
 if(resourceAttempted.exchange(true)) return; // one game device per process
 {std::lock_guard<std::mutex> lock(resourceMutex);deviceInfo={instance,physical,device};}
 bridgeBarrier=reinterpret_cast<PFN_vkCmdPipelineBarrier>(getProc(device,"vkCmdPipelineBarrier"));
 noaaBlit=reinterpret_cast<PFN_vkCmdBlitImage>(getProc(device,"vkCmdBlitImage"));
 cas::Init(device,getProc);smaa::Init(device,getProc);
 bridgeWaitIdle=reinterpret_cast<PFN_vkDeviceWaitIdle>(getProc(device,"vkDeviceWaitIdle"));
 originalCreateImage=reinterpret_cast<PFN_vkCreateImage>(getProc(device,"vkCreateImage"));
 originalDestroyImage=reinterpret_cast<PFN_vkDestroyImage>(getProc(device,"vkDestroyImage"));
 originalCreateView=reinterpret_cast<PFN_vkCreateImageView>(getProc(device,"vkCreateImageView"));
 originalDestroyView=reinterpret_cast<PFN_vkDestroyImageView>(getProc(device,"vkDestroyImageView"));
 if(!originalCreateImage || !originalDestroyImage || !originalCreateView || !originalDestroyView) {Log("[Fledge] Vulkan image tracking missing entry point; native FSR2 continues");return;}
 LONG err=DetourTransactionBegin();
 if(err!=NO_ERROR) {Log("[Fledge] image tracking transaction begin failed");return;}
 err=DetourUpdateThread(GetCurrentThread());
 if(err==NO_ERROR) err=DetourAttach(reinterpret_cast<PVOID*>(&originalCreateImage),reinterpret_cast<PVOID>(TrackCreateImage));
 if(err==NO_ERROR) err=DetourAttach(reinterpret_cast<PVOID*>(&originalDestroyImage),reinterpret_cast<PVOID>(TrackDestroyImage));
 if(err==NO_ERROR) err=DetourAttach(reinterpret_cast<PVOID*>(&originalCreateView),reinterpret_cast<PVOID>(TrackCreateView));
 if(err==NO_ERROR) err=DetourAttach(reinterpret_cast<PVOID*>(&originalDestroyView),reinterpret_cast<PVOID>(TrackDestroyView));
 bool driverHooks=false;
 if(err!=NO_ERROR) {DetourTransactionAbort();char msg[128];sprintf_s(msg,"[Fledge] image tracking attach failed: %ld",err);Log(msg);}
 else {
  err=DetourTransactionCommit();
  if(err!=NO_ERROR) {char msg[128];sprintf_s(msg,"[Fledge] image tracking commit failed: %ld",err);Log(msg);}
  else driverHooks=true;
 }
 bool loaderHooks=false;
 if(!driverHooks) {
  // Driver entry points stay unhooked here, so originalCreateImage etc. still point at the real functions.
  procAddrTracking.store(true);
  loaderHooks=AttachLoaderTracking();
  char msg[200];sprintf_s(msg,"[Fledge] image tracking fallback active: deviceProcAddrOverride=1 loaderExports=%u",unsigned(loaderHooks));Log(msg);
 }
 resourceHooks.store(true);
 InitMvFloat(device,getProc,driverHooks||loaderHooks);
 InitAlloc(physical,device,getProc);
 InitShaderHooks(device,getProc);
 InitHairFinder(device,getProc);
 // Query the actual device's permitted sampler bias; fail closed if unavailable.
 if(auto vk=GetModuleHandleW(L"vulkan-1.dll")) if(auto props=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(GetProcAddress(vk,"vkGetPhysicalDeviceProperties"))) {VkPhysicalDeviceProperties p{};props(physical,&p);if(std::isfinite(p.limits.maxSamplerLodBias) && p.limits.maxSamplerLodBias>0.f)deviceMaxBias.store(p.limits.maxSamplerLodBias);if(std::isfinite(p.limits.maxSamplerAnisotropy)&&p.limits.maxSamplerAnisotropy>=1.f)deviceMaxAniso.store(p.limits.maxSamplerAnisotropy);}
 originalCreateSampler=reinterpret_cast<PFN_vkCreateSampler>(getProc(device,"vkCreateSampler"));
 if(originalCreateSampler && DetourTransactionBegin()==NO_ERROR) {
  LONG se=DetourUpdateThread(GetCurrentThread());
  if(se==NO_ERROR) se=DetourAttach(reinterpret_cast<PVOID*>(&originalCreateSampler),reinterpret_cast<PVOID>(TrackCreateSampler));
  if(se==NO_ERROR) se=DetourTransactionCommit();else DetourTransactionAbort();
  Log(se==NO_ERROR?"[Fledge] sampler observation attached":"[Fledge] sampler observation unavailable");
 }
 char msg[256];sprintf_s(msg,"[Fledge] Vulkan resource tracking installed instance=%p physical=%p device=%p",(void*)instance,(void*)physical,(void*)device);Log(msg);
}
PFN_vkVoidFunction FledgeDiagnostic::DeviceProcOverride(const char* name) {
 if(auto hfHook=HairFinderProcOverride(name)) return hfHook;
 if(rpViaOverride.load()&&name&&!std::strcmp(name,"vkCreateRenderPass")) return reinterpret_cast<PFN_vkVoidFunction>(RpCreate);
 if(!procAddrTracking.load() || !name) return nullptr;
 if(!std::strcmp(name,"vkCreateImage")) return reinterpret_cast<PFN_vkVoidFunction>(TrackCreateImage);
 if(!std::strcmp(name,"vkDestroyImage")) return reinterpret_cast<PFN_vkVoidFunction>(TrackDestroyImage);
 if(!std::strcmp(name,"vkCreateImageView")) return reinterpret_cast<PFN_vkVoidFunction>(TrackCreateView);
 if(!std::strcmp(name,"vkDestroyImageView")) return reinterpret_cast<PFN_vkVoidFunction>(TrackDestroyView);
 return nullptr;
}
void FledgeDiagnostic::ForgetDevice(VkDevice device) {
 if(!installed.load()) return;
 ReleaseBridge(device);
 std::lock_guard<std::mutex> lock(resourceMutex);
 if(device==deviceInfo.device) {images.clear();views.clear();deviceInfo=DeviceMeta{};resourceHooks.store(false);}
 // Hooks stay installed for the process lifetime.
}


void FledgeDiagnostic::ObserveBarriers(VkCommandBuffer cmd,VkPipelineStageFlags srcStage,VkPipelineStageFlags dstStage,uint32_t count,const VkImageMemoryBarrier* barriers) {
 if(!installed.load(std::memory_order_relaxed) || !frame.sample || !barriers) return;
 for(uint32_t i=0;i<count;++i) {const auto& b=barriers[i];RecordBarrier(cmd,b.image,b.oldLayout,b.newLayout,b.subresourceRange,b.srcQueueFamilyIndex,b.dstQueueFamilyIndex,srcStage,dstStage,b.srcAccessMask,b.dstAccessMask);}
}
void FledgeDiagnostic::ObserveBarriers2(VkCommandBuffer cmd,const VkDependencyInfo* info) {
 if(!installed.load(std::memory_order_relaxed) || !frame.sample || !info || !info->pImageMemoryBarriers) return;
 for(uint32_t i=0;i<info->imageMemoryBarrierCount;++i) {const auto& b=info->pImageMemoryBarriers[i];RecordBarrier(cmd,b.image,b.oldLayout,b.newLayout,b.subresourceRange,b.srcQueueFamilyIndex,b.dstQueueFamilyIndex,b.srcStageMask,b.dstStageMask,b.srcAccessMask,b.dstAccessMask);}
}


void FledgeDiagnostic::Report(){
 if(!installed.load()) return;
 auto now=GetTickCount64();
 PollTriggers(now); // every present: mode changes also apply while no FSR2 dispatch runs
 auto prev=last.load(); if(now-prev<2000 || !last.compare_exchange_strong(prev,now)) return;
 UpdateLODControls();
}

void FledgeDiagnostic::DrawOverlay() {
 if(!installed.load() || !ReplacementEnabled()) return;
 if(!ImGui::CollapsingHeader("Atlas Fallen - Fledge Bridge")) return;
 if(!fixedApplied || !liveScaleBits) {ImGui::TextUnformatted("Start with a fixed preset in INI (FixedPreset) to enable live scaling.");return;}
 const char* names[]={"Native AA (100%)","Ultra Quality (77%)","Quality (66.7%)","Balanced (58%)","Performance (50%)","Ultra Performance (33.3%)","Custom %"};
 const float scales[]={1.f,.77f,2.f/3.f,.58f,.50f,1.f/3.f};
 constexpr int kCustom=6;
 static int index=-1,mi=-1,customPct=70;
 const char* models[]={"Default","C (legacy CNN)","E (CNN)","F (CNN)","J","K","L","M"};const int hints[]={0,3,5,6,10,11,12,13};
 if(index<0) {index=kCustom;customPct=std::clamp(int(std::lround(CurrentScale()*100.f)),33,100);for(int i=0;i<6;++i) if(std::fabs(CurrentScale()-scales[i])<0.0005f) index=i;}
 if(mi<0) {mi=0;for(int i=0;i<8;++i) if(modelHint.load()==hints[i]) mi=i;}
 ImGui::Combo("Render scale##Fledge",&index,names,7);
 if(index==kCustom)ImGui::SliderInt("Custom render scale %##Fledge",&customPct,33,100,"%d%%");
 const float chosenScale=index==kCustom?float(customPct)/100.f:scales[index];
 if(ngxPath.load()==0)ImGui::Combo("DLSS model##Fledge",&mi,models,8);
 else ImGui::TextUnformatted("DLSS preset: use the OptiScaler menu (layer path)");
 static const char* status="Select settings and press Apply.";
 if(ImGui::Button("Apply scale and model##Fledge")) {
  std::unique_lock<std::mutex> lock(dlssMutex,std::try_to_lock);
  if(!lock.owns_lock()) status="Renderer busy. Press Apply again.";
  else {
   const auto out=lastOutputSize.load();bool cached=false;
   for(const auto& f:features) if(f.handle && f.model==hints[mi] && f.outW==uint32_t(out>>32) && f.outH==uint32_t(out) && std::fabs(f.requestedScale-chosenScale)<0.00001f) cached=true;
   {if(ngxPath.load()==0)modelHint.store(hints[mi]);SetScale(chosenScale);status="Applied.";char msg[160];sprintf_s(msg,"[Fledge] overlay applied scale=%.8f model=%d cached=%u",chosenScale,hints[mi],unsigned(cached));Log(msg);}
  }
 }
 ImGui::TextWrapped("%s",status);
 auto r=lastRenderSize.load(),o=lastOutputSize.load();
 unsigned char flags[3]{};const bool haveFlags=Snapshot(reinterpret_cast<void*>(coreBase+0x54A170C),flags,sizeof(flags));const auto now=GetTickCount64();const auto dl=latestDLSS.load(),na=latestNative.load();const bool live=haveFlags&&flags[1]&&flags[2]&&dl&&now-dl<1000&&dl>=na;
 ImGui::Text("Path: %s",!haveFlags?"unknown":!flags[1]?"native non-FSR2":!flags[2]?"FSR2 inactive":live?kAANames[aaMode.load()%kAAModes]:na&&now-na<1000?"native FSR2":"awaiting dispatch");
 if(live){ImGui::Text("DLSS input: %u x %u, output: %u x %u",unsigned(r>>32),unsigned(r),unsigned(o>>32),unsigned(o));}
 ImGui::Separator();
 {int pth=ngxPath.load();const char* pn[]={"Direct DLSS","OptiScaler (DLSS / XeSS / FSR, pick in its menu)"};if(ImGui::Combo("Upscaler path##Fledge",&pth,pn,2)){ngxPath.store(pth);{std::lock_guard<std::mutex> g(dlssMutex);ClearFailureLatch("path change");}Log(pth?"[Fledge] upscaler path: OptiScaler layer":"[Fledge] upscaler path: direct NGX");}}
 // every literal goes through "%s" (ImGui Text* calls are printf-style, so a bare "%" in a literal would be read as a format)
 if(ngxAttempted.load()&&!ngxReady.load())ImGui::TextWrapped("%s","DLSS is not available on this GPU or driver: use the OptiScaler path (XeSS / FSR), SMAA or the in-engine FSR2.");
 else if(!ngxAttempted.load())ImGui::TextWrapped("%s","DLSS support is checked when the game's FSR2 first runs (dynamic resolution and FSR2 on in the game settings).");
 {int m=aaMode.load();if(ImGui::Combo("Anti-aliasing##Fledge",&m,kAANames,kAAModes))SetAAMode(m,"overlay");
  if(m==3)ImGui::TextWrapped("%s","The game's own FSR2 runs (with the hair, material and foliage fixes). DLSS, OptiScaler and output scaling are not used.");
  if(CopyPath()&&(noaaState.load()==2||smaa::state.load()==2))ImGui::TextUnformatted("This mode is unavailable (see log); DLSS stays on");
  if(m==2&&smaa::state.load()==1)ImGui::TextUnformatted("Below 100% scale the frame is stretched first, then SMAA runs at output size");}
 if(JitterSliderMode()){float js=jitterStrength.load();if(ImGui::SliderFloat("Jitter strength (lower = sharper, less anti-aliasing)##Fledge",&js,0.f,1.f,"%.2f")){jitterStrength.store(js);SetJitterCaveScale(engineJitterScale.load()*js);if(aaMode.load()==3)nativeReset.store(true);else manualReset.store(true);} // cave updated at once so projection and sent jitter change on the same frame
  if(js<0.001f)ImGui::TextWrapped("%s","Jitter off: sharpest image, no sub-pixel anti-aliasing. Works best at 100% render scale.");}
 {static float sh=cas::strength.load();if(ImGui::SliderFloat("Sharpening##Fledge",&sh,0.f,1.f,"%.2f"))cas::strength.store(sh);
  if(cas::state.load()==2)ImGui::TextUnformatted("Sharpening unavailable (see log)");}
 if(lodAvailable.load()) {
  static bool factorOn=geometryFactor.load()>0.f;static float factor=factorOn?std::max(1.f,geometryFactor.load()):1.f;
  ImGui::Checkbox("Override LOD distance##Fledge",&factorOn);ImGui::BeginDisabled(!factorOn);ImGui::SliderFloat("LOD distance factor##Fledge",&factor,1.f,4.f,"%.2f");ImGui::EndDisabled();
  if(ImGui::Button("Apply LOD distance##Fledge"))geometryFactor.store(factorOn?factor:0.f);
 }
}
