/**
 * @file    gpu/backend/backend.cpp
 */
#include "renut_engine/gpu/backend/backend.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <rex/cvar.h>

#include <plume_vulkan.h>
#if defined(_WIN32)
#include <plume_d3d12.h>
#endif
#if defined(__SWITCH__)
#include <unistd.h>  // sbrk (QueryGpuMemory: the heap's room)
extern "C" char *fake_heap_end;  // libnx: the end of the malloc heap (the SDK's __libnx_initheap sets it)
#endif
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // banjo-nx (2026-10-17): the deko3d back end
#include "renut_engine/gpu/backend/host_shader_blob.h"  // port 1920
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#include "renut_engine/gpu/shaders/host/host_shader_dictionary.h"
#endif

#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/banjo_renut_record.h"  // banjo-nx (package 28b)

REXCVAR_DEFINE_STRING(renut_gpu_backend, "d3d12", "Nuts&Bolts/Graphics",
                      "Renderer backend: d3d12 or vulkan. Takes effect after a restart. "
                      "Non-Windows builds always use vulkan. banjo-nx: deko3d on the Switch, plume's deko3d "
                      "back end (docs/deko3d-renderer.md); elsewhere it means vulkan.")
    .allowed({"d3d12", "vulkan", "deko3d"})
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(renut_gpu_dred, false, "Nuts&Bolts/Graphics",
                    "D3D12 device removed diagnostics (DRED breadcrumbs and page faults) for "
                    "debugging GPU crashes. Costs CPU and GPU time on every command. Takes "
                    "effect after a restart.")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(renut_vulkan_debug_layers, false, "Nuts&Bolts/Graphics",
                    "Vulkan validation and crash diagnostic layers (needs the Vulkan SDK): API "
                    "misuse goes to logs/vulkan_validation.log, and a lost device writes what the "
                    "GPU was executing to logs/vulkan_crash. Very slow. Takes effect after a "
                    "restart.")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

namespace plume {
std::unique_ptr<RenderInterface> CreateVulkanInterface();
#if defined(_WIN32)
std::unique_ptr<RenderInterface> CreateD3D12Interface();
#endif
} // namespace plume

namespace renut::gpu {

namespace {

Backend ResolveBackend() {
#if defined(_WIN32)
  return REXCVAR_GET(renut_gpu_backend) == "d3d12" ? Backend::D3D12 : Backend::Vulkan;
#elif defined(PLUME_DEKO3D) && BANJO_SWITCH_NO_VULKAN
  // banjo-nx (2026-10-20): no Vulkan driver in this Switch build (switch_vulkan_stubs.c): deko3d whatever the config.
  if (REXCVAR_GET(renut_gpu_backend) != "deko3d")
    RGPU_WARN("renut_gpu_backend = \"{}\" needs Vulkan, which this build does not have: deko3d instead",
              REXCVAR_GET(renut_gpu_backend));
  return Backend::Deko3D;
#elif defined(PLUME_DEKO3D)
  return REXCVAR_GET(renut_gpu_backend) == "deko3d" ? Backend::Deko3D : Backend::Vulkan;
#else
  return Backend::Vulkan;
#endif
}

#if defined(_WIN32)

// DRED must be switched on before the device exists.
void EnableDeviceRemovedDiagnostics() {
  ID3D12DeviceRemovedExtendedDataSettings *settings = nullptr;
  if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings))) || !settings) {
    RGPU_WARN("D3D12 device removed diagnostics (DRED) unavailable");
    return;
  }
  settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  settings->Release();
}

const char *BreadcrumbOpName(D3D12_AUTO_BREADCRUMB_OP op) {
  switch (op) {
  case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED:
    return "DrawInstanced";
  case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED:
    return "DrawIndexedInstanced";
  case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION:
    return "CopyBufferRegion";
  case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION:
    return "CopyTextureRegion";
  case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE:
    return "ResolveSubresource";
  case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCEREGION:
    return "ResolveSubresourceRegion";
  case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW:
    return "ClearRenderTargetView";
  case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW:
    return "ClearDepthStencilView";
  case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER:
    return "ResourceBarrier";
  case D3D12_AUTO_BREADCRUMB_OP_PRESENT:
    return "Present";
  default:
    return "other";
  }
}

