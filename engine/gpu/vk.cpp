#include "engine/gpu/vk.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>
#include <utility>

#include "engine/paths.hpp"

namespace otaru::gpu {

namespace {

void vk_check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(r) + ")");
}

template <class T>
T info(VkStructureType type) {
    T t{};
    t.sType = type;
    return t;
}

// The first memory type of `bits` that has all of `want` and none of `avoid`; memoryTypeCount: none.
uint32_t memory_type(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (f & want) == want && (f & avoid) == 0) return i;
    }
    return mp.memoryTypeCount;
}

uint32_t host_type(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits) {   // Memory::Host's
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const uint32_t cached = memory_type(mp, bits, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    return cached != mp.memoryTypeCount ? cached : memory_type(mp, bits, hv, 0);
}

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

constexpr uint32_t kMaxSets = 4096, kMaxDescriptors = kMaxSets * 8, kMaxQueries = 4096;   // per flush (4096 timestamps are the most a Mac gives)

// A SPIR-V module with NoContraction on every float add, subtract and multiply (OpFAdd, OpFSub, OpFMul, the vector and matrix products and
// OpDot): each is rounded by itself. A driver that fuses them (Mesa's KosmicKrisp) does so where it likes, so the same line of two shaders,
// or of one shader with another part switched on, gave other last bits.
std::vector<uint32_t> unfused(const std::vector<uint32_t>& in) {
    std::vector<uint32_t> marks;
    std::set<uint32_t> marked;   // `precise` in the source: a second mark is not allowed
    size_t types = 0;   // the first instruction after the decorations: they go in front of it
    for (size_t at = 5; at < in.size();) {
        const uint32_t op = in[at] & 0xFFFF, n = in[at] >> 16;
        if (n == 0 || at + n > in.size()) throw std::runtime_error("bad SPIR-V");
        if (!types && op >= 19 && op <= 39) types = at;   // OpTypeVoid .. OpTypeForwardPointer
        if (op == 71 && n == 3 && in[at + 2] == 42) marked.insert(in[at + 1]);   // OpDecorate %id NoContraction
        if ((op == 129 || op == 131 || op == 133 || (op >= 142 && op <= 148)) && n >= 3 && !marked.contains(in[at + 2]))
            marks.insert(marks.end(), {3u << 16 | 71, in[at + 2], 42});
        at += n;
    }
    std::vector<uint32_t> out(in.begin(), in.begin() + ptrdiff_t(types));
    out.insert(out.end(), marks.begin(), marks.end());
    out.insert(out.end(), in.begin() + ptrdiff_t(types), in.end());
    return out;
}

int device_rank(VkPhysicalDeviceType t) {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 1;
        default: return 0;
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                          VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    std::fprintf(stderr, "[vulkan] %s\n", data->pMessage);
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++*static_cast<std::atomic<uint32_t>*>(user);
    return VK_FALSE;
}

int find_compute_family(VkPhysicalDevice d) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(d, &n, nullptr);
    std::vector<VkQueueFamilyProperties> f(n);
    vkGetPhysicalDeviceQueueFamilyProperties(d, &n, f.data());
    for (uint32_t i = 0; i < n; ++i)
        if (f[i].queueFlags & VK_QUEUE_COMPUTE_BIT) return static_cast<int>(i);
    return -1;
}

}  // namespace

int choose_device(const std::vector<DeviceCandidate>& c) {
    int best = -1;
    for (int i = 0; i < static_cast<int>(c.size()); ++i) {
        if (!c[i].has_compute_queue || c[i].api_version < VK_API_VERSION_1_3) continue;
        if (best < 0 || device_rank(c[i].type) > device_rank(c[best].type)) best = i;
    }
    return best;
}

std::filesystem::path shader_path(const std::string& name) { return resource_dir() / "shaders" / (name + ".spv"); }

// ---------------------------------------------------------------- Context

