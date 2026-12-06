#include "Interaction.hpp"
#include "GraphEngine.hpp"
#include "PlatformInput.hpp"
#include "ScaleBenchmark.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <pixie/render/gl/GlLoader.hpp>
#include <pixie_capi.h>
#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>

#include <array>
#include <limits>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <numbers>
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

Json GraphEngineIdentity() {
    const auto abi = cge_v1_abi_version();
    const auto version = EngineText(cge_v1_version());
    if (abi != CGE_ABI_VERSION || version != EXPLORER_GRAPH_ENGINE_VERSION)
        throw std::runtime_error("The loaded CatgirlGraphEngine version differs from the compiled SDK");
    HMODULE library = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&cge_v1_abi_version), &library)) {
        throw std::runtime_error("Cannot identify the loaded CatgirlGraphEngine library");
    }
    const auto path = ModulePath(library);
    const auto expectedPath = ModulePath(nullptr).parent_path() / "CatgirlGraphEngine.dll";
    if (!std::filesystem::equivalent(path, expectedPath))
        throw std::runtime_error("The loaded CatgirlGraphEngine library is outside the Explorer runtime");
    const auto hash = FileSha256(path);
    if (hash != EXPLORER_GRAPH_ENGINE_SHA256)
        throw std::runtime_error("The loaded CatgirlGraphEngine checksum differs from the SDK manifest");
    const auto utf8 = path.u8string();
    return {{"path", std::string(utf8.begin(), utf8.end())}, {"version", version}, {"abiVersion", abi},
            {"sha256", hash}, {"sdkId", EXPLORER_GRAPH_ENGINE_SDK_ID}};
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