void LogAllocations(const char *what, const D3D12_DRED_ALLOCATION_NODE *node) {
  for (int n = 0; node && n < 16; node = node->pNext, ++n) {
    RGPU_ERROR("DRED:   {} allocation '{}' (type {})", what,
               node->ObjectNameA ? node->ObjectNameA : "", uint32_t(node->AllocationType));
  }
}

// Where the GPU stopped: each command list's breadcrumb trail up to the last
// operation it completed, and the allocation behind a page fault.
void LogDeviceRemovedData(ID3D12Device *d3d) {
  ID3D12DeviceRemovedExtendedData *dred = nullptr;
  if (FAILED(d3d->QueryInterface(IID_PPV_ARGS(&dred))) || !dred) {
    RGPU_ERROR("DRED: no data (set renut_gpu_dred = true to record where the GPU stopped)");
    return;
  }
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
  if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
    for (const D3D12_AUTO_BREADCRUMB_NODE *node = breadcrumbs.pHeadAutoBreadcrumbNode; node;
         node = node->pNext) {
      const UINT count = node->BreadcrumbCount;
      const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
      if (done >= count)
        continue;  // finished
      UINT draws = 0;
      for (UINT i = 0; i < done; ++i) {
        const D3D12_AUTO_BREADCRUMB_OP op = node->pCommandHistory[i];
        draws += op == D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED ||
                 op == D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED;
      }
      const D3D12_AUTO_BREADCRUMB_OP op = node->pCommandHistory[done];
      RGPU_ERROR("DRED: command list '{}' stopped at operation {} of {}: {} ({}), after {} draws",
                 node->pCommandListDebugNameA ? node->pCommandListDebugNameA : "", done, count,
                 BreadcrumbOpName(op), uint32_t(op), draws);
    }
  }
  D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA) {
    RGPU_ERROR("DRED: page fault at GPU address {:016X}", uint64_t(fault.PageFaultVA));
    LogAllocations("existing", fault.pHeadExistingAllocationNode);
    LogAllocations("recently freed", fault.pHeadRecentFreedAllocationNode);
  }
  dred->Release();
}

#endif

// Vulkan blend constants. plume's pipelines keep the constant static (zero)
// and it has no call to set it, so pipeline creation goes through
// CreateGraphicsPipelines, which makes the constant dynamic state in pipelines
// whose blend factors read it, and SetBlendConstant records it. Both reach
// Vulkan through volk's function pointers, which plume calls as well.
PFN_vkCreateGraphicsPipelines g_create_graphics_pipelines = nullptr;

bool ReadsBlendConstant(VkBlendFactor factor) {
  return factor >= VK_BLEND_FACTOR_CONSTANT_COLOR &&
         factor <= VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
}

bool ReadsBlendConstant(const VkGraphicsPipelineCreateInfo &info) {
  const VkPipelineColorBlendStateCreateInfo *blend = info.pColorBlendState;
  if (!blend || !blend->pAttachments)
    return false;
  for (uint32_t i = 0; i < blend->attachmentCount; ++i) {
    const VkPipelineColorBlendAttachmentState &a = blend->pAttachments[i];
    if (a.blendEnable &&
        (ReadsBlendConstant(a.srcColorBlendFactor) || ReadsBlendConstant(a.dstColorBlendFactor) ||
         ReadsBlendConstant(a.srcAlphaBlendFactor) || ReadsBlendConstant(a.dstAlphaBlendFactor))) {
      return true;
    }
  }
  return false;
}

