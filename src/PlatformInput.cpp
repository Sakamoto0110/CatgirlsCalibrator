#include "PlatformInput.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdexcept>

namespace explorer {
namespace {
template<class Function>
void Resolve(Function& address, HMODULE library, const char* symbol) {
    address = reinterpret_cast<Function>(GetProcAddress(library, symbol));
    if (!address) throw std::runtime_error(std::string("Missing GLFW input function ") + symbol);
}
constexpr int GlfwFocused = 0x00020001;
}

thread_local PlatformInput* PlatformInput::active_ = nullptr;

PlatformInput::PlatformInput(const pixie::Window& window) : window_(window.Handle()) {
    if (active_) throw std::logic_error("This event thread already has a graph window");
    // Window owns GLFW. Resolve input symbols from its loaded, staged dependency.
    const auto library = GetModuleHandleW(L"glfw3.dll");
    if (!library) throw std::runtime_error("The Pixie window did not load its staged GLFW dependency");
    Resolve(getCursor_, library, "glfwGetCursorPos");
    Resolve(getWindowSize_, library, "glfwGetWindowSize");
    Resolve(getAttribute_, library, "glfwGetWindowAttrib");
    Resolve(setKey_, library, "glfwSetKeyCallback");
    Resolve(setMouse_, library, "glfwSetMouseButtonCallback");
    Resolve(setScroll_, library, "glfwSetScrollCallback");
    Resolve(setChar_, library, "glfwSetCharCallback");
    active_ = this;
    previousKey_ = setKey_(window_, Key);
    previousMouse_ = setMouse_(window_, Mouse);
    previousScroll_ = setScroll_(window_, Scroll);
    previousChar_ = setChar_(window_, Character);
}

PlatformInput::~PlatformInput() {
    setChar_(window_, previousChar_);
    setScroll_(window_, previousScroll_);
    setMouse_(window_, previousMouse_);
    setKey_(window_, previousKey_);
    active_ = nullptr;
}

void PlatformInput::Key(GLFWwindow* window, int code, int scanCode, int action, int modifiers) {
    if (active_ && active_->window_ == window) {
        active_->transitions_.push_back({false, code, scanCode, action, modifiers});
    }
}

void PlatformInput::Mouse(GLFWwindow* window, int button, int action, int modifiers) {
    if (active_ && active_->window_ == window) {
        active_->transitions_.push_back({true, button, 0, action, modifiers});
    }
}

void PlatformInput::Scroll(GLFWwindow* window, double x, double y) {
    if (active_ && active_->window_ == window) active_->scroll_ += pxVec2(x, y);
}

void PlatformInput::Character(GLFWwindow* window, unsigned int codepoint) {
    if (active_ && active_->window_ == window) active_->pendingText_.push_back(static_cast<char32_t>(codepoint));
}

const pixie::Input& PlatformInput::Poll(pixie::FramebufferSize size) {
    input_.EndUpdate();
    const auto focused = getAttribute_(window_, GlfwFocused) != 0;
    if (focused != focused_) input_.SetFocus(focused);
    int width = 0, height = 0;
    getWindowSize_(window_, &width, &height);
    if (focused && width > 0 && height > 0) {
        double x = 0, y = 0;
        getCursor_(window_, &x, &y);
        const pxPoint cursor{x * size.width / width, y * size.height / height};
        if (focused_) input_.SetCursor(cursor);
        else input_.SyncCursor(cursor);
        // Replay both transitions even when a short click or tap ends before the next frame.
        for (const auto& transition : transitions_) {
            const auto action = static_cast<pixie::InputAction>(transition.action);
            const auto modifiers = static_cast<pixie::InputModifiers>(transition.modifiers);
            if (transition.mouse) input_.SetMouseButton(transition.code, action, modifiers);
            else input_.SetKey(transition.code, action, modifiers, transition.scanCode);
        }
        if (scroll_.x != 0 || scroll_.y != 0) input_.AddScroll(scroll_);
    }
    text_.clear();
    if (focused) text_.swap(pendingText_);
    pendingText_.clear();
    focused_ = focused;
    transitions_.clear();
    scroll_ = pxVec2(0.0);
    return input_;
}
}  // namespace explorer