void ValidateNavigation(const Graph& graph, const SemanticMap& map, const EngineCatalog& catalog,
                        pixie::Window& window, Renderer& renderer,
                        const std::filesystem::path& directory, Json identity, bool capture) {
    std::filesystem::create_directories(directory);
    const auto size = window.GetFramebufferSize();
    const auto hwnd = NativeWindow(window);
    auto camera = renderer.MakeNavigation();
    SemanticBrowser browser;
    pixie::Input input;
    ManualEditor* activeEditor = nullptr;
    ConstraintSession* activeConstraints = nullptr;
    ConfigurationPanel* activeSearch = nullptr;
    Json states = Json::array();
    const auto frame = [&] {
        camera.Update({size.width - PanelWidth(size.width), size.height});
        renderer.Draw(camera, browser, size, activeEditor);
    };
    const auto apply = [&](std::u32string_view text = {}) {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 1.0 / 60.0, activeEditor, text, activeConstraints, activeSearch);
    };
    const auto mouse = [&](pxPoint point) {
        input.SyncCursor(point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        apply();
        input.EndUpdate();
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
        apply();
        input.EndUpdate();
        frame();
    };
    const auto scenePoint = [&](Vertex vertex) -> std::optional<pxPoint> {
        const auto projected = camera.Camera().WorldToScreen(renderer.Place(vertex).position);
        if (!projected) return std::nullopt;
        const auto point = projected->pixel;
        if (point.x <= 0 || point.x >= camera.Camera().Viewport().width || point.y <= GraphHeaderHeight ||
            point.y >= size.height - GraphFooterHeight || renderer.Target(point)) return std::nullopt;
        const auto ray = camera.Camera().ScreenRay(point);
        if (!ray || renderer.PickVertex(*ray, browser.Hierarchy()) != vertex) return std::nullopt;
        return point;
    };
    const auto pick = [&](Vertex vertex) {
        const auto point = scenePoint(vertex);
        if (!point) throw std::runtime_error("Cannot pick the expected vertex in the scene: " + graph.At(vertex).id);
        const auto pose = camera.Pose();
        mouse(*point);
        if (browser.View().node != vertex || camera.Pose() != pose) {
            throw std::runtime_error("Viewport selection changed the camera or missed the visible graph vertex");
        }
    };
    const auto faceForPick = [&](Vertex vertex) {
        if (scenePoint(vertex)) return;
        const auto previous = camera.Pose();
        for (const auto pitch : {0.0, 0.5, -0.5, 0.9, -0.9}) {
            for (const auto yaw : {0.0, 0.55, -0.55, 1.1, -1.1, 1.7, -1.7, 3.14}) {
                auto pose = previous;
                pose.yaw += yaw;
                pose.pitch = std::clamp(pose.pitch + pitch, -1.48, 1.48);
                camera.Restore(pose);
                camera.Focus(renderer.Place(vertex));
                frame();
                if (scenePoint(vertex)) return;
            }
        }
        camera.Restore(previous);
        frame();
        throw std::runtime_error("No unobstructed viewport angle for " + graph.At(vertex).id);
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
        mouse(*point);
    };
    constexpr auto controlKey = static_cast<int>(pixie::Key::LeftControl);
    const auto press = [&](pixie::Key key, bool control = false) {
        if (control) input.SetKey(controlKey, true);
        input.SetKey(static_cast<int>(key), true);
        input.SetKey(static_cast<int>(key), false);
        if (control) input.SetKey(controlKey, false);
        apply();
        input.EndUpdate();
        frame();
    };
    const auto hold = [&](std::initializer_list<pixie::Key> keys, std::u32string_view text = {}) {
        for (const auto key : keys) input.SetKey(static_cast<int>(key), true);
        apply(text);
        for (const auto key : keys) input.SetKey(static_cast<int>(key), false);
        input.EndUpdate();
        frame();
    };
    const auto wheel = [&](double amount, bool control = false, std::optional<pxPoint> at = {}) {
        input.SyncCursor(at.value_or(pxPoint{camera.Camera().Viewport().width * 0.5, size.height * 0.5}));
        if (control) input.SetKey(controlKey, true);
        input.AddScroll({0, amount});
        if (control) input.SetKey(controlKey, false);
        apply();
        input.EndUpdate();
        frame();
    };
    const auto drag = [&](pixie::MouseButton button, pxPoint offset, std::optional<pixie::Key> modifier = {},
                          std::optional<pxPoint> start = {}) {
        const auto center = start.value_or(pxPoint{camera.Camera().Viewport().width * 0.5, size.height * 0.5});
        input.SyncCursor(center);
        if (modifier) input.SetKey(static_cast<int>(*modifier), true);
        input.SetMouseButton(static_cast<int>(button), true);
        input.SetCursor({center.x + offset.x, center.y + offset.y});
        apply();
        input.SetMouseButton(static_cast<int>(button), false);
        if (modifier) input.SetKey(static_cast<int>(*modifier), false);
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

    if (!renderer.VolumeOutlinesVisible()) throw std::runtime_error("Volume outlines must start visible");
    save("01_overview", "Open the spatial overview");
    press(pixie::Key::F1);
    if (renderer.VolumeOutlinesVisible()) throw std::runtime_error("F1 did not hide volume outlines");
    save("08_01_overview_volumes_hidden", "Hide volume outlines from the overview");
    press(pixie::Key::Home);
    if (renderer.VolumeOutlinesVisible()) throw std::runtime_error("Home reset the volume outline setting");
    press(pixie::Key::F1);
    if (!renderer.VolumeOutlinesVisible()) throw std::runtime_error("F1 did not restore volume outlines");
    save("08_02_overview_volumes_restored", "Restore volume outlines after Home");
    const auto start = camera.Camera().Position();
    const auto hairPosition = renderer.Place(hair).position;
    const auto still = [&] {
        if (glm::distance(start, camera.Camera().Position()) > 1e-10 || renderer.Place(hair).position != hairPosition) {
            throw std::runtime_error("Selection changed the camera or spatial positions");
        }
    };
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        if (!graph.At(vertex).children.empty() || map.Anchor(vertex)) continue;
        if (!scenePoint(vertex)) continue;
        pick(vertex);
        identity["viewportPickedId"] = graph.At(vertex).id;
        break;
    }
    if (!identity.contains("viewportPickedId")) throw std::runtime_error("No non-anchor leaf was pickable in the spatial overview");
    still();
    click({ActionKind::Overview});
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
    if (graph.At(hoodText).source == graph.At(species).source) throw std::runtime_error("Expected a cross-source relation");
    click({ActionKind::FollowTo, outfitEdge});
    if (browser.View().node != species) throw std::runtime_error("Cross-source relation did not reach its destination");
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

    if (capture) {
        const auto top = id("outfits#/k:slots/k:top");
        const auto hoodie = id("outfits#/k:slots/k:top/k:pieces/id:hoodie");
        expose(top);
        save("07_01_outfit_top", "Open Parte de cima in the semantic inspector");
        select(hoodie);
        save("07_02_hoodie", "Select Moletom com orelhinhas no capuz");
        const auto& incident = graph.At(hoodie).relations;
        const auto usesHood = std::ranges::find_if(incident, [&](auto index) {
            const auto& edge = graph.edges[index];
            return edge.from == hoodie && edge.to == hood && edge.type == "uses-property";
        });
        if (usesHood == incident.end()) throw std::runtime_error("Missing the hoodie-to-hood relation");
        click({ActionKind::Relation, *usesHood});
        save("07_03_uses_property", "Inspect the uses-property relation from the hoodie to Capuz");
        click({ActionKind::FollowTo, *usesHood});
        if (browser.View().node != hood || browser.View().relation != NoItem)
            throw std::runtime_error("The hoodie relation did not reach Capuz");
        still();
        click({ActionKind::Focus});
        const auto& place = renderer.Place(hood);
        if (camera.Pose().overview || (place.cluster.radius == 0.0 && camera.Pose().target != place.position))
            throw std::runtime_error("Focus did not frame Capuz");
        if (place.cluster.radius > 0.0) {
            for (int i = 0; i < 8; ++i) {
                const auto pixel = camera.Camera().WorldToScreen(place.cluster.center +
                    pxVec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1) * place.cluster.radius);
                if (!pixel || pixel->pixel.y <= GraphHeaderHeight || pixel->pixel.y >= size.height - GraphFooterHeight)
                    throw std::runtime_error("The focused Capuz envelope crosses the header or footer");
            }
        }
        save("07_04_hood_focus", "Focus the canonical Capuz property");
        wheel(45);
        save("07_05_hood_extreme", "Zoom from Capuz focus to the camera's minimum distance");
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL hoodie route capture failed");
        press(pixie::Key::Home);
        click({ActionKind::Overview});
    }

    click({ActionKind::Raw});
    select(graph.At(graph.root).children.front());
    if (browser.View().node != graph.At(graph.root).children.front()) throw std::runtime_error("Original source tree did not remain navigable");
    press(pixie::Key::Home);
    {
        using pixie::Key;
        const auto overview = camera.Pose();
        const auto forward = glm::normalize(overview.target - camera.Camera().Position());
        const auto right = glm::normalize(glm::cross(forward, pxVec3(0.0, 1.0, 0.0)));
        const auto up = glm::cross(right, forward);
        const auto move = [&](std::initializer_list<Key> keys, pxVec3 direction) {
            camera.Restore(overview);
            frame();
            const auto origin = camera.Camera().Position();
            hold(keys);
            const auto pose = camera.Pose();
            const auto delta = camera.Camera().Position() - origin;
            const auto step = glm::dot(delta, direction);
            if (step <= 0.1 || glm::length(delta - direction * step) > 1e-10 ||
                glm::distance(delta, pose.target - overview.target) > 1e-10 ||
                pose.distance != overview.distance || pose.yaw != overview.yaw || pose.pitch != overview.pitch) {
                throw std::runtime_error("Held movement keys did not translate the camera and target at a fixed zoom");
            }
            return step;
        };
        const auto wStep = move({Key::W}, up), sStep = move({Key::S}, -up);
        if (std::abs(move({Key::E}, up) - wStep) > 1e-10 ||
            std::abs(move({Key::Q}, -up) - sStep) > 1e-10 ||
            std::abs(move({Key::W, Key::E}, up) - wStep) > 1e-10 ||
            std::abs(move({Key::S, Key::Q}, -up) - sStep) > 1e-10) {
            throw std::runtime_error("Equivalent vertical keys changed the movement speed");
        }
        move({Key::A}, -right);
        move({Key::D}, right);
        move({Key::LeftShift, Key::W}, forward);
        move({Key::RightShift, Key::S}, -forward);
        press(Key::Home);
        press(Key::W);
        press(Key::S);
        if (camera.Pose() != overview) throw std::runtime_error("Released movement keys changed the camera");
        wheel(1.0);
        const auto zoomIn = camera.Pose();
        wheel(-2.0);
        const auto zoomOut = camera.Pose();
        if (zoomIn.target != overview.target || zoomOut.target != overview.target ||
            zoomIn.distance >= overview.distance || zoomOut.distance <= overview.distance) {
            throw std::runtime_error("Viewport wheel did not zoom around the camera target");
        }
        press(Key::Home);
        still();

        auto overlay = LinkOverlay::Open(directory / "text-input-smoke-overlay.json",
            identity.at("datasetSha256").get<std::string>(), graph);
        ManualEditor editor(overlay, graph);
        activeEditor = &editor;
        wheel(-2.0, true);
        const auto fieldPose = camera.Pose();
        click({ActionKind::Raw});
        select(graph.At(graph.root).children.front());
        click({ActionKind::ManualNew});
        click({ActionKind::ManualTitle});
        const auto editingView = browser.View();
        hold({Key::W}, U"w");
        hold({Key::S}, U"s");
        hold({Key::Num0}, U"0");
        press(Key::Num0, true);
        wheel(2.0, true);
        if (editor.Field() != TextField::Title || !editor.Draft() || editor.Draft()->title != "ws0" ||
            browser.View() != editingView || camera.Pose() != fieldPose || camera.VerticalFov() != 58.0) {
            throw std::runtime_error("Typing or a lens shortcut escaped the focused text field");
        }
        click({ActionKind::ManualCancel});
        activeEditor = nullptr;
        press(Key::Home);
        identity["cameraControls"] = {{"verticalStepW", wStep}, {"verticalStepS", sStep},
            {"distance", overview.distance}, {"wheelZoomInDistance", zoomIn.distance},
            {"wheelZoomOutDistance", zoomOut.distance}, {"equivalentKeysShareSpeed", true},
            {"sidewaysAndShiftMovement", true}, {"focusedFieldAcceptsWS", true}, {"focusedFieldKeepsLens", true}};
    }

    {
        using pixie::Key;
        using pixie::MouseButton;
        const pxPoint offset{36, -14};
        constexpr double sensitivity = 0.006;
        const auto snapshot = [&] {
            const auto pose = camera.Pose();
            const auto eye = camera.Camera().Position();
            return Json{{"position", {eye.x, eye.y, eye.z}}, {"target", {pose.target.x, pose.target.y, pose.target.z}},
                {"yaw", pose.yaw}, {"pitch", pose.pitch}, {"distance", pose.distance}, {"verticalFov", camera.VerticalFov()}};
        };
        const auto image = [&](std::string_view label) {
            if (capture) CaptureFrame(directory / (std::string(label) + ".ppm"), size);
        };
        const auto check = [](bool condition, const char* message) { if (!condition) throw std::runtime_error(message); };
        Json gestures = Json::object();
        const auto testDrag = [&](std::string_view name, std::optional<Key> alt = {}) {
            const auto before = camera.Pose();
            const auto eye = camera.Camera().Position();
            const auto lens = camera.VerticalFov();
            const auto view = browser.View();
            const auto initial = snapshot();
            drag(MouseButton::Right, offset, alt);
            const auto after = camera.Pose();
            const auto nextEye = camera.Camera().Position();
            check(after.distance == before.distance && camera.VerticalFov() == lens && browser.View() == view,
                  "A right drag changed the distance, lens or selection");
            check(std::abs(after.yaw - before.yaw + offset.x * sensitivity) < 1e-12 &&
                  std::abs(after.pitch - before.pitch - offset.y * sensitivity) < 1e-12,
                  "Right drag angular sensitivity changed");
            check(std::abs(glm::distance(after.target, nextEye) - before.distance) < 1e-9,
                  "Right drag displaced the target along the view ray");
            if (alt)
                check(after.target == before.target && glm::distance(nextEye, eye) > 0.1, "Alt drag did not orbit its target");
            else
                check(nextEye == eye && after.target != before.target, "Free look did not keep the eye fixed");
            gestures[name] = {{"before", initial}, {"after", snapshot()}, {"pixels", {offset.x, offset.y}}};
        };
        image("13_01_opening_before");
        testDrag("openingFreeLook");
        image("13_02_opening_free_look");
        testDrag("leftAltOrbit", Key::LeftAlt);
        image("13_03_left_alt_orbit");

        press(Key::Home);
        expose(prefabs);
        press(Key::F);
        testDrag("focusedFreeLook");
        const auto flyPose = camera.Pose();
        const auto flyEye = camera.Camera().Position();
        const auto flyForward = glm::normalize(flyPose.target - flyEye);
        hold({Key::LeftShift, Key::W});
        const auto step = camera.Camera().Position() - flyEye;
        check(glm::dot(step, flyForward) > 0.0 && glm::length(glm::cross(step, flyForward)) < 1e-10 &&
              glm::distance(step, camera.Pose().target - flyPose.target) < 1e-10 &&
              camera.Pose().yaw == flyPose.yaw && camera.Pose().pitch == flyPose.pitch &&
              camera.Pose().distance == flyPose.distance, "Forward flight changed the free-look rotation or zoom");
        wheel(1.0);
        wheel(-4.0, true);
        check(camera.Pose().distance < flyPose.distance && camera.VerticalFov() == 64.0,
              "Free-look lens and distance qualification did not change the camera setup");
        image("13_04_close_before");
        testDrag("freeLookAfterFlyZoomAndFov");
        image("13_05_close_free_look");

        const auto historyPose = camera.Pose();
        const auto historyEye = camera.Camera().Position();
        press(Key::Up);
        check(browser.View().node == graph.At(prefabs).parent.value(), "Cannot test Back from a free-look pose");
        press(Key::F);
        check(camera.Pose() != historyPose, "Focus did not move away from the saved free-look pose");
        press(Key::Backspace);
        check(browser.View().node == prefabs && camera.Pose() == historyPose &&
              camera.Camera().Position() == historyEye && camera.VerticalFov() == 64.0,
              "Back did not restore the free-look pose and session lens");
        testDrag("rightAltOrbit", Key::RightAlt);
        image("13_06_right_alt_orbit");

        const auto beforePanel = snapshot();
        const pxPoint inspector{static_cast<double>(size.width - 100), size.height * 0.5};
        drag(MouseButton::Right, offset, {}, inspector);
        drag(MouseButton::Right, offset, Key::RightAlt, inspector);
        check(snapshot() == beforePanel, "A right drag over the inspector turned the camera");

        constexpr auto right = static_cast<int>(MouseButton::Right);
        constexpr auto leftAlt = static_cast<int>(Key::LeftAlt);
        const pxPoint center{camera.Camera().Viewport().width * 0.5, size.height * 0.5};
        const auto flush = [&] { apply(); input.EndUpdate(); frame(); };
        input.SyncCursor(center);
        input.SetMouseButton(right, true);
        flush();
        const auto beforeSwitch = snapshot();
        input.SetKey(leftAlt, true);
        flush();
        check(snapshot() == beforeSwitch, "Pressing Alt mid-drag changed the camera");
        input.SetKey(leftAlt, false);
        flush();
        check(snapshot() == beforeSwitch, "Releasing Alt mid-drag changed the camera");

        auto expected = camera;
        expected.Look(12, -6);
        expected.Orbit(-7, 3);
        expected.Look(5, 9);
        expected.Update(camera.Camera().Viewport());
        input.SetCursor({center.x + 12, center.y - 6});
        input.SetKey(leftAlt, true);
        input.SetCursor({center.x + 5, center.y - 3});
        input.SetKey(leftAlt, false);
        input.SetCursor({center.x + 10, center.y + 6});
        input.SetMouseButton(right, false);
        flush();
        check(camera.Pose() == expected.Pose() && camera.Camera().Position() == expected.Camera().Position(),
              "Pointer movement was assigned to the wrong mode in a buffered drag");
        gestures["bufferedModeSwitch"] = {{"before", beforeSwitch}, {"after", snapshot()},
            {"segments", {{"look", {12, -6}}, {"orbit", {-7, 3}}, {"lookAgain", {5, 9}}}}};

        press(Key::F);
        faceForPick(prefabs);
        pick(prefabs);
        press(Key::Home);
        still();
        identity["rightDrag"] = {{"radiansPerPixel", sensitivity}, {"gestures", std::move(gestures)},
            {"stationaryModifierSwitch", true}, {"inspectorStable", true}, {"backRestoredFreeLook", true},
            {"focusedPicking", true}, {"forwardTranslation", true}};
    }

    const auto requireFov = [&](double degrees) {
        const auto projection = camera.Camera().MakeView().ProjectionMatrix()[1][1];
        const auto expected = 1.0 / std::tan(degrees * std::numbers::pi / 360.0);
        if (camera.VerticalFov() != degrees || std::abs(projection - expected) > 1e-10)
            throw std::runtime_error("The field of view and camera projection disagree");
    };
    const auto requirePosition = [&](const CameraPose& pose, pxVec3 position) {
        const auto current = camera.Pose();
        if (current.target != pose.target || current.yaw != pose.yaw || current.pitch != pose.pitch ||
            current.distance != pose.distance || camera.Camera().Position() != position)
            throw std::runtime_error("A field of view gesture moved the camera");
    };
    {
        using pixie::Key;
        const auto overview = camera.Pose();
        const auto origin = camera.Camera().Position();
        wheel(100.0, true);
        requireFov(25.0);
        requirePosition(overview, origin);
        wheel(-100.0, true);
        requireFov(90.0);
        requirePosition(overview, origin);
        press(Key::Num0, true);
        requireFov(52.0);
        requirePosition(overview, origin);

        expose(prefabs);
        const auto inspectorStart = browser.Scroll();
        const auto overflow = renderer.ScrollLimit();
        if (overflow <= inspectorStart) throw std::runtime_error("The prefab inspector must have rows below the viewport");
        const pxPoint inspector{static_cast<double>(size.width - 25), 310};
        wheel(-3.0, true, inspector);
        const auto inspectorScrolled = browser.Scroll();
        if (inspectorScrolled <= inspectorStart)
            throw std::runtime_error("Control wheel did not scroll the inspector");
        wheel(3.0, false, inspector);
        if (browser.Scroll() != inspectorStart) throw std::runtime_error("Plain wheel did not return the inspector scroll");
        requireFov(52.0);
        requirePosition(overview, origin);

        click({ActionKind::Overview});
        expose(hood);
        drag(pixie::MouseButton::Right, {57, 45}, Key::LeftAlt);
        press(Key::F);
        const auto oblique = camera.Pose();
        const auto eye = camera.Camera().Position();
        if (oblique.overview || oblique.yaw == overview.yaw || oblique.pitch == overview.pitch)
            throw std::runtime_error("The field of view evidence camera is not oblique and focused");

        Json lenses = Json::array();
        const auto record = [&](std::string name, std::string description, double degrees) {
            requireFov(degrees);
            requirePosition(oblique, eye);
            const auto& aim = oblique.target;
            const auto lens = camera.Camera().MakeView().ProjectionMatrix()[1][1];
            const auto viewport = camera.Camera().Viewport();
            lenses.push_back({{"file", name + ".png"}, {"verticalFov", degrees}, {"projectionY", lens},
                {"position", {eye.x, eye.y, eye.z}}, {"target", {aim.x, aim.y, aim.z}},
                {"yaw", oblique.yaw}, {"pitch", oblique.pitch}, {"distance", oblique.distance},
                {"viewport", {viewport.width, viewport.height}}});
            if (capture) save(std::move(name), std::move(description));
        };
        record("10_01_fov_default", "Hold the oblique camera pose at the default field of view", 52.0);
        wheel(8.0, true);
        record("10_02_fov_narrow", "Narrow the field of view with Control and the wheel", 28.0);
        wheel(-18.0, true);
        record("10_03_fov_wide", "Widen the field of view with Control and the wheel", 82.0);
        const auto viewport = camera.Camera().Viewport();
        camera.Update({viewport.width - 100, viewport.height - 80});
        requireFov(82.0);
        requirePosition(oblique, eye);
        frame();
        press(Key::Num0, true);
        record("10_04_fov_reset", "Restore 52 degrees without moving the oblique camera", 52.0);

        wheel(-10.0, true);
        const auto beforePan = camera.Camera().WorldToScreen(oblique.target);
        drag(pixie::MouseButton::Middle, {24, -19});
        const auto afterPan = camera.Camera().WorldToScreen(oblique.target);
        if (!beforePan || !afterPan || std::abs(afterPan->pixel.x - beforePan->pixel.x - 24) > 1e-7 ||
            std::abs(afterPan->pixel.y - beforePan->pixel.y + 19) > 1e-7)
            throw std::runtime_error("Camera pan did not match the active field of view");
        const auto pickAt = [&](double angle) {
            press(Key::F);
            requireFov(angle);
            faceForPick(hood);
            pick(hood);
            requireFov(angle);
        };
        pickAt(82.0);
        wheel(18.0, true);
        pickAt(28.0);
        wheel(100.0, true);
        pickAt(25.0);
        wheel(-100.0, true);
        pickAt(90.0);
        press(Key::Home);
        requireFov(52.0);
        still();
        identity["fieldOfView"] = {{"samples", std::move(lenses)}, {"minimum", 25}, {"maximum", 90},
            {"overviewPosePreserved", true}, {"inspectorScroll", true}, {"resizeKeepsAngle", true},
            {"inspectorScrollLimit", overflow}, {"inspectorScrollBefore", inspectorStart},
            {"inspectorScrollAfterControlWheel", inspectorScrolled},
            {"panMatchesProjection", true}, {"focusAndPicking", true}, {"pickingAngles", {25, 28, 82, 90}}};
    }

    const auto catalogRoot = id("catalog#");
    const auto catalogVars = id("catalog#/k:vars");
    const auto hoodOptions = *graph.At(hoodOption).parent;
    const auto& hierarchy = browser.Hierarchy();
    const auto prefabPosition = renderer.Place(prefab).position;
    click({ActionKind::Raw});
    select(catalogRoot);
    select(catalogVars);
    click({ActionKind::ToggleBranch, catalogVars});
    select(catalogRoot);
    click({ActionKind::ToggleBranch, catalogRoot});
    if (hierarchy.Representative(species) != catalogRoot || hierarchy.Visible(species)) {
        throw std::runtime_error("A folded source did not cover its nested vertex");
    }

    click({ActionKind::Overview});
    expose(hood);
    click({ActionKind::Focus});
    faceForPick(hood);
    const auto foldPose = camera.Pose();
    click({ActionKind::ToggleBranch, hood});
    if (hierarchy.Visible(hoodOptions) || hierarchy.HiddenDescendants(hood) < 2 || camera.Pose() != foldPose) {
        throw std::runtime_error("Folding Hood did not only change its local visibility");
    }
    const auto foldedView = browser.View();
    const auto foldedRevision = hierarchy.Revision();
    const auto foldedPick = scenePoint(hood);
    if (!foldedPick) throw std::runtime_error("The folded Hood marker must remain pickable");
    const auto checkVolumes = [&](bool visible) {
        if (renderer.VolumeOutlinesVisible() != visible || camera.Pose() != foldPose ||
            browser.View() != foldedView || hierarchy.Revision() != foldedRevision ||
            !hierarchy.Collapsed(hood) || hierarchy.Visible(hoodOptions) || scenePoint(hood) != foldedPick) {
            throw std::runtime_error("Toggling outlines changed the folded scene or failed to apply");
        }
    };
    save("08_03_folded_volumes_visible", "Keep the selected Hood and its folded branch with volumes visible");
    constexpr auto volumeKey = static_cast<int>(pixie::Key::F1);
    input.SyncCursor({static_cast<double>(size.width - 25), 310});
    input.SetKey(volumeKey, true);
    apply();
    input.EndUpdate();
    frame();
    checkVolumes(false);
    input.SetKey(volumeKey, pixie::InputAction::Repeat, pixie::InputModifiers::None);
    apply();
    input.SetKey(volumeKey, false);
    input.EndUpdate();
    frame();
    checkVolumes(false);
    save("08_04_folded_volumes_hidden", "Hide volumes with the cursor over the inspector");
    press(pixie::Key::F1);
    checkVolumes(true);
    save("08_05_folded_volumes_restored", "Restore volumes at the same camera, selection and fold state");
    if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL volume outline toggle failed");

    press(pixie::Key::F1);
    click({ActionKind::Relation, outfitEdge});
    if (browser.View().relation != outfitEdge) throw std::runtime_error("Folded source relation could not be inspected");
    click({ActionKind::Back});
    if (renderer.VolumeOutlinesVisible()) throw std::runtime_error("Inspector navigation reset the volume outline setting");
    press(pixie::Key::F1);
    identity["volumeOutlines"] = {{"visibleOnStartup", true}, {"persistentAcrossHomeAndNavigation", true},
        {"singleToggleWhenHeld", true}, {"preservedCameraSelectionFoldsAndPicking", true}};
    click({ActionKind::ToggleBranch, hood});
    faceForPick(hoodOptions);
    pick(hoodOptions);
    click({ActionKind::Focus});
    click({ActionKind::ToggleBranch, hoodOptions});
    if (hierarchy.Visible(hoodOption) || hierarchy.Representative(hoodText) != hoodOptions) {
        throw std::runtime_error("Folding a nested branch did not hide its descendants");
    }
    if (scenePoint(hoodOption)) throw std::runtime_error("A folded marker was still pickable");
    click({ActionKind::ToggleBranch, hoodOptions});
    faceForPick(hoodOption);
    pick(hoodOption);
    click({ActionKind::Focus});
    for (int step = 0; step < 18 && !scenePoint(hoodText); ++step) wheel(-0.65);
    faceForPick(hoodText);
    pick(hoodText);
    (void)relation(hoodText, species);
    wheel(-4.0, true);
    const auto beforeFollow = camera.Pose();
    const auto sourceView = browser.View();
    click({ActionKind::FollowScene, species});
    requireFov(64.0);
    if (browser.View().node != species || !hierarchy.Visible(species) ||
        hierarchy.Collapsed(catalogRoot) || hierarchy.Collapsed(catalogVars) || camera.Pose() == beforeFollow) {
        throw std::runtime_error("Scene follow did not reveal and focus the cross-source endpoint");
    }
    wheel(-2.0, true);
    click({ActionKind::Back});
    requireFov(70.0);
    if (browser.View() != sourceView || camera.Pose() != beforeFollow || hierarchy.Visible(species) ||
        !hierarchy.Collapsed(catalogRoot) || !hierarchy.Collapsed(catalogVars) ||
        renderer.Place(prefab).position != prefabPosition || !hierarchy.Visible(prefab)) {
        throw std::runtime_error("Back failed to restore the view or changed an unrelated region");
    }
    press(pixie::Key::Num0, true);
    requireFov(52.0);
    identity["fieldOfView"]["backKeepsAngle"] = true;
    save("06_spatial_branch_return", "Return to the Outfit relation and restore the folded Catalog and previous camera");
    identity["spatialTraversal"] = {{"pickedDescendants", {graph.At(hoodOptions).id, graph.At(hoodOption).id, graph.At(hoodText).id}},
                                    {"source", graph.At(hoodText).id}, {"destination", graph.At(species).id},
                                    {"restoredSelectionCameraAndFolds", true}, {"unrelatedRegionPreserved", true}};
    if (const auto selfie = graph.ids.find("prefabs#/k:prefabs/id:mirror-selfie-full"); selfie != graph.ids.end()) {
        press(pixie::Key::Home);
        expose(prefabs);
        select(selfie->second);
        click({ActionKind::Focus});
        click({ActionKind::Overview});
        faceForPick(selfie->second);
        pick(selfie->second);
        identity["selfiePicking"] = graph.At(selfie->second).id;
        save("09_selfie", "Pick the mirror selfie prefab at its focused position");
        press(pixie::Key::Home);
    }
    if (const auto added = graph.ids.find("prefabs#/k:prefabs/id:ed-lapel"); added != graph.ids.end()) {
        press(pixie::Key::Home);
        expose(prefabs);
        select(added->second);
        click({ActionKind::Focus});
        click({ActionKind::Overview});
        faceForPick(added->second);
        pick(added->second);
        const auto defaults = id("prefabs#/k:prefabs/id:ed-lapel/k:defaults");
        select(defaults);
        const auto followDefault = [&](std::string field, Vertex destination) {
            const auto from = id("prefabs#/k:prefabs/id:ed-lapel/k:defaults/k:" + field);
            const auto& rows = graph.At(from).relations;
            const auto found = std::ranges::find_if(rows, [&](std::size_t index) {
                const auto& edge = graph.edges[index];
                return edge.from == from && edge.to == destination && edge.type == "prefab-default";
            });
            if (found == rows.end()) throw std::runtime_error("Missing imported preset default: " + field);
            click({ActionKind::Relation, *found});
            const auto sourceView = browser.View();
            const auto sourcePose = camera.Pose();
            click({ActionKind::FollowScene, destination});
            if (browser.View().node != destination) throw std::runtime_error("Could not follow expanded preset default");
            click({ActionKind::Back});
            if (browser.View() != sourceView || camera.Pose() != sourcePose) {
                throw std::runtime_error("Expanded preset traversal did not restore its source view");
            }
            return graph.At(destination).id;
        };
        const auto newBackground = followDefault("background", id("catalog#/k:vars/k:background/k:options/id:studio-noir"));
        const auto existingOutfit = followDefault("outfit", id("outfits#/k:slots/k:full/k:pieces/id:office"));
        identity["catalogExpansionTraversal"] = {{"pickedNewVertex", graph.At(added->second).id},
                                                 {"followedNewBackground", newBackground},
                                                 {"followedExistingOutfit", existingOutfit},
                                                 {"returnedToSource", true}};
        const auto destination = id("outfits#/k:slots/k:full/k:pieces/id:office");
        const auto& outgoing = graph.At(added->second).relations;
        const auto derived = std::ranges::find_if(outgoing, [&](std::size_t index) {
            const auto& edge = graph.edges[index];
            return edge.derivation && edge.from == added->second && edge.to == destination &&
                edge.type == "prefab-default" && edge.qualifier == "outfit";
        });
        if (derived == outgoing.end()) throw std::runtime_error("Missing canonical prefab-to-outfit default");
        auto overlay = LinkOverlay::Open(directory / "topology-smoke-overlay.json",
            identity.at("datasetSha256").get<std::string>(), graph);
        ManualEditor editor(overlay, graph);
        activeEditor = &editor;
        select(added->second);
        if (browser.View().node != added->second) throw std::runtime_error("Expected the canonical prefab for traversal");
        const auto stationaryCamera = camera.Pose();
        const auto stationaryPosition = renderer.Place(destination).position;
        click({ActionKind::ManualFilters});
        click({ActionKind::ManualOriginFilter, static_cast<std::size_t>(LinkFilter::Derived)});
        click({ActionKind::ManualDepth, 1});
        const auto one = Explore(graph, map, overlay, added->second, editor.Query(), 768);
        click({ActionKind::ManualDepth, 1});
        const auto two = Explore(graph, map, overlay, added->second, editor.Query(), 768);
        if (one.edges.empty() || two.edges.size() <= one.edges.size() || editor.Query().depth != 2 ||
            !std::ranges::all_of(two.edges, [](const VisibleRelation& edge) { return edge.origin == RelationOrigin::Derived; }) ||
            camera.Pose() != stationaryCamera || renderer.Place(destination).position != stationaryPosition) {
            throw std::runtime_error("Derived neighborhoods did not expand while preserving spatial context");
        }
        click({ActionKind::ManualFilters});
        click({ActionKind::Relation, *derived});
        const auto relationView = browser.View();
        if (relationView.relation != *derived || renderer.FollowTarget(browser) != destination)
            throw std::runtime_error("Derived relation did not highlight the canonical endpoint in the scene");
        click({ActionKind::FollowScene, destination});
        if (browser.View().node != destination || camera.Pose() == stationaryCamera)
            throw std::runtime_error("Could not follow the derived connection across source regions");
        click({ActionKind::Back});
        if (browser.View() != relationView || camera.Pose() != stationaryCamera ||
            renderer.Place(destination).position != stationaryPosition)
            throw std::runtime_error("Derived traversal did not restore the source view");
        const auto& edge = graph.edges[*derived];
        identity["topologyTraversal"] = {{"source", graph.At(edge.from).id}, {"destination", graph.At(edge.to).id},
            {"type", edge.type}, {"qualifier", edge.qualifier}, {"rule", edge.derivation->rule},
            {"oneHopEdges", one.edges.size()}, {"twoHopEdges", two.edges.size()}, {"returnedToSource", true}};
        if (std::ranges::find(editor.Types(), "co-occurrence") != editor.Types().end()) {
            const auto cameraOption = id("catalog#/k:vars/k:camera/k:options/id:knees");
            const auto& incident = graph.At(destination).relations;
            const auto observation = std::ranges::find_if(incident, [&](std::size_t index) {
                const auto& candidate = graph.edges[index];
                return candidate.from == cameraOption && candidate.to == destination && candidate.type == "co-occurrence";
            });
            if (observation == incident.end()) throw std::runtime_error("Missing observed camera and outfit defaults");
            const auto& observedEdge = graph.edges[*observation];
            const auto& proof = observedEdge.derivation->coOccurrence.value();
            if (observedEdge.directed || proof.frequency != 2 || proof.contexts.size() != 1 ||
                proof.contexts.front().prefabs.size() != 2) throw std::runtime_error("Invalid observed prefab support");
            click({ActionKind::FollowScene, destination});
            const auto previousPose = camera.Pose();
            click({ActionKind::ManualFilters});
            click({ActionKind::ManualDirectionFilter, static_cast<std::size_t>(DirectionFilter::Undirected)});
            click({ActionKind::ManualFilters});
            click({ActionKind::Relation, *observation});
            if (renderer.FollowTarget(browser) != cameraOption || camera.Pose() != previousPose)
                throw std::runtime_error("Undirected co-occurrence did not highlight from its outfit endpoint");
            const auto coOccurrenceView = browser.View();
            click({ActionKind::FollowScene, cameraOption});
            if (browser.View().node != cameraOption) throw std::runtime_error("Co-occurrence did not cross into Catalog");
            click({ActionKind::Back});
            if (browser.View() != coOccurrenceView || camera.Pose() != previousPose)
                throw std::runtime_error("Co-occurrence traversal did not restore the outfit and camera");
            Json witnesses = Json::array();
            for (const auto prefab : proof.contexts.front().prefabs) witnesses.push_back(graph.At(prefab).id);
            identity["coOccurrenceTraversal"] = {{"source", graph.At(destination).id}, {"destination", graph.At(cameraOption).id},
                {"direction", "undirected"}, {"frequency", proof.frequency}, {"prefabs", std::move(witnesses)},
                {"returnedToSource", true}};
        }
        ConstraintSession partial(graph, catalog);
        ConfigurationPanel search;
        renderer.SetConstraints(partial);
        renderer.SetSearch(search);
        activeConstraints = &partial;
        activeSearch = &search;
        const auto modeAxis = id("outfits#/k:modes");
        const auto ready = id("outfits#/k:modes/id:ready");
        const auto full = id("outfits#/k:slots/k:full");
        const auto idolPiece = id("outfits#/k:slots/k:full/k:pieces/id:theme-idol");
        const auto themeAxis = id("catalog#/k:vars/k:theme");
        const auto gothic = id("catalog#/k:vars/k:theme/k:options/id:gothic");
        const auto initialDraftPose = camera.Pose();
        const auto rulesSelect = [&](Vertex axis, Vertex option) {
            if (browser.RuleScope() != NoItem) click({ActionKind::RuleScopes});
            click({ActionKind::RuleScope, partial.Find({axis}).value()});
            click({ActionKind::RuleToggle, option});
        };
        click({ActionKind::RulePanel});
        rulesSelect(modeAxis, ready);
        rulesSelect(full, idolPiece);
        rulesSelect(themeAxis, gothic);
        const auto conflicts = partial.ConflictCount();
        if (!conflicts || camera.Pose() != initialDraftPose || browser.View().node != gothic)
            throw std::runtime_error("The draft did not show the theme conflict at a stable camera pose");
        click({ActionKind::RuleToggle, gothic});
        if (partial.ConflictCount()) throw std::runtime_error("Removing the theme did not resolve the local conflict");
        rulesSelect(full, idolPiece);
        const auto& domain = partial.Domains()[partial.Find({themeAxis}).value()];
        if (!std::ranges::all_of(domain.options, [](const auto& option) {
                return option.state == OptionState::Available && !option.selected;
            })) throw std::runtime_error("Removing the piece did not restore the theme domain");
        identity["constraintInteraction"] = {{"piece", graph.At(idolPiece).id}, {"conflictingTheme", graph.At(gothic).id},
            {"reportedConflicts", conflicts}, {"cameraStable", true}, {"themeDomainRestored", true}};
        rulesSelect(full, idolPiece);
        const auto draftRevision = partial.Revision();
        click({ActionKind::SearchPanel});
        click({ActionKind::SearchScope, partial.Find({full}).value()});
        click({ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Find)});
        while (search.Report() && search.Report()->stop == SearchStop::Running) search.Advance();
        const auto* searchReport = search.Report();
        const auto idol = id("catalog#/k:vars/k:theme/k:options/id:idol");
        if (!searchReport || searchReport->status != SearchStatus::Sat ||
            !std::ranges::any_of(searchReport->witnesses.front().raw, [&](const auto& row) {
                return row.choice.value == idol && row.use == ValueUse::Effective;
            }) || camera.Pose() != initialDraftPose || partial.Revision() != draftRevision)
            throw std::runtime_error("Configuration search did not produce the expected witness on a stable draft and camera");
        click({ActionKind::Select, idol});
        if (browser.View().node != idol || camera.Pose() != initialDraftPose)
            throw std::runtime_error("Witness navigation did not preserve the camera");
        identity["configurationSearch"] = {{"status", "SAT"}, {"includedScope", graph.At(full).id},
            {"witnessVertex", graph.At(idol).id}, {"states", searchReport->states},
            {"elapsedMs", searchReport->elapsedMs}, {"cameraStable", true}, {"draftPreserved", true}};
        const auto builder = id("outfits#/k:slots/k:full/k:pieces/id:exp2-bikini-builder");
        const auto declaration = id("outfits#/k:slots/k:full/k:pieces/id:exp2-bikini-builder/k:modestyProfile");
        const auto lighting = id("catalog#/k:vars/k:sceneLighting");
        const auto golden = id("catalog#/k:vars/k:sceneLighting/k:options/id:exp2-light-golden");
        click({ActionKind::SearchPanel});
        rulesSelect(full, idolPiece);
        click({ActionKind::RuleToggle, builder});
        click({ActionKind::RuleSource, declaration});
        if (browser.View().node != declaration || camera.Pose() != initialDraftPose)
            throw std::runtime_error("Expansion profile declaration did not open at a stable camera pose");
        click({ActionKind::RulePanel});
        rulesSelect(lighting, golden);
        const auto expansionRevision = partial.Revision();
        click({ActionKind::SearchPanel});
        click({ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Find)});
        while (search.Report() && search.Report()->stop == SearchStop::Running) search.Advance();
        const auto* expansion = search.Report();
        if (!expansion || expansion->status != SearchStatus::Sat ||
            !std::ranges::any_of(expansion->witnesses.front().raw, [&](const auto& row) {
                return row.choice.value == golden && row.locked && row.use == ValueUse::Effective;
            }))
            throw std::runtime_error("Expansion search missed the graph's locked scene-lighting value");
        click({ActionKind::Select, golden});
        if (browser.View().node != golden || camera.Pose() != initialDraftPose || partial.Revision() != expansionRevision)
            throw std::runtime_error("Expansion witness navigation changed the draft or camera");
        identity["expansion02"] = {{"status", "SAT"}, {"profileDeclaration", graph.At(declaration).id},
            {"witnessVertex", graph.At(golden).id}, {"states", expansion->states},
            {"cameraStable", true}, {"draftPreserved", true}};
        activeSearch = nullptr;
        activeConstraints = nullptr;
        activeEditor = nullptr;
    }
    identity["status"] = "passed";
    identity["graphics"] = GraphicsIdentity();
    identity["window"] = {{"framebuffer", {size.width, size.height}}, {"dpi", GetDpiForWindow(hwnd)},
                          {"maximized", IsZoomed(hwnd) != 0}, {"visible", IsWindowVisible(hwnd) != 0}};
    identity["interaction"] = {"viewport-picking", "nested-folds", "scene-follow", "cross-source-relation", "macro", "subdomain", "axis", "option", "canonical-domain", "source-hierarchy",
                                "inspect-relation", "follow-destination", "back", "stationary-selection", "focus", "reset",
                                "keyboard-movement", "viewport-wheel-zoom", "focused-text-input", "field-of-view",
                                "free-look", "alt-orbit"};
    identity["states"] = std::move(states);
    WriteJson(directory / "runtime-validation.json", identity);
}