// Any thread (the pipeline prebuild workers create pipelines too).
VKAPI_ATTR VkResult VKAPI_CALL CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache,
                                                       uint32_t count,
                                                       const VkGraphicsPipelineCreateInfo *infos,
                                                       const VkAllocationCallbacks *allocator,
                                                       VkPipeline *pipelines) {
  if (!std::any_of(infos, infos + count,
                   [](const VkGraphicsPipelineCreateInfo &info) { return ReadsBlendConstant(info); })) {
    return g_create_graphics_pipelines(device, cache, count, infos, allocator, pipelines);
  }
  std::vector<VkGraphicsPipelineCreateInfo> patched(infos, infos + count);
  std::vector<std::vector<VkDynamicState>> states(count);
  std::vector<VkPipelineDynamicStateCreateInfo> dynamic(count);
  for (uint32_t i = 0; i < count; ++i) {
    if (!ReadsBlendConstant(patched[i]))
      continue;
    if (const VkPipelineDynamicStateCreateInfo *old = patched[i].pDynamicState) {
      dynamic[i] = *old;
      states[i].assign(old->pDynamicStates, old->pDynamicStates + old->dynamicStateCount);
    } else {
      dynamic[i] = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    }
    if (std::find(states[i].begin(), states[i].end(), VK_DYNAMIC_STATE_BLEND_CONSTANTS) ==
        states[i].end()) {
      states[i].push_back(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
    }
    dynamic[i].dynamicStateCount = uint32_t(states[i].size());
    dynamic[i].pDynamicStates = states[i].data();
    patched[i].pDynamicState = &dynamic[i];
  }
  return g_create_graphics_pipelines(device, cache, count, patched.data(), allocator, pipelines);
}

void SetEnv(const char *name, const std::string &value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

// renut_vulkan_debug_layers: the Vulkan loader enables layers named in the
// environment when the instance is created, and the layers read their
// settings from it too (VK_<LAYER>_<SETTING>).
void EnableVulkanDebugLayers() {
  std::error_code ec;
  const std::filesystem::path logs = std::filesystem::absolute("logs", ec);
  std::filesystem::create_directories(logs / "vulkan_crash", ec);
#if defined(_WIN32)
  constexpr const char *kSeparator = ";";
#else
  constexpr const char *kSeparator = ":";
#endif
  SetEnv("VK_INSTANCE_LAYERS", std::string("VK_LAYER_KHRONOS_validation") + kSeparator +
                                   "VK_LAYER_LUNARG_crash_diagnostic");
  SetEnv("VK_LOADER_LAYERS_ENABLE", "*validation,*crash_diagnostic");
  SetEnv("VK_KHRONOS_VALIDATION_DEBUG_ACTION", "VK_DBG_LAYER_ACTION_LOG_MSG");
  SetEnv("VK_KHRONOS_VALIDATION_REPORT_FLAGS", "error,warn");
  SetEnv("VK_KHRONOS_VALIDATION_LOG_FILENAME", (logs / "vulkan_validation.log").string());
  // Crash diagnostic layer (its manifest's names): where the GPU stopped, and
  // semaphores too (a GPU hang waiting on one never signalled).
  SetEnv("CDL_OUTPUT_PATH", (logs / "vulkan_crash").string());
  SetEnv("CDL_TRACK_SEMAPHORES", "1");
  SetEnv("CDL_DUMP_QUEUE_SUBMITS", "all");
  SetEnv("CDL_LOG_FILE", (logs / "vulkan_crash" / "cdl.log").string());
  RGPU_WARN("Vulkan debug layers requested (renut_vulkan_debug_layers): validation to {}, "
            "crash dumps to {}",
            (logs / "vulkan_validation.log").string(), (logs / "vulkan_crash").string());
}

// After plume loaded the Vulkan functions (plume::CreateVulkanInterface).
void RouteVulkanPipelineCreation() {
  if (!vkCreateGraphicsPipelines || vkCreateGraphicsPipelines == CreateGraphicsPipelines)
    return;
  g_create_graphics_pipelines = vkCreateGraphicsPipelines;
  vkCreateGraphicsPipelines = CreateGraphicsPipelines;
}

} // namespace

// banjo-nx (2026-10-19, CPU proposal 5): ActiveBackend() is inline (backend.h), a byte load after the first call.
namespace detail {
uint8_t g_backend_plus1 = 0;
Backend LatchBackend() {
  static const Backend backend = ResolveBackend();
  g_backend_plus1 = uint8_t(uint8_t(backend) + 1);
  return backend;
}
}  // namespace detail

const char *BackendName(Backend backend) {
  return backend == Backend::Vulkan ? "Vulkan" : backend == Backend::Deko3D ? "deko3d" : "D3D12";
}

plume::RenderShaderFormat HostShaderFormat() {
  if (IsDeko3D())
    return plume::RenderShaderFormat::DEKO3D;
  return IsVulkan() ? plume::RenderShaderFormat::SPIRV : plume::RenderShaderFormat::DXIL;
}

std::unique_ptr<plume::RenderInterface> CreateRenderInterface() {
#if defined(PLUME_DEKO3D) && BANJO_SWITCH_NO_VULKAN
  detail::LatchBackend();  // port 1491: ActiveBackend() is a constant here; the line about another choice
#endif
#if defined(PLUME_DEKO3D)
  if (IsDeko3D()) {
    // banjo-nx: the DKSH cache (variants compiled before, on the PC or by this console) before the device exists.
    banjo::renut_gpu::deko3d::InstallShaderCache();
    return plume::CreateDeko3DInterface();
  }
#endif
#if defined(_WIN32)
  if (!IsVulkan()) {
    if (REXCVAR_GET(renut_gpu_dred))
      EnableDeviceRemovedDiagnostics();
    return plume::CreateD3D12Interface();
  }
#endif
  if (REXCVAR_GET(renut_vulkan_debug_layers))
    EnableVulkanDebugLayers();
  auto render_interface = plume::CreateVulkanInterface();
  if (render_interface)
    RouteVulkanPipelineCreation();
  return render_interface;
}

plume::RenderBufferFlags AddressableBufferFlags() {
  return plume::RenderBufferFlag::DEVICE_ADDRESSABLE |
         (UsesVulkanBindings() ? plume::RenderBufferFlags(plume::RenderBufferFlag::CONSTANT) : 0);
}

plume::RenderBufferFlags StorageBufferFlags() {
  return plume::RenderBufferFlag::UNORDERED_ACCESS |
         (UsesVulkanBindings() ? plume::RenderBufferFlags(plume::RenderBufferFlag::STORAGE) : 0);
}

bool TextureCreated(const plume::RenderTexture *texture) {
  if (!texture)
    return false;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D())
    return static_cast<const plume::Deko3DTexture *>(texture)->valid;
#endif
#if defined(_WIN32)
  if (!IsVulkan())
    return static_cast<const plume::D3D12Texture *>(texture)->d3d != nullptr;
#endif
  return static_cast<const plume::VulkanTexture *>(texture)->vk != VK_NULL_HANDLE;
}

