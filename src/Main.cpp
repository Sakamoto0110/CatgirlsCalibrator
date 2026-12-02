#include "Interaction.hpp"
#include "PlatformInput.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <pixie/render/gl/GlLoader.hpp>
#include <pixie_capi.h>
#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <limits>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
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

std::string FileSha256(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length < 0 || static_cast<std::uint64_t>(length) > std::numeric_limits<ULONG>::max()) {
        throw std::runtime_error("Cannot hash input: " + path.string());
    }
    std::vector<UCHAR> bytes(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), length)) {
        throw std::runtime_error("Cannot read input: " + path.string());
    }
    BCRYPT_ALG_HANDLE provider = nullptr;
    if (BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw std::runtime_error("Cannot initialize SHA-256");
    }
    std::array<UCHAR, 32> digest{};
    const auto status = BCryptHash(provider, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()),
                                   digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(provider, 0);
    if (status < 0) throw std::runtime_error("Cannot calculate SHA-256");
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    for (const auto byte : digest) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

HWND NativeWindow(const pixie::Window& window) {
    using GetNative = HWND (*)(GLFWwindow*);
    const auto library = GetModuleHandleW(L"glfw3.dll");
    const auto get = reinterpret_cast<GetNative>(GetProcAddress(library, "glfwGetWin32Window"));
    if (!get) throw std::runtime_error("Cannot find the native GLFW window");
    return get(window.Handle());
}

Json GraphicsIdentity() {
    return {{"GL_VENDOR", GlString(GL_VENDOR)}, {"GL_RENDERER", GlString(GL_RENDERER)},
            {"GL_VERSION", GlString(GL_VERSION)}, {"remoteSession", GetSystemMetrics(SM_REMOTESESSION) != 0}};
}

