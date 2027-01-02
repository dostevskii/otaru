#pragma once
#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/gpu/card_use.hpp"

namespace otaru::gpu {

struct DeviceCandidate {
    std::string name;
    VkPhysicalDeviceType type;
    uint32_t api_version;
    bool has_compute_queue;
};

// Order of preference: discrete > integrated > virtual > cpu.
// Candidates without a compute queue or with api_version < 1.3 are excluded. Returns -1 if none remain.
int choose_device(const std::vector<DeviceCandidate>& c);

// One timed command (Context::set_profiling). label = scope path + "/" + shader name ("copy" for copy_buffer).
struct ProfileRecord {
    std::string label;
    double gpu_ms;    // timestamp delta around the command; -1: no GPU command
    double wall_ms;   // CPU time of the call: recording only, the submit and wait happen in Context::flush()
};

// Always on. *_bytes are the sizes of the live Buffers; *_peak the highest value since construction or reset_peaks().
struct Counters {
    uint64_t submits = 0, dispatches = 0, copies = 0, allocations = 0;
    uint64_t device_bytes = 0, device_peak = 0, host_bytes = 0, host_peak = 0;
};

class Buffer;

// A render that would take more GPU memory than the budget leaves (P23b-R10, Mist::apply; thrown before allocating), or a Device Buffer
// the driver had no memory for (VK_ERROR_OUT_OF_DEVICE_MEMORY; plan 31).
class GpuMemoryShort : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Dispatches and copies are only recorded into one command buffer per Context; they run when the host needs the
// result: Buffer::data(), ~Buffer, ~Kernel, ~Context, a full descriptor or timestamp pool, take_profile() and flush().
// A Context, and everything made on it (Kernel, Buffer, copy_buffer), is used by one thread at a time.
class Context {
public:
    // Throws std::runtime_error on failure. validation=true enables VK_LAYER_KHRONOS_validation and a debug messenger.
    // present=true also enables VK_KHR_surface + the system's own (kWindowSurface) and VK_KHR_swapchain (display::Presenter).
    explicit Context(bool validation, bool present = false);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    VkInstance instance() const { return instance_; }
    VkDevice device() const { return device_; }
    VkPhysicalDevice physical() const { return physical_; }
    VkQueue queue() const { return queue_; }
    uint32_t queue_family() const { return queue_family_; }
    const std::string& device_name() const { return device_name_; }
    VkPhysicalDeviceType device_type() const { return device_type_; }
    uint32_t validation_errors() const { return errors_; }  // number of ERROR severity messages
    uint64_t max_storage_buffer_range() const { return max_storage_range_; }
    uint32_t max_compute_shared_memory() const { return max_shared_; }   // maxComputeSharedMemorySize in bytes
    uint32_t max_compute_invocations() const { return max_invocations_; }   // maxComputeWorkGroupInvocations
    uint32_t max_compute_size_x() const { return max_size_x_; }   // maxComputeWorkGroupSize[0]
    bool unfuse() const { return unfuse_; }   // the driver fuses multiply and add where it likes: Kernel marks the shaders

    // Submits the recorded commands (if any), waits, resets the per-flush descriptor pool and resolves the timestamps.
    void flush();
    bool pending() const { return pending_; }
    // The shared command buffer, for recording outside the engine (the canvas copy into a swapchain image).
    // The commands run at the next flush().
    VkCommandBuffer commands() { return record(0); }