namespace {

// Vulkan has no device-removed query: a fence's status reports a lost
// device. plume's own calls only print their errors to stderr, and after a
// loss acquire and present may go on succeeding, which leaves the screen on
// the last image presented while the game runs on.
bool VulkanDeviceLost(plume::RenderDevice *device) {
  VkDevice vk = static_cast<plume::VulkanDevice *>(device)->vk;
  if (!vk)
    return false;
  // Never submitted: its status is VK_NOT_READY until the device is lost.
  static const VkFence probe = [vk] {
    VkFenceCreateInfo info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    return vkCreateFence(vk, &info, nullptr, &fence) == VK_SUCCESS ? fence : VK_NULL_HANDLE;
  }();
  return probe && vkGetFenceStatus(vk, probe) == VK_ERROR_DEVICE_LOST;
}

} // namespace

bool ReportDeviceLost(plume::RenderDevice *device) {
  static std::atomic<bool> lost{false};
  if (lost.load(std::memory_order_acquire))
    return true;
  if (!device)
    return false;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D()) {
    if (!plume::Deko3DDeviceLost(device) || lost.exchange(true))
      return lost.load();
    RGPU_ERROR("deko3d queue in an error state: the GPU faulted executing an earlier frame; nothing is drawn from "
               "here on (deko3d's messages are in the stderr log)");
    return true;
  }
#endif
  if (IsVulkan()) {
    if (!VulkanDeviceLost(device) || lost.exchange(true))
      return lost.load();
    RGPU_ERROR("Vulkan device lost: the GPU faulted or hung executing an earlier frame; nothing "
               "is drawn from here on (plume's messages are in the stderr log)");
    return true;
  }
#if defined(_WIN32)
  ID3D12Device *d3d = static_cast<plume::D3D12Device *>(device)->d3d;
  if (!d3d)
    return false;
  const HRESULT reason = d3d->GetDeviceRemovedReason();
  if (SUCCEEDED(reason) || lost.exchange(true))
    return lost.load();
  RGPU_ERROR("D3D12 device removed (reason {:08X})", uint32_t(reason));
  LogDeviceRemovedData(d3d);
  return true;