Context::Context(bool validation, bool present) {
    try {
        const char* layer = "VK_LAYER_KHRONOS_validation";
        std::vector<const char*> inst_ext;
        if (validation) inst_ext.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (present) {
            inst_ext.push_back("VK_KHR_surface");
            inst_ext.push_back(kWindowSurface);
        }
        if (validation) {
            uint32_t n = 0;
            vkEnumerateInstanceLayerProperties(&n, nullptr);
            std::vector<VkLayerProperties> layers(n);
            vkEnumerateInstanceLayerProperties(&n, layers.data());
            bool found = std::any_of(layers.begin(), layers.end(),
                                     [&](const VkLayerProperties& p) { return std::strcmp(p.layerName, layer) == 0; });
            if (!found) throw std::runtime_error("validation requested but VK_LAYER_KHRONOS_validation is not installed");
        }

        auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "OTARU";
        app.apiVersion = VK_API_VERSION_1_3;
        auto ici = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        ici.pApplicationInfo = &app;
        if (validation) {
            ici.enabledLayerCount = 1;
            ici.ppEnabledLayerNames = &layer;
        }
        ici.enabledExtensionCount = uint32_t(inst_ext.size());
        ici.ppEnabledExtensionNames = inst_ext.data();
        vk_check(vkCreateInstance(&ici, nullptr, &instance_), "vkCreateInstance");

        if (validation) {
            auto mci = info<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
            mci.messageSeverity =
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mci.pfnUserCallback = on_message;
            mci.pUserData = &errors_;
            auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
            if (!create) throw std::runtime_error("vkCreateDebugUtilsMessengerEXT not available");
            vk_check(create(instance_, &mci, nullptr, &messenger_), "vkCreateDebugUtilsMessengerEXT");
        }

        uint32_t count = 0;
        vk_check(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> devices(count);
        vk_check(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");
        std::vector<DeviceCandidate> cands;
        for (VkPhysicalDevice d : devices) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            cands.push_back({p.deviceName, p.deviceType, p.apiVersion, find_compute_family(d) >= 0});
        }
        int pick = choose_device(cands);
        if (pick < 0) throw std::runtime_error("no Vulkan 1.3 device with a compute queue");
        physical_ = devices[pick];
        device_name_ = cands[pick].name;
        device_type_ = cands[pick].type;
        queue_family_ = static_cast<uint32_t>(find_compute_family(physical_));

        uint32_t n_ext = 0;
        vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n_ext, nullptr);
        std::vector<VkExtensionProperties> exts(n_ext);
        vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n_ext, exts.data());
        has_memory_budget_ = std::any_of(exts.begin(), exts.end(), [](const VkExtensionProperties& e) {
            return std::strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0;
        });
        std::vector<const char*> dev_ext;
        if (has_memory_budget_) dev_ext.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        if (present) {
            const bool has_swapchain = std::any_of(exts.begin(), exts.end(), [](const VkExtensionProperties& e) {
                return std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
            });
            if (!has_swapchain) throw std::runtime_error("the device does not support VK_KHR_swapchain");
            dev_ext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        }

        float prio = 1.0f;
        auto qci = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        qci.queueFamilyIndex = queue_family_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        auto dci = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = uint32_t(dev_ext.size());
        dci.ppEnabledExtensionNames = dev_ext.data();
        vk_check(vkCreateDevice(physical_, &dci, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physical_, &props);
        max_storage_range_ = props.limits.maxStorageBufferRange;
        max_shared_ = props.limits.maxComputeSharedMemorySize;
        max_invocations_ = props.limits.maxComputeWorkGroupInvocations;
        max_size_x_ = props.limits.maxComputeWorkGroupSize[0];
        auto driver = info<VkPhysicalDeviceDriverProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES);
        auto props2 = info<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        props2.pNext = &driver;
        vkGetPhysicalDeviceProperties2(physical_, &props2);
        unfuse_ = driver.driverID == VK_DRIVER_ID_MESA_KOSMICKRISP;

        timestamp_ms_ = double(props.limits.timestampPeriod) * 1e-6;
        uint32_t n_fam = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n_fam, nullptr);
        std::vector<VkQueueFamilyProperties> fam(n_fam);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n_fam, fam.data());
        const uint32_t bits = fam[queue_family_].timestampValidBits;
        timestamp_mask_ = bits >= 64 ? ~0ull : (1ull << bits) - 1;
        auto qpci = info<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = kMaxQueries;
        vk_check(vkCreateQueryPool(device_, &qpci, nullptr, &queries_), "vkCreateQueryPool");

        auto cpi = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpi.queueFamilyIndex = queue_family_;
        vk_check(vkCreateCommandPool(device_, &cpi, nullptr, &cmd_pool_), "vkCreateCommandPool");
        auto cbai = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        cbai.commandPool = cmd_pool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(device_, &cbai, &cmd_), "vkAllocateCommandBuffers");
        auto fci = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        vk_check(vkCreateFence(device_, &fci, nullptr, &fence_), "vkCreateFence");
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxDescriptors};
        auto dpci = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dpci.maxSets = kMaxSets;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &ps;
        vk_check(vkCreateDescriptorPool(device_, &dpci, nullptr, &set_pool_), "vkCreateDescriptorPool");
    } catch (...) {
        cleanup();
        throw;
    }
}