    // Timestamps around every dispatch and copy; off by default (then no timestamp is written). Flushes first.
    void set_profiling(bool on);
    bool profiling() const { return profiling_; }
    std::vector<ProfileRecord> take_profile();   // flushes, then returns and clears
    const Counters& counters() const { return counters_; }
    void reset_peaks();                          // device_peak = device_bytes, host_peak = host_bytes
    // VK_EXT_memory_budget (enabled when present): sums over the DEVICE_LOCAL heaps. False when the extension is absent.
    bool memory_budget(uint64_t& usage, uint64_t& budget) const;
    // Tests only (P23b-R10): memory_budget's budget becomes min(the driver's, bytes); 0 turns the limit off.
    void limit_budget_for_test(uint64_t bytes) { budget_limit_ = bytes; }
    // The card's own memory (the DEVICE_LOCAL heaps) and what the other programs hold of it (CardUse less our own usage; nullopt: not known),
    // asked again when the last answer is a second old. The first call waits for the counter, about 150 ms, unless watch_card() ran before (plan 31)
    struct Card {
        uint64_t bytes = 0;
        std::optional<uint64_t> others;
    };
    Card card();
    void watch_card();   // opens the counter on another thread; returns at once
    // True when `bytes` in Host Buffers would be off the card and leave the PC room (system_memory_for)
    bool host_room(uint64_t bytes) const;
    // Tests only (plan 31 task 8): what is said or fails instead of the real thing
    struct Faults {
        std::optional<uint64_t> others;   // card()'s
        bool no_host_room = false;        // host_room() is false
        uint64_t host_max = 0;            // a Host Buffer of more bytes fails; 0: none
        int submit = 0;                   // this submit from now fails (1: the next), then 0 again; 0: none
    };
    Faults& faults_for_test() { return faults_; }

private:
    friend class Buffer;
    friend class Kernel;
    friend class ProfileScope;
    friend void copy_buffer(Context&, const Buffer&, Buffer&, VkDeviceSize, VkDeviceSize, VkDeviceSize);
    // The shared command buffer, begun on first use. Flushes first when `descriptors` more would overflow the descriptor
    // pool (or a timestamp pair the query pool); `descriptors` is 0 for a copy.
    VkCommandBuffer record(uint32_t descriptors);
    VkDescriptorSet alloc_set(VkDescriptorSetLayout layout, uint32_t descriptors);
    uint32_t profile_begin(VkCommandBuffer cmd);   // first timestamp, returns its query (UINT32_MAX when off)
    void profile_end(VkCommandBuffer cmd, uint32_t query, const std::string& name, double wall_ms);   // second timestamp
    void flush_quietly() noexcept;             // for destructors: a failure is kept and thrown by the next flush() or record()
    void rethrow_deferred();
    std::string scope_label(const std::string& name) const;
    void cleanup();
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    std::string device_name_;
    VkPhysicalDeviceType device_type_ = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint64_t max_storage_range_ = 0;
    uint32_t max_shared_ = 0;
    uint32_t max_invocations_ = 0;
    uint32_t max_size_x_ = 0;
    bool unfuse_ = false;
    std::atomic<uint32_t> errors_{0};
    bool profiling_ = false;
    bool has_memory_budget_ = false;
    uint64_t budget_limit_ = 0;   // limit_budget_for_test, 0: off
    std::future<std::unique_ptr<CardUse>> card_opening_;
    std::unique_ptr<CardUse> card_use_;   // null: no counter
    std::optional<std::chrono::steady_clock::time_point> card_at_;   // when card_ was asked
    Card card_;
    Faults faults_;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkDescriptorPool set_pool_ = VK_NULL_HANDLE;   // reset at every flush
    bool pending_ = false;                          // cmd_ is recording
    std::exception_ptr deferred_;                   // error of a flush inside a destructor
    uint32_t sets_used_ = 0, descriptors_used_ = 0, queries_used_ = 0;
    struct PendingRecord {
        uint32_t query;
        std::string label;
        double wall_ms;
    };
    std::vector<PendingRecord> pending_records_;
    double timestamp_ms_ = 0;       // timestampPeriod in ms
    uint64_t timestamp_mask_ = 0;   // valid timestamp bits of the queue family
    std::vector<std::string> scopes_;
    std::vector<ProfileRecord> records_;
    Counters counters_;
    friend class DispatchArea;
    std::array<uint32_t, 4> area_{};   // DispatchArea: first group x, y, group count x, y; a count of 0: off
};

// While it lives, every Kernel::dispatch runs the workgroups [x, x + nx) x [y, y + ny) instead of its own count from (0, 0): the same
// pipeline and the same invocation ids as in the whole dispatch, so the same bits. Only for kernels with one invocation per pixel (not
// a reduction, a recursive blur or an FFT).
class DispatchArea {
public:
    DispatchArea(Context& ctx, uint32_t x, uint32_t y, uint32_t nx, uint32_t ny) : ctx_(ctx) { ctx_.area_ = {x, y, nx, ny}; }
    ~DispatchArea() { ctx_.area_ = {}; }
    DispatchArea(const DispatchArea&) = delete;
    DispatchArea& operator=(const DispatchArea&) = delete;

private:
    Context& ctx_;
};

// RAII scope name for the profile labels ("expose" then "halation" gives "expose/halation/<shader>"). Cheap when profiling is off.
class ProfileScope {
public:
    ProfileScope(Context& ctx, std::string name) : ctx_(ctx) { ctx_.scopes_.push_back(std::move(name)); }
    ~ProfileScope() { ctx_.scopes_.pop_back(); }
    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;

private:
    Context& ctx_;
};

// Host: HOST_VISIBLE|HOST_COHERENT (HOST_CACHED preferred when available), mapped on creation.
// Device: DEVICE_LOCAL (a type without HOST_VISIBLE preferred), not mapped (data() == nullptr).
enum class Memory { Host, Device };

// Storage buffer that is also a transfer source and destination (see copy_buffer).
class Buffer {
public:
    // Throws std::runtime_error if bytes exceeds Context::max_storage_buffer_range(), before allocating.
    Buffer(Context& ctx, VkDeviceSize bytes, Memory memory = Memory::Host);
    ~Buffer();
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    // Flushes the context first when commands are pending, so host reads and writes see finished work. Re-call it after
    // recording a dispatch or copy that writes this buffer: an older pointer shows the contents before that command.
    void* data() {
        if (ctx_.pending()) ctx_.flush();
        return mapped_;
    }
    VkBuffer handle() const { return buffer_; }
    VkDeviceSize size() const { return size_; }
    Memory memory() const { return kind_; }

private:
    Context& ctx_;
    Memory kind_;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    void* mapped_ = nullptr;
    VkDeviceSize size_;
};

// Compute pipeline with buffer_count storage buffers (binding 0..N-1) and a push constant block.
class Kernel {
public:
    // constant0: the shader's specialization constant 0 (a 32-bit one); without it the shader's own value.
    Kernel(Context& ctx, const std::filesystem::path& spv, uint32_t buffer_count, uint32_t push_bytes,
           std::optional<uint32_t> constant0 = std::nullopt);
    ~Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;

    // Records barrier + bind + push + dispatch into the context's command buffer; does not submit.
    void dispatch(std::span<Buffer* const> buffers, const void* push,
                  uint32_t groups_x, uint32_t groups_y = 1, uint32_t groups_z = 1);

private:
    void cleanup();
    Context& ctx_;
    uint32_t buffer_count_;
    uint32_t push_bytes_;
    std::string name_;   // shader file name without extension, for the profile labels
    VkShaderModule shader_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

// Records vkCmdCopyBuffer of the first `bytes` bytes with a barrier on each side; does not submit (like Kernel::dispatch).
void copy_buffer(Context& ctx, Buffer& src, Buffer& dst, VkDeviceSize bytes);
// The same for the `bytes` bytes at src_offset of src into dst at dst_offset (a region, e.g. one pixel).
void copy_buffer(Context& ctx, const Buffer& src, Buffer& dst, VkDeviceSize bytes, VkDeviceSize src_offset, VkDeviceSize dst_offset);

// resource_dir() / "shaders" / (name + ".spv")
std::filesystem::path shader_path(const std::string& name);

}  // namespace otaru::gpu
