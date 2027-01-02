#include "display/presenter.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace otaru::display {

namespace {

void vk_check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(r) + ")");
}

}  // namespace

Presenter::Presenter(gpu::Context& ctx, uintptr_t native_window) : ctx_(ctx) {
    try {
        vk_check(create_surface(ctx_.instance(), native_window, &surface_), "making the window's surface");

        VkBool32 supported = VK_FALSE;
        vk_check(vkGetPhysicalDeviceSurfaceSupportKHR(ctx_.physical(), ctx_.queue_family(), surface_, &supported),
                 "vkGetPhysicalDeviceSurfaceSupportKHR");
        if (!supported) throw std::runtime_error("the context's queue family cannot present to this window");

        uint32_t n = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical(), surface_, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(n);
        vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical(), surface_, &n, formats.data());
        if (std::none_of(formats.begin(), formats.end(), [](const VkSurfaceFormatKHR& f) {
                return f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            }))
            throw std::runtime_error("the surface offers no B8G8R8A8_UNORM / SRGB_NONLINEAR format");

        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical(), surface_, &n, nullptr);
        std::vector<VkPresentModeKHR> modes(n);
        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical(), surface_, &n, modes.data());
        if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end())
            mode_ = VK_PRESENT_MODE_MAILBOX_KHR;

        VkFenceCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        vk_check(vkCreateFence(ctx_.device(), &fi, nullptr, &fence_), "vkCreateFence");
    } catch (...) {
        vkDestroyFence(ctx_.device(), fence_, nullptr);
        vkDestroySurfaceKHR(ctx_.instance(), surface_, nullptr);
        throw;
    }
}

Presenter::~Presenter() {
    try {
        ctx_.flush();
    } catch (...) {
    }
    vkQueueWaitIdle(ctx_.queue());
    vkDestroySwapchainKHR(ctx_.device(), swapchain_, nullptr);
    vkDestroyFence(ctx_.device(), fence_, nullptr);
    vkDestroySurfaceKHR(ctx_.instance(), surface_, nullptr);
}

// What the surface is now; an extent of 0x0 when there is nothing to show on
static VkSurfaceCapabilitiesKHR surface_now(const gpu::Context& ctx, VkSurfaceKHR surface) {
    VkSurfaceCapabilitiesKHR caps;
    vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx.physical(), surface, &caps), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (caps.currentExtent.width == UINT32_MAX) caps.currentExtent = {0, 0};   // "not known": a Mac's layer without a size (a window never shown)
    return caps;
}

// (Re)creates the swapchain at the surface's current extent; nothing changes when that extent is empty.
void Presenter::recreate() {
    const VkSurfaceCapabilitiesKHR caps = surface_now(ctx_, surface_);
    if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0) return;

    VkSwapchainCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = surface_;
    ci.minImageCount = std::max(caps.minImageCount, mode_ == VK_PRESENT_MODE_MAILBOX_KHR ? 3u : 2u);
    if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    ci.imageExtent = caps.currentExtent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = mode_;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain_;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    vk_check(vkCreateSwapchainKHR(ctx_.device(), &ci, nullptr, &created), "vkCreateSwapchainKHR");
    // The old swapchain's images may still be queued for presentation: wait for the queue, then destroy it.
    vkQueueWaitIdle(ctx_.queue());
    vkDestroySwapchainKHR(ctx_.device(), swapchain_, nullptr);
    swapchain_ = created;
    extent_ = caps.currentExtent;
    uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, nullptr);
    images_.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, images_.data());
}

VkExtent2D Presenter::ensure_extent() {
    const VkSurfaceCapabilitiesKHR caps = surface_now(ctx_, surface_);
    const VkExtent2D now = caps.currentExtent;
    if (now.width == 0 || now.height == 0) return {0, 0};
    if (!swapchain_ || now.width != extent_.width || now.height != extent_.height) recreate();
    return extent_;
}

bool Presenter::present(const gpu::Buffer& pixels, VkExtent2D extent) {
    if (pixels.size() < VkDeviceSize(extent.width) * extent.height * 4)
        throw std::invalid_argument("Presenter::present: pixel buffer smaller than extent.width*extent.height*4 bytes");
    if (!swapchain_ || extent.width != extent_.width || extent.height != extent_.height) {
        recreate();
        return false;
    }

    uint32_t index = 0;
    VkResult r = vkAcquireNextImageKHR(ctx_.device(), swapchain_, UINT64_MAX, VK_NULL_HANDLE, fence_, &index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate();
        return false;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) vk_check(r, "vkAcquireNextImageKHR");
    try {
        vk_check(vkWaitForFences(ctx_.device(), 1, &fence_, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        vk_check(vkResetFences(ctx_.device(), 1, &fence_), "vkResetFences");

        VkCommandBuffer cmd = ctx_.commands();
        // The canvas pass (or an earlier copy) wrote `pixels`; the copy reads it.
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT};
        VkImageMemoryBarrier ib{};
        ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = images_[index];
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 1, &ib);
        VkBufferImageCopy region{};
        region.bufferRowLength = extent.width;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyBufferToImage(cmd, pixels.handle(), images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.dstAccessMask = 0;
        ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &ib);
        ctx_.flush();   // the host waits for the copy, so the present needs no semaphore

        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &index;
        r = vkQueuePresentKHR(ctx_.queue(), &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
            recreate();
            return false;
        }
        vk_check(r, "vkQueuePresentKHR");
        return true;
    } catch (...) {   // the image acquired was not given back: the next draw makes the swapchain again, or acquiring could wait forever
        extent_ = {};
        throw;
    }
}

}  // namespace otaru::display
