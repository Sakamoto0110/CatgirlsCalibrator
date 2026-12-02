#include "Interaction.hpp"
#include "PlatformInput.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <pixie/render/gl/GlLoader.hpp>
#include <pixie_capi.h>
#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>

namespace explorer {
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr std::string_view Title = "Cat Girl Graph Explorer";
constexpr int Width = 1440, Height = 900;

pixie::FramebufferSize InitialWindowSize() {
    RECT area{};
    RECT decoration{0, 0, 0, 0};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0) ||
        !AdjustWindowRectExForDpi(&decoration, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem())) {
        return {Width, Height};
    }
    constexpr int desktopMargin = 28;
    const auto usableWidth = static_cast<int>(area.right - area.left - decoration.right + decoration.left);
    const auto usableHeight = static_cast<int>(area.bottom - area.top - decoration.bottom + decoration.top);
    return {std::clamp(usableWidth - desktopMargin, 560, Width),
            std::clamp(usableHeight - desktopMargin, 320, Height)};
}

std::filesystem::path ModulePath(HMODULE module) {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) throw std::runtime_error("Cannot resolve a loaded module path");
    path.resize(length);
    return path;
}

void ConfigureLocalOpenGl(const std::filesystem::path& executableDirectory) {
    if (!std::filesystem::is_regular_file(executableDirectory / "opengl32.dll") ||
        !std::filesystem::is_regular_file(executableDirectory / "libgallium_wgl.dll")) return;
    // The staged RDP edition uses llvmpipe unless the caller explicitly selected a driver.
    if (GetEnvironmentVariableW(L"GALLIUM_DRIVER", nullptr, 0) == 0 &&
        _putenv_s("GALLIUM_DRIVER", "llvmpipe") != 0) {
        throw std::runtime_error("Cannot configure the app-local Mesa driver");
    }
    if (GetEnvironmentVariableW(L"LIBGL_ALWAYS_SOFTWARE", nullptr, 0) == 0 &&
        _putenv_s("LIBGL_ALWAYS_SOFTWARE", "true") != 0) {
        throw std::runtime_error("Cannot configure app-local software rendering");
    }
}

Json RuntimeIdentity() {
    const auto length = pixie_sdk_identity(nullptr, 0);
    if (length <= 0 || length > 65535) throw std::runtime_error("Invalid Pixie runtime identity");
    std::string serialized(length + 1, '\0');
    if (pixie_sdk_identity(serialized.data(), static_cast<int>(serialized.size())) != length) {
        throw std::runtime_error("Cannot read Pixie runtime identity");
    }
    serialized.resize(length);
    auto native = Json::parse(serialized);
    if (native.at("sdkId") != PIXIE_SDK_ID || native.at("sdkBuildId") != PIXIE_SDK_BUILD_ID ||
        native.at("productVersion") != EXPLORER_PIXIE_VERSION) {
        throw std::runtime_error("The loaded SDK identity differs from the compiled baseline");
    }
    HMODULE library = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&pixie_sdk_identity), &library)) {
        throw std::runtime_error("Cannot identify the loaded Pixie library");
    }
    const auto path = ModulePath(library).u8string();
    return {{"runtime", native}, {"path", std::string(path.begin(), path.end())},
            {"headerSdkId", PIXIE_SDK_ID}, {"headerBuildId", PIXIE_SDK_BUILD_ID}};
}

std::string GlString(GLenum key) {
    const auto* value = glGetString(key);
    return value ? reinterpret_cast<const char*>(value) : "";
}

void WriteJson(const std::filesystem::path& path, const Json& object) {
    std::ofstream file(path, std::ios::binary);
    file << object.dump(2) << '\n';
    if (!file) throw std::runtime_error("Cannot write validation evidence: " + path.string());
}

