#pragma once

#include <pixie/platform/Input.hpp>
#include <pixie/platform/Window.hpp>

#include <string>
#include <variant>
#include <vector>

namespace explorer {
class PlatformInput {
public:
    explicit PlatformInput(const pixie::Window& window);
    ~PlatformInput();
    PlatformInput(const PlatformInput&) = delete;
    PlatformInput& operator=(const PlatformInput&) = delete;
    const pixie::Input& Poll(pixie::FramebufferSize size);
    const std::u32string& Text() const { return text_; }

private:
    using KeyCallback = void (*)(GLFWwindow*, int, int, int, int);
    using MouseCallback = void (*)(GLFWwindow*, int, int, int);
    using CursorCallback = void (*)(GLFWwindow*, double, double);
    using CharCallback = void (*)(GLFWwindow*, unsigned int);
    using ScrollCallback = void (*)(GLFWwindow*, double, double);
    static void Key(GLFWwindow* window, int code, int scanCode, int action, int modifiers);
    static void Mouse(GLFWwindow* window, int button, int action, int modifiers);
    static void Cursor(GLFWwindow* window, double x, double y);
    static void Character(GLFWwindow* window, unsigned int codepoint);
    static void Scroll(GLFWwindow* window, double x, double y);

    struct Transition {
        bool mouse;
        int code, scanCode, action, modifiers;
        pxPoint cursor{};
    };
    struct Wheel {
        pxVec2 offset;
        pxPoint cursor;
    };
    struct Motion {
        pxPoint cursor;
    };

    GLFWwindow* window_;
    pixie::Input input_;
    void (*getCursor_)(GLFWwindow*, double*, double*);
    void (*getWindowSize_)(GLFWwindow*, int*, int*);
    int (*getAttribute_)(GLFWwindow*, int);
    KeyCallback (*setKey_)(GLFWwindow*, KeyCallback);
    MouseCallback (*setMouse_)(GLFWwindow*, MouseCallback);
    CursorCallback (*setCursor_)(GLFWwindow*, CursorCallback);
    CharCallback (*setChar_)(GLFWwindow*, CharCallback);
    ScrollCallback (*setScroll_)(GLFWwindow*, ScrollCallback);
    KeyCallback previousKey_;
    MouseCallback previousMouse_;
    CursorCallback previousCursor_;
    ScrollCallback previousScroll_;
    CharCallback previousChar_;
    std::u32string pendingText_, text_;
    std::vector<std::variant<Transition, Wheel, Motion>> events_;
    bool focused_ = false;
    static thread_local PlatformInput* active_;
};
}  // namespace explorer