void Context::cleanup() {
    if (device_) {
        vkDestroyDescriptorPool(device_, set_pool_, nullptr);
        vkDestroyFence(device_, fence_, nullptr);
        vkDestroyCommandPool(device_, cmd_pool_, nullptr);   // frees cmd_
        vkDestroyQueryPool(device_, queries_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (messenger_) {
        auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        destroy(instance_, messenger_, nullptr);
    }
    if (instance_) vkDestroyInstance(instance_, nullptr);
    device_ = VK_NULL_HANDLE;
    messenger_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
}

Context::~Context() {
    flush_quietly();
    cleanup();
}

void Context::set_profiling(bool on) {
    if (on && timestamp_mask_ == 0) throw std::runtime_error("the compute queue has no timestamp support");
    flush();   // a batch is either all timed or not at all
    profiling_ = on;
}

std::vector<ProfileRecord> Context::take_profile() {
    flush();
    std::vector<ProfileRecord> r = std::move(records_);
    records_.clear();
    return r;
}

void Context::reset_peaks() {
    counters_.device_peak = counters_.device_bytes;
    counters_.host_peak = counters_.host_bytes;
}

bool Context::memory_budget(uint64_t& usage, uint64_t& budget) const {
    usage = budget = 0;
    if (!has_memory_budget_) return false;
    auto b = info<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
    auto p = info<VkPhysicalDeviceMemoryProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
    p.pNext = &b;
    vkGetPhysicalDeviceMemoryProperties2(physical_, &p);
    for (uint32_t h = 0; h < p.memoryProperties.memoryHeapCount; ++h)
        if (p.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            usage += b.heapUsage[h];
            budget += b.heapBudget[h];
        }
    if (const std::optional<uint64_t> more = shared_memory_free()) {   // the Mac's driver counts only untouched pages as free: 1.8 of 28 GB
        uint64_t heap = 0;
        for (uint32_t h = 0; h < p.memoryProperties.memoryHeapCount; ++h) heap += p.memoryProperties.memoryHeaps[h].size;
        usage = counters_.device_bytes;
        budget = std::min(heap, usage + *more);
    }
    if (budget_limit_) budget = std::min(budget, budget_limit_);
    return true;
}

void Context::watch_card() {
    if (card_opening_.valid() || card_at_) return;
    auto id = info<VkPhysicalDeviceIDProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES);
    auto p = info<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    p.pNext = &id;
    vkGetPhysicalDeviceProperties2(physical_, &p);
    card_opening_ = std::async(std::launch::async, [id] { return id.deviceLUIDValid ? std::make_unique<CardUse>(id.deviceLUID) : nullptr; });
}

Context::Card Context::card() {
    const auto now = Clock::now();
    if (faults_.others && card_at_) return {card_.bytes, faults_.others};
    if (card_at_ && now - *card_at_ < std::chrono::seconds(1)) return card_;
    if (!card_at_) {
        watch_card();
        card_use_ = card_opening_.get();
        VkPhysicalDeviceMemoryProperties m;
        vkGetPhysicalDeviceMemoryProperties(physical_, &m);
        for (uint32_t h = 0; h < m.memoryHeapCount; ++h)
            if (m.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) card_.bytes += m.memoryHeaps[h].size;
    }
    card_at_ = now;
    uint64_t usage = 0, budget = 0;
    if (!memory_budget(usage, budget)) usage = counters_.device_bytes;
    card_.others = card_use_ ? card_use_->read() : std::nullopt;
    if (card_.others) *card_.others -= std::min(*card_.others, usage);
    return faults_.others ? Card{card_.bytes, faults_.others} : card_;
}

bool Context::host_room(uint64_t bytes) const {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physical_, &mp);
    const uint32_t type = host_type(mp, ~0u);
    const bool on_card = type == mp.memoryTypeCount || (mp.memoryHeaps[mp.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
    return !faults_.no_host_room && !on_card && system_memory_for(bytes);
}

std::string Context::scope_label(const std::string& name) const {
    std::string p;
    for (const auto& s : scopes_) p += s + "/";
    return p + name;
}

VkCommandBuffer Context::record(uint32_t descriptors) {
    rethrow_deferred();
    if (kMac && profiling_) flush();   // Metal gives no times inside a batch (all alike): one command a batch, timed as a whole
    if (pending_ && (sets_used_ + (descriptors ? 1 : 0) > kMaxSets || descriptors_used_ + descriptors > kMaxDescriptors ||
                     (profiling_ && queries_used_ + 2 > kMaxQueries)))
        flush();
    if (!pending_) {
        vk_check(vkResetCommandBuffer(cmd_, 0), "vkResetCommandBuffer");
        auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(cmd_, &bi), "vkBeginCommandBuffer");
        if (profiling_) vkCmdResetQueryPool(cmd_, queries_, 0, kMaxQueries);
        pending_ = true;
    }
    return cmd_;
}

VkDescriptorSet Context::alloc_set(VkDescriptorSetLayout layout, uint32_t descriptors) {
    auto dsai = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = set_pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &layout;
    VkDescriptorSet set;
    vk_check(vkAllocateDescriptorSets(device_, &dsai, &set), "vkAllocateDescriptorSets");
    ++sets_used_;
    descriptors_used_ += descriptors;
    return set;
}

uint32_t Context::profile_begin(VkCommandBuffer cmd) {
    if (!profiling_) return UINT32_MAX;
    const uint32_t q = queries_used_;
    queries_used_ += 2;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, q);
    return q;
}