#else
  return false;
#endif
}

GpuMemoryUsage QueryGpuMemory(plume::RenderDevice *device) {
  GpuMemoryUsage usage;
  if (!device)
    return usage;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D()) {
    // deko3d: what the back end made (one memory on the Switch: all of it counts as local).
    const plume::Deko3DStats &st = plume::GetDeko3DStats();
    usage.local_used = st.imageBytes + st.bufferBytes + st.codeBytes + st.commandBytes;
    usage.local_budget = 0;
#if defined(__SWITCH__)
    // banjo-nx (2026-10-22): plume takes deko3d's memory from the malloc heap (memalign), which also holds the guest's
    // memory and everything of the CPU's: the budget is what deko3d holds plus the heap's room left, so "budget left"
    // is that room and the texture rules work here too (render/textures.cpp: banjo_renut_textures_reserve_mb, Renut's
    // backstop at 85 %). With a budget of 0 they never released a host texture on the Switch: loading the town filled
    // the heap (consoles runs of 36z3 and 36z6: std::bad_alloc, 2,903 of 3,090 MB in use, 744 MB of textures).
    // The room is what sbrk has not handed out yet (O(1)); the free pieces inside what it has (mallinfo walks them
    // all) are left out: many are too small for an image, so this errs on the side of releasing earlier.
    {
      const char *top = static_cast<const char *>(sbrk(0));
      const uint64_t room = (top && fake_heap_end > top) ? uint64_t(fake_heap_end - top) : 0;
      usage.local_budget = usage.local_used + room;
    }
#endif
    usage.valid = true;
    return usage;
  }
#endif
#if defined(_WIN32)
  if (!IsVulkan()) {
    IDXGIAdapter1 *adapter = static_cast<plume::D3D12Device *>(device)->adapter;
    IDXGIAdapter3 *adapter3 = nullptr;
    if (!adapter || FAILED(adapter->QueryInterface(IID_PPV_ARGS(&adapter3))) || !adapter3)
      return usage;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{}, shared{};
    usage.valid =
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) &&
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared));
    adapter3->Release();
    usage.local_used = local.CurrentUsage;
    usage.local_budget = local.Budget;
    usage.shared_used = shared.CurrentUsage;
    usage.shared_budget = shared.Budget;
    return usage;
  }
#endif
  VmaAllocator allocator = static_cast<plume::VulkanDevice *>(device)->allocator;
  if (!allocator)
    return usage;
  const VkPhysicalDeviceMemoryProperties *properties = nullptr;
  vmaGetMemoryProperties(allocator, &properties);
  if (!properties)
    return usage;
  VmaBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
  vmaGetHeapBudgets(allocator, budgets);
  for (uint32_t i = 0; i < properties->memoryHeapCount; ++i) {
    const bool local = properties->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    (local ? usage.local_used : usage.shared_used) += budgets[i].usage;
    (local ? usage.local_budget : usage.shared_budget) += budgets[i].budget;
  }
  usage.valid = true;
  return usage;
}

bool SetBlendConstant(plume::RenderCommandList *cmd, const float rgba[4]) {
#if defined(_WIN32)
  if (!IsVulkan()) {
    ID3D12GraphicsCommandList *d3d = static_cast<plume::D3D12CommandList *>(cmd)->d3d;
    if (!d3d)
      return false;
    d3d->OMSetBlendFactor(rgba);
    return true;
  }
#endif
#if defined(PLUME_DEKO3D)
  // banjo-nx: deko3d keeps the constant across pipeline binds (no dynamic state to declare).
  if (IsDeko3D()) {
    if (banjo::renut_gpu::record::SetBlendConstants(cmd, rgba))
      return true;
    return plume::Deko3DSetBlendConstant(cmd, rgba);
  }
#endif
  // Pipelines that read the constant have it as dynamic state
  // (CreateGraphicsPipelines).
  // banjo-nx (banjo_renut_record_worker): on the proxy it is recorded; the worker sets it on the real list.
  if (vkCmdSetBlendConstants && banjo::renut_gpu::record::SetBlendConstants(cmd, rgba))
    return true;
  VkCommandBuffer vk = static_cast<plume::VulkanCommandList *>(cmd)->vk;
  if (!vk || !vkCmdSetBlendConstants)
    return false;
  vkCmdSetBlendConstants(vk, rgba);
  return true;
}

