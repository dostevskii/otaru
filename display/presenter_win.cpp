#include "display/presenter.hpp"

namespace otaru::display {

VkResult create_surface(VkInstance instance, uintptr_t native_window, VkSurfaceKHR* surface) {
    VkWin32SurfaceCreateInfoKHR si{};
    si.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    si.hinstance = GetModuleHandleW(nullptr);
    si.hwnd = reinterpret_cast<HWND>(native_window);
    return vkCreateWin32SurfaceKHR(instance, &si, nullptr, surface);
}

}  // namespace otaru::display