void Context::profile_end(VkCommandBuffer cmd, uint32_t query, const std::string& name, double wall_ms) {
    if (query == UINT32_MAX) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, query + 1);
    pending_records_.push_back({query, scope_label(name), wall_ms});
}

void Context::flush() {
    rethrow_deferred();
    if (!pending_) return;
    // Whatever happens below, the batch is over: nothing is recording and the pools and bookkeeping start again.
    const auto done = [&] {
        pending_ = false;
        pending_records_.clear();
        sets_used_ = descriptors_used_ = queries_used_ = 0;
    };
    try {
        // Shader and transfer writes become visible to the host reads that follow the wait.
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vk_check(vkEndCommandBuffer(cmd_), "vkEndCommandBuffer");
        if (faults_.submit && --faults_.submit == 0) vk_check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "vkQueueSubmit (test)");
        auto si = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd_;
        const auto t0 = Clock::now();
        vk_check(vkQueueSubmit(queue_, 1, &si, fence_), "vkQueueSubmit");
        vk_check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        const double batch_ms = ms_since(t0);
        vk_check(vkResetFences(device_, 1, &fence_), "vkResetFences");
        ++counters_.submits;
        vk_check(vkResetDescriptorPool(device_, set_pool_, 0), "vkResetDescriptorPool");
        if (!pending_records_.empty()) {
            std::vector<uint64_t> t(queries_used_);
            vk_check(vkGetQueryPoolResults(device_, queries_, 0, queries_used_, t.size() * sizeof(uint64_t), t.data(),
                                           sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                     "vkGetQueryPoolResults");
            for (auto& r : pending_records_)
                records_.push_back({std::move(r.label),
                                    kMac ? batch_ms : double((t[r.query + 1] - t[r.query]) & timestamp_mask_) * timestamp_ms_, r.wall_ms});
        }
    } catch (...) {
        done();
        throw;
    }
    done();
}

void Context::rethrow_deferred() {
    if (!deferred_) return;
    std::rethrow_exception(std::exchange(deferred_, nullptr));
}

// A destructor cannot throw: keep the error and throw it from the next flush() or record(), so data() or the next
// dispatch reports it instead of handing out stale memory.
void Context::flush_quietly() noexcept {
    try {
        flush();
    } catch (...) {
        deferred_ = std::current_exception();
    }
}

// ---------------------------------------------------------------- Buffer

