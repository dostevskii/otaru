#include "display/presenter.hpp"

namespace otaru::display {

VkResult create_surface(VkInstance instance, uintptr_t native_window, VkSurfaceKHR* surface) {
    VkMetalSurfaceCreateInfoEXT si{};
    si.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    si.pLayer = reinterpret_cast<CAMetalLayer*>(native_window);
    return vkCreateMetalSurfaceEXT(instance, &si, nullptr, surface);
}

}  // namespace otaru::display