bool GraphicsPipelineCreated(const plume::RenderPipeline *pipeline) {
  if (!pipeline)
    return false;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D())
    return static_cast<const plume::Deko3DGraphicsPipeline *>(pipeline)->valid;
#endif
#if defined(_WIN32)
  if (!IsVulkan())
    return static_cast<const plume::D3D12GraphicsPipeline *>(pipeline)->d3d != nullptr;
#endif
  return static_cast<const plume::VulkanGraphicsPipeline *>(pipeline)->vk != VK_NULL_HANDLE;
}

#if defined(PLUME_DEKO3D)
[[gnu::cold]] const std::vector<uint8_t> &HostShaderDictionary() {
  static const std::vector<uint8_t> &bytes = *new std::vector<uint8_t>([] {  // (never freed: uam's thread may ask while the program ends)
    const char *why = "";
    std::vector<uint8_t> b = UnpackBytes(g_host_shader_dictionary, sizeof(g_host_shader_dictionary), g_host_shader_dictionary_size,
                                         nullptr, &why);
    if (b.empty())
      RGPU_ERROR("The host shaders' dictionary does not unpack ({}): none of them can be made", why);
    return b;
  }());
  return bytes;
}

// Port 1920: a deko3d host shader stored packed (host_shader_blob.h): unpacked for the back end, which keeps the default variant's code
// and, as with the game's own shaders (CreateGameShader), unpacks the text again when a variant needs it, not holding it meanwhile.
[[gnu::cold]] static std::unique_ptr<plume::RenderShader> CreatePackedHostShader(plume::RenderDevice *device, const HostShaderBlob &blob,
                                                                                 const char *name) {
  const std::span<const uint8_t> stored(blob.deko3d, blob.deko3d_size);
  const char *why = "";
  const std::vector<uint8_t> bytes = UnpackHostShader(stored, &why);
  if (bytes.empty()) {
    RGPU_ERROR("Host shader '{}' does not unpack: {}", name, why);
    return nullptr;
  }
  auto shader = device->createShader(bytes.data(), bytes.size(), "main", HostShaderFormat());
  if (shader)
    plume::Deko3DShaderSetGlslLoader(shader.get(), [stored] {
      const char *unused = nullptr;
      const std::vector<uint8_t> again = UnpackHostShader(stored, &unused);
      plume::Deko3DShaderBlob header;
      if (again.size() < sizeof(header))
        return std::string();
      std::memcpy(&header, again.data(), sizeof(header));
      return std::string(reinterpret_cast<const char *>(again.data()) + sizeof(header), header.glslSize);
    });
  return shader;
}
#endif

std::unique_ptr<plume::RenderShader> CreateHostShader(plume::RenderDevice *device,
                                                      const HostShaderBlob &blob,
                                                      const char *name) {
  const bool vulkan = IsVulkan();
  const void *data = vulkan ? static_cast<const void *>(blob.spirv) : blob.dxil;
  size_t size = vulkan ? blob.spirv_size : blob.dxil_size;
  if (IsDeko3D()) {  // banjo-nx
    data = blob.deko3d;
    size = blob.deko3d_size;
  }
  if (!device || !data || size == 0) {
    RGPU_ERROR("Host shader '{}' has no {} blob", name, BackendName(ActiveBackend()));
    return nullptr;
  }
#if defined(PLUME_DEKO3D)
  const bool packed = IsDeko3D() && HostShaderPacked({blob.deko3d, blob.deko3d_size});  // port 1920
  auto shader = packed ? CreatePackedHostShader(device, blob, name) : device->createShader(data, size, "main", HostShaderFormat());
#else
  auto shader = device->createShader(data, size, "main", HostShaderFormat());
#endif
  if (!shader)
    RGPU_ERROR("createShader failed for host shader '{}'", name);
  else
    shader->setName(name);
  return shader;
}

} // namespace renut::gpu