void ValidateNavigation(const Graph& graph, const SemanticMap& map, pixie::Window& window, Renderer& renderer,
                        const std::filesystem::path& directory, Json identity, bool capture) {
    std::filesystem::create_directories(directory);
    const auto size = window.GetFramebufferSize();
    const auto hwnd = NativeWindow(window);
    Navigation camera;
    SemanticBrowser browser;
    pixie::Input input;
    Json states = Json::array();
    const auto frame = [&] {
        camera.Update({size.width - PanelWidth(size.width), size.height});
        renderer.Draw(camera, browser, size);
    };
    const auto apply = [&] {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 1.0 / 60.0);
    };
    const auto click = [&](Action action) {
        // Locate the actual on-screen hit target and dispatch through the normal interaction path.
        std::optional<pxPoint> point;
        for (int attempts = 0; attempts < 35 && !point; ++attempts) {
            frame();
            point = renderer.ControlPoint(action);
            if (point) break;
            input.SyncCursor({static_cast<double>(size.width - 25), 310});
            const auto scroll = browser.Scroll();
            input.AddScroll({0, -3.0});
            apply();
            input.EndUpdate();
            if (scroll == browser.Scroll()) break;
        }
        if (!point || renderer.Target(*point) != action) {
            throw std::runtime_error("Requested navigation control is not visible: " +
                                     std::to_string(static_cast<int>(action.kind)) + " / " + std::to_string(action.index));
        }
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        apply();
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
        input.EndUpdate();
        frame();
    };
    const auto press = [&](pixie::Key key) {
        input.SetKey(static_cast<int>(key), true);
        input.SetKey(static_cast<int>(key), false);
        apply();
        input.EndUpdate();
        frame();
    };
    const auto save = [&](std::string name, std::string action) {
        frame();
        const auto& view = browser.View();
        const auto& pos = camera.Camera().Position();
        Json state{{"file", name + ".png"}, {"action", action}, {"cameraPosition", {pos.x, pos.y, pos.z}}};
        if (view.macro != NoItem) {
            const auto& region = map.Macros().at(view.macro);
            state["macro"] = region.key;
            if (view.group != NoItem) state["subdomain"] = region.groups.at(view.group).key;
        }
        if (view.node != NoItem) {
            const auto& node = graph.At(view.node);
            state["id"] = node.id;
            state["source"] = node.source + ".json#" + node.pointer;
        }
        if (view.relation != NoItem) {
            const auto& edge = graph.edges.at(view.relation);
            state["relation"] = {{"index", view.relation}, {"from", graph.At(edge.from).id}, {"to", graph.At(edge.to).id},
                                 {"type", edge.type}, {"qualifier", edge.qualifier}};
        }
        states.push_back(std::move(state));
        if (capture) CaptureFrame(directory / (name + ".ppm"), size);
        window.Present();
        window.PollEvents();
    };
    const auto select = [&](Vertex vertex) { click({ActionKind::Select, vertex}); };
    const auto expose = [&](Vertex vertex) {
        const auto* anchor = map.Anchor(vertex);
        if (!anchor) throw std::runtime_error("Evidence route does not have an anchor");
        click({ActionKind::Macro, anchor->macro});
        click({ActionKind::Group, anchor->group});
        select(vertex);
        if (browser.View().node != vertex) throw std::runtime_error("Navigation did not reach the anchor");
    };
    const auto relation = [&](Vertex origin, Vertex target) {
        for (const auto index : graph.At(origin).relations) {
            const auto& edge = graph.edges[index];
            if (edge.from == origin && edge.to == target && edge.type == "template-condition" && edge.qualifier == "trait:cat") {
                click({ActionKind::Relation, index});
                if (browser.View().relation == index) return index;
            }
        }
        throw std::runtime_error("Missing selected template-condition edge");
    };
    const auto id = [&](std::string value) { return graph.ids.at(value); };
    const auto hair = id("catalog#/k:vars/k:hairDyeColor");
    const auto colors = id("catalog#/k:lists/k:colors");
    const auto beige = id("catalog#/k:lists/k:colors/id:beige");
    const auto hood = id("outfits#/k:props/k:hood");
    const auto hoodOption = id("outfits#/k:props/k:hood/k:options/id:up");
    const auto hoodText = id("outfits#/k:props/k:hood/k:options/id:up/k:en");
    const auto prefabs = id("prefabs#/k:prefabs");
    const auto prefab = id("prefabs#/k:prefabs/id:ombro");
    const auto prefabText = id("prefabs#/k:prefabs/id:ombro/k:pose");
    const auto species = id("catalog#/k:vars/k:species");

    save("01_overview", "Open the semantic overview");
    const auto start = camera.Camera().Position();
    const auto hairPosition = map.Place(hair).position;
    const auto still = [&] {
        if (glm::distance(start, camera.Camera().Position()) > 1e-10 || map.Place(hair).position != hairPosition) {
            throw std::runtime_error("Selection changed the camera or semantic positions");
        }
    };
    const auto* hairAnchor = map.Anchor(hair);
    click({ActionKind::Macro, hairAnchor->macro});
    click({ActionKind::Group, hairAnchor->group});
    save("05_01_hair_subdomain", "Expand Hair and open Color");
    select(hair);
    if (hairAnchor->domain != colors) throw std::runtime_error("Hair dye must point to the canonical colors domain");
    still();
    save("02_hair_expanded", "Select the hairDyeColor axis");
    select(beige);
    still();
    save("05_02_hair_option", "Select the canonical beige option with the camera stationary");
    click({ActionKind::Back});
    select(colors);
    if (browser.View().node != colors) throw std::runtime_error("Shared domain link did not reach its canonical identity");
    still();
    save("05_03_shared_colors", "Return to the axis and follow its shared colors domain");
    click({ActionKind::Overview});
    expose(hood);
    select(hoodOption);
    select(hoodText);
    const auto outfitEdge = relation(hoodText, species);
    still();
    save("03_outfit_cat_condition", "Open Hood > Up > en and inspect the lexical condition");
    // Use the inspector destination, rather than a shortcut or an overlapping viewport marker.
    select(species);
    still();
    save("05_04_relation_destination", "Follow To to the canonical species axis without moving the camera");
    click({ActionKind::Back});
    if (browser.View().node != hoodText || browser.View().relation != outfitEdge) throw std::runtime_error("Back did not restore the inspected relation");
    save("05_05_relation_return", "Return to the outfit condition with its highlighted relation");
    click({ActionKind::Overview});

    expose(prefabs);
    select(prefab);
    select(prefabText);
    (void)relation(prefabText, species);
    still();
    save("04_prefab_cat_condition", "Open the ombro pose field and inspect its lexical condition");
    click({ActionKind::Focus});
    if (glm::distance(start, camera.Camera().Position()) <= 0.1) throw std::runtime_error("Explicit focus did not move the camera");
    save("05_06_explicit_focus", "Press the visible Focus control to reframe the selected source");
    press(pixie::Key::Home);
    still();
    save("05_07_overview_reset", "Press Home to restore the overview camera");

    click({ActionKind::Raw});
    select(graph.At(graph.root).children.front());
    if (browser.View().node != graph.At(graph.root).children.front()) throw std::runtime_error("Original source tree did not remain navigable");
    press(pixie::Key::Home);
    press(pixie::Key::W);
    if (glm::distance(start, camera.Camera().Position()) <= 0.1) throw std::runtime_error("W tap did not zoom");
    press(pixie::Key::S);
    still();
    identity["status"] = "passed";
    identity["graphics"] = GraphicsIdentity();
    identity["window"] = {{"framebuffer", {size.width, size.height}}, {"dpi", GetDpiForWindow(hwnd)},
                          {"maximized", IsZoomed(hwnd) != 0}, {"visible", IsWindowVisible(hwnd) != 0}};
    identity["interaction"] = {"macro", "subdomain", "axis", "option", "canonical-domain", "source-hierarchy",
                                "inspect-relation", "follow-destination", "back", "stationary-selection", "focus", "reset", "keyboard-zoom"};
    identity["states"] = std::move(states);
    WriteJson(directory / "runtime-validation.json", identity);
}