std::filesystem::path DefaultOverlayPath() {
    return ModulePath(nullptr).parent_path() / "runtime25" / "manual-links.json";
}

void KeepWindowOpen(const pixie::Window& window) {
    using SetShouldClose = void (*)(GLFWwindow*, int);
    const auto module = GetModuleHandleW(L"glfw3.dll");
    const auto reset = reinterpret_cast<SetShouldClose>(GetProcAddress(module, "glfwSetWindowShouldClose"));
    if (!reset) throw std::runtime_error("Cannot protect an unsaved overlay from closing");
    reset(window.Handle(), 0);
}

void ValidateAuthorship(std::string_view stage, const std::filesystem::path& directory, const Graph& graph,
                        const SemanticMap& map, pixie::Window& window, Renderer& renderer, Json report) {
    std::filesystem::create_directories(directory);
    const auto fixture = directory / "TEST-FIXTURE-manual-links.json";
    const bool creating = stage == "create-edit";
    if (std::filesystem::exists(fixture) == creating) {
        throw std::runtime_error(creating ? "Use a new evidence directory" : "Prior process did not save the test overlay");
    }
    auto overlay = LinkOverlay::Open(fixture, report.at("datasetSha256").get<std::string>(), graph);
    if (!overlay.Writable()) throw std::runtime_error(overlay.Error());
    ManualEditor editor(overlay, graph);
    SemanticBrowser browser;
    auto camera = renderer.MakeNavigation();
    pixie::Input input;
    const auto size = window.GetFramebufferSize();
    const auto hwnd = NativeWindow(window);
    Json states = Json::array();
    const auto frame = [&] {
        camera.Update({size.width - PanelWidth(size.width), size.height});
        renderer.Draw(camera, browser, size, &editor);
    };
    const auto apply = [&](std::u32string_view text = {}) {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 1.0 / 60.0, &editor, text);
    };
    const auto require = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(message);
    };
    const auto click = [&](Action action) {
        std::optional<pxPoint> point;
        while (!point) {
            frame();
            point = renderer.ControlPoint(action);
            if (point) break;
            const auto offset = browser.Scroll();
            input.SyncCursor({static_cast<double>(size.width - 25), 310});
            input.AddScroll({0, -3.0});
            apply();
            input.EndUpdate();
            if (offset == browser.Scroll()) break;
        }
        if (!point || renderer.Target(*point) != action) {
            throw std::runtime_error("Evidence control unavailable: " + std::to_string(static_cast<int>(action.kind)) +
                                     " / " + std::to_string(action.index));
        }
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        apply();
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
        input.EndUpdate();
        frame();
    };
    const auto key = [&](pixie::Key code) {
        input.SetKey(static_cast<int>(code), true);
        input.SetKey(static_cast<int>(code), false);
        apply();
        input.EndUpdate();
    };
    const auto select = [&](Vertex node) { click({ActionKind::Select, node}); };
    const auto expose = [&](Vertex node) {
        const auto* anchor = map.Anchor(node);
        click({ActionKind::Overview});
        click({ActionKind::Macro, anchor->macro});
        click({ActionKind::Group, anchor->group});
        select(node);
    };
    frame();
    const auto initialCamera = camera.Camera().Position();
    const auto beige = graph.ids.at("catalog#/k:lists/k:colors/id:beige");
    const auto colors = graph.ids.at("catalog#/k:lists/k:colors");
    const auto hair = graph.ids.at("catalog#/k:vars/k:hairDyeColor");
    const auto species = graph.ids.at("catalog#/k:vars/k:species");
    const auto hood = graph.ids.at("outfits#/k:props/k:hood");
    const auto beigePosition = renderer.Place(beige).position;
    const auto speciesPosition = renderer.Place(species).position;
    const auto capture = [&](std::string filename, std::string action) {
        frame();
        const auto position = camera.Camera().Position();
        require(glm::distance(position, initialCamera) <= 1e-10 &&
                renderer.Place(beige).position == beigePosition && renderer.Place(species).position == speciesPosition,
                "Selection or editing changed the camera or presentation positions");
        Json state{{"file", filename + ".png"}, {"action", action}, {"authoredCount", overlay.Links().size()},
                   {"camera", {position.x, position.y, position.z}}};
        if (browser.View().node != NoItem) state["selection"] = graph.At(browser.View().node).id;
        if (browser.View().relation != NoItem) {
            const auto& edge = graph.edges.at(browser.View().relation);
            state["importedRelation"] = {{"index", browser.View().relation}, {"from", graph.At(edge.from).id},
                                         {"to", graph.At(edge.to).id}, {"type", edge.type}, {"qualifier", edge.qualifier}};
        }
        if (const auto* link = editor.Inspected()) {
            state["link"] = {{"id", link->id}, {"title", link->fields.title}, {"annotation", link->fields.note},
                             {"from", link->fields.from}, {"to", link->fields.to},
                             {"direction", DirectionName(link->fields.direction)},
                             {"createdAt", link->createdAt}, {"updatedAt", link->updatedAt}};
        }
        states.push_back(std::move(state));
        CaptureFrame(directory / (filename + ".ppm"), size);
        window.Present();
        window.PollEvents();
    };

    constexpr std::string_view editedTitle = "TEST FIXTURE: shared beige and species";
    if (creating) {
        expose(colors);
        select(beige);
        const auto canonical = browser.View().node;
        expose(hair);
        select(beige);
        require(browser.View().node == canonical, "Shared options changed identity across contexts");

        click({ActionKind::ManualNew});
        expose(hood);
        click({ActionKind::ManualUseTo});
        click({ActionKind::ManualDirected});
        click({ActionKind::ManualTitle});
        apply(U"TEST FIXTURE: beige to hood");
        key(pixie::Key::Backspace);
        apply(U"d");
        click({ActionKind::ManualSave});
        require(overlay.Links().size() == 1 && !overlay.Pending() && editor.Inspected(),
                "Creation was not saved");
        const auto id = editor.Inspected()->id;
        const auto createdAt = editor.Inspected()->createdAt;
        require(editor.Inspected()->fields.direction == LinkDirection::Directed &&
                editor.Inspected()->fields.title == "TEST FIXTURE: beige to hood" &&
                overlay.Resolve(editor.Inspected()->fields).to == hood, "Creation text, endpoint or direction differed");
        capture("01_created", "Pick canonical beige through hair and hood as destination, and save a directed test link");
        std::filesystem::copy_file(fixture, directory / "01-test-overlay-created.json");

        click({ActionKind::ManualEdit});
        expose(species);
        click({ActionKind::ManualUseTo});
        click({ActionKind::ManualTitle});
        input.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        key(pixie::Key::A);
        input.SetKey(static_cast<int>(pixie::Key::LeftControl), false);
        input.EndUpdate();
        apply(U"TEST FIXTURE: shared beige and species");
        click({ActionKind::ManualNote});
        apply(U"Test data only. Anotação de ensaio.");
        click({ActionKind::ManualUndirected});
        click({ActionKind::ManualSave});
        require(editor.Inspected() && editor.Inspected()->id == id && editor.Inspected()->createdAt == createdAt &&
                editor.Inspected()->fields.direction == LinkDirection::Undirected &&
                editor.Inspected()->fields.title == editedTitle && overlay.Resolve(editor.Inspected()->fields).to == species &&
                !overlay.Pending(), "Edit changed identity or did not save the replacement endpoint");
        capture("02_edited", "Change destination to species and edit title, annotation and direction with the same stable ID");
        std::filesystem::copy_file(fixture, directory / "02-test-overlay-edited.json");
        report["sharedOptionConfirmed"] = graph.At(canonical).id;
    } else if (stage == "reopen-remove") {
        require(overlay.Links().size() == 1 && overlay.Links().front().fields.title == editedTitle &&
                overlay.Links().front().fields.direction == LinkDirection::Undirected &&
                overlay.Links().front().fields.note == "Test data only. Anotação de ensaio.", "Edited content did not reopen");
        const auto pair = overlay.Resolve(overlay.Links().front().fields);
        require(pair.from == beige && pair.to == species, "Saved endpoints did not reopen");

        click({ActionKind::ManualLibrary});
        click({ActionKind::ManualInspect, 0});
        capture("03_reopened", "Reopen the app in a new process and inspect the saved link");
        click({ActionKind::ManualFrom});
        require(browser.View().node == beige, "Clicking From did not navigate to canonical beige");
        click({ActionKind::Back});
        require(editor.Inspected() && editor.Inspected()->id == overlay.Links().front().id,
                "Back did not restore the authored relation inspection");
        click({ActionKind::ManualFrom});
        click({ActionKind::ManualAuthored});
        require(renderer.ControlPoint({ActionKind::ManualInspect, 0}).has_value(), "Authored filter hid a matching authored link");
        click({ActionKind::ManualImported});
        require(!renderer.ControlPoint({ActionKind::ManualInspect, 0}), "Imported filter exposed an authored row");
        click({ActionKind::ManualBoth});
        click({ActionKind::ManualInspect, 0});
        click({ActionKind::ManualTo});
        require(browser.View().node == species, "Clicking To did not navigate to species");
        click({ActionKind::ManualAuthored});
        capture("05_endpoint_navigation", "Follow both endpoints from the saved link and show the authored filter");
        click({ActionKind::ManualBoth});
        const auto origin = graph.ids.at("outfits#/k:props/k:hood/k:options/id:up/k:en");
        const auto& imported = graph.At(origin).relations;
        const auto condition = std::ranges::find_if(imported, [&](std::size_t index) {
            return graph.edges[index].to == species && graph.edges[index].type == "template-condition";
        });
        require(condition != imported.end(), "Expected imported hood condition is missing");
        click({ActionKind::Relation, *condition});
        capture("06_imported_provenance", "Inspect the original imported hood condition, with its owning field and qualifier");
        click({ActionKind::ManualInspect, 0});
        click({ActionKind::ManualDelete});
        click({ActionKind::ManualConfirmDelete});
        require(overlay.Links().empty() && !overlay.Pending(), "Removal was not saved");
        click({ActionKind::Focus});
        require(glm::distance(camera.Camera().Position(), initialCamera) > 0.1, "Explicit focus did not move the camera");
        key(pixie::Key::Home);
        require(glm::distance(camera.Camera().Position(), initialCamera) <= 1e-10, "Home failed to restore overview");
        report["filterAndEndpointChecks"] = "passed";
        report["explicitFocusAndReset"] = "passed";
    } else if (stage == "reopen-empty") {
        require(overlay.Links().empty() && !overlay.Pending(), "Removed link reappeared after reopen");
        click({ActionKind::ManualLibrary});
        capture("04_removed_after_reopen", "Reopen again in a distinct process and observe no authored links");
    } else {
        throw std::invalid_argument("Unknown authored evidence stage");
    }

    report["processId"] = GetCurrentProcessId();
    report["stage"] = stage;
    report["status"] = "passed";
    report["graphics"] = GraphicsIdentity();
    report["framebuffer"] = {size.width, size.height};
    report["dpi"] = GetDpiForWindow(hwnd);
    report["maximized"] = IsZoomed(hwnd) != 0;
    report["visible"] = IsWindowVisible(hwnd) != 0;
    report["imported"] = {{"vertices", graph.nodes.size()}, {"dimensions", graph.dimensions.size()},
                          {"edges", graph.edges.size()}, {"macrodomains", map.Macros().size()}};
    report["states"] = std::move(states);
    WriteJson(directory / ("runtime-" + std::string(stage) + ".json"), report);
}

