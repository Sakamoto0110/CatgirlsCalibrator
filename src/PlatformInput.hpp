#pragma once

#include <pixie/platform/Input.hpp>
#include <pixie/platform/Window.hpp>

namespace explorer {
class PlatformInput {
public:
    explicit PlatformInput(const pixie::Window& window);
    ~PlatformInput();
    PlatformInput(const PlatformInput&) = delete;
    PlatformInput& operator=(const PlatformInput&) = delete;
    const pixie::Input& Poll(pixie::FramebufferSize size);

private:
    using KeyCallback = void (*)(GLFWwindow*, int, int, int, int);
    using MouseCallback = void (*)(GLFWwindow*, int, int, int);
    using ScrollCallback = void (*)(GLFWwindow*, double, double);
    static void Key(GLFWwindow* window, int code, int scanCode, int action, int modifiers);
    static void Mouse(GLFWwindow* window, int button, int action, int modifiers);
    static void Scroll(GLFWwindow* window, double x, double y);

    struct Transition {
        bool mouse;
        int code, scanCode, action, modifiers;
    };

    GLFWwindow* window_;
    pixie::Input input_;
    void (*getCursor_)(GLFWwindow*, double*, double*);
    void (*getWindowSize_)(GLFWwindow*, int*, int*);
    int (*getAttribute_)(GLFWwindow*, int);
    KeyCallback (*setKey_)(GLFWwindow*, KeyCallback);
    MouseCallback (*setMouse_)(GLFWwindow*, MouseCallback);
    ScrollCallback (*setScroll_)(GLFWwindow*, ScrollCallback);
    KeyCallback previousKey_;
    MouseCallback previousMouse_;
    ScrollCallback previousScroll_;
    std::vector<Transition> transitions_;
    pxVec2 scroll_{0.0};
    bool focused_ = false;
    static thread_local PlatformInput* active_;
};
}  // namespace explorer