Buffer::Buffer(Context& ctx, VkDeviceSize bytes, Memory memory) : ctx_(ctx), kind_(memory), size_(bytes) {
    if (bytes > ctx.max_storage_buffer_range())
        throw std::runtime_error("buffer of " + std::to_string(bytes) + " bytes exceeds maxStorageBufferRange " +
                                 std::to_string(ctx.max_storage_buffer_range()));
    VkDevice dev = ctx_.device();
    try {
        auto bci = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bci.size = bytes;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        vk_check(vkCreateBuffer(dev, &bci, nullptr, &buffer_), "vkCreateBuffer");

        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, buffer_, &req);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(ctx_.physical(), &mp);
        uint32_t type;
        if (memory == Memory::Host) {
            if (ctx_.faults_.host_max && bytes > ctx_.faults_.host_max) vk_check(VK_ERROR_OUT_OF_HOST_MEMORY, "vkAllocateMemory (test)");
            type = host_type(mp, req.memoryTypeBits);
            if (type == mp.memoryTypeCount) throw std::runtime_error("no HOST_VISIBLE|HOST_COHERENT memory type");
        } else {
            // Prefer plain video memory so the small host-visible (ReBAR) window stays free.
            type = memory_type(mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            if (type == mp.memoryTypeCount) type = memory_type(mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
            if (type == mp.memoryTypeCount) throw std::runtime_error("no DEVICE_LOCAL memory type");
        }

        auto mai = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        const VkResult got = vkAllocateMemory(dev, &mai, nullptr, &memory_);
        if (got == VK_ERROR_OUT_OF_DEVICE_MEMORY && memory == Memory::Device) throw GpuMemoryShort("vkAllocateMemory failed (VkResult -2)");
        vk_check(got, "vkAllocateMemory");
        vk_check(vkBindBufferMemory(dev, buffer_, memory_, 0), "vkBindBufferMemory");
        if (memory == Memory::Host) vk_check(vkMapMemory(dev, memory_, 0, VK_WHOLE_SIZE, 0, &mapped_), "vkMapMemory");
    } catch (...) {
        vkFreeMemory(dev, memory_, nullptr);
        vkDestroyBuffer(dev, buffer_, nullptr);
        throw;
    }
    Counters& c = ctx_.counters_;
    ++c.allocations;
    uint64_t& bytes_now = memory == Memory::Device ? c.device_bytes : c.host_bytes;
    uint64_t& peak = memory == Memory::Device ? c.device_peak : c.host_peak;
    bytes_now += size_;
    peak = std::max(peak, bytes_now);
}

Buffer::~Buffer() {
    ctx_.flush_quietly();   // recorded commands may still use this buffer
    (kind_ == Memory::Device ? ctx_.counters_.device_bytes : ctx_.counters_.host_bytes) -= size_;
    vkFreeMemory(ctx_.device(), memory_, nullptr);  // also unmaps
    vkDestroyBuffer(ctx_.device(), buffer_, nullptr);
}

void copy_buffer(Context& ctx, Buffer& src, Buffer& dst, VkDeviceSize bytes) { copy_buffer(ctx, src, dst, bytes, 0, 0); }

void copy_buffer(Context& ctx, const Buffer& src, Buffer& dst, VkDeviceSize bytes, VkDeviceSize src_offset, VkDeviceSize dst_offset) {
    if (src_offset > src.size() || bytes > src.size() - src_offset || dst_offset > dst.size() || bytes > dst.size() - dst_offset)
        throw std::runtime_error("copy_buffer: range exceeds a buffer");
    const auto t0 = Clock::now();
    VkCommandBuffer cmd = ctx.record(0);
    // Earlier copies are in the source stages too, so a copy that reads what the one before wrote is ordered.
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                           VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    VkBufferCopy region{src_offset, dst_offset, bytes};
    const uint32_t q = ctx.profile_begin(cmd);
    vkCmdCopyBuffer(cmd, src.handle(), dst.handle(), 1, &region);
    ctx.profile_end(cmd, q, "copy", ms_since(t0));
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, nullptr, 0,
                         nullptr);
    ++ctx.counters_.copies;
}

// ---------------------------------------------------------------- Kernel

