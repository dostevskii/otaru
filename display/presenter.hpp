#pragma once
// Shows Canvas::pixels() in a window (P6-R6): a B8G8R8A8_UNORM / SRGB_NONLINEAR swapchain (MAILBOX when offered, else
// FIFO), filled by a buffer-to-image copy that is recorded into the context's shared command buffer.
#include <cstdint>
#include <vector>

#include "engine/gpu/vk.hpp"

namespace otaru::display {

// The surface of a native window (presenter_win.cpp, presenter_mac.cpp)
VkResult create_surface(VkInstance instance, uintptr_t native_window, VkSurfaceKHR* surface);

class Presenter {
public:
    // ctx made with present = true. Throws std::runtime_error when the context's queue cannot present to the window
    // or the surface lacks B8G8R8A8_UNORM + SRGB_NONLINEAR. native_window: an HWND on Windows (QWidget::winId()), a CAMetalLayer on a Mac.
    Presenter(gpu::Context& ctx, uintptr_t native_window);
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    // Recreates the swapchain when the surface's current extent differs from it; returns that extent, {0, 0} when the
    // client area is empty (a minimised top-level window): then nothing may be presented.
    VkExtent2D ensure_extent();
    // pixels: extent.width*extent.height uint32 (Canvas::pixels()). Acquires (fence), copies with the barriers
    // UNDEFINED -> TRANSFER_DST -> PRESENT_SRC through ctx.commands(), ctx.flush(), vkQueuePresentKHR.
    // False when nothing new was shown (extent differs from the swapchain's, OUT_OF_DATE, SUBOPTIMAL): the swapchain
    // is recreated; call ensure_extent() and draw again. Throws std::invalid_argument when pixels is smaller than
    // extent.width*extent.height*4 bytes.
    bool present(const gpu::Buffer& pixels, VkExtent2D extent);
    VkPresentModeKHR mode() const { return mode_; }   // MAILBOX when offered, else FIFO
    uint32_t image_count() const { return uint32_t(images_.size()); }

private:
    void recreate();
    gpu::Context& ctx_;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkPresentModeKHR mode_ = VK_PRESENT_MODE_FIFO_KHR;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    VkFence fence_ = VK_NULL_HANDLE;
};

}  // namespace otaru::display