int Run(int argc, char** argv) {
    auto identity = RuntimeIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--identity") {
        std::cout << identity.dump(2) << '\n';
        return 0;
    }
    const auto mode = argc == 3 ? std::string_view(argv[1]) : std::string_view{};
    const bool smoke = mode == "--smoke";
    const bool capture = mode == "--capture-semantic";
    if (argc != 1 && !smoke && !capture) {
        throw std::runtime_error("Use --identity, --smoke <directory> or --capture-semantic <directory>");
    }
    const auto executable = ModulePath(nullptr);
    const auto data = executable.parent_path() / "data";
    const auto dataset = data / "graph.json";
    const auto overlay = data / "mapa_macros_grafo.json";
    ConfigureLocalOpenGl(executable.parent_path());
    const auto graph = Graph::Load(dataset);
    const auto datasetHash = FileSha256(dataset);
    const auto map = SemanticMap::Load(graph, overlay, datasetHash);
    pixie::Window window;
    const auto windowSize = InitialWindowSize();
    if (!window.Create(windowSize.width, windowSize.height, std::string(Title), !smoke)) {
        throw std::runtime_error("Cannot open a Pixie OpenGL 4.5 window");
    }
    window.MakeCurrent();
    if (!pixie::LoadGl()) throw std::runtime_error("Cannot initialize Pixie OpenGL");
    window.SetVsync(!smoke);
    Renderer renderer(graph, map);
    if (smoke || capture) {
        if (capture) {
            ShowWindow(NativeWindow(window), SW_MAXIMIZE);
            window.PollEvents();
        }
        identity["datasetSha256"] = datasetHash;
        identity["mapSha256"] = FileSha256(overlay);
        identity["executableSha256"] = FileSha256(executable);
        ValidateNavigation(graph, map, window, renderer, std::filesystem::path(argv[2]), std::move(identity), capture);
        return 0;
    }

    PlatformInput platformInput(window);
    Navigation navigation;
    SemanticBrowser browser;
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
        ApplyInput(graph, map, renderer, navigation, browser, input, size, elapsed);
        renderer.Draw(navigation, browser, size);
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