Json Memory() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        throw std::runtime_error("Cannot measure process memory");
    }
    return {{"workingSetBytes", counters.WorkingSetSize}, {"peakWorkingSetBytes", counters.PeakWorkingSetSize},
            {"privateBytes", counters.PrivateUsage}};
}

double Milliseconds(Clock::time_point since) {
    return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
}

Json Percentiles(std::vector<double> times) {
    std::ranges::sort(times);
    return {{"samples", times.size()}, {"median", times.at(times.size() / 2)},
            {"p95", times.at((times.size() - 1) * 95 / 100)}, {"maximum", times.back()}};
}

void MeasureCatalog(const Graph& graph, const SemanticMap& map, const std::filesystem::path& overlayPath,
                    const std::filesystem::path& output, const RevisionChanges& revision,
                    pixie::Window& window, Renderer& renderer, Json metrics) {
    std::filesystem::create_directories(output);
    const auto size = window.GetFramebufferSize();
    const auto hwnd = NativeWindow(window);
    const auto beforeOverlay = Clock::now();
    auto overlay = LinkOverlay::Open(overlayPath, metrics.at("datasetSha256"), graph);
    if (!overlay.Writable()) throw std::runtime_error(overlay.Error());
    const auto conflicts = overlay.ContradictedCount();
    const auto unresolved = overlay.UnresolvedCount();
    metrics["loadMs"]["overlayAndIndexes"] = Milliseconds(beforeOverlay);
    ManualEditor editor(overlay, graph);
    SemanticBrowser browser;
    auto navigation = renderer.MakeNavigation();
    navigation.Update({size.width - PanelWidth(size.width), size.height});
    const auto initialCamera = navigation.Camera().Position();
    const auto frame = [&] {
        renderer.Draw(navigation, browser, size, &editor);
        glFinish();
    };
    const auto capture = [&](std::string name) {
        frame();
        CaptureFrame(output / (name + ".ppm"), size);
        window.Present();
        window.PollEvents();
    };
    const auto maxRelations = std::ranges::max_element(graph.nodes, {}, [](const Node& item) { return item.relations.size(); });
    const auto selected = static_cast<Vertex>(maxRelations - graph.nodes.begin());
    const auto selectedPosition = renderer.Place(selected).position;
    capture("01-catalog-overview");
    std::vector<double> frames, selection;
    for (int i = 0; i < 36; ++i) {
        window.PollEvents();
        const auto start = Clock::now();
        frame();
        window.Present();
        if (i >= 6) frames.push_back(Milliseconds(start));
    }
    for (int i = 0; i < 10; ++i) {
        browser.Apply(map, graph, {ActionKind::Overview});
        frame();
        const auto start = Clock::now();
        browser.Apply(map, graph, {ActionKind::Select, selected});
        frame();
        window.Present();
        selection.push_back(Milliseconds(start));
    }
    capture("02-high-degree-selection");
    const auto selectionMemory = Memory();
    const auto selectControl = [&](Action action) {
        pixie::Input input;
        frame();
        auto point = renderer.ControlPoint(action);
        while (!point) {
            const auto before = browser.Scroll();
            browser.ScrollBy(6, renderer.ScrollLimit());
            if (browser.Scroll() == before) throw std::runtime_error("Expected runtime control is missing");
            frame();
            point = renderer.ControlPoint(action);
        }
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        ApplyInput(graph, map, renderer, navigation, browser, input, size, 0.0, &editor);
        frame();
    };
    selectControl({ActionKind::ManualFilters});
    selectControl({ActionKind::ManualDepth, 1});
    selectControl({ActionKind::ManualDepth, 1});
    capture("03-two-hop-neighborhood");
    const auto neighborhood = Explore(graph, map, overlay, selected, editor.Query(), 768);
    if (editor.Query().depth != 2 || (!graph.At(selected).relations.empty() && neighborhood.edges.empty()) ||
        glm::distance(initialCamera, navigation.Camera().Position()) > 1e-10 || renderer.Place(selected).position != selectedPosition) {
        throw std::runtime_error("Neighborhood navigation affected positions or failed to activate");
    }
    const auto neighborhoodMemory = Memory();
    selectControl({ActionKind::ManualDiagnostics});
    capture("04-relation-diagnostics");
    if (conflicts) {
        const auto first = std::ranges::find_if(overlay.Links(), [&](const ManualLink& link) {
            return overlay.Contradicted(static_cast<std::size_t>(&link - overlay.Links().data()));
        });
        selectControl({ActionKind::ManualInspect, static_cast<std::size_t>(first - overlay.Links().begin())});
        capture("05-typed-relation");
    }

    browser.Apply(map, graph, {ActionKind::Overview});
    editor.LeaveDetails();
    selectControl({ActionKind::ManualRevision});
    capture("06-revision-changes");

    metrics["status"] = "passed";
    metrics["imported"] = {{"vertices", graph.nodes.size()}, {"edges", graph.edges.size()}, {"dimensions", graph.dimensions.size()},
        {"maximumHierarchyDepth", std::ranges::max_element(graph.nodes, {}, &Node::depth)->depth}};
    metrics["classification"] = {{"macrodomains", map.Macros().size()}, {"anchors", map.AnchorCount()},
        {"unclassifiedVertices", map.UnclassifiedCount()}, {"missingMappings", map.MissingMappings()}, {"contentClasses", map.ContentClasses()}};
    metrics["authored"] = {{"records", overlay.Links().size()}, {"unresolved", unresolved}, {"contradicted", conflicts}};
    metrics["revision"] = {{"previousDigest", revision.previousDigest}, {"added", revision.added.size()},
        {"removed", revision.removed.size()}, {"modified", revision.modified.size()}, {"reinserted", revision.reinserted.size()}};
    metrics["memory"]["selected"] = selectionMemory;
    metrics["memory"]["neighborhood"] = neighborhoodMemory;
    metrics["frameTimeMs"] = Percentiles(std::move(frames));
    metrics["selectionToFrameMs"] = Percentiles(std::move(selection));
    metrics["selectedVertex"] = {{"id", graph.At(selected).id}, {"incidentImported", graph.At(selected).relations.size()}};
    metrics["neighborhood"] = {{"hops", 2}, {"drawnEdges", neighborhood.edges.size()},
        {"truncated", neighborhood.truncated}, {"stableCameraAndPositions", true}};
    metrics["graphics"] = GraphicsIdentity();
    metrics["framebuffer"] = {size.width, size.height};
    metrics["dpi"] = GetDpiForWindow(hwnd);
    metrics["maximized"] = IsZoomed(hwnd) != 0;
    WriteJson(output / "measurement.json", metrics);
}