void VerifyControls(const Graph& graph, const std::vector<Placement>& layout, Renderer& renderer,
                    Navigation& nav, Selection& selection, const pixie::FramebufferSize size) {
    pixie::Input input;
    const auto update = [&] { ApplyInput(graph, layout, renderer, nav, selection, input, size, 1.0 / 60); };
    const auto key = [&](pixie::Key pressed) {
        input.SetKey(static_cast<int>(pressed), true);
        update();
        input.EndUpdate();
        input.SetKey(static_cast<int>(pressed), false);
        input.EndUpdate();
    };

    update();
    const auto start = nav.Camera().Position();
    const auto world = layout.at(graph.root).position;
    const auto projection = nav.Camera().WorldToScreen(world);
    if (!projection) throw std::runtime_error("The graph root is outside the initial camera");
    input.SyncCursor(projection->pixel);
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
    update();
    if (selection.Current() != graph.root) throw std::runtime_error("Click picking did not select the visible graph root");
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
    input.EndUpdate();

    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Right), true);
    input.SetCursor(projection->pixel + pxVec2(21.0, 9.0));
    update();
    if (glm::distance(start, nav.Camera().Position()) <= 0.1) throw std::runtime_error("Orbit did not move the camera");
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Right), false);
    input.EndUpdate();
    const auto orbit = nav.Camera().Position();
    input.AddScroll({0.0, 2.0});
    update();
    const auto wheelForward = nav.Camera().Position() - orbit;
    if (glm::length(wheelForward) <= 0.1) throw std::runtime_error("Zoom did not move the camera");
    input.EndUpdate();
    input.AddScroll({0.0, -2.0});
    update();
    if (glm::distance(orbit, nav.Camera().Position()) > 1e-9) throw std::runtime_error("Zoom out failed");
    input.EndUpdate();
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Middle), true);
    input.SetCursor(input.Cursor() + pxVec2(17.0, 13.0));
    update();
    const auto panned = nav.Camera().Position();
    if (glm::distance(orbit, panned) <= 0.1) throw std::runtime_error("Pan did not move the camera");
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Middle), false);
    input.EndUpdate();
    input.SyncCursor({static_cast<double>(size.width - 25), 260.0});
    const auto tap = [&](pixie::Key pressed) {
        input.SetKey(static_cast<int>(pressed), true);
        input.SetKey(static_cast<int>(pressed), false);
        update();
        input.EndUpdate();
    };
    tap(pixie::Key::W);
    if (glm::dot(wheelForward, nav.Camera().Position() - panned) <= 0.1) {
        throw std::runtime_error("A quick W tap did not zoom in");
    }
    tap(pixie::Key::S);
    if (glm::distance(panned, nav.Camera().Position()) > 1e-9) {
        throw std::runtime_error("A quick S tap did not zoom back out");
    }
    input.SetKey(static_cast<int>(pixie::Key::LeftShift), true);
    key(pixie::Key::W);
    input.SetKey(static_cast<int>(pixie::Key::LeftShift), false);
    input.EndUpdate();
    if (glm::distance(panned, nav.Camera().Position()) <= 0.01) throw std::runtime_error("Flight did not move the camera");
    key(pixie::Key::Num1);
    const auto domain = graph.At(graph.root).children.front();
    if (selection.Current() != domain) throw std::runtime_error("Domain selection failed");
    key(pixie::Key::Down);
    if (!selection.Current() || graph.At(*selection.Current()).parent != domain) {
        throw std::runtime_error("Child traversal failed");
    }
    key(pixie::Key::Up);
    if (selection.Current() != domain) throw std::runtime_error("Parent traversal failed");
    renderer.Draw(nav, selection, size);
    if (renderer.ScrollLimit(290) == 0) throw std::runtime_error("Inspector did not build child rows");
    key(pixie::Key::F);
    if (glm::distance(start, nav.Camera().Position()) < 0.1) throw std::runtime_error("Focus failed");
    selection.Choose(graph.ids.at("prefabs#/k:prefabs"));
    renderer.Draw(nav, selection, size);
    input.SyncCursor({static_cast<double>(size.width - 25), 260.0});
    input.AddScroll({0.0, -2.0});
    update();
    if (selection.Scroll() == 0) throw std::runtime_error("Inspector scrolling failed");
    input.EndUpdate();
    bool testedLink = false;
    for (int y = 226; y < size.height - 22; y += 21) {
        const auto target = renderer.InspectorTarget(y, selection.Scroll());
        if (!target) continue;
        input.SyncCursor({static_cast<double>(size.width - 25), static_cast<double>(y)});
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        update();
        if (selection.Current() != target) throw std::runtime_error("Inspector link selection failed");
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
        input.EndUpdate();
        testedLink = true;
        break;
    }
    if (!testedLink) throw std::runtime_error("No inspector link was visible");
    key(pixie::Key::Home);
    if (glm::distance(start, nav.Camera().Position()) > 1e-10 || layout.at(graph.root).position != world) {
        throw std::runtime_error("Home or spatial stability check failed");
    }
    selection.Clear();
}

