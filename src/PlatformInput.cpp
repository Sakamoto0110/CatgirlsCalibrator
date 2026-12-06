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
    Resolve(setCursor_, library, "glfwSetCursorPosCallback");
    Resolve(setScroll_, library, "glfwSetScrollCallback");
    Resolve(setChar_, library, "glfwSetCharCallback");
    active_ = this;
    previousKey_ = setKey_(window_, Key);
    previousMouse_ = setMouse_(window_, Mouse);
    previousCursor_ = setCursor_(window_, Cursor);
    previousScroll_ = setScroll_(window_, Scroll);
    previousChar_ = setChar_(window_, Character);
}

PlatformInput::~PlatformInput() {
    setChar_(window_, previousChar_);
    setScroll_(window_, previousScroll_);
    setCursor_(window_, previousCursor_);
    setMouse_(window_, previousMouse_);
    setKey_(window_, previousKey_);
    active_ = nullptr;
}

void PlatformInput::Key(GLFWwindow* window, int code, int scanCode, int action, int modifiers) {
    if (active_ && active_->window_ == window) {
        active_->events_.emplace_back(Transition{false, code, scanCode, action, modifiers});
    }
}

void PlatformInput::Mouse(GLFWwindow* window, int button, int action, int modifiers) {
    if (active_ && active_->window_ == window) {
        double x = 0, y = 0;
        active_->getCursor_(window, &x, &y);
        active_->events_.emplace_back(Transition{true, button, 0, action, modifiers, {x, y}});
    }
}

void PlatformInput::Cursor(GLFWwindow* window, double x, double y) {
    if (active_ && active_->window_ == window) {
        active_->events_.emplace_back(Motion{{x, y}});
        if (active_->previousCursor_) active_->previousCursor_(window, x, y);
    }
}

void PlatformInput::Scroll(GLFWwindow* window, double x, double y) {
    if (active_ && active_->window_ == window) {
        double cursorX = 0, cursorY = 0;
        active_->getCursor_(window, &cursorX, &cursorY);
        active_->events_.emplace_back(Wheel{{x, y}, {cursorX, cursorY}});
    }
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
        const auto framebufferPoint = [&](pxPoint point) {
            return pxPoint{point.x * size.width / width, point.y * size.height / height};
        };
        const auto cursor = framebufferPoint({x, y});
        if (!focused_) input_.SyncCursor(cursor);
        // Replay motion between key and button transitions so a change of
        // drag mode applies to subsequent pointer movement in this poll.
        for (const auto& event : events_) {
            if (const auto* motion = std::get_if<Motion>(&event)) {
                if (focused_) input_.SetCursor(framebufferPoint(motion->cursor));
            } else if (const auto* wheel = std::get_if<Wheel>(&event)) {
                const auto previous = input_.Cursor();
                input_.SyncCursor(framebufferPoint(wheel->cursor));
                input_.AddScroll(wheel->offset);
                input_.SyncCursor(previous);
            } else {
                const auto& transition = std::get<Transition>(event);
                const auto action = static_cast<pixie::InputAction>(transition.action);
                const auto modifiers = static_cast<pixie::InputModifiers>(transition.modifiers);
                if (transition.mouse) {
                    const auto previous = input_.Cursor();
                    input_.SyncCursor(framebufferPoint(transition.cursor));
                    input_.SetMouseButton(transition.code, action, modifiers);
                    input_.SyncCursor(previous);
                } else input_.SetKey(transition.code, action, modifiers, transition.scanCode);
            }
        }
        if (focused_) input_.SetCursor(cursor);
    }
    text_.clear();
    if (focused) text_.swap(pendingText_);
    pendingText_.clear();
    focused_ = focused;
    events_.clear();
    return input_;
}
}  // namespace explorer