void ValidateClusters(const Graph& graph, const SemanticMap& map, const EngineCatalog& catalog,
                      pixie::Window& window, Renderer& renderer, const std::filesystem::path& output,
                      const std::filesystem::path& clusterPath, const std::string& datasetHash) {
    std::filesystem::create_directories(output);
    window.PollEvents();
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    const auto initialPose = camera.Pose();
    SemanticBrowser browser;
    auto overlay = LinkOverlay::Open(output / "isolated-links.json", datasetHash, graph);
    ManualEditor manual(overlay, graph);
    ConstraintSession constraints(graph, catalog);
    ConfigurationPanel search;
    renderer.SetConstraints(constraints);
    renderer.SetSearch(search);
    pixie::Input input;
    constexpr auto left = static_cast<int>(pixie::MouseButton::Left);
    constexpr auto shift = static_cast<int>(pixie::Key::LeftShift);
    constexpr auto alt = static_cast<int>(pixie::Key::LeftAlt);
    const auto check = [](bool condition, const char* message) { if (!condition) throw std::runtime_error(message); };
    const auto draw = [&] { renderer.Draw(camera, browser, size, &manual); };
    const auto frame = [&] {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0.0, &manual, {}, &constraints, &search);
        input.EndUpdate();
        draw();
    };
    const auto key = [&](pixie::Key key) {
        input.SetKey(static_cast<int>(key), true);
        input.SetKey(static_cast<int>(key), false);
        frame();
    };
    const auto handle = [&](Vertex source) {
        const auto point = renderer.ClusterHandlePoint(source);
        if (!point) throw std::runtime_error("Missing cluster name handle: " + graph.At(source).id);
        return *point;
    };
    const auto press = [&](pxPoint point) {
        input.SyncCursor(point);
        input.SetMouseButton(left, true);
        frame();
    };
    const auto release = [&] { input.SetMouseButton(left, false); frame(); };
    const auto click = [&](Action action) {
        const auto point = renderer.ControlPoint(action);
        check(point && renderer.Target(*point) == action, "Missing cluster inspector action");
        press(*point);
        release();
    };
    const auto scroll = [&](Vertex source, double notches) {
        input.SyncCursor(handle(source));
        input.SetKey(alt, true);
        input.AddScroll({0, notches});
        input.SetKey(alt, false);
        frame();
    };
    const auto outfits = graph.ids.at("outfits#");
    const auto prefabs = graph.ids.at("prefabs#");
    const auto center = [&](Vertex source) { return renderer.Place(source).cluster.center; };
    const auto vector = [](pxVec3 value) { return Json::array({value.x, value.y, value.z}); };
    std::vector<Placement> automatic;
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) automatic.push_back(renderer.Place(vertex));
    draw();
    CaptureFrame(output / "01-before.ppm", size);
    check(!std::filesystem::exists(clusterPath), "Automatic view created a cluster layout file");
    key(pixie::Key::F1);
    check(!renderer.VolumeOutlinesVisible(), "F1 did not hide the envelopes");
    press(handle(outfits));
    check(browser.View().node == NoItem, "Click selected before the cluster gesture ended");
    release();
    check(browser.View().node == outfits && center(outfits) == automatic[outfits].cluster.center &&
          !std::filesystem::exists(clusterPath), "A plain cluster click moved or persisted the cluster");
    key(pixie::Key::Escape);

    scroll(prefabs, 1.0);
    check(renderer.Place(prefabs).cluster.radius > automatic[prefabs].cluster.radius, "Prefabs did not expand in the opening view");
    scroll(outfits, 1.0);
    check(renderer.Place(outfits).cluster.radius > automatic[outfits].cluster.radius, "Outfits did not expand in the opening view");
    scroll(outfits, -1.0);
    check(renderer.Place(outfits).cluster.radius < automatic[outfits].cluster.radius * 1.001,
          "Outfits did not contract in the opening view");
    const auto before = center(outfits);
    const auto point = handle(outfits);
    press(point);
    input.SetCursor(point + pxVec2(-74, 32));
    frame();
    const auto plane = center(outfits) - before;
    const auto forward = glm::normalize(camera.Pose().target - camera.Camera().Position());
    check(glm::length(plane) > 1.0 && std::abs(glm::dot(plane, forward)) < 1e-8,
          "Cluster translation did not update live in the camera plane");
    input.SetKey(shift, true);
    input.SetCursor(point + pxVec2(-74, -25));
    frame();
    release();
    input.SetKey(shift, false);
    frame();
    const auto depth = center(outfits) - before - plane;
    check(glm::dot(depth, forward) > 1.0 && glm::length(glm::cross(depth, forward)) < 1e-8,
          "Shift drag did not move the cluster in depth");
    check(browser.View().node == NoItem && camera.Pose() == initialPose && camera.VerticalFov() == 52.0,
          "A cluster gesture changed selection or camera");
    key(pixie::Key::F1);
    CaptureFrame(output / "02-edited-same-camera.ppm", size);

    std::ifstream savedFile(clusterPath);
    const auto saved = Json::parse(savedFile);
    savedFile.close();
    const auto reopenPath = output / "reopen.json";
    WriteJson(reopenPath, saved);
    Json markers = Json::object(), envelopes = Json::object();
    std::vector<pxVec3> doubleCenters, gpuCenters;
    std::vector<double> radii, gpuRadii;
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        const auto& place = renderer.Place(vertex);
        check(place.radius == automatic[vertex].radius, "An edit changed a marker radius");
        auto source = vertex;
        while (graph.At(source).parent && graph.At(source).parent != graph.root) source = *graph.At(source).parent;
        const auto& records = saved.at("clusters");
        const auto& sourceId = graph.At(source).id;
        if (records.contains(sourceId)) {
            const auto scale = records.at(sourceId).at("scale").get<double>();
            const auto expected = center(source) + scale * (automatic[vertex].position - automatic[source].cluster.center);
            check(glm::length(place.position - expected) < 1e-10, "A linked subtree changed its internal transform");
            check(glm::length(place.position - center(source)) + place.radius <= renderer.Place(source).cluster.radius + 1e-8,
                  "An edited marker escaped its cluster envelope");
        } else check(place.position == automatic[vertex].position, "An unrelated marker moved");
        markers[graph.At(vertex).id] = {{"position", vector(place.position)}, {"radius", place.radius}};
        doubleCenters.push_back(place.position);
        gpuCenters.emplace_back(pxVec3f(place.position));
        radii.push_back(place.radius);
        gpuRadii.push_back(static_cast<float>(place.radius));
    }
    for (const auto source : graph.At(graph.root).children) {
        const auto& sphere = renderer.Place(source).cluster;
        envelopes[graph.At(source).id] = {{"center", vector(sphere.center)}, {"radius", sphere.radius}};
    }
    double minDouble = std::numeric_limits<double>::infinity(), minGpu = minDouble;
    for (Vertex i = 0; i < radii.size(); ++i) {
        for (Vertex j = i + 1; j < radii.size(); ++j) {
            minDouble = std::min(minDouble, glm::length(doubleCenters[i] - doubleCenters[j]) - radii[i] - radii[j]);
            minGpu = std::min(minGpu, glm::length(gpuCenters[i] - gpuCenters[j]) - gpuRadii[i] - gpuRadii[j]);
        }
    }
    check(minDouble > 0.0 && minGpu > 0.0, "Edited graph has marker penetration");
    key(pixie::Key::Home);
    CaptureFrame(output / "03-edited-home.ppm", size);
    {
        Renderer reopened(graph, map, viewport, nullptr, false, reopenPath);
        reopened.SetConstraints(constraints);
        reopened.SetSearch(search);
        auto reopenedCamera = reopened.MakeNavigation();
        reopenedCamera.Update(viewport);
        check(reopenedCamera.Pose() == camera.Pose(), "Reopened camera did not fit the saved layout");
        for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex)
            check(reopened.Place(vertex).position == renderer.Place(vertex).position &&
                  reopened.Place(vertex).cluster.radius == renderer.Place(vertex).cluster.radius,
                  "Reopened geometry differs from the saved edit");
        reopened.Draw(reopenedCamera, browser, size, &manual);
        CaptureFrame(output / "04-reopened.ppm", size);
    }

    std::optional<Vertex> picked;
    for (Vertex vertex = 0; vertex < graph.nodes.size() && !picked; ++vertex) {
        if (renderer.Place(vertex).position == automatic[vertex].position) continue;
        const auto projection = camera.Camera().WorldToScreen(renderer.Place(vertex).position);
        if (!projection || projection->pixel.y < GraphHeaderHeight || projection->pixel.y >= size.height - GraphFooterHeight ||
            projection->pixel.x < 0 || projection->pixel.x >= viewport.width || renderer.Target(projection->pixel)) continue;
        const auto ray = camera.Camera().ScreenRay(projection->pixel);
        if (!ray || renderer.PickVertex(*ray, browser.Hierarchy()) != vertex) continue;
        press(projection->pixel);
        release();
        if (browser.View().node == vertex) picked = vertex;
    }
    check(picked.has_value(), "Cannot pick a moved marker through application input");
    press(handle(outfits));
    release();
    key(pixie::Key::X);
    check(browser.Hierarchy().Collapsed(outfits), "Edited cluster did not fold");
    key(pixie::Key::X);
    key(pixie::Key::Escape);

    const auto other = graph.ids.at("catalog#");
    const auto from = camera.Camera().WorldToScreen(center(prefabs));
    const auto to = camera.Camera().WorldToScreen(center(other));
    check(from && to, "Cannot project the collision test clusters");
    const auto collisionHandle = handle(prefabs);
    press(collisionHandle);
    input.SetCursor(collisionHandle + (to->pixel - from->pixel) * 2.0);
    frame();
    release();
    const auto& moving = renderer.Place(prefabs).cluster;
    const auto clearance = [&](ClusterSphere obstacle) {
        return glm::length(moving.center - obstacle.center) - moving.radius - obstacle.radius;
    };
    const auto& root = renderer.Place(graph.root);
    double contactGap = clearance({root.position, root.radius});
    for (const auto source : graph.At(graph.root).children)
        if (source != prefabs) contactGap = std::min(contactGap, clearance(renderer.Place(source).cluster));
    check(contactGap >= 0.01 && contactGap < 0.011, "Cluster drag did not stop at the obstacle clearance");

    const auto distantHandle = handle(outfits);
    const auto farStart = center(outfits);
    press(distantHandle);
    input.SetCursor({distantHandle.x - 2.0 * size.width, distantHandle.y});
    frame();
    release();
    check(glm::length(center(outfits) - farStart) > 50.0 && !renderer.ClusterHandlePoint(outfits),
          "Distant recovery check did not move the name outside the viewport");
    key(pixie::Key::Home);
    for (const auto source : graph.At(graph.root).children) handle(source);
    const auto farPose = camera.Pose();
    press(handle(outfits));
    release();
    click({ActionKind::ResetCluster, outfits});
    check(center(outfits) == automatic[outfits].cluster.center && camera.Pose() == farPose,
          "Independent reset did not restore automatic placement without changing the camera");
    key(pixie::Key::Escape);
    click({ActionKind::ResetClusters});
    check(camera.Pose() == farPose, "Reset all changed the camera");
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex)
        check(renderer.Place(vertex).position == automatic[vertex].position, "Reset all did not restore automatic placement");
    key(pixie::Key::Home);
    check(camera.Pose() == initialPose && glGetError() == GL_NO_ERROR, "Cluster smoke did not restore the opening pose");
    CaptureFrame(output / "05-reset.ppm", size);
    WriteJson(output / "clusters.json", {{"datasetSha256", datasetHash}, {"graphics", GraphicsIdentity()},
        {"framebuffer", {size.width, size.height}}, {"edited", saved.at("clusters")},
        {"markers", markers}, {"envelopes", envelopes}, {"markerPairs", radii.size() * (radii.size() - 1) / 2},
        {"minimumClearance", minDouble}, {"gpuMinimumClearance", minGpu}, {"planeDrag", vector(plane)},
        {"depthDrag", vector(depth)}, {"sweptEnvelopeClearance", contactGap},
        {"picked", graph.At(*picked).id}, {"distantNamesRecovered", true},
        {"individualReset", true}, {"resetAll", true}, {"cameraStable", true}});
}