void Benchmark(const Graph& graph, const std::vector<Placement>& layout, pixie::Window& window,
               Renderer& renderer, const std::filesystem::path& evidence, const Json& identity) {
    std::filesystem::create_directories(evidence);
    auto size = window.GetFramebufferSize();
    Navigation navigation;
    Selection selection;
    VerifyControls(graph, layout, renderer, navigation, selection, size);
    renderer.Draw(navigation, selection, size);
    CaptureFrame(evidence / "overview.ppm", size);
    const auto inspected = graph.ids.at("catalog#/k:vars/k:hairColor");
    selection.Choose(inspected);
    navigation.Focus(layout[inspected]);
    navigation.Update({size.width - PanelWidth(size.width), size.height});
    renderer.Draw(navigation, selection, size);
    CaptureFrame(evidence / "inspector.ppm", size);
    navigation.Reset();
    selection.Clear();
    std::vector<double> samples;
    constexpr int measured = 180, warmup = 30;
    navigation.Update({size.width - PanelWidth(size.width), size.height});
    for (int frame = 0; frame < warmup + measured; ++frame) {
        window.PollEvents();
        const auto begin = Clock::now();
        navigation.Orbit(0.35, -0.08);
        navigation.Update({size.width - PanelWidth(size.width), size.height});
        renderer.Draw(navigation, selection, size);
        glFinish();
        window.Present();
        if (frame >= warmup) samples.push_back(std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
    }
    const auto average = std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
    std::ranges::sort(samples);
    WriteJson(evidence / "runtime-validation.json",
        {{"status", "passed"}, {"sdkIdentity", identity},
         {"interaction", {"rotation", "zoom-in", "zoom-out", "keyboard-zoom-in", "keyboard-zoom-out", "pan", "flight", "click-picking", "hierarchy-traversal", "inspector-scroll", "inspector-link", "focus", "reset"}},
         {"graphics", {{"vendor", GlString(GL_VENDOR)}, {"renderer", GlString(GL_RENDERER)}, {"version", GlString(GL_VERSION)}}},
         {"measurement", {{"framebuffer", {size.width, size.height}}, {"vsync", false}, {"warmupFrames", warmup},
                          {"sampleFrames", measured}, {"averageMilliseconds", average},
                          {"p50Milliseconds", samples[measured / 2]}, {"p95Milliseconds", samples[measured * 95 / 100]},
                          {"averageFramesPerSecond", 1000.0 / average}}}});
}

int Run(int argc, char** argv) {
    const auto identity = RuntimeIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--identity") {
        std::cout << identity.dump(2) << '\n';
        return 0;
    }
    const bool smoke = argc == 3 && std::string_view(argv[1]) == "--smoke";
    if (argc != 1 && !smoke) throw std::runtime_error("Use --identity or --smoke <evidence-directory>");
    const auto executableDirectory = ModulePath(nullptr).parent_path();
    ConfigureLocalOpenGl(executableDirectory);
    const auto graph = Graph::Load(executableDirectory / "data/graph.json");
    const auto layout = Arrange(graph);
    ValidateLayout(graph, layout);
    pixie::Window window;
    const auto windowSize = InitialWindowSize();
    if (!window.Create(windowSize.width, windowSize.height, std::string(Title), !smoke)) {
        throw std::runtime_error("Cannot open a Pixie OpenGL 4.5 window");
    }
    window.MakeCurrent();
    if (!pixie::LoadGl()) throw std::runtime_error("Cannot initialize Pixie OpenGL");
    window.SetVsync(!smoke);
    Renderer renderer(graph, layout);
    if (smoke) {
        Benchmark(graph, layout, window, renderer, std::filesystem::path(argv[2]), identity);
        return 0;
    }

    PlatformInput platformInput(window);
    Navigation navigation;
    Selection selection;
    auto previous = Clock::now();
    while (!window.ShouldClose()) {
        window.PollEvents();
        const auto size = window.GetFramebufferSize();
        if (size.width < 560 || size.height < 320) {
            window.WaitEvents(0.1);
            previous = Clock::now();
            continue;
        }
        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration<double>(now - previous).count();
        previous = now;
        const auto& input = platformInput.Poll(size);
        ApplyInput(graph, layout, renderer, navigation, selection, input, size, elapsed);
        renderer.Draw(navigation, selection, size);
        window.Present();
    }
    return 0;
}
}  // namespace
}  // namespace explorer

int main(int argc, char** argv) {
    try {
        return explorer::Run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "Cat Girl Graph Explorer: " << error.what() << '\n';
        return 1;
    }
}