Kernel::Kernel(Context& ctx, const std::filesystem::path& spv, uint32_t buffer_count, uint32_t push_bytes,
               std::optional<uint32_t> constant0)
    : ctx_(ctx), buffer_count_(buffer_count), push_bytes_(push_bytes), name_(utf8_of(spv.stem().native())) {
    VkDevice dev = ctx_.device();
    try {
        std::ifstream f(spv, std::ios::binary | std::ios::ate);
        if (!f) throw std::runtime_error("cannot open shader " + utf8_of(spv.native()));
        std::streamsize bytes = f.tellg();
        if (bytes <= 0 || bytes % 4 != 0) throw std::runtime_error("bad SPIR-V size: " + utf8_of(spv.native()));
        std::vector<uint32_t> code(static_cast<size_t>(bytes) / 4);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(code.data()), bytes);
        if (!f) throw std::runtime_error("cannot read shader " + utf8_of(spv.native()));
        if (ctx_.unfuse()) code = unfused(code);

        auto smci = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = code.size() * 4;
        smci.pCode = code.data();
        vk_check(vkCreateShaderModule(dev, &smci, nullptr, &shader_), "vkCreateShaderModule");

        std::vector<VkDescriptorSetLayoutBinding> binds(buffer_count_);
        for (uint32_t i = 0; i < buffer_count_; ++i)
            binds[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto dslci = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        dslci.bindingCount = buffer_count_;
        dslci.pBindings = binds.data();
        vk_check(vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &set_layout_), "vkCreateDescriptorSetLayout");

        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes_};
        auto plci = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &set_layout_;
        plci.pushConstantRangeCount = push_bytes_ ? 1 : 0;
        plci.pPushConstantRanges = &pcr;
        vk_check(vkCreatePipelineLayout(dev, &plci, nullptr, &pipeline_layout_), "vkCreatePipelineLayout");

        auto cpci = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                      shader_, "main", nullptr};
        const VkSpecializationMapEntry entry{0, 0, sizeof(uint32_t)};
        const VkSpecializationInfo spec{1, &entry, sizeof(uint32_t), constant0 ? &*constant0 : nullptr};
        if (constant0) cpci.stage.pSpecializationInfo = &spec;
        cpci.layout = pipeline_layout_;
        cpci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;   // DispatchArea
        vk_check(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline_),
                 "vkCreateComputePipelines");
    } catch (...) {
        cleanup();
        throw;
    }
}

// Destroying VK_NULL_HANDLE is a no-op, so this is safe on a partly built Kernel.
void Kernel::cleanup() {
    VkDevice dev = ctx_.device();
    vkDestroyPipeline(dev, pipeline_, nullptr);
    vkDestroyPipelineLayout(dev, pipeline_layout_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    vkDestroyShaderModule(dev, shader_, nullptr);
}

Kernel::~Kernel() {
    ctx_.flush_quietly();   // recorded commands may still use the pipeline
    cleanup();
}

void Kernel::dispatch(std::span<Buffer* const> buffers, const void* push, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (buffers.size() != buffer_count_) throw std::runtime_error("Kernel::dispatch: wrong buffer count");
    const auto t0 = Clock::now();
    VkCommandBuffer cmd = ctx_.record(buffer_count_);
    VkDescriptorSet set = ctx_.alloc_set(set_layout_, buffer_count_);

    std::vector<VkDescriptorBufferInfo> infos(buffer_count_);
    std::vector<VkWriteDescriptorSet> writes(buffer_count_);
    for (uint32_t i = 0; i < buffer_count_; ++i) {
        infos[i] = {buffers[i]->handle(), 0, VK_WHOLE_SIZE};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, i, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
    }
    vkUpdateDescriptorSets(ctx_.device(), buffer_count_, writes.data(), 0, nullptr);

    // Earlier shader and copy writes are visible to this dispatch's reads and writes.
    VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &pre, 0, nullptr, 0, nullptr);
    const uint32_t q = ctx_.profile_begin(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_, 0, 1, &set, 0, nullptr);
    if (push_bytes_) vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes_, push);
    if (const auto& a = ctx_.area_; a[2]) vkCmdDispatchBase(cmd, a[0], a[1], 0, a[2], a[3], 1);
    else vkCmdDispatch(cmd, gx, gy, gz);
    ctx_.profile_end(cmd, q, name_, ms_since(t0));
    ++ctx_.counters_.dispatches;
}

}  // namespace otaru::gpu