void ValidateAnchors(const Graph& graph, const SemanticMap& map, pixie::Window& window,
                     Renderer& renderer, const std::filesystem::path& output, Json identity) {
    if (!std::filesystem::create_directories(output)) throw std::invalid_argument("Choose a fresh anchor smoke directory");
    window.PollEvents();
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    const auto openingPose = camera.Pose();
    SemanticBrowser browser;
    auto overlay = LinkOverlay::Open(output / "isolated-links.json", identity.at("datasetSha256").get<std::string>(), graph);
    ManualEditor manual(overlay, graph);
    const auto check = [](bool condition, const char* message) { if (!condition) throw std::runtime_error(message); };
    check(renderer.Anchors() != nullptr, "The connected layout has no anchor routing");
    const auto& anchors = *renderer.Anchors();
    const auto draw = [&] {
        camera.Update(viewport);
        renderer.Draw(camera, browser, size, &manual);
    };
    const auto apply = [&](Action action) { browser.Apply(map, graph, action, &camera); };
    const auto edit = [&](Action action) { manual.Apply(action, browser.View().node, graph, map); };
    const auto vector = [](pxVec3 value) { return Json::array({value.x, value.y, value.z}); };
    Json records = Json::object();
    Json bundleRecords = Json::object();
    const auto bundleSnapshot = [&](std::string_view name) {
        auto corridors = Json::array();
        std::size_t total = 0, submitted = 0;
        const auto view = camera.Camera().MakeView();
        const auto isPole = [&](pxVec3f point) {
            return std::ranges::any_of(anchors.Points(), [point](const AnchorPoint& anchor) {
                return pxVec3f(anchor.position) == point && anchor.connections != 0;
            });
        };
        for (const auto& corridor : renderer.BundleCorridors()) {
            check(corridor.first == total && corridor.count != 0 && isPole(corridor.exit) && isPole(corridor.entry),
                  "The bundle cache does not use its active world-space poles");
            const auto detail = BundleDetailAt(corridor, view);
            corridors.push_back({{"exit", vector(pxVec3(corridor.exit))}, {"entry", vector(pxVec3(corridor.entry))},
                {"relations", corridor.count}, {"submitted", detail.submitted}, {"distantFraction", detail.distantFraction},
                {"stepsPerLeg", detail.stepsPerLeg},
                {"colorScale", detail.colorScale}, {"opacityScale", detail.opacityScale}});
            total += corridor.count;
            submitted += detail.submitted;
        }
        check(total == anchors.Usage().routes, "Bundled relation count differs from active anchor occupancy");
        bundleRecords[std::string(name)] = {{"camera", vector(camera.Camera().Position())}, {"relations", total},
            {"submitted", submitted}, {"highlightStrokes", renderer.HighlightStrokeCount()}, {"corridors", std::move(corridors)}};
    };
    const std::array<pxVec3, AnchorPoleCount> axes{{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
    const auto snapshot = [&](std::string_view name) {
        const auto& usage = anchors.Usage();
        Json points = Json::array();
        std::size_t total = 0, active = 0;
        for (const auto& anchor : anchors.Points()) {
            const auto& sphere = renderer.Place(anchor.ref.source).cluster;
            const auto expected = sphere.center + sphere.radius * axes.at(static_cast<std::size_t>(anchor.ref.pole));
            check(anchor.position == expected, "An anchor left its world-space pole");
            total += anchor.connections;
            active += anchor.connections != 0;
            const auto pixel = camera.Camera().WorldToScreen(anchor.position);
            const bool inspected = renderer.InspectedAnchors() &&
                (anchor.ref == renderer.InspectedAnchors()->exit || anchor.ref == renderer.InspectedAnchors()->entry);
            points.push_back({{"group", graph.At(anchor.ref.source).id}, {"pole", AnchorRouting::Name(anchor.ref.pole)},
                              {"position", vector(anchor.position)}, {"occupancy", anchor.connections}, {"inspected", inspected},
                              {"pixel", pixel ? Json::array({pixel->pixel.x, pixel->pixel.y}) : Json{}}});
        }
        check(points.size() == graph.At(graph.root).children.size() * AnchorPoleCount && total == 2 * usage.routes,
              "Anchor occupancy does not match the active route count");
        records[std::string(name)] = {{"routes", usage.routes}, {"ownerCrossings", usage.ownerCrossings},
            {"thirdCrossings", usage.thirdCrossings}, {"activePoles", active}, {"recounts", anchors.UsageRevision()},
            {"points", std::move(points)}};
        bundleSnapshot(name);
        CaptureFrame(output / (std::string(name) + ".ppm"), size);
    };
    const auto polePixels = [&](std::string_view name, std::size_t corridor, EdgeLayer layer = EdgeLayer::Base) {
        const auto& route = renderer.BundleCorridors(layer)[corridor];
        const auto probePoint = [&](pxVec3 point) {
            const auto projected = camera.Camera().WorldToScreen(point);
            check(projected.has_value(), "The bundle witness is behind the eye");
            const int x = static_cast<int>(std::floor(projected->pixel.x));
            const int y = viewport.height - 1 - static_cast<int>(std::floor(projected->pixel.y));
            constexpr int radius = 3, width = radius * 2 + 1;
            check(x >= radius && x < viewport.width - radius && y >= radius && y < viewport.height - radius,
                  "The bundle witness is outside the graph viewport");
            std::array<unsigned char, width * width * 4> pixels{};
            glReadPixels(x - radius, y - radius, width, width, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            int peak = 0, lit = 0;
            for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4) {
                const int value = std::max({pixels[pixel], pixels[pixel + 1], pixels[pixel + 2]});
                peak = std::max(peak, value);
                lit += value > 3;
            }
            check(peak > 5 && lit >= 2, "The rasterized bundle missed its projected pole or corridor");
            return Json{{"pixel", {projected->pixel.x, projected->pixel.y}}, {"peak", peak}, {"litPixels", lit}};
        };

        // Draw the production buffer and shader alone to keep the pole
        // markers, vertex spheres and unrelated edges out of the samples.
        glViewport(0, 0, viewport.width, viewport.height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        renderer.DrawBundleEvidence(camera.Camera().MakeView(), corridor, layer);
        const auto exit = pxVec3(route.exit), entry = pxVec3(route.entry);
        bundleRecords[std::string(name)]["poleRaster"] = {{"exit", probePoint(exit)}, {"entry", probePoint(entry)},
            {"bridge", probePoint((exit + entry) * 0.5)}, {"verticalFov", camera.VerticalFov()},
            {"layer", layer == EdgeLayer::Neighborhood ? "neighborhood" : "base"}};
        CaptureFrame(output / (std::string(name) + "-pole-proof.ppm"), size);
    };
    const auto owner = [&](Vertex vertex) {
        if (vertex == graph.root) return NoItem;
        while (graph.At(vertex).parent && *graph.At(vertex).parent != graph.root)
            vertex = *graph.At(vertex).parent;
        return vertex;
    };
    const auto expectedImported = [&] {
        const auto& hierarchy = browser.Hierarchy();
        return std::ranges::count_if(graph.edges, [&](const Edge& edge) {
            if (edge.type == "contains" || !Includes(map, manual.Query(), Imported(edge))) return false;
            const auto from = owner(hierarchy.Representative(edge.from)), to = owner(hierarchy.Representative(edge.to));
            return from != NoItem && to != NoItem && from != to;
        });
    };
    const auto available = [&](AnchorRef ref) {
        const auto position = camera.Camera().WorldToScreen(anchors.Point(ref).position);
        return position && position->pixel.y > GraphHeaderHeight + 40 &&
            position->pixel.y < viewport.height - GraphFooterHeight - 10 &&
            position->pixel.x > 8 && position->pixel.x < viewport.width - 8 &&
            !renderer.Target(position->pixel);
    };

    draw();
    const auto originalCount = anchors.Usage().routes;
    check(originalCount != 0 && originalCount == expectedImported(), "Opening occupancy does not match the graph draw routes");
    snapshot("01-used");
    const auto toggleVolumes = [&] {
        pixie::Input key;
        key.SetKey(static_cast<int>(pixie::Key::F1), true);
        ApplyInput(graph, map, renderer, camera, browser, key, size, 0.0, &manual);
        draw();
    };
    const auto beforeF1 = anchors.UsageRevision();
    toggleVolumes();
    check(!renderer.VolumeOutlinesVisible() && camera.Pose() == openingPose && anchors.UsageRevision() == beforeF1,
          "F1 moved or rebuilt the bundles");
    snapshot("12-bundles-volumes-hidden");
    toggleVolumes();
    check(renderer.VolumeOutlinesVisible(), "F1 did not restore the volume outlines");
    const auto witness = std::ranges::find_if(graph.edges, [&](const Edge& edge) {
        if (edge.type == "contains") return false;
        const auto route = anchors.Resolve(edge.from, edge.to);
        return route && available(route->exit) && available(route->entry);
    });
    check(witness != graph.edges.end(), "No cross-source inspection witness");
    const auto witnessIndex = static_cast<std::size_t>(witness - graph.edges.begin());
    const auto route = anchors.Resolve(witness->from, witness->to).value();
    const auto position = anchors.Point(route.exit).position;
    const auto openingPixel = camera.Camera().WorldToScreen(position).value().pixel;
    const auto ray = camera.Camera().ScreenRay(openingPixel).value();
    const auto picked = renderer.PickVertex(ray, browser.Hierarchy());
    pixie::Input input;
    input.SyncCursor(openingPixel);
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
    ApplyInput(graph, map, renderer, camera, browser, input, size, 0.0, &manual);
    check(browser.View().node == picked.value_or(NoItem), "Clicking a pole intercepted the real vertex picker");
    apply({ActionKind::Select, witness->from});
    apply({ActionKind::Relation, witnessIndex});
    draw();
    check(renderer.InspectedAnchors() == route && camera.Pose() == openingPose && renderer.HighlightStrokeCount() == 1,
          "Inspection lost its direct stroke, its anchor pair or camera");
    snapshot("02-inspected");

    const auto beforeOrbit = anchors.UsageRevision();
    const auto orbitPose = camera.Pose();
    const auto orbitEye = camera.Camera().Position();
    pixie::Input orbitInput;
    const pxPoint orbitStart{viewport.width * 0.5, viewport.height * 0.5};
    orbitInput.SyncCursor(orbitStart);
    orbitInput.SetKey(static_cast<int>(pixie::Key::LeftAlt), true);
    orbitInput.SetMouseButton(static_cast<int>(pixie::MouseButton::Right), true);
    orbitInput.SetCursor({orbitStart.x + 170, orbitStart.y - 52});
    ApplyInput(graph, map, renderer, camera, browser, orbitInput, size, 0.0, &manual);
    draw();
    check(camera.Pose().target == orbitPose.target && camera.Pose().distance == orbitPose.distance &&
          camera.Camera().Position() != orbitEye && camera.Camera().WorldToScreen(position).value().pixel != openingPixel &&
          anchors.Point(route.exit).position == position && renderer.InspectedAnchors() == route &&
          anchors.UsageRevision() == beforeOrbit, "The orbit changed or recomputed world routing");
    for (int frame = 0; frame < 24; ++frame) draw();
    check(anchors.UsageRevision() == beforeOrbit, "Idle frames recounted anchor occupancy");
    snapshot("03-orbit");

    camera.Restore(openingPose);
    apply({ActionKind::Overview});
    edit({ActionKind::ManualAuthored});
    draw();
    check(!anchors.Usage().routes && renderer.BundleCorridors().empty() && !renderer.InspectedAnchors(),
          "An empty authored filter left active bundles");
    snapshot("04-idle-filter");

    overlay.Create({graph.At(witness->from).id, graph.At(witness->to).id, "Anchor smoke", {},
                    LinkDirection::Directed, RelationKind::Association, std::nullopt});
    edit({ActionKind::ManualInspect, 0});
    draw();
    check(anchors.Usage().routes == 1 && renderer.InspectedAnchors() == route && renderer.HighlightStrokeCount() == 3,
          "The isolated authored relation lost its two poles or its direct arrow");
    snapshot("05-authored");
    edit({ActionKind::ManualImported});
    draw();
    check(anchors.Usage().routes == originalCount && !renderer.InspectedAnchors(), "The imported filter retained authored occupancy");

    apply({ActionKind::ToggleBranch, route.exit.source});
    draw();
    check(browser.Hierarchy().Collapsed(route.exit.source) && anchors.Usage().routes == expectedImported(),
          "Folding did not count the same surviving cross-source edges");
    snapshot("06-folded");
    apply({ActionKind::ToggleBranch, route.exit.source});
    apply({ActionKind::ToggleBranch, graph.root});
    draw();
    check(!anchors.Usage().routes, "The folded root left routes assigned to hidden groups");
    apply({ActionKind::ToggleBranch, graph.root});
    draw();
    check(anchors.Usage().routes == originalCount, "Reopening the graph did not restore occupancy");

    const auto liveCorridors = renderer.BundleCorridors();
    const auto denseIterator = std::ranges::max_element(liveCorridors, {}, &BundleCorridor::count);
    check(denseIterator != liveCorridors.end(), "No corridor is available for the detail transition");
    const auto denseIndex = static_cast<std::size_t>(denseIterator - liveCorridors.begin());
    const auto dense = *denseIterator;
    check(dense.count >= 100, "No dense corridor is available for the detail transition");
    const auto reclaim = anchors.UsageRevision();
    const auto center = (pxVec3(dense.exit) + pxVec3(dense.entry)) * 0.5;
    const auto timeDetail = [&] {
        constexpr int samples = 24;
        for (int i = 0; i < 5; ++i) draw();
        glFinish();
        GLuint timer = 0;
        glCreateQueries(GL_TIME_ELAPSED, 1, &timer);
        std::array<double, samples> cpu{}, gpu{};
        for (int i = 0; i < samples; ++i) {
            glBeginQuery(GL_TIME_ELAPSED, timer);
            const auto started = Clock::now();
            draw();
            cpu[i] = Milliseconds(started);
            glEndQuery(GL_TIME_ELAPSED);
            GLuint64 nanoseconds = 0;
            glGetQueryObjectui64v(timer, GL_QUERY_RESULT, &nanoseconds);
            gpu[i] = static_cast<double>(nanoseconds) / 1e6;
        }
        glDeleteQueries(1, &timer);
        std::ranges::sort(cpu);
        std::ranges::sort(gpu);
        return Json{{"samples", samples}, {"cpuDrawP50Ms", cpu[samples / 2]}, {"cpuDrawP95Ms", cpu[22]},
            {"gpuP50Ms", gpu[samples / 2]}, {"gpuP95Ms", gpu[22]}};
    };
    const auto captureDetail = [&](std::string_view label, double distance) {
        camera.Restore({center, openingPose.yaw, openingPose.pitch, distance, false});
        draw();
        snapshot(label);
        polePixels(label, denseIndex);
        bundleRecords[std::string(label)]["timing"] = timeDetail();
        return BundleDetailAt(dense, camera.Camera().MakeView());
    };
    const auto distantDetail = captureDetail("08-bundle-far", 3.55 * dense.fullDetailDistance);
    const auto middleDetail = captureDetail("09-bundle-middle", 1.72 * dense.fullDetailDistance);
    const auto closeDetail = captureDetail("10-bundle-near", 0.67 * dense.fullDetailDistance);
    check(distantDetail.distantFraction == 1 && distantDetail.submitted <= 30 &&
          middleDetail.distantFraction > 0 && middleDetail.distantFraction < 1 &&
          middleDetail.submitted > distantDetail.submitted && middleDetail.submitted < closeDetail.submitted &&
          closeDetail.distantFraction == 0 && closeDetail.submitted == dense.count && anchors.UsageRevision() == reclaim,
          "Zoom did not progressively reveal the dense corridor without rebuilding its world routes");

    const auto exitAnchor = std::ranges::find_if(anchors.Points(), [&](const AnchorPoint& point) {
        return pxVec3f(point.position) == dense.exit && point.connections != 0;
    });
    check(exitAnchor != anchors.Points().end(), "The dense exit pole has no source sphere");
    const auto& shell = renderer.Place(exitAnchor->ref.source).cluster;
    const auto exit = pxVec3(dense.exit);
    const auto inside = glm::normalize(shell.center - exit);
    const auto across = glm::normalize(glm::cross(inside, std::abs(inside.y) < 0.9 ? pxVec3(0, 1, 0) : pxVec3(1, 0, 0)));
    const auto eye = exit + inside * std::min(10.0, shell.radius * 0.42) + across * std::min(12.0, shell.radius * 0.48);
    const auto direction = glm::normalize(eye - center);
    const CameraPose extreme{center, std::atan2(direction.x, direction.z), std::asin(direction.y),
        glm::distance(eye, center), false};
    camera.Restore(extreme);
    draw();
    check(glm::distance(camera.Camera().Position(), shell.center) < shell.radius,
          "The extreme witness did not enter the source cluster");
    snapshot("13-inside-cluster");
    polePixels("13-inside-cluster", denseIndex);
    bundleRecords["13-inside-cluster"]["cameraInsideSource"] = graph.At(exitAnchor->ref.source).id;
    bundleRecords["13-inside-cluster"]["timing"] = timeDetail();
    camera.AdjustVerticalFov(-3);
    draw();
    check(camera.Pose() == extreme && camera.VerticalFov() != Navigation::DefaultVerticalFov &&
          anchors.UsageRevision() == reclaim, "The FOV witness moved or rerouted the bundle");
    snapshot("14-inside-cluster-fov");
    polePixels("14-inside-cluster-fov", denseIndex);
    bundleRecords["14-inside-cluster-fov"]["cameraInsideSource"] = graph.At(exitAnchor->ref.source).id;
    bundleRecords["14-inside-cluster-fov"]["timing"] = timeDetail();
    camera.ResetVerticalFov();
    camera.Restore(openingPose);
    draw();

    apply({ActionKind::Select, witness->to});
    edit({ActionKind::ManualDepth, 1});
    edit({ActionKind::ManualDepth, 1});
    draw();
    const auto neighborhoodCorridors = renderer.BundleCorridors(EdgeLayer::Neighborhood);
    const auto neighborhoodWitness = std::ranges::max_element(neighborhoodCorridors, {}, &BundleCorridor::count);
    check(neighborhoodWitness != neighborhoodCorridors.end() && neighborhoodWitness->count > 1,
          "The two-hop neighborhood did not build a shared cross-source corridor");
    const auto neighborhoodIndex = static_cast<std::size_t>(neighborhoodWitness - neighborhoodCorridors.begin());
    snapshot("15-neighborhood");
    polePixels("15-neighborhood", neighborhoodIndex, EdgeLayer::Neighborhood);
    bundleRecords["15-neighborhood"]["neighborhoodRelations"] = neighborhoodWitness->count;
    apply({ActionKind::Relation, witnessIndex});
    draw();
    check(renderer.HighlightStrokeCount() == 1 && !renderer.BundleCorridors(EdgeLayer::Neighborhood).empty(),
          "Inspection did not retain one direct stroke above the routed neighborhood");
    snapshot("16-neighborhood-inspected");
    edit({ActionKind::ManualDepth, 0});
    edit({ActionKind::ManualDepth, 0});
    apply({ActionKind::Overview});
    draw();
    check(renderer.BundleCorridors(EdgeLayer::Neighborhood).empty(), "The hidden neighborhood kept its routed buffer");

    const auto outfits = graph.ids.at("outfits#");
    const auto shellRadius = renderer.Place(outfits).cluster.radius;
    const auto pole = anchors.Point({outfits, AnchorPole::PositiveY}).position;
    const auto captureOutfitsFan = [&](std::string_view label, AnchorRef other, pxVec3 offset, double yaw, double pitch,
                                      double distance) {
        const auto needle = pxVec3f(anchors.Point(other).position);
        const auto corridors = renderer.BundleCorridors();
        const auto found = std::ranges::find_if(corridors, [&](const BundleCorridor& corridor) {
            const auto own = pxVec3f(pole);
            return (corridor.exit == own && corridor.entry == needle) ||
                   (corridor.entry == own && corridor.exit == needle);
        });
        check(found != corridors.end(), "The Outfits fan witness is missing");
        camera.Restore({pole + offset * shellRadius, yaw, pitch, shellRadius * distance, false});
        draw();
        snapshot(label);
        const auto projected = camera.Camera().WorldToScreen(pole);
        check(projected && projected->pixel.x > 0 && projected->pixel.x < viewport.width &&
              projected->pixel.y > GraphHeaderHeight && projected->pixel.y < viewport.height - GraphFooterHeight,
              "The Outfits fan pole is outside the usable graph viewport");
        auto& record = bundleRecords[std::string(label)];
        record["fanWitness"] = {{"source", graph.At(other.source).id}, {"pole", AnchorRouting::Name(other.pole)},
            {"outfitsPolePixel", {projected->pixel.x, projected->pixel.y}}, {"relations", found->count}};
        glViewport(0, 0, viewport.width, viewport.height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        renderer.DrawBundleEvidence(camera.Camera().MakeView(), static_cast<std::size_t>(found - corridors.begin()),
                                    EdgeLayer::Base);
        CaptureFrame(output / (std::string(label) + "-isolated.ppm"), size);
        record["timing"] = timeDetail();
    };
    captureOutfitsFan("17-outfits-fan-frontal", {graph.ids.at("catalog#"), AnchorPole::NegativeY},
                      {0, -0.15, 0}, 0.32, 0.12, 0.54);
    captureOutfitsFan("18-outfits-fan-oblique", {graph.ids.at("prefabs#"), AnchorPole::NegativeY},
                      {0.16, -0.12, 0.12}, -0.92, 0.37, 0.55);
    camera.Restore(openingPose);
    draw();

    const auto beforeMove = renderer.Place(outfits).cluster;
    const auto beforeEdit = anchors.UsageRevision();
    renderer.ScaleCluster(outfits, 1.0);
    draw();
    check(renderer.Place(outfits).cluster.radius > beforeMove.radius && anchors.UsageRevision() > beforeEdit,
          "Scaling did not invalidate the anchor layout");
    snapshot("11-scaled");
    const auto handle = renderer.ClusterHandlePoint(outfits).value();
    check(renderer.BeginClusterDrag(handle), "Anchors blocked the cluster name drag handle");
    renderer.DragCluster(handle + pxVec2(-74, 32), false, camera);
    draw();
    renderer.EndClusterDrag();
    check(renderer.Place(outfits).cluster.center != beforeMove.center && anchors.UsageRevision() > beforeEdit + 1 &&
          anchors.Usage().routes == originalCount && camera.Pose() == openingPose &&
          camera.VerticalFov() == Navigation::DefaultVerticalFov, "Dragging changed counts or camera instead of moving anchors");
    snapshot("07-edited");

    check(glGetError() == GL_NO_ERROR, "OpenGL anchor smoke failed");
    identity["status"] = "passed";
    identity["graphics"] = GraphicsIdentity();
    identity["framebuffer"] = {size.width, size.height};
    identity["catalog"] = {{"vertices", graph.nodes.size()}, {"edges", graph.edges.size()}};
    identity["witness"] = {{"from", graph.At(witness->from).id}, {"to", graph.At(witness->to).id},
        {"type", witness->type}, {"exit", AnchorRouting::Name(route.exit.pole)}, {"entry", AnchorRouting::Name(route.entry.pole)}};
    identity["captures"] = std::move(records);
    identity["bundles"] = std::move(bundleRecords);
    WriteJson(output / "anchors.json", identity);
}

int Run(int argc, char** argv) {
    auto identity = RuntimeIdentity();
    identity["graphEngine"] = GraphEngineIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--identity") {
        std::cout << identity.dump(2) << '\n';
        return 0;
    }
    const auto mode = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
    const bool smoke = mode == "--smoke" && argc >= 3;
    const bool capture = mode == "--capture-semantic" && argc >= 3;
    const bool spatialCapture = mode == "--capture-spatial" && argc == 3;
    const bool overviewCapture = mode == "--capture-overview" && argc >= 3;
    const bool clusterSmoke = mode == "--cluster-smoke" && argc >= 3;
    const bool anchorSmoke = mode == "--anchor-smoke" && argc >= 3;
    const bool authored = mode == "--authored-evidence" && argc == 4;
    const auto executable = ModulePath(nullptr);
    auto data = executable.parent_path() / "data";
    std::filesystem::path overlayPath, revisionPath, metricsOutput, qualificationOutput, sceneDraftPath, sceneSmokePath, clusterPath;
    std::optional<std::string_view> captureFocus;
    bool captureVolumes = true;
    bool headless = false;
    bool referenceLayout = spatialCapture;
    const bool legacyEvidence = spatialCapture || authored;
    if (!legacyEvidence) {
        const bool evidence = smoke || capture || overviewCapture || clusterSmoke || anchorSmoke;
        for (int index = evidence ? 3 : 1; index < argc; index += 2) {
            if (index + 1 >= argc) throw std::invalid_argument("Each catalog option needs a value");
            const auto flag = std::string_view(argv[index]);
            const std::filesystem::path path(argv[index + 1]);
            if (flag == "--catalog") data = path;
            else if (flag == "--cluster-layout") clusterPath = path;
            else if (flag == "--layout") {
                const auto value = std::string_view(argv[index + 1]);
                if (value != "reference" && value != "connected")
                    throw std::invalid_argument("Choose connected or reference layout");
                referenceLayout = value == "reference";
            }
            else if (overviewCapture && flag == "--focus") captureFocus = argv[index + 1];
            else if (overviewCapture && flag == "--volumes") {
                const auto value = std::string_view(argv[index + 1]);
                if (value != "on" && value != "off") throw std::invalid_argument("Choose on or off for capture volumes");
                captureVolumes = value == "on";
            }
            else if (evidence) throw std::invalid_argument("Invalid capture or smoke option");
            else if (flag == "--scene-draft") sceneDraftPath = path;
            else if (flag == "--scene-smoke") sceneSmokePath = path;
            else if (flag == "--overlay") overlayPath = path;
            else if (flag == "--state") revisionPath = path;
            else if (flag == "--measure") metricsOutput = path;
            else if (flag == "--scale-model" || flag == "--scale-graphics") {
                if (!qualificationOutput.empty()) throw std::invalid_argument("Choose one scale benchmark mode");
                qualificationOutput = path;
                headless = flag == "--scale-model";
            }
            else throw std::invalid_argument("Unknown catalog option");
        }
        if (!sceneDraftPath.empty()) {
            if (!overlayPath.empty() || !revisionPath.empty() || !qualificationOutput.empty() || !metricsOutput.empty())
                throw std::invalid_argument("The experimental scene uses an isolated runtime directory");
            data = executable.parent_path() / "data" / "scene25";
        } else if (!sceneSmokePath.empty()) throw std::invalid_argument("Scene smoke requires --scene-draft");
        if (!qualificationOutput.empty()) {
            if (!metricsOutput.empty() || !overlayPath.empty() || !revisionPath.empty())
                throw std::invalid_argument("Scale qualification uses an isolated overlay and revision ledger");
            if (!std::filesystem::create_directories(qualificationOutput))
                throw std::runtime_error("Choose a fresh output directory for scale qualification");
            overlayPath = qualificationOutput / "isolated-links.json";
            revisionPath = qualificationOutput / "catalog-revisions.json";
        }
        if (!evidence) {
            if (overlayPath.empty()) overlayPath = metricsOutput.empty() ? DefaultOverlayPath() : metricsOutput / "isolated-links.json";
            if (revisionPath.empty()) revisionPath = overlayPath.parent_path() / "catalog-revisions.json";
            if (overlayPath == DefaultOverlayPath()) std::filesystem::create_directories(overlayPath.parent_path());
            if (clusterPath.empty() && metricsOutput.empty() && qualificationOutput.empty() && sceneSmokePath.empty())
                clusterPath = DefaultOverlayPath().parent_path() / "cluster-layout.json";
        }
        if (clusterSmoke) {
            if (referenceLayout) throw std::invalid_argument("Cluster smoke requires connected layout");
            if (clusterPath.empty()) clusterPath = std::filesystem::path(argv[2]) / "edited.json";
            if (std::filesystem::exists(clusterPath)) throw std::invalid_argument("Cluster smoke needs a fresh placement file");
        }
        if (anchorSmoke) {
            if (referenceLayout || !clusterPath.empty())
                throw std::invalid_argument("Anchor smoke needs connected layout and its own isolated placement file");
            clusterPath = std::filesystem::path(argv[2]) / "isolated-placements.json";
        }
    }
    const auto dataset = data / "graph.json";
    const auto newMap = data / "classification.json";
    const auto overlay = std::filesystem::exists(newMap) ? newMap : data / "mapa_macros_grafo.json";
    const bool qualify = !qualificationOutput.empty();
    if (!headless) ConfigureLocalOpenGl(executable.parent_path());
    const auto start = Clock::now();
    const auto beforeLoad = !qualify && metricsOutput.empty() ? Json{} : Memory();
    const auto catalogStart = Clock::now();
    const auto catalog = sceneDraftPath.empty() ? EngineCatalog::FromGraph(dataset) : EngineCatalog::FromScene(data);
    const auto catalogMs = Milliseconds(catalogStart);
    GraphLoadTimings graphTimings;
    const auto graph = Graph::FromCatalog(catalog, qualify ? &graphTimings : nullptr);
    graphTimings.parseMs += catalogMs;
    const auto graphMs = Milliseconds(start);
    const auto afterLoad = qualify ? Memory() : Json{};
    const auto beforeHash = Clock::now();
    const auto datasetHash = FileSha256(dataset);
    std::optional<Json> sceneProjection;
    if (!sceneDraftPath.empty()) {
        const auto manifest = Json::parse(ReadEngineInput(data / "manifest.json"));
        const auto source = data / "scene25.json";
        if (manifest.at("graphSha256") != datasetHash || manifest.at("files").at("scene25.json") != FileSha256(source))
            throw std::runtime_error("Experimental scene catalog checksum mismatch");
        if (std::filesystem::file_size(sceneDraftPath) > 16 * 1024 * 1024)
            throw std::invalid_argument("Scene input is over 16 MiB");
        sceneProjection = catalog.Scene(CGE_SCENE_EVALUATE, ReadEngineInput(sceneDraftPath));
    }
    const auto hashMs = Milliseconds(beforeHash);
    const auto beforeRevision = Clock::now();
    auto revision = RevisionState::Open(revisionPath);
    const auto revisionMs = Milliseconds(beforeRevision);
    const auto beforeMap = Clock::now();
    const auto map = SemanticMap::Load(graph, overlay, datasetHash, &revision);
    const auto& revisionChanges = map.Changes();
    const auto mapMs = Milliseconds(beforeMap);
    const auto beforeSave = Clock::now();
    revision.Save();
    const auto saveMs = Milliseconds(beforeSave);
    const auto afterModel = !qualify && metricsOutput.empty() ? Json{} : Memory();
    Json qualification;
    if (qualify) {
        qualification = identity;
        qualification["status"] = "model-loaded";
        qualification["mode"] = headless ? "model" : "graphics";
        qualification["datasetSha256"] = datasetHash;
        qualification["datasetBytes"] = std::filesystem::file_size(dataset);
        qualification["executableSha256"] = FileSha256(executable);
        qualification["graph"] = {{"vertices", graph.nodes.size()}, {"edges", graph.edges.size()},
                                   {"dimensions", graph.dimensions.size()}};
        qualification["loadMs"] = {{"graphTotal", graphMs}, {"graphParse", graphTimings.parseMs},
            {"graphIndex", graphTimings.indexMs}, {"datasetHash", hashMs}, {"openRevision", revisionMs},
            {"classificationAndRevision", mapMs}, {"persistRevision", saveMs}};
        qualification["memory"] = {{"beforeGraph", beforeLoad}, {"loadedGraph", afterLoad}, {"loadedModel", afterModel}};
        WriteJson(qualificationOutput / "result.json", qualification);
        std::cout << "Model loaded: " << graph.nodes.size() << " vertices, " << graph.edges.size() << " edges" << std::endl;
    }
    if (headless) {
        auto links = LinkOverlay::Open(overlayPath, datasetHash, graph);
        BenchmarkModel(graph, map, links, qualification);
        qualification["status"] = "passed";
        qualification["memory"]["end"] = Memory();
        WriteJson(qualificationOutput / "result.json", qualification);
        return 0;
    }
    pixie::Window window;
    auto windowSize = InitialWindowSize();
    if (spatialCapture) {
        // Match the aspect of the historical graph viewport in the current window.
        constexpr double referenceAspect = 1042.0 / 785.0;
        windowSize.height = std::clamp(static_cast<int>(
            (windowSize.width - PanelWidth(windowSize.width)) / referenceAspect), 320, windowSize.height);
    }
    if (!window.Create(windowSize.width, windowSize.height,
                       sceneProjection ? "Cat Girl Graph Explorer / Experimental 2.5" : std::string(Title),
                       !smoke && !overviewCapture && !clusterSmoke && !anchorSmoke && sceneSmokePath.empty())) {
        throw std::runtime_error("Cannot open a Pixie OpenGL 4.5 window");
    }
    window.MakeCurrent();
    if (!pixie::LoadGl()) throw std::runtime_error("Cannot initialize Pixie OpenGL");
    window.SetVsync(!smoke && !qualify && metricsOutput.empty());
    const auto beforeRenderer = Clock::now();
    ScaleRenderTrace trace;
    const auto initialFrame = window.GetFramebufferSize();
    const pixie::FramebufferSize initialViewport{initialFrame.width - PanelWidth(initialFrame.width), initialFrame.height};
    Renderer renderer(graph, map, initialViewport, qualify ? &trace : nullptr, referenceLayout, clusterPath);
    if (sceneProjection) renderer.SetSceneProjection(*sceneProjection);
    if (clusterSmoke) {
        ValidateClusters(graph, map, catalog, window, renderer, argv[2], clusterPath, datasetHash);
        return 0;
    }
    if (anchorSmoke) {
        identity["datasetSha256"] = datasetHash;
        identity["executableSha256"] = FileSha256(executable);
        ValidateAnchors(graph, map, window, renderer, argv[2], std::move(identity));
        return 0;
    }
    if (!sceneSmokePath.empty()) {
        auto navigation = renderer.MakeNavigation();
        SemanticBrowser browser;
        const auto size = window.GetFramebufferSize();
        navigation.Update({size.width - PanelWidth(size.width), size.height});
        const auto pose = navigation.Pose();
        browser.ShowScene(true);
        renderer.Draw(navigation, browser, size);
        if (!renderer.ControlPoint({ActionKind::SceneProjection})) throw std::runtime_error("Missing scene inspector control");
        const auto projected = std::ranges::find_if(sceneProjection->at("fields"), [](const Json& row) {
            return row.at("state") == "effective" && !row.at("canonicalValues").empty();
        });
        if (projected == sceneProjection->at("fields").end()) throw std::runtime_error("Scene smoke requires an effective selection");
        const auto canonical = graph.ids.at(projected->at("canonicalValues").front().get<std::string>());
        const Action select{ActionKind::Select, canonical};
        for (int i = 0; !renderer.ControlPoint(select) && i < 64; ++i) {
            browser.ScrollBy(6, renderer.ScrollLimit());
            renderer.Draw(navigation, browser, size);
        }
        if (const auto point = renderer.ControlPoint(select)) {
            pixie::Input input;
            input.SyncCursor(*point);
            input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
            ApplyInput(graph, map, renderer, navigation, browser, input, size, 1.0 / 60.0);
        }
        if (browser.View().node != canonical || pose != navigation.Pose() || glGetError() != GL_NO_ERROR)
            throw std::runtime_error("Experimental scene projection did not select the canonical vertex");
        WriteJson(sceneSmokePath, {{"status", "passed"}, {"graphics", GraphicsIdentity()}, {"datasetSha256", datasetHash},
            {"counts", sceneProjection->at("counts")}, {"cameraStable", true}, {"sceneButtonAvailable", true},
            {"selectedCanonicalVertex", graph.At(canonical).id}});
        return 0;
    }
    const auto rendererMs = Milliseconds(beforeRenderer);
    if (qualify) {
        window.PollEvents();
        qualification["graphics"] = GraphicsIdentity();
        qualification["loadMs"]["rendererConstructor"] = rendererMs;
        qualification["memory"]["rendererReady"] = Memory();
        auto links = LinkOverlay::Open(overlayPath, datasetHash, graph);
        BenchmarkGraphics(graph, map, links, window, renderer, trace, qualification);
        const auto error = glGetError();
        if (error != GL_NO_ERROR) throw std::runtime_error("OpenGL scale benchmark error: " + std::to_string(error));
        qualification["status"] = "passed";
        qualification["memory"]["end"] = Memory();
        WriteJson(qualificationOutput / "result.json", qualification);
        return 0;
    }
    if (spatialCapture || overviewCapture) {
        window.PollEvents();
        const auto size = window.GetFramebufferSize();
        auto camera = renderer.MakeNavigation();
        const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
        camera.Update(viewport);
        if (captureFocus) {
            camera.Focus(renderer.Place(graph.ids.at(std::string(*captureFocus))));
            camera.Update(viewport);
        }
        if (!captureVolumes) renderer.ToggleVolumeOutlines();
        SemanticBrowser browser;
        const auto linksPath = std::filesystem::path(argv[2]).parent_path() / "isolated-links.json";
        auto links = LinkOverlay::Open(clusterPath.empty() ? DefaultOverlayPath() : linksPath, datasetHash, graph);
        const ManualEditor manual(links, graph);
        std::optional<ConstraintSession> constraints;
        ConfigurationPanel search;
        if (overviewCapture) {
            constraints.emplace(graph, catalog);
            renderer.SetConstraints(*constraints);
            renderer.SetSearch(search);
            std::cout << GraphicsIdentity().dump() << '\n';
        }
        renderer.Draw(camera, browser, size, &manual);
        CaptureFrame(argv[2], size);
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL overview capture failed");
        window.Present();
        return 0;
    }
    if (!metricsOutput.empty()) {
        ShowWindow(NativeWindow(window), SW_MAXIMIZE);
        window.PollEvents();
        identity["datasetSha256"] = datasetHash;
        identity["mapSha256"] = FileSha256(overlay);
        identity["executableSha256"] = FileSha256(executable);
        identity["loadMs"] = {{"graph", graphMs}, {"classificationAndRevision", mapMs},
            {"persistRevision", saveMs}, {"gpuResources", rendererMs}};
        identity["memory"] = {{"beforeGraph", beforeLoad}, {"loadedModel", afterModel}, {"ready", Memory()}};
        MeasureCatalog(graph, map, overlayPath, metricsOutput, revisionChanges, window, renderer, std::move(identity));
        return 0;
    }
    if (smoke || capture || authored) {
        if (capture || authored) {
            ShowWindow(NativeWindow(window), SW_MAXIMIZE);
            window.PollEvents();
        }
        identity["datasetSha256"] = datasetHash;
        identity["mapSha256"] = FileSha256(overlay);
        identity["executableSha256"] = FileSha256(executable);
        if (authored) ValidateAuthorship(argv[2], argv[3], graph, map, window, renderer, std::move(identity));
        else ValidateNavigation(graph, map, catalog, window, renderer,
                                std::filesystem::path(argv[2]), std::move(identity), capture);
        return 0;
    }

    auto overlayState = LinkOverlay::Open(overlayPath, datasetHash, graph);
    ManualEditor manual(overlayState, graph);
    ConstraintSession constraints(graph, catalog);
    ConfigurationPanel search;
    renderer.SetConstraints(constraints);
    renderer.SetSearch(search);
    PlatformInput platformInput(window);
    auto navigation = renderer.MakeNavigation();
    SemanticBrowser browser;
    if (sceneProjection) browser.ShowScene(true);
    auto previous = Clock::now();
    for (;;) {
        window.PollEvents();
        if (window.ShouldClose()) {
            if (!overlayState.Pending() || !overlayState.RecoveryPath().empty()) break;
            KeepWindowOpen(window);
        }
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
        ApplyInput(graph, map, renderer, navigation, browser, input, size, elapsed, &manual, platformInput.Text(), &constraints, &search);
        search.Advance();
        renderer.Draw(navigation, browser, size, &manual);
        window.Present();
    }
    renderer.EndClusterDrag(true);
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
