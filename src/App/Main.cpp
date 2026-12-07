#include "Interaction.hpp"
#include "Engine.hpp"
#include "PlatformInput.hpp"
#include "ScaleBenchmark.hpp"
#include "WeightedPilot.hpp"
#include "Connections.hpp"
#include "DrawSimulation.hpp"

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
constexpr std::string_view Title = "Catgirls Calibrator";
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

Json CatgirlEngineIdentity() {
    const auto abi = cge_v1_abi_version();
    const auto version = EngineText(cge_v1_version());
    if (abi != CGE_ABI_VERSION || version != EXPLORER_ENGINE_VERSION)
        throw std::runtime_error("The loaded CatgirlEngine version differs from the compiled SDK");
    HMODULE library = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&cge_v1_abi_version), &library)) {
        throw std::runtime_error("Cannot identify the loaded CatgirlEngine library");
    }
    const auto path = ModulePath(library);
    const auto expectedPath = ModulePath(nullptr).parent_path() / "CatgirlEngine.dll";
    if (!std::filesystem::equivalent(path, expectedPath))
        throw std::runtime_error("The loaded CatgirlEngine library is outside the Explorer runtime");
    const auto hash = FileSha256(path);
    if (hash != EXPLORER_ENGINE_SHA256)
        throw std::runtime_error("The loaded CatgirlEngine checksum differs from the SDK manifest");
    const auto utf8 = path.u8string();
    return {{"path", std::string(utf8.begin(), utf8.end())}, {"version", version}, {"abiVersion", abi},
            {"sha256", hash}, {"sdkId", EXPLORER_ENGINE_SDK_ID},
            {"weightedSelection", WeightedSelectionAvailable}, {"calibratedConnections", ConnectionsAvailable},
            {"connectionWeightEditing", ConnectionWeightEditingAvailable}};
}

Json WeightedInputIdentity(const std::filesystem::path& data, const std::filesystem::path& pilot) {
    const auto manifestPath = data / "manifest.json";
    const auto manifest = Json::parse(ReadEngineInput(manifestPath));
    const auto graphHash = FileSha256(data / "graph.json");
    const auto rulesHash = FileSha256(data / "scene25.json");
    if (manifest.at("graphSha256") != graphHash || manifest.at("files").at("scene25.json") != rulesHash)
        throw std::runtime_error("Weighted pilot catalog checksum mismatch");
    return {{"catalogRef", manifest.at("catalogRef")}, {"graphSha256", graphHash},
            {"sceneSha256", rulesHash}, {"manifestSha256", FileSha256(manifestPath)},
            {"pilotSha256", FileSha256(pilot)}};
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
    click({ActionKind::SourceDetails});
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
        auto traversal = editor.Query();
        traversal.depth = 1;
        const auto one = Explore(graph, map, overlay, added->second, traversal, 768);
        traversal.depth = 2;
        const auto two = Explore(graph, map, overlay, added->second, traversal, 768);
        if (one.edges.empty() || two.edges.size() <= one.edges.size() || renderer.IncidentRelationCount() != one.edges.size() ||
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
        click({ActionKind::SidebarTools});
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
        if (!browser.ToolsVisible()) click({ActionKind::SidebarTools});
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

        click({ActionKind::SidebarTools});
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
        click({ActionKind::SidebarTools});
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
    capture("03-incident-relations");
    const auto incident = IncidentRelations(graph, map, &overlay, selected, editor.Query());
    if (renderer.IncidentRelationCount() != incident.size() ||
        glm::distance(initialCamera, navigation.Camera().Position()) > 1e-10 || renderer.Place(selected).position != selectedPosition) {
        throw std::runtime_error("Incident relation rendering affected positions or omitted a relation");
    }
    const auto incidentMemory = Memory();
    selectControl({ActionKind::SidebarTools});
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
    selectControl({ActionKind::SidebarTools});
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
    metrics["memory"]["incident"] = incidentMemory;
    metrics["frameTimeMs"] = Percentiles(std::move(frames));
    metrics["selectionToFrameMs"] = Percentiles(std::move(selection));
    metrics["selectedVertex"] = {{"id", graph.At(selected).id}, {"incidentImported", graph.At(selected).relations.size()}};
    metrics["incident"] = {{"relations", incident.size()}, {"stableCameraAndPositions", true}};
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

    // The same two marker centers must separate on screen at a fixed camera.
    const auto spacing = [&](Vertex a, Vertex b) {
        const auto first = camera.Camera().WorldToScreen(renderer.Place(a).position);
        const auto second = camera.Camera().WorldToScreen(renderer.Place(b).position);
        check(first && second, "Cannot project the spacing witness");
        return glm::length(second->pixel - first->pixel);
    };
    const auto& outfitChildren = graph.At(outfits).children;
    check(!outfitChildren.empty(), "The spacing fixture needs an Outfits child marker");
    const auto witness = *std::ranges::max_element(outfitChildren, {}, [&](Vertex child) { return spacing(outfits, child); });
    const auto originalSpacing = spacing(outfits, witness);
    scroll(outfits, 1.0);
    const auto expandedSpacing = spacing(outfits, witness);
    check(expandedSpacing > originalSpacing && camera.Pose() == initialPose,
          "The spacing gesture did not separate marker centers at the same camera");
    CaptureFrame(output / "06-spacing-expanded.ppm", size);
    scroll(outfits, 100.0);
    const auto stopped = renderer.Place(outfits).cluster;
    const auto stoppedSpacing = spacing(outfits, witness);
    const auto gapTo = [&](Vertex obstacle) {
        const auto& place = renderer.Place(obstacle);
        const auto sphere = obstacle == graph.root ? ClusterSphere{place.position, place.radius} : place.cluster;
        return glm::length(stopped.center - sphere.center) - stopped.radius - sphere.radius;
    };
    auto obstacle = graph.root;
    for (const auto source : graph.At(graph.root).children)
        if (source != outfits && gapTo(source) < gapTo(obstacle)) obstacle = source;
    const auto gap = gapTo(obstacle);
    check(obstacle != graph.root && stoppedSpacing > expandedSpacing && std::abs(gap - 0.01) < 1e-6,
          "Expansion did not stop at the existing obstacle clearance");
    const auto stoppedFile = FileSha256(clusterPath);
    CaptureFrame(output / "07-spacing-at-contact.ppm", size);
    scroll(outfits, 100.0);
    check(renderer.Place(outfits).cluster.center == stopped.center && renderer.Place(outfits).cluster.radius == stopped.radius &&
          spacing(outfits, witness) == stoppedSpacing && camera.Pose() == initialPose &&
          camera.VerticalFov() == Navigation::DefaultVerticalFov && FileSha256(clusterPath) == stoppedFile,
          "Further expansion changed the camera, geometry or saved placement");
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        const auto& place = renderer.Place(vertex);
        check(place.radius == automatic[vertex].radius, "Spacing changed a marker radius");
        if (graph.At(vertex).source != graph.At(outfits).source)
            check(place.position == automatic[vertex].position, "Expansion pushed a neighboring marker");
    }
    for (const auto source : graph.At(graph.root).children)
        if (source != outfits)
            check(center(source) == automatic[source].cluster.center &&
                  renderer.Place(source).cluster.radius == automatic[source].cluster.radius,
                  "Expansion changed a neighboring envelope");
    CaptureFrame(output / "08-spacing-blocked.ppm", size);
    renderer.ResetCluster(outfits);
    draw();
    check(glGetError() == GL_NO_ERROR, "OpenGL spacing validation failed");

    WriteJson(output / "clusters.json", {{"datasetSha256", datasetHash}, {"graphics", GraphicsIdentity()},
        {"framebuffer", {size.width, size.height}}, {"edited", saved.at("clusters")},
        {"markers", markers}, {"envelopes", envelopes}, {"markerPairs", radii.size() * (radii.size() - 1) / 2},
        {"minimumClearance", minDouble}, {"gpuMinimumClearance", minGpu}, {"planeDrag", vector(plane)},
        {"depthDrag", vector(depth)}, {"sweptEnvelopeClearance", contactGap},
        {"picked", graph.At(*picked).id}, {"distantNamesRecovered", true},
        {"individualReset", true}, {"resetAll", true}, {"cameraStable", true},
        {"fixedCameraSpacing", {{"markers", {graph.At(outfits).id, graph.At(witness).id}},
            {"originalPx", originalSpacing}, {"expandedPx", expandedSpacing}, {"stoppedPx", stoppedSpacing},
            {"obstacle", graph.At(obstacle).id}, {"clearance", gap}, {"neighborsUnchanged", true},
            {"furtherExpansionBlocked", true}}}});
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
            {"layer", layer == EdgeLayer::Incident ? "incident" : "base"}};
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
    check(renderer.HasHighlightedPath() && renderer.InspectedAnchors() == route && camera.Pose() == openingPose &&
          renderer.HighlightStrokeCount() == (witness->directed ? 2u : 0u),
          "Inspection lost the anchored path, directed arrows or camera");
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
    check(anchors.Usage().routes == 1 && renderer.HasHighlightedPath() && renderer.InspectedAnchors() == route &&
          renderer.HighlightStrokeCount() == 2, "The isolated authored relation lost its anchored path or target arrow");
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
    draw();
    const auto incidentCorridors = renderer.BundleCorridors(EdgeLayer::Incident);
    const auto incidentWitness = std::ranges::max_element(incidentCorridors, {}, &BundleCorridor::count);
    check(incidentWitness != incidentCorridors.end() && renderer.IncidentRelationCount() == graph.At(witness->to).relations.size(),
          "Node selection omitted an incident cross-source relation");
    const auto incidentIndex = static_cast<std::size_t>(incidentWitness - incidentCorridors.begin());
    snapshot("15-incident");
    polePixels("15-incident", incidentIndex, EdgeLayer::Incident);
    bundleRecords["15-incident"]["relations"] = renderer.IncidentRelationCount();
    apply({ActionKind::Relation, witnessIndex});
    draw();
    check(renderer.HasHighlightedPath() && renderer.InspectedAnchors() == route &&
          renderer.IncidentRelationCount() == graph.At(witness->to).relations.size(),
          "Inspection did not retain the chosen route or its cached incident set");
    snapshot("16-incident-inspected");
    apply({ActionKind::Overview});
    draw();
    check(renderer.BundleCorridors(EdgeLayer::Incident).empty() && !renderer.IncidentStrokeCount(),
          "Clearing selection retained an incident draw buffer");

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

void ValidateRelationInspection(const Graph& graph, const SemanticMap& map, pixie::Window& window,
                                Renderer& renderer, const std::filesystem::path& output, Json report) {
    if (!std::filesystem::create_directories(output))
        throw std::runtime_error("Choose a fresh relation inspection output directory");
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    const auto overview = camera.Pose();
    const auto fixture = output / "isolated-links.json";
    const auto digest = report.at("datasetSha256").get<std::string>();
    auto links = LinkOverlay::Open(fixture, digest, graph);
    ManualEditor editor(links, graph);
    SemanticBrowser browser;
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "The relation smoke window became visible");
        renderer.Draw(camera, browser, size, &editor);
    };
    const auto capture = [&](std::string_view name) {
        draw();
        CaptureFrame(output / (std::string(name) + ".ppm"), size);
    };
    const auto control = [&](Action action) {
        draw();
        if (const auto point = renderer.ControlPoint(action)) return point;
        browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        draw();
        for (;;) {
            if (const auto point = renderer.ControlPoint(action)) return point;
            const auto before = browser.Scroll();
            browser.ScrollBy(6, renderer.ScrollLimit());
            if (browser.Scroll() == before) return std::optional<pxPoint>{};
            draw();
        }
    };
    const auto click = [&](Action action) {
        const auto point = control(action);
        check(point && renderer.Target(*point) == action, "A relation inspection control is missing");
        pixie::Input input;
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0.0, &editor);
        draw();
    };
    const auto select = [&](Vertex vertex) { browser.Apply(map, graph, {ActionKind::Select, vertex}, &camera); };
    const auto mixed = graph.ids.at("catalog#/k:vars/k:background/k:options/id:hallway");
    const auto pilot = graph.ids.at("prefabs#/k:prefabs/id:mirror-selfie-full");
    const auto importedRows = [&](Vertex vertex) {
        Json rows = Json::array();
        for (const auto index : graph.At(vertex).relations) {
            check(control({ActionKind::Relation, index}).has_value(), "A catalog relation row is missing");
            const auto& edge = graph.edges[index];
            rows.push_back({{"index", index}, {"from", graph.At(edge.from).id}, {"to", graph.At(edge.to).id},
                {"type", edge.type}, {"qualifier", edge.qualifier}, {"directed", edge.directed},
                {"origin", OriginName(Imported(edge).origin)}});
        }
        browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        return rows;
    };
    capture("overview-before");
    select(pilot);
    report["pilot"] = {{"id", graph.At(pilot).id}, {"rows", importedRows(pilot)}};
    const auto& incident = graph.At(pilot).relations;
    const auto background = graph.ids.at("catalog#/k:vars/k:background/k:options/id:exp2-dressing-mirror");
    const auto found = std::ranges::find_if(incident, [&](auto index) { return graph.edges[index].to == background; });
    check(found != incident.end(), "The pilot background relation is missing");
    const auto witness = *found;
    capture("pilot-list");
    click({ActionKind::Relation, witness});
    const auto route = renderer.InspectedAnchors();
    check(route && renderer.HasHighlightedPath() && renderer.HighlightStrokeCount() == 2 &&
          renderer.FollowTarget(browser) == background && camera.Pose() == overview, "The outgoing pilot path is incomplete");
    capture("pilot-outgoing-far");
    const auto* anchors = renderer.Anchors();
    const auto exit = anchors->Point(route->exit).position, entry = anchors->Point(route->entry).position;
    const auto gap = glm::length(entry - exit);
    const auto from = renderer.Place(pilot).position, to = renderer.Place(background).position;
    const auto center = (exit + entry) * 0.5;
    const auto heading = glm::normalize(entry - exit);
    const auto rootOffset = renderer.Place(graph.root).position - center;
    const auto lateral = rootOffset - glm::dot(rootOffset, heading) * heading;
    // Frame the bridge from the side opposite the root marker so the
    // mid-corridor arrow is visible between the two pole markers.
    const auto eye = glm::length(lateral) > 1e-6 ? -glm::normalize(lateral) : pxVec3(0.0, 0.0, 1.0);
    camera.Restore({(from + to) * 0.5, std::atan2(eye.x, eye.z), std::asin(eye.y),
                    std::max(gap * 2.1, glm::length(to - from) * 1.45), false});
    camera.Update(viewport);
    const auto close = camera.Pose();
    click({ActionKind::DismissRelation});
    check(browser.View().node == pilot && camera.Pose() == close && !renderer.HasHighlightedPath(),
          "Clearing the pilot row changed the node or the current camera");
    capture("pilot-near-unselected");
    click({ActionKind::Relation, witness});
    check(renderer.InspectedAnchors() == route, "Zoom changed the selected pole pair");
    capture("pilot-outgoing-near");
    click({ActionKind::DismissRelation});
    capture("pilot-near-restored");

    camera.Restore(overview);
    camera.Update(viewport);
    select(mixed);
    report["mixed"] = {{"id", graph.At(mixed).id}, {"rows", importedRows(mixed)}};
    capture("mixed-list");
    const auto& mixedRows = graph.At(mixed).relations;
    const auto undirected = std::ranges::find_if(mixedRows, [&](auto index) { return !graph.edges[index].directed; });
    check(undirected != mixedRows.end(), "The mixed node lacks an undirected relation");
    click({ActionKind::Relation, *undirected});
    check(renderer.HasHighlightedPath() && renderer.HighlightStrokeCount() <= 1,
          "An undirected relation drew a directional arrow");
    capture("mixed-undirected");
    click({ActionKind::DismissRelation});

    const auto source = graph.ids.at("catalog#");
    select(source);
    click({ActionKind::ToggleBranch, source});
    click({ActionKind::Relation, witness});
    check(browser.Hierarchy().Representative(background) == source &&
          renderer.InspectedAnchors() == renderer.Anchors()->Resolve(pilot, source) &&
          renderer.FollowTarget(browser) == pilot, "A folded route lost its exact endpoints or used the wrong representative");
    capture("pilot-folded-endpoint");
    click({ActionKind::FollowTo, witness});
    check(browser.View().node == background && browser.Hierarchy().Visible(background) && camera.Pose() == overview,
          "Following the folded endpoint failed to reveal its canonical vertex");
    click({ActionKind::Back});
    check(browser.View().relation == witness && browser.Hierarchy().Collapsed(source), "Back did not restore the fold and row");
    click({ActionKind::DismissRelation});
    click({ActionKind::ToggleBranch, source});
    click({ActionKind::Overview});
    capture("overview-restored");

    const auto hood = graph.ids.at("outfits#/k:props/k:hood");
    const auto authored = [&](Vertex from, Vertex to, std::string title, LinkDirection direction) {
        return links.Create({graph.At(from).id, graph.At(to).id, std::move(title), "Isolated relation fixture",
                             direction, RelationKind::Association, std::nullopt});
    };
    const std::array ids{authored(hood, mixed, "Hood to hallway", LinkDirection::Directed),
                         authored(mixed, hood, "Hallway to hood", LinkDirection::Directed),
                         authored(mixed, hood, "Hallway and hood", LinkDirection::Undirected)};
    check(links.Save(), "Could not save the isolated authored relations");
    links = LinkOverlay::Open(fixture, digest, graph);
    select(mixed);
    click({ActionKind::ManualAuthored});
    capture("authored-list");
    std::optional<AnchorRoute> incomingRoute;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        click({ActionKind::ManualInspect, i});
        check(editor.Inspected() && editor.Inspected()->id == ids[i] && renderer.FollowTarget(browser) == hood,
              "An authored row selected the wrong stable ID or endpoint");
        const auto anchors = renderer.InspectedAnchors();
        check(anchors && renderer.HasHighlightedPath() && renderer.HighlightStrokeCount() == (i == 2 ? 0u : 2u),
              "An authored path has incorrect arrows or anchors");
        if (i == 0) incomingRoute = anchors;
        else check(incomingRoute->exit == anchors->entry && incomingRoute->entry == anchors->exit,
                   "The reverse record did not reverse the anchor route");
        capture(i == 0 ? "authored-incoming" : i == 1 ? "authored-outgoing" : "authored-undirected");
        click({ActionKind::DismissRelation});
        check(!editor.Inspected() && !renderer.HasHighlightedPath() && browser.View().node == mixed && camera.Pose() == overview,
              "Clearing an authored row failed to return to the same node");
    }
    click({ActionKind::ManualFilters});
    click({ActionKind::ManualDirectionFilter, static_cast<std::size_t>(DirectionFilter::Undirected)});
    click({ActionKind::ManualFilters});
    check(!control({ActionKind::ManualInspect, 0}) && !control({ActionKind::ManualInspect, 1}) &&
          control({ActionKind::ManualInspect, 2}), "The undirected filter included reciprocal directed records");
    click({ActionKind::ManualFilters});
    click({ActionKind::ManualDirectionFilter, static_cast<std::size_t>(DirectionFilter::Any)});
    click({ActionKind::ManualFilters});
    click({ActionKind::ManualImported});
    check(!control({ActionKind::ManualInspect, 2}), "The imported-only filter exposed an authored row");
    click({ActionKind::ManualBoth});
    click({ActionKind::Overview});
    check(glGetError() == GL_NO_ERROR, "OpenGL relation smoke failed");
    report["authoredIds"] = ids;
    report["status"] = "passed";
    report["windowVisible"] = false;
    report["graphics"] = GraphicsIdentity();
    report["framebuffer"] = {size.width, size.height};
    WriteJson(output / "inspection.json", report);
}

void ValidateWeightedPilot(const Graph& graph, const SemanticMap& map, pixie::Window& window,
                           Renderer& renderer, const WeightedInspection& pilot,
                           const std::filesystem::path& output, Json report) {
    if (!std::filesystem::create_directories(output))
        throw std::invalid_argument("Choose a fresh weighted smoke directory");
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    const auto originalPose = camera.Pose();
    auto links = LinkOverlay::Open(output / "isolated-links.json", report.at("inputs").at("graphSha256"), graph);
    ManualEditor editor(links, graph);
    SemanticBrowser browser;
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "The weighted smoke window became visible");
        renderer.Draw(camera, browser, size, &editor);
    };
    const auto capture = [&](std::string_view name) {
        draw();
        CaptureFrame(output / (std::string(name) + ".ppm"), size);
    };
    const auto click = [&](Action action) {
        draw();
        auto point = renderer.ControlPoint(action);
        if (!point) browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        while (!point) {
            draw();
            point = renderer.ControlPoint(action);
            if (point) break;
            const auto before = browser.Scroll();
            browser.ScrollBy(4, renderer.ScrollLimit());
            check(browser.Scroll() != before, "A weighted inspector control is missing");
        }
        pixie::Input input;
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        check(renderer.Target(*point) == action, "A weighted inspector control is covered");
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0, &editor);
        draw();
    };
    const auto choose = [&](std::string_view name) {
        const auto cases = pilot.Cases();
        const auto found = std::ranges::find(cases, name, &WeightedCase::id);
        check(found != cases.end(), "Missing weighted fixture case");
        click({ActionKind::WeightedCase, static_cast<std::size_t>(found - cases.begin())});
    };
    const auto candidate = [&](std::string_view id) {
        const auto& rows = pilot.Result().at("candidates");
        const auto found = std::ranges::find_if(rows, [&](const Json& row) {
            return row.at("id").get_ref<const std::string&>() == id;
        });
        check(found != rows.end(), "Missing weighted fixture candidate");
        click({ActionKind::WeightedCandidate, static_cast<std::size_t>(found - rows.begin())});
    };
    click({ActionKind::SidebarTools});
    click({ActionKind::WeightedPanel});
    capture("01-ranking");
    click({ActionKind::WeightedInput});
    check(pilot.Evaluation() && !pilot.Evaluation()->at("fields").empty(), "Missing effective input selections");
    capture("02-effective-input");
    click({ActionKind::WeightedRanking});
    candidate("portrait");
    click({ActionKind::WeightedContribution, 0});
    check(pilot.Contribution() && renderer.HasHighlightedPath(), "The portrait contribution lost its catalog relation");
    const auto edgeIndex = WeightedGraphEdge(graph, *pilot.Contribution());
    check(edgeIndex.has_value(), "The portrait contribution resolved to no imported edge");
    const auto& edge = graph.edges[*edgeIndex];
    check(edge.type == "prefab-default" && edge.directed, "The weighted highlight changed the relation type or direction");
    const auto from = renderer.Place(edge.from).position, to = renderer.Place(edge.to).position;
    const auto route = renderer.InspectedAnchors();
    check(route.has_value() && camera.Pose() == originalPose, "A contribution lost its anchors or moved the camera");
    const auto exit = renderer.Anchors()->Point(route->exit).position;
    const auto entry = renderer.Anchors()->Point(route->entry).position;
    const auto heading = glm::normalize(entry - exit);
    const auto offset = renderer.Place(graph.root).position - (exit + entry) * 0.5;
    const auto lateral = offset - glm::dot(offset, heading) * heading;
    const auto eye = glm::length(lateral) > 1e-6 ? -glm::normalize(lateral) : pxVec3(0, 0, 1);
    capture("03-portrait-contribution-far");
    camera.Restore({(from + to) * 0.5, std::atan2(eye.x, eye.z), std::asin(eye.y),
                    std::max(glm::length(entry - exit) * 2.1, glm::length(to - from) * 1.45), false});
    camera.Update(viewport);
    capture("04-portrait-contribution-near");
    const auto closePose = camera.Pose();
    const auto catalogRoot = graph.ids.at("catalog#");
    browser.Apply(map, graph, {ActionKind::ToggleBranch, catalogRoot});
    capture("05-portrait-folded");
    check(browser.Hierarchy().Representative(edge.to) == catalogRoot &&
          renderer.InspectedAnchors() == renderer.Anchors()->Resolve(edge.from, catalogRoot),
          "Folding the catalog discarded the weighted path or its anchors");
    click({ActionKind::WeightedVertex, edge.to});
    check(browser.View().node == edge.to && browser.Hierarchy().Visible(edge.to) && camera.Pose() == closePose,
          "Following the folded canonical endpoint changed the camera or failed to reveal it");
    click({ActionKind::Relation, *edgeIndex});
    capture("06-ordinary-relation");
    check(renderer.HasHighlightedPath() && !browser.SceneVisible(), "The directional inspector did not open");
    click({ActionKind::DismissRelation});
    click({ActionKind::SidebarTools});
    click({ActionKind::WeightedPanel});
    click({ActionKind::WeightedRanking});
    candidate("landscape");
    click({ActionKind::WeightedContribution, 0});
    check(pilot.Contribution() && !WeightedGraphEdge(graph, *pilot.Contribution()) &&
          !renderer.HasHighlightedPath(), "A review without a catalog relation produced a graph edge");
    capture("07-landscape-contribution");
    click({ActionKind::WeightedRanking});
    choose("camera-conflicts");
    candidate("portrait.read.exp2-seated-editorial");
    check(pilot.Candidate()->at("status") == "blocked" && !pilot.Evaluation(), "A blocked candidate was projected");
    capture("08-camera-conflict");
    click({ActionKind::WeightedRanking});
    choose("locked-portrait");
    candidate("landscape");
    check(pilot.Candidate()->at("reasons").front().at("code") == "locked-choice", "Missing lock explanation");
    capture("09-locked-format");
    click({ActionKind::WeightedRanking});
    choose("occupied-hands");
    candidate("reading");
    capture("10-occupied-hands");
    pixie::Input input;
    input.SetKey(static_cast<int>(pixie::Key::F1), true);
    ApplyInput(graph, map, renderer, camera, browser, input, size, 0, &editor);
    check(!renderer.VolumeOutlinesVisible() && camera.Pose() == closePose, "F1 or the pilot altered camera controls");
    capture("11-volumes-off");
    const auto base = RelationEdgeStyle(Imported(edge), EdgeLayer::Highlight);
    const auto boosted = WeightedEdgeStyle(base, 1.0);
    const auto negative = WeightedEdgeStyle(base, -1.0);
    check(boosted.colorWidth == negative.colorWidth && boosted.treatment == negative.treatment &&
          boosted.colorWidth.w > base.colorWidth.w && boosted.colorWidth.w <= 3.0f &&
          boosted.treatment.z == base.treatment.z && boosted.treatment.y <= 0.24f,
          "The weighted style changed relation encoding or exceeded its bounds");
    check(glGetError() == GL_NO_ERROR, "OpenGL weighted smoke failed");
    report["status"] = "passed";
    report["windowVisible"] = false;
    report["graphics"] = GraphicsIdentity();
    report["catalogEdgeCount"] = graph.edges.size();
    report["existingWeightedEdge"] = {{"from", graph.At(edge.from).id}, {"to", graph.At(edge.to).id},
        {"type", edge.type}, {"directed", edge.directed}};
    report["style"] = {{"originalWidthPx", base.colorWidth.w}, {"maximumWeightedWidthPx", boosted.colorWidth.w},
        {"maximumWeightedHaloOpacity", boosted.treatment.y}};
    report["verified"] = {"ranking", "effective input", "canonical directions", "distance", "folded endpoints",
                          "missing graph relation", "camera conflict", "locks", "occupied hands", "F1", "camera pose"};
    WriteJson(output / "inspection.json", report);
}

void ValidateDraw(const Graph& graph, const SemanticMap& map, pixie::Window& window, Renderer& renderer,
                  const EngineCatalog& catalog, const Connections* connections, const std::filesystem::path& preferencesPath,
                  const std::filesystem::path& output, Json report) {
    const auto check = [](bool ok, std::string_view message) {
        if (!ok) throw std::runtime_error(std::string(message));
    };
    const auto preferenceHash = [&]() -> Json {
        return !preferencesPath.empty() && std::filesystem::exists(preferencesPath) ? Json(FileSha256(preferencesPath)) : Json{};
    };
    const auto before = preferenceHash();
    const auto size = window.GetFramebufferSize();
    auto camera = renderer.MakeNavigation();
    camera.Update({size.width - PanelWidth(size.width), size.height});
    SemanticBrowser browser;
    auto* model = renderer.DrawInspector();
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "The draw smoke window became visible");
        renderer.Draw(camera, browser, size);
    };
    const auto input = [&](const pixie::Input& events, std::u32string_view text = {}) {
        ApplyInput(graph, map, renderer, camera, browser, events, size, 0.0, nullptr, text);
        draw();
    };
    const auto click = [&](Action action) {
        browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        draw();
        auto point = renderer.ControlPoint(action);
        while (!point) {
            const auto beforeScroll = browser.Scroll();
            browser.ScrollBy(5, renderer.ScrollLimit());
            check(beforeScroll != browser.Scroll(), "Missing draw action " + std::to_string(static_cast<int>(action.kind)));
            draw();
            point = renderer.ControlPoint(action);
        }
        check(renderer.Target(*point) == action, "The draw control is covered");
        pixie::Input events;
        events.SyncCursor(*point);
        events.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        input(events);
    };
    const auto capture = [&](std::string_view name) { CaptureFrame(output / (std::string(name) + ".ppm"), size); };
    draw();
    capture("01-startup");
    if (!model) {
        check(connections == nullptr, "A connection scene did not enable the draw inspector");
        check(!renderer.ControlPoint({ActionKind::DrawOpen}), "Draw enabled without an active scene");
        report["drawDisabledWithoutScene"] = true;
    } else {
#ifdef CGE_SCENE_WEIGHTED_SAMPLE
        check(connections != nullptr, "The draw smoke expects a connection scene");
        const auto pose = camera.Pose();
        click({ActionKind::DrawOpen});
        check(model->HasResult(), "The sampler failed: " + model->Feedback());
        check(camera.Pose() == pose, "Opening the draw moved the camera");
        const auto first = model->Result();
        const auto sample = [&](std::uint64_t seed, std::string_view temperature) {
            auto alternatives = Json::array();
            for (const auto& row : first.at("candidates"))
                alternatives.push_back({{"id", row.at("id")}, {"assignments", row.at("assignments")}});
            Json request = {{"alternatives", std::move(alternatives)}, {"seeds", Json::array({seed})}, {"temperature", temperature}};
            if (!connections->Preferences().is_null()) {
                request["preferences"] = connections->Preferences();
                request["preferenceRevision"] = connections->Preferences().at("revision");
            }
            return catalog.Scene(CGE_SCENE_WEIGHTED_SAMPLE, connections->Draft(), request.dump());
        };
        check(first == sample(0, "normal"), "Default inspector result differs from the direct sampler");
        click({ActionKind::DrawRun});
        check(model->Result() == first, "Identical seeds changed the result");
        const auto& results = first.at("candidates");
        std::array<std::size_t, 4> counts{};
        for (const auto& link : model->Links()) ++counts[static_cast<std::size_t>(link.state)];
        check(!model->ShowUnevaluated(), "Unevaluated connections are visible by default");
        check(renderer.HasDrawStrokes() == (counts[1] + counts[2] + counts[3] > 0), "The overlay omitted evaluated connections");
        if (renderer.HasDrawStrokes()) click({ActionKind::DrawFocus});
        capture("02-draw");
        click({ActionKind::DrawAlternatives});
        capture("03-alternatives");
        for (std::size_t i = 0; i < results.size(); ++i) {
            const auto& row = results[i];
            if (row.at("status") != "blocked") continue;
            const auto probability = row.find("probability");
            check((probability == row.end() || probability->is_null()) && row.at("breakdown").is_null() && !row.at("reasons").empty(),
                  "A blocked alternative received a probability or lost its reasons");
            click({ActionKind::DrawAlternative, i});
            capture("04-blocked-alternative");
            break;
        }
        click({ActionKind::DrawAlternatives});
        auto verifiedBlocks = Json::array();
        for (std::size_t i = 0; i < model->Links().size(); ++i) {
            const auto& link = model->Links()[i];
            for (const auto& match : link.matches) {
                if (match.state != DrawConnectionState::Blocked) continue;
                check(!match.reasons.empty() && link.weight.has_value(), "A blocked pair lacks restriction evidence");
                verifiedBlocks.push_back({{"from", graph.At(link.from).id}, {"to", graph.At(link.to).id},
                    {"scope", link.scope}, {"reasons", match.reasons}});
                if (verifiedBlocks.size() != 1) continue;
                click({ActionKind::DrawConnection, i});
                capture("05-blocked-connection");
                click({ActionKind::DrawConnection});
            }
        }
        if (counts[0]) {
            click({ActionKind::DrawUnevaluated});
            check(model->ShowUnevaluated() && renderer.HasDrawStrokes(), "The gray connection toggle did not draw links");
            capture("06-unevaluated");
            click({ActionKind::DrawUnevaluated});
        }
        click({ActionKind::DrawClear});
        check(!model->HasResult() && !renderer.HasDrawStrokes() && model->Seed() == "0" && model->Temperature() == "normal",
              "Clear left a draw or changed the inputs");
        capture("07-cleared");
        const auto seed = [&](std::u32string_view digits) {
            click({ActionKind::DrawSeed});
            pixie::Input replace;
            replace.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
            replace.SetKey(static_cast<int>(pixie::Key::A), true);
            input(replace);
            input(pixie::Input{}, digits);
        };
        seed(U"18446744073709551616");
        click({ActionKind::DrawRun});
        check(!model->HasResult() && !model->Feedback().empty(), "An overflowing seed was accepted");
        seed(U"18446744073709551615");
        click({ActionKind::DrawTemperature});
        click({ActionKind::DrawRun});
        check(model->Result() == sample(UINT64_MAX, "high"), "Edited seed or temperature did not reach the sampler");
        report["defaultSample"] = first;
        report["maxSeedHighSample"] = model->Result();
        report["repeatMatches"] = true;
        report["connectionCounts"] = {{"unevaluated", counts[0]}, {"blocked", counts[1]}, {"eligible", counts[2]}, {"chosen", counts[3]}};
        report["verifiedPairRestrictions"] = std::move(verifiedBlocks);
#else
        throw std::runtime_error("The draw smoke requires weighted sampling");
#endif
    }
    check(preferenceHash() == before, "The draw modified the preferences file");
    check(glGetError() == GL_NO_ERROR, "OpenGL draw inspector smoke failed");
    report["preferencesSha256"] = before;
    report["status"] = "passed";
    report["graphics"] = GraphicsIdentity();
    report["windowVisible"] = false;
    WriteJson(output / "report.json", report);
}

void ValidateConnections(const Graph& graph, const SemanticMap& map, pixie::Window& window, Renderer& renderer,
                         Connections& connections, const EngineCatalog& catalog,
                         const std::filesystem::path& draftPath, const std::filesystem::path& rulesPath,
                         const std::filesystem::path& preferences, const std::filesystem::path& output, Json report) {
    const auto check = [](bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string(message));
    };
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    const auto original = camera.Pose();
    const auto initialGraphSize = graph.edges.size();
    const auto graphPath = rulesPath.parent_path() / "graph.json";
    const auto catalogDigest = FileSha256(graphPath);
    const auto rulesDigest = FileSha256(rulesPath);
    const auto manifestPath = rulesPath.parent_path() / "manifest.json";
    const auto manifestDigest = FileSha256(manifestPath);
    const auto manualPath = output / "isolated-manual.json";
    auto manualOverlay = LinkOverlay::Open(manualPath, catalogDigest, graph);
    manualOverlay.Create({"outfits#/k:props/k:hood", "catalog#/k:vars/k:background/k:options/id:hallway",
        "Isolated display link", {}, LinkDirection::Directed, RelationKind::Association, std::nullopt});
    check(manualOverlay.Save(), "Could not prepare the isolated manual display link");
    const auto manualDigest = FileSha256(manualPath);
    ManualEditor editor(manualOverlay, graph);
    SemanticBrowser browser;
    const auto source = graph.ids.at("prefabs#/k:prefabs/id:mirror-selfie-full");
    const auto target = graph.ids.at("catalog#/k:vars/k:format/k:options/id:landscape");
    const auto& fromId = graph.At(source).id;
    const auto& toId = graph.At(target).id;
    auto concurrent = Connections(catalog, graph, draftPath, rulesPath, preferences);
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "Connection smoke window became visible");
        renderer.Draw(camera, browser, size, &editor);
    };
    const auto capture = [&](std::string_view name) {
        draw();
        CaptureFrame(output / (std::string(name) + ".ppm"), size);
    };
    const auto dispatch = [&](Action action) {
        draw();
        auto point = renderer.ControlPoint(action);
        if (!point) browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        while (!point) {
            draw();
            point = renderer.ControlPoint(action);
            if (point) break;
            const auto old = browser.Scroll();
            browser.ScrollBy(5, renderer.ScrollLimit());
            check(old != browser.Scroll(), "Missing connection inspector action " + std::to_string(static_cast<int>(action.kind)));
        }
        pixie::Input input;
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        check(renderer.Target(*point) == action, "Obscured connection control");
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0, &editor);
        draw();
    };
    const auto click = [&](Action action) {
        if ((action.kind == ActionKind::ConnectionsType || action.kind == ActionKind::ConnectionsDirection ||
             action.kind == ActionKind::ConnectionsScope || action.kind == ActionKind::ConnectionsReload) &&
            !browser.ToolsVisible()) dispatch({ActionKind::SidebarTools});
        dispatch(action);
    };
    const auto text = [&](ActionKind field, std::u32string_view characters) {
        click({field == ActionKind::ConnectionsSearch ? ActionKind::KeywordSearch : field});
        pixie::Input clear;
        clear.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        clear.SetKey(static_cast<int>(pixie::Key::A), true);
        ApplyInput(graph, map, renderer, camera, browser, clear, size, 0, &editor);
        pixie::Input input;
        input.SetKey(static_cast<int>(pixie::Key::Enter), true);
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0, &editor, characters);
        draw();
    };
    const auto indexOf = [&](std::string_view id) {
        const auto& rows = connections.Page().at("rows");
        const auto found = std::ranges::find_if(rows, [&](const Json& row) {
            return row.at("destination").get_ref<const std::string&>() == id;
        });
        check(found != rows.end(), "Expected connection was not returned by the SDK");
        return static_cast<std::size_t>(found - rows.begin());
    };
    const auto findLandscape = [&] {
        text(ActionKind::ConnectionsSearch, U"landscape");
        click({ActionKind::ConnectionsCandidate, indexOf(toId)});
    };

    browser.Apply(map, graph, {ActionKind::Select, source}, &camera);
    click({ActionKind::SidebarTab, static_cast<std::size_t>(SidebarTab::Calibrate)});
    if constexpr (ConnectionWeightEditingAvailable) {
        click({ActionKind::ConnectionsView});
        click({ActionKind::ConnectionsCategories});
    }
    check(!connections.ReadOnly() && connections.Groups() && connections.Page().at("rows").size() == 1,
          "The initial view did not request just one row with category counts");
    capture("01-categories");
    const auto groups = connections.Page().at("groups");
    const auto group = std::ranges::find_if(groups, [](const Json& row) { return row.at("count").get<std::size_t>() > 8; });
    check(group != groups.end(), "No paginated category was available for the pilot");
    click({ActionKind::ConnectionsAxis, static_cast<std::size_t>(group - groups.begin())});
    const auto first = connections.Page().at("rows");
    const auto next = connections.Page().at("nextOffset").get<std::size_t>();
    click({ActionKind::ConnectionsPage, next});
    check(connections.Page().at("offset") == next && connections.Page().at("rows") != first,
          "Paged results did not advance");
    click({ActionKind::ConnectionsPage, 0});
    check(connections.Page().at("rows") == first, "Paging back changed stable results");
    click({ActionKind::ConnectionsAxis});
    click({ActionKind::ConnectionsView});
    check(connections.Page().at("total") == 11 &&
          (ConnectionWeightEditingAvailable || !connections.Page().at("nextOffset").is_null()),
          "Expected four prefab defaults and seven separately browsable structural relations");
    const auto structural = std::ranges::find_if(connections.Page().at("rows"), [](const Json& row) {
        return row.at("type") == "contains";
    });
    check(structural != connections.Page().at("rows").end() && structural->at("eligibility") == "read-only" &&
          structural->at("canAuthor") == false, "Structural containment became an authorable destination");
    click({ActionKind::ConnectionsDirection});
    check(connections.Page().at("total") == 10 && connections.Direction() == "outgoing",
          "Outgoing filter did not exclude the structural parent");
    text(ActionKind::ConnectionsType, U"prefab-default");
    const auto defaults = connections.Page().at("rows");
    check(defaults.size() == 4 && std::ranges::all_of(defaults, [](const Json& row) {
        return row.at("origin") == "imported" && row.at("eligibility") == "read-only" &&
               row.at("direction") == "outgoing" && row.at("weight").is_null();
    }), "The source defaults did not remain four unweighted imported relations");
    capture("02-imported-defaults");
    click({ActionKind::ConnectionsView});
    click({ActionKind::ConnectionsScope});
    click({ActionKind::ConnectionsScope});
    findLandscape();
    check(connections.Link()->at("scope") == "actor-scene" && connections.Link()->at("origin") == "available",
          "Expected an available actor-to-scene preference");
    if constexpr (ConnectionWeightEditingAvailable) click({ActionKind::ConnectionsEditWeight});
    check(connections.CanPreview() && camera.Pose() == original, "Eligible source selection changed the camera");
    text(ActionKind::ConnectionsWeight, U"-0.25");
    click({ActionKind::ConnectionsPreview});
    check(connections.CanSave() && renderer.HasHighlightedPath() && renderer.InspectedAnchors() &&
          !std::filesystem::exists(preferences), "Preview did not create an anchored detached highlight");
    const auto preview = connections.Result();
    const auto anchors = *renderer.InspectedAnchors();
    const auto a = renderer.Anchors()->Point(anchors.exit).position;
    const auto b = renderer.Anchors()->Point(anchors.entry).position;
    const auto from = renderer.Place(source).position, to = renderer.Place(target).position;
    const auto heading = glm::normalize(b - a);
    const auto offset = renderer.Place(graph.root).position - (a + b) * 0.5;
    const auto lateral = offset - glm::dot(offset, heading) * heading;
    const auto eye = glm::length(lateral) > 1e-6 ? -glm::normalize(lateral) : pxVec3(0, 0, 1);
    camera.Restore({(from + to) * 0.5, std::atan2(eye.x, eye.z), std::asin(eye.y),
                    std::max(glm::length(b - a) * 2.1, glm::length(to - from) * 1.45), false});
    camera.Update(viewport);
    const auto nearPose = camera.Pose();
    capture("03-preview");
    click({ActionKind::ConnectionsCancel});
    check(!renderer.HasHighlightedPath() && !std::filesystem::exists(preferences),
          "Cancelling changed the saved preferences or left a preview");
    capture("04-cancelled");

    findLandscape();
    if constexpr (ConnectionWeightEditingAvailable) click({ActionKind::ConnectionsEditWeight});
    text(ActionKind::ConnectionsWeight, U"-0.25");
    click({ActionKind::ConnectionsPreview});
    concurrent.Apply({ActionKind::ConnectionsOpen}, source);
    if constexpr (ConnectionWeightEditingAvailable) concurrent.Apply({ActionKind::ConnectionsView}, source);
    concurrent.Apply({ActionKind::ConnectionsSearch}, source);
    concurrent.EditText(U"landscape", false, false, true, false);
    concurrent.Apply({ActionKind::ConnectionsCandidate, 0}, source);
    if constexpr (ConnectionWeightEditingAvailable) concurrent.Apply({ActionKind::ConnectionsEditWeight}, source);
    concurrent.Apply({ActionKind::ConnectionsWeight}, source);
    concurrent.EditText(U"0.5", false, false, true, false);
    concurrent.Apply({ActionKind::ConnectionsPreview}, source);
    check(concurrent.CanSave(), "The competing session did not stage its own preview");
    click({ActionKind::ConnectionsSave});
    check(std::filesystem::exists(preferences), "Save did not persist the returned revision");
    const auto saved = Json::parse(ReadEngineInput(preferences));
    const auto savedHash = FileSha256(preferences);
    check(saved.at("edges").size() == 1 && saved.at("edges").front().at("to") == toId,
          "The saved preference set did not contain exactly the additional destination");
    concurrent.Apply({ActionKind::ConnectionsSave}, source);
    check(concurrent.Feedback().find("changed on disk") != std::string::npos &&
          FileSha256(preferences) == savedHash, "A stale session changed the saved revision");
    click({ActionKind::ConnectionsReload});
    auto reopened = Connections(catalog, graph, draftPath, rulesPath, preferences);
    check(!reopened.ReadOnly() && reopened.Preferences() == saved, "A new inspector did not reopen the saved revision");
    findLandscape();
    check(!connections.CanPreview() && connections.CanRemove() && connections.Link()->at("origin") == "override",
          "The saved override did not disable duplicate authoring and enable removal");
    capture("05-reloaded-override");

#ifdef CGE_SCENE_CONNECTIONS
    auto input = Json::parse(ReadEngineInput(draftPath));
    if (input.contains("fixture")) {
        auto draft = input.at("fixture").at("draft");
        input = std::move(draft);
    }
    const auto native = [&](const Json& request) {
        return catalog.Scene(CGE_SCENE_CONNECTIONS, input.dump(), request.dump());
    };
    const Json proposed = {{"from", fromId}, {"to", toId}, {"scope", "actor-scene"}, {"direction", "directed"},
        {"type", "preference"}, {"weight", -0.25}};
    const auto duplicate = native({{"operation", "preview"}, {"preferences", saved}, {"expectedRevision", saved.at("revision")},
        {"owner", connections.Owner()}, {"link", proposed}});
    const auto stale = native({{"operation", "preview"}, {"preferences", saved}, {"expectedRevision", nullptr},
        {"owner", connections.Owner()}, {"link", proposed}});
    check(duplicate.at("status") == "duplicate" && stale.at("status") == "stale",
          "Native duplicate or revision control was not rejected");
    auto missing = saved;
    missing["edges"][0]["to"] = "catalog#/removed-test-destination";
    const auto missingPath = output / "missing-endpoint.json";
    WriteJson(missingPath, missing);
    const auto missingHash = FileSha256(missingPath);
    auto missingSession = Connections(catalog, graph, draftPath, rulesPath, missingPath);
    check(missingSession.ReadOnly() && missingSession.Feedback().find("missing-preference-endpoint") != std::string::npos &&
          FileSha256(missingPath) == missingHash, "A stale endpoint was not flagged or its file changed");
    auto wrongCatalog = saved;
    wrongCatalog["catalogRef"] = "sha256:" + std::string(64, '0');
    const auto wrongCatalogPath = output / "catalog-mismatch.json";
    WriteJson(wrongCatalogPath, wrongCatalog);
    const auto wrongCatalogHash = FileSha256(wrongCatalogPath);
    auto wrongCatalogSession = Connections(catalog, graph, draftPath, rulesPath, wrongCatalogPath);
    check(wrongCatalogSession.ReadOnly() &&
          wrongCatalogSession.Feedback().find("catalog-revision-mismatch") != std::string::npos &&
          FileSha256(wrongCatalogPath) == wrongCatalogHash, "A catalog mismatch was not preserved for review");
    const auto weighted = native({{"operation", "apply"}, {"preferences", saved}});
    check(weighted.at("weightedOptions").at("preferences") == saved, "The saved preference could not be applied");
    auto lockedInput = input;
    lockedInput["scene"]["locks"] = Json::array({"attributes.format"});
    const auto locked = catalog.Scene(CGE_SCENE_CONNECTIONS, lockedInput.dump(),
        Json{{"operation", "preview"}, {"expectedRevision", nullptr}, {"owner", connections.Owner()}, {"link", proposed}}.dump());
    check(locked.at("status") == "blocked" && std::ranges::any_of(locked.at("reasons"), [](const Json& row) {
        return row.at("code") == "locked-choice";
    }), "A format lock did not block the proposed destination");
    auto occupiedLink = proposed;
    occupiedLink["from"] = "prefabs#/k:prefabs/id:brucos";
    occupiedLink["to"] = "scene25#/k:actions/id:read";
    occupiedLink["scope"] = "actor";
    const auto occupied = native({{"operation", "preview"}, {"expectedRevision", nullptr},
        {"owner", connections.Owner()}, {"link", occupiedLink}});
    check(occupied.at("status") == "blocked" && std::ranges::any_of(occupied.at("reasons"), [](const Json& row) {
        return row.at("code") == "activity-hands-occupied-by-pose";
    }), "The occupied-hands control did not report its specific native reason");
    report["nativeControls"] = {{"duplicate", duplicate}, {"staleRevision", stale}, {"lock", locked},
        {"occupiedHands", occupied}, {"applied", weighted.at("weightedOptions")}};
#endif

    click({ActionKind::ConnectionsRemove});
    click({ActionKind::ConnectionsConfirmRemove});
    const auto reset = Json::parse(ReadEngineInput(preferences));
    check(reset.at("revision") != saved.at("revision") && reset.at("edges").empty(),
          "Removing the preference did not return to an empty preference set");
    findLandscape();
    const auto canCreate = ConnectionWeightEditingAvailable ? connections.CanStartWeightEdit() : connections.CanPreview();
    check(canCreate && !renderer.HasHighlightedPath(), "Removal did not restore the original absence");
    click({ActionKind::ConnectionsCancel});
    text(ActionKind::ConnectionsSearch, U"exp2-seated-editorial");
    const auto cameraChoice = graph.ids.at("catalog#/k:vars/k:camera/k:options/id:exp2-seated-editorial");
    click({ActionKind::ConnectionsCandidate, indexOf(graph.At(cameraChoice).id)});
    check(connections.Link()->at("eligibility") == "blocked" && !connections.CanPreview(), "A conflict was authorable");
    capture("06-blocked");
    click({ActionKind::ConnectionsCancel});
    click({ActionKind::ConnectionsView});
    text(ActionKind::ConnectionsSearch, U"");
    click({ActionKind::ConnectionsScope});
    click({ActionKind::ConnectionsScope});
    text(ActionKind::ConnectionsType, U"prefab-default");
    check(connections.Page().at("rows") == defaults && camera.Pose() == nearPose &&
          FileSha256(manualPath) == manualDigest && graph.edges.size() == initialGraphSize &&
          FileSha256(graphPath) == catalogDigest && FileSha256(rulesPath) == rulesDigest &&
          FileSha256(manifestPath) == manifestDigest && glGetError() == GL_NO_ERROR,
          "Reset changed the four defaults, camera, graph, catalog or manual store");
    capture("07-reset");
    browser.Apply(map, graph, {ActionKind::Select, target}, &camera);
    click({ActionKind::SidebarTab, static_cast<std::size_t>(SidebarTab::Calibrate)});
    click({ActionKind::ConnectionsOpen});
    if constexpr (ConnectionWeightEditingAvailable) click({ActionKind::ConnectionsView});
    text(ActionKind::ConnectionsSearch, U"mirror-selfie-full");
    const auto& incoming = connections.Page().at("rows").at(indexOf(fromId));
    check(connections.Owner() == "$scene" && incoming.at("direction") == "incoming" &&
          incoming.at("from") == fromId && incoming.at("to") == toId && incoming.at("scope") == "actor-scene",
          "An incoming browse changed the canonical actor-to-scene direction");
    report["status"] = "passed";
    report["windowVisible"] = false;
    report["graphics"] = GraphicsIdentity();
    report["catalogEdges"] = initialGraphSize;
    report["importedDefaults"] = defaults;
    report["incomingReview"] = incoming;
    report["preview"] = preview;
    report["saved"] = saved;
    report["reset"] = reset;
    report["storage"] = {{"atomicCompareAndReplace", true}, {"staleSessionPreservedBytes", true},
        {"manualLinksUnchanged", true}, {"catalogUnchanged", true}, {"previewAndCancelLeftNoFile", true}};
    WriteJson(output / "inspection.json", report);
}

#if defined(EXPLORER_CONNECTION_WEIGHT_EDIT)
void ValidateConnectionEditing(const Graph& graph, const SemanticMap& map, pixie::Window& window, Renderer& renderer,
                               Connections& connections, const EngineCatalog& catalog,
                               const std::filesystem::path& fixturePath, const std::filesystem::path& rulesPath,
                               const std::filesystem::path& preferences, const std::filesystem::path& output, Json report) {
    const auto check = [](bool condition, std::string_view message) {
        if (!condition) throw std::runtime_error(std::string(message));
    };
    const auto fixture = Json::parse(ReadEngineInput(fixturePath));
    check(fixture.at("schemaVersion") == "catgirl.connection-weight-edit-fixture/1", "Expected the weight-edit fixture");
    const auto& steps = fixture.at("steps");
    const auto step = [&](std::string_view id) -> const Json& {
        const auto found = std::ranges::find_if(steps, [&](const Json& item) { return item.at("id").get_ref<const std::string&>() == id; });
        check(found != steps.end(), "Missing fixture step");
        return *found;
    };
    const auto& link = step("create").at("request").at("link");
    const auto source = graph.ids.at(link.at("from").get<std::string>());
    const std::string target = link.at("to").get<std::string>();
    const auto draft = fixture.at("draft").dump();
    WriteJson(output / "draft.json", fixture.at("draft"));
    WriteJson(output / "rank-request.json", fixture.at("rankRequest"));
    const auto graphPath = rulesPath.parent_path() / "graph.json";
    const auto manifest = rulesPath.parent_path() / "manifest.json";
    const auto graphHash = FileSha256(graphPath), rulesHash = FileSha256(rulesPath), manifestHash = FileSha256(manifest);
    const auto manualPath = output / "isolated-manual.json";
    auto overlay = LinkOverlay::Open(manualPath, graphHash, graph);
    overlay.Create({graph.At(source).id, target, "Disposable display link", {}, LinkDirection::Directed,
                    RelationKind::Association, 0.42});
    check(overlay.Save(), "Could not save isolated manual data");
    const auto manualHash = FileSha256(manualPath);
    ManualEditor manual(overlay, graph);
    const auto size = window.GetFramebufferSize();
    auto camera = renderer.MakeNavigation();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    camera.Update(viewport);
    camera.Restore({{-22.95107850367137, 2.9564152232255103, -8.675848780391}, -1.0471975511965976, 0.86, 6.5, false});
    camera.Update(viewport);
    const auto pose = camera.Pose();
    SemanticBrowser browser;
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "Weight edit smoke window became visible");
        renderer.Draw(camera, browser, size, &manual);
    };
    const auto send = [&](const pixie::Input& input, std::u32string_view text = {}) {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 0.0, &manual, text);
        draw();
    };
    const auto click = [&](Action action) {
        browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        draw();
        auto point = renderer.ControlPoint(action);
        while (!point && browser.Scroll() < renderer.ScrollLimit()) {
            browser.ScrollBy(5, renderer.ScrollLimit());
            draw();
            point = renderer.ControlPoint(action);
        }
        if (!point || renderer.Target(*point) != action)
            throw std::runtime_error("Missing or obscured weight edit control " + std::to_string(static_cast<int>(action.kind)));
        pixie::Input input;
        input.SyncCursor(*point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        send(input);
    };
    const auto tab = [&](SidebarTab value) { click({ActionKind::SidebarTab, static_cast<std::size_t>(value)}); };
    const auto type = [&](std::u32string_view text) {
        pixie::Input clear;
        clear.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        clear.SetKey(static_cast<int>(pixie::Key::A), true);
        send(clear);
        pixie::Input enter;
        enter.SetKey(static_cast<int>(pixie::Key::Enter), true);
        send(enter, text);
    };
    const auto search = [&](std::u32string_view text) {
        pixie::Input input;
        input.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        input.SetKey(static_cast<int>(pixie::Key::F), true);
        send(input);
        check(connections.Field() == ConnectionField::Search, "Ctrl+F did not focus contextual connection search");
        type(text);
    };
    const auto choose = [&](std::string_view id) {
        const auto& rows = connections.Page().at("rows");
        const auto found = std::ranges::find_if(rows, [&](const Json& row) { return row.at("destination").get_ref<const std::string&>() == id; });
        check(found != rows.end(), "The expected target was missing from connection search");
        click({ActionKind::ConnectionsCandidate, static_cast<std::size_t>(found - rows.begin())});
    };
    const auto capture = [&](std::string name) {
        browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        draw();
        CaptureFrame(output / (name + ".ppm"), size);
    };
    const auto drag = [&](double fraction, double expected) {
        const auto destination = renderer.ConnectionWeightPoint(fraction);
        const auto start = renderer.ConnectionWeightPoint((connections.ProposedWeight().value_or(0) + 1) / 2);
        check(start && destination, "Weight slider was absent");
        pixie::Input input;
        const auto left = static_cast<int>(pixie::MouseButton::Left);
        input.SyncCursor(*start);
        input.SetMouseButton(left, true);
        send(input);
        check(renderer.DraggingConnectionWeight(), "The slider did not capture the press");
        input.EndUpdate();
        input.SetCursor(*destination);
        send(input);
        check(connections.ProposedWeight() == expected, "Pointer movement did not synchronize the numeric weight");
        input.EndUpdate();
        input.SetMouseButton(left, false);
        send(input);
        check(!renderer.DraggingConnectionWeight() && camera.Pose() == pose, "The slider release moved the camera");
    };
    const auto checkPreview = [&](std::string_view id) {
        click({ActionKind::ConnectionsPreview});
        check(connections.CanSave() && renderer.HasHighlightedPath(), "Native preview was unavailable");
        const auto expectedOperation = id == "previewCreate" ? "preview" : "preview-update";
        const auto& result = connections.Result();
        const auto& expected = step(id).at("expected");
        check(result.at("operation") == expectedOperation && !result.contains("serialized"), "Preview returned a saved document");
        const auto& preview = result.at("preview");
        check(preview.at("before").at("score") == expected.at("beforeScore") &&
              preview.at("after").at("score") == expected.at("afterScore") &&
              preview.at("before").at("contributionCount") == expected.at("beforeContributionCount") &&
              preview.at("after").at("contributionCount") == expected.at("afterContributionCount"),
              "Native preview did not match the fixture");
        report["previews"][std::string(id)] = result;
    };
    const auto saveControlBytes = [&](std::string_view control, std::string_view side) {
        const auto directory = output / "controls" / control;
        std::filesystem::create_directories(directory);
        std::filesystem::copy_file(preferences, directory / (std::string(side) + ".json"));
    };
    const auto rankStage = [&](std::string_view id) {
        const auto path = output / "reopened" / id;
        std::filesystem::create_directories(path);
        const auto copy = path / "preferences.json";
        std::filesystem::copy_file(preferences, copy);
        auto reopened = Connections(catalog, graph, fixturePath, rulesPath, copy);
        const auto bytes = ReadEngineInput(copy);
        const auto saved = Json::parse(bytes);
        check(!reopened.ReadOnly() && saved == reopened.Preferences() && saved == connections.Preferences() &&
              bytes == ReadEngineInput(preferences), "Reopening changed the saved preference bytes");
        const auto applied = catalog.Scene(CGE_SCENE_CONNECTIONS, draft,
            Json{{"operation", "apply"}, {"preferences", reopened.Preferences()}}.dump());
        auto request = fixture.at("rankRequest");
        request.update(applied.at("weightedOptions"));
        const auto ranking = catalog.Scene(CGE_SCENE_WEIGHTED_RANK, draft, request.dump());
        const auto& expected = step(id).at("expected");
        const auto& candidates = ranking.at("candidates");
        const auto landscape = std::ranges::find_if(candidates, [](const Json& row) { return row.at("id") == "landscape"; });
        check(landscape != candidates.end(), "The native rank omitted landscape");
        const auto& breakdown = landscape->at("breakdown");
        const auto& edges = saved.at("edges");
        if (expected.at("savedWeight").is_null()) check(edges.empty(), "Reset kept a reviewed weight");
        else check(edges.size() == 1 && edges.front().at("weight") == expected.at("savedWeight"), "Saved weight differs from fixture");
        check(applied.at("status") == "ok" && ranking.at("preferenceRevision") == saved.at("revision") &&
              breakdown.at("score") == expected.at("landscapeScore") &&
              breakdown.at("contributionCount") == expected.at("landscapeContributionCount"), "Reopened native rank differs from fixture");
        WriteJson(path / "rank.json", ranking);
        WriteJson(path / "apply.json", applied);
        report["reopened"][std::string(id)] = {{"revision", saved.at("revision")}, {"weight", expected.at("savedWeight")},
            {"sha256", FileSha256(copy)}, {"rankSha256", FileSha256(path / "rank.json")}};
    };

    browser.Apply(map, graph, {ActionKind::Select, source}, &camera);
    tab(SidebarTab::Calibrate);
    check(connections.Source() == source && connections.Relations(), "Calibrate did not open existing connections");
    const auto opening = connections.Page().at("rows");
    const auto defaults = std::ranges::count_if(opening, [](const Json& row) { return row.at("type") == "prefab-default"; });
    check(defaults == 4, "The selfie did not retain its four catalog defaults");
    capture("01-existing-connections");
    const auto imported = std::ranges::find_if(opening, [](const Json& row) { return row.at("type") == "prefab-default"; });
    click({ActionKind::ConnectionsCandidate, static_cast<std::size_t>(imported - opening.begin())});
    check(!connections.CanStartWeightEdit() && !connections.CanRemove() && connections.Link()->at("weight").is_null(),
          "A catalog relation became editable");
    capture("02-read-only-catalog");
    click({ActionKind::ConnectionsCancel});
    click({ActionKind::ConnectionsView});
    check(connections.Groups() && !connections.CategoriesVisible(), "Add connection expanded all categories");
    capture("03-add-connection");
    search(U"landscape");
    choose(target);
    click({ActionKind::ConnectionsEditWeight});
    check(!std::filesystem::exists(preferences), "The weight test needs an empty preference store");
    for (const auto invalid : {U"nan", U"-1.01", U"+1.01", U"+-0.2", U"0.5x"}) {
        click({ActionKind::ConnectionsWeight});
        type(invalid);
        click({ActionKind::ConnectionsPreview});
        check(!connections.ProposedWeight() && !connections.CanSave() && !std::filesystem::exists(preferences),
              "An invalid value reached a saveable preview");
    }
    drag(0.0, -1.0);
    drag(1.0, 1.0);
    drag(0.5, 0.0);
    click({ActionKind::ConnectionsWeight});
    type(U"-0.25");
    check(connections.ProposedWeight() == -0.25, "Typed weight did not synchronize the slider");
    checkPreview("previewCreate");
    capture("04-create-preview");
    check(!std::filesystem::exists(preferences), "Creation preview wrote preferences");
    click({ActionKind::ConnectionsSave});
    rankStage("create");

    click({ActionKind::ConnectionsView});
    search(U"landscape");
    choose(target);
    click({ActionKind::ConnectionsEditWeight});
    drag(0.75, 0.5);
    checkPreview("previewUpdate");
    capture("05-edit-preview");
    const auto createdBytes = ReadEngineInput(preferences);
    const auto cancelBefore = FileSha256(preferences);
    saveControlBytes("cancel", "before");
    const auto preview = connections.Result();
    tab(SidebarTab::Inspect);
    tab(SidebarTab::Explore);
    tab(SidebarTab::Calibrate);
    check(connections.Result() == preview && browser.View().node == source && camera.Pose() == pose,
          "Changing sidebar tabs discarded the preview, camera or selection");
    for (const auto key : {pixie::Key::F1, pixie::Key::F2}) {
        const bool old = key == pixie::Key::F1 ? renderer.VolumeOutlinesVisible() : renderer.OverviewEdgesVisible();
        for (int i = 0; i < 2; ++i) {
            pixie::Input input;
            input.SetKey(static_cast<int>(key), true);
            send(input);
            const bool state = key == pixie::Key::F1 ? renderer.VolumeOutlinesVisible() : renderer.OverviewEdgesVisible();
            check(state == (i == 0 ? !old : old), "Calibration intercepted an F1/F2 toggle");
        }
    }
    check(connections.Result() == preview && camera.Pose() == pose && browser.View().node == source,
          "F1 or F2 changed the review or camera");
    click({ActionKind::ConnectionsCancel});
    check(ReadEngineInput(preferences) == createdBytes, "Cancel changed the saved bytes");
    saveControlBytes("cancel", "after");
    report["storeChecks"]["cancel"] = {{"beforeSha256", cancelBefore}, {"afterSha256", FileSha256(preferences)}};

    choose(target);
    click({ActionKind::ConnectionsEditWeight});
    const auto invalidBefore = FileSha256(preferences);
    saveControlBytes("invalid", "before");
    click({ActionKind::ConnectionsWeight});
    type(U"+1.01");
    click({ActionKind::ConnectionsPreview});
    check(!connections.ProposedWeight() && !connections.CanSave() && ReadEngineInput(preferences) == createdBytes,
          "An invalid update changed the saved document");
    saveControlBytes("invalid", "after");
    report["storeChecks"]["invalid"] = {{"beforeSha256", invalidBefore}, {"afterSha256", FileSha256(preferences)}};
    drag(0.75, 0.5);
    checkPreview("previewUpdate");

    auto writer = Connections(catalog, graph, fixturePath, rulesPath, preferences);
    writer.Apply({ActionKind::ConnectionsOpen}, source);
    const auto& otherRows = writer.Page().at("rows");
    const auto other = std::ranges::find_if(otherRows, [&](const Json& row) {
        return row.at("destination") == target && row.at("origin") == "override";
    });
    check(other != otherRows.end(), "Independent reader did not reopen the created preference");
    writer.Apply({ActionKind::ConnectionsCandidate, static_cast<std::size_t>(other - otherRows.begin())}, source);
    writer.Apply({ActionKind::ConnectionsEditWeight}, source);
    writer.Apply({ActionKind::ConnectionsPreview}, source);
    check(writer.CanSave(), "Concurrent writer did not preview the existing weight");
    writer.Apply({ActionKind::ConnectionsSave}, source);
    const auto concurrent = ReadEngineInput(preferences);
    const auto concurrentBefore = FileSha256(preferences);
    saveControlBytes("stale", "before");
    check(concurrent != createdBytes, "Concurrent writer did not advance the revision");
    click({ActionKind::ConnectionsSave});
    check(connections.ReloadRequired() && !connections.CanSave() && ReadEngineInput(preferences) == concurrent,
          "A stale editor overwrote the concurrent revision");
    saveControlBytes("stale", "after");
    const auto conflict = output / "reopened" / "concurrent";
    std::filesystem::create_directories(conflict);
    std::filesystem::copy_file(preferences, conflict / "preferences.json");
    report["storeChecks"]["concurrent"] = {{"staleSha256", cancelBefore},
        {"winnerBeforeSha256", concurrentBefore}, {"afterStaleAttemptSha256", FileSha256(preferences)},
        {"winnerRevision", Json::parse(concurrent).at("revision")}};
    capture("06-stale-revision");
    click({ActionKind::ConnectionsReload});
    check(!connections.ReloadRequired() && connections.Preferences() == Json::parse(concurrent),
          "Reload did not pick up the winning revision");
    choose(target);
    click({ActionKind::ConnectionsEditWeight});
    drag(0.75, 0.5);
    checkPreview("previewUpdate");
    click({ActionKind::ConnectionsSave});
    rankStage("update");

    const auto updated = connections.Preferences();
    auto lockedDraft = fixture.at("draft");
    lockedDraft["scene"]["locks"] = Json::array({"attributes.format"});
    auto request = step("update").at("request");
    request["preferences"] = updated;
    request["expectedRevision"] = updated.at("revision");
    const auto locked = catalog.Scene(CGE_SCENE_CONNECTIONS, lockedDraft.dump(), request.dump());
    check(locked.at("status") == "blocked" && !locked.contains("serialized") &&
          std::ranges::any_of(locked.at("reasons"), [](const Json& row) { return row.at("code") == "locked-choice"; }),
          "A locked update did not preserve the native reason");
    report["lockedUpdate"] = locked;
    choose(target);
    click({ActionKind::ConnectionsEditWeight});
    drag(0.5, 0.0);
    checkPreview("zero");
    click({ActionKind::ConnectionsSave});
    rankStage("zero");
    choose(target);
    capture("07-reviewed-zero");
    click({ActionKind::ConnectionsRemove});
    click({ActionKind::ConnectionsConfirmRemove});
    rankStage("reset");

    click({ActionKind::ConnectionsView});
    search(U"landscape");
    choose(target);
    check(connections.Link()->at("weight").is_null() && connections.CanStartWeightEdit(),
          "Reset did not restore unreviewed eligibility");
    capture("08-unreviewed-after-reset");
    click({ActionKind::ConnectionsCancel});
    search(U"exp2-seated-editorial");
    choose("catalog#/k:vars/k:camera/k:options/id:exp2-seated-editorial");
    check(connections.Link()->at("eligibility") == "blocked" && !connections.CanStartWeightEdit(),
          "The contextual conflict became editable");
    capture("09-blocked-candidate");
    report["blockedCandidate"] = *connections.Link();
    check(FileSha256(manualPath) == manualHash && FileSha256(graphPath) == graphHash &&
          FileSha256(rulesPath) == rulesHash && FileSha256(manifest) == manifestHash &&
          browser.View().node == source && camera.Pose() == pose && glGetError() == GL_NO_ERROR,
          "Editing altered the camera, selection, catalog, manual links, or OpenGL state");
    report["checks"] = {{"invalidInput", true}, {"draggedExtremesAndZero", true}, {"cancelPreservedBytes", true},
        {"staleWritePreservedWinningRevision", true}, {"manualAndCatalogPreserved", true},
        {"cameraAndSelectionStable", true}, {"tabsAndF1F2", true}, {"readOnlyDefaults", defaults}};
    report["graphics"] = GraphicsIdentity();
    report["windowVisible"] = false;
    report["status"] = "passed";
    WriteJson(output / "weight-edit.json", report);
}
#endif

void ValidateSidebar(const Graph& graph, const SemanticMap& map, pixie::Window& window, Renderer& renderer,
                     Connections* connections, const std::filesystem::path& output, Json report) {
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    const auto size = window.GetFramebufferSize();
    auto camera = renderer.MakeNavigation();
    camera.Update({size.width - PanelWidth(size.width), size.height});
    SemanticBrowser browser;
    auto links = LinkOverlay::Open(output / "isolated-manual.json", report.at("datasetSha256").get<std::string>(), graph);
    ManualEditor editor(links, graph);
    const auto draw = [&] {
        check(!IsWindowVisible(NativeWindow(window)), "The sidebar smoke window became visible");
        renderer.Draw(camera, browser, size, &editor);
    };
    const auto input = [&](const pixie::Input& events, std::u32string_view text = {}) {
        ApplyInput(graph, map, renderer, camera, browser, events, size, 0.0, &editor, text);
        draw();
    };
    const auto save = [&](std::string_view name) {
        CaptureFrame(output / (std::string(name) + ".ppm"), size);
    };
    const auto click = [&](Action action) {
        draw();
        auto point = renderer.ControlPoint(action);
        if (!point) browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
        while (!point) {
            draw();
            point = renderer.ControlPoint(action);
            if (point) break;
            const auto before = browser.Scroll();
            browser.ScrollBy(5, renderer.ScrollLimit());
            if (before == browser.Scroll())
                throw std::runtime_error("Missing sidebar action " + std::to_string(static_cast<int>(action.kind)));
        }
        check(renderer.Target(*point) == action, "The sidebar action is covered");
        pixie::Input events;
        events.SyncCursor(*point);
        events.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        input(events);
    };
    const auto tab = [&](SidebarTab value) { click({ActionKind::SidebarTab, static_cast<std::size_t>(value)}); };
    const auto ctrlFind = [&] {
        pixie::Input events;
        events.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        events.SetKey(static_cast<int>(pixie::Key::F), true);
        input(events);
    };
    const auto submit = [&](std::u32string_view text) {
        pixie::Input clear;
        clear.SetKey(static_cast<int>(pixie::Key::LeftControl), true);
        clear.SetKey(static_cast<int>(pixie::Key::A), true);
        input(clear);
        pixie::Input enter;
        enter.SetKey(static_cast<int>(pixie::Key::Enter), true);
        input(enter, text);
    };
    const auto right = [&](bool drag) {
        pixie::Input events;
        constexpr auto button = static_cast<int>(pixie::MouseButton::Right);
        const pxPoint point{static_cast<double>(size.width - 28), 310};
        events.SyncCursor(point);
        events.SetMouseButton(button, true);
        if (drag) events.SetCursor({point.x, point.y + 20});
        events.SetMouseButton(button, false);
        input(events);
    };
    const auto prefabs = graph.ids.at("prefabs#");
    const auto hallway = graph.ids.at("catalog#/k:vars/k:background/k:options/id:hallway");
    draw();
    click({ActionKind::KeywordSearch});
    submit(U"PREFABS#");
    check(!browser.KeywordMatches().empty() && browser.KeywordMatches().front() == prefabs,
          "Exact catalog ID did not rank first");
    click({ActionKind::KeywordResult, prefabs});
    const auto pose = camera.Pose();
    const auto selected = browser.View();
    tab(SidebarTab::Explore);
    check(browser.View() == selected && camera.Pose() == pose && browser.KeywordText() == "PREFABS#",
          "Explore changed selection, camera or the catalog keyword");
    save("01-explore-prefabs");
    right(true);
    check(browser.Tab() == SidebarTab::Explore, "A sidebar drag triggered Back");
    right(false);
    check(browser.Tab() == SidebarTab::Inspect && browser.View() == selected && camera.Pose() == pose,
          "Right-click Back failed to restore the previous tab");
    click({ActionKind::KeywordSearch});
    submit(U"corredor escola");
    const std::vector<Vertex> byClick(browser.KeywordMatches().begin(), browser.KeywordMatches().end());
    click({ActionKind::Back});
    ctrlFind();
    check(browser.KeywordEditing() && browser.KeywordText() == "corredor escola",
          "Ctrl+F did not reopen the catalog field with its keyword");
    submit(U"CORREDOR ESCOLA");
    check(std::ranges::equal(byClick, browser.KeywordMatches()) &&
          std::ranges::find(browser.KeywordMatches(), hallway) != browser.KeywordMatches().end() &&
          camera.Pose() == pose, "The catalog field and shortcut disagreed on the Hallway query");
    save("02-catalog-search");
    click({ActionKind::KeywordResult, hallway});
    check(browser.Tab() == SidebarTab::Inspect && browser.View().node == hallway && camera.Pose() == pose,
          "A search result did not inspect the exact Hallway vertex");
    const Action parent{ActionKind::Select, graph.At(hallway).parent.value()};
    check(!browser.SourceDetailsVisible() && !renderer.ControlPoint(parent),
          "Source details should start collapsed");
    save("03-inspect-hallway");
    click({ActionKind::SourceDetails});
    check(browser.SourceDetailsVisible() && renderer.ControlPoint(parent) && browser.View().node == hallway &&
          camera.Pose() == pose, "Showing source details lost the structural endpoint or moved the camera");
    save("03-inspect-source-details");
    click({ActionKind::SourceDetails});
    check(!renderer.ControlPoint(parent), "Hiding source details retained the technical rows");
    check(!graph.At(hallway).relations.empty(), "The Hallway witness has no relations");
    const auto relation = graph.At(hallway).relations.front();
    click({ActionKind::Relation, relation});
    const auto inspectedRoute = renderer.InspectedAnchors();
    tab(SidebarTab::Explore);
    check(browser.View().relation == relation && renderer.HasHighlightedPath() &&
          renderer.InspectedAnchors() == inspectedRoute && camera.Pose() == pose, "Explore lost the inspected path");
    tab(SidebarTab::Inspect);
    click({ActionKind::DismissRelation});

    if (connections) {
        const auto selfie = graph.ids.at("prefabs#/k:prefabs/id:mirror-selfie-full");
        browser.Apply(map, graph, {ActionKind::Select, selfie}, &camera);
        tab(SidebarTab::Calibrate);
        check(connections->Source() == selfie, "Calibrate did not pin the selfie source");
        if constexpr (ConnectionWeightEditingAvailable) click({ActionKind::ConnectionsView});
        check(connections->Groups(), "Calibrate did not open the scoped destination search");
        save("04-calibrate-selfie");
        ctrlFind();
        check(connections->Field() == ConnectionField::Search, "Ctrl+F did not focus destination search");
        submit(U"landscape");
        const auto& rows = connections->Page().at("rows");
        const auto target = std::ranges::find_if(rows, [](const Json& row) {
            return row.at("destination") == "catalog#/k:vars/k:format/k:options/id:landscape";
        });
        check(target != rows.end() && connections->Source() == selfie &&
              browser.View().node == selfie && camera.Pose() == pose, "Destination search changed the canonical source");
        save("05-destination-search");
        click({ActionKind::ConnectionsCandidate, static_cast<std::size_t>(target - rows.begin())});
        if constexpr (ConnectionWeightEditingAvailable) click({ActionKind::ConnectionsEditWeight});
        click({ActionKind::ConnectionsWeight});
        submit(U"-0.25");
        click({ActionKind::ConnectionsPreview});
        const auto preview = connections->Result();
        check(connections->CanSave() && renderer.HasHighlightedPath(), "The existing preview was unavailable in Calibrate");
        click({ActionKind::Back});
        check(connections->Result() == preview && connections->HasPendingReview(), "Back discarded the pending preview");
        tab(SidebarTab::Explore);
        tab(SidebarTab::Calibrate);
        check(connections->Result() == preview && renderer.HasHighlightedPath() &&
              connections->Source() == selfie && camera.Pose() == pose, "Tabs discarded the preview or moved the camera");
        click({ActionKind::ConnectionsCancel});
        click({ActionKind::KeywordScope});
        ctrlFind();
        submit(U"hallway");
        click({ActionKind::KeywordResult, hallway});
        tab(SidebarTab::Calibrate);
        check(browser.View().node == hallway && connections->Source() == selfie &&
              !std::filesystem::exists(output / "isolated-preferences.json"),
              "Catalog search replaced the pinned source or persisted a disposable preview");
        report["calibrationSource"] = graph.At(selfie).id;
        report["previewRetainedAcrossTabsAndBack"] = true;
    }
    check(glGetError() == GL_NO_ERROR, "OpenGL sidebar smoke failed");
    report["status"] = "passed";
    report["windowVisible"] = false;
    report["cameraStable"] = camera.Pose() == pose;
    report["hallway"] = graph.At(hallway).id;
    report["sameSearchThroughClickAndShortcut"] = true;
    report["sourceDetailsCollapsedByDefaultAndReversible"] = true;
    report["rightClickBackAndDragSeparated"] = true;
    report["graphics"] = GraphicsIdentity();
    WriteJson(output / "sidebar.json", report);
}

void ValidateNodeSelection(const Graph& graph, const SemanticMap& map, pixie::Window& window,
                           Renderer& renderer, const std::filesystem::path& output,
                           const std::filesystem::path& views, Json report) {
    const auto check = [](bool passed, const std::string& message) {
        if (!passed) throw std::runtime_error(message);
    };
    check(!IsWindowVisible(NativeWindow(window)), "The node selection smoke window became visible");
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    const auto specs = Json::parse(ReadEngineInput(views));
    check(specs.is_array() && !specs.empty(), "Node selection views must be a nonempty array");
    constexpr int samples = 24;
    const auto timeDraw = [&](const auto& draw) {
        for (int i = 0; i < 6; ++i) draw();
        glFinish();
        GLuint timer = 0;
        glCreateQueries(GL_TIME_ELAPSED, 1, &timer);
        std::vector<double> times;
        for (int i = 0; i < samples; ++i) {
            glBeginQuery(GL_TIME_ELAPSED, timer);
            draw();
            glEndQuery(GL_TIME_ELAPSED);
            GLuint64 elapsed = 0;
            glGetQueryObjectui64v(timer, GL_QUERY_RESULT, &elapsed);
            times.push_back(static_cast<double>(elapsed) / 1e6);
        }
        glDeleteQueries(1, &timer);
        return Percentiles(std::move(times));
    };
    const auto pixelCount = static_cast<std::size_t>(viewport.width) * viewport.height;
    bool checkedOverviewToggle = false;
    for (const auto& spec : specs) {
        const auto name = spec.at("name").get<std::string>();
        check(!name.empty() && std::ranges::all_of(name, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        }), "Invalid node selection view name");
        const auto selected = spec.contains("selected") ? graph.ids.at(spec.at("selected").get<std::string>()) : NoItem;
        auto navigation = renderer.MakeNavigation();
        navigation.Update(viewport);
        if (spec.contains("target") || spec.contains("targetVertex")) {
            pxVec3 target;
            if (spec.contains("targetVertex")) {
                target = renderer.Place(graph.ids.at(spec.at("targetVertex").get<std::string>())).position;
            } else {
                const auto point = spec.at("target").get<std::array<double, 3>>();
                target = {point[0], point[1], point[2]};
            }
            navigation.Restore({target, spec.at("yaw").get<double>(), spec.at("pitch").get<double>(),
                spec.at("distance").get<double>(), false});
            navigation.Update(viewport);
        }
        const auto pose = navigation.Pose();
        const auto camera = navigation.Camera().MakeView();
        SemanticBrowser browser;
        const auto draw = [&] { renderer.Draw(navigation, browser, size); };
        const auto markers = [&] {
            glViewport(0, 0, viewport.width, viewport.height);
            glDepthMask(GL_TRUE);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            renderer.DrawNodeMarkers(camera);
        };
        const auto read = [&] {
            std::vector<std::array<std::uint8_t, 4>> rgba(pixelCount);
            std::vector<float> depth(pixelCount);
            glReadPixels(0, 0, viewport.width, viewport.height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            glReadPixels(0, 0, viewport.width, viewport.height, GL_DEPTH_COMPONENT, GL_FLOAT, depth.data());
            return std::pair{std::move(rgba), std::move(depth)};
        };
        const auto press = [&](pixie::Key key) {
            pixie::Input input;
            input.SetKey(static_cast<int>(key), true);
            ApplyInput(graph, map, renderer, navigation, browser, input, size, 0.0);
            draw();
        };

        draw();
        auto& result = report["views"][name];
        result["camera"] = {{"target", {pose.target.x, pose.target.y, pose.target.z}},
            {"yaw", pose.yaw}, {"pitch", pose.pitch}, {"distance", pose.distance}, {"overview", pose.overview}};
        if (selected == NoItem) {
            CaptureFrame(output / (name + ".ppm"), size);
            continue;
        }
        std::optional<decltype(read())> hiddenOverview;
        if (!checkedOverviewToggle) {
            const auto visibleOverview = read();
            press(pixie::Key::F2);
            hiddenOverview = read();
            check(!renderer.OverviewEdgesVisible() && renderer.VolumeOutlinesVisible() &&
                  visibleOverview.first != hiddenOverview->first && visibleOverview.second == hiddenOverview->second,
                  "F2 did not hide overview edges while retaining the depth and volume outlines");
            CaptureFrame(output / (name + "-overview-edges-off.ppm"), size);
            press(pixie::Key::F1);
            check(!renderer.OverviewEdgesVisible() && !renderer.VolumeOutlinesVisible(), "F1 changed the saved F2 state");
            press(pixie::Key::F1);
        }
        const auto center = navigation.Camera().WorldToScreen(renderer.Place(selected).position);
        check(center.has_value(), "The selection witness is outside the camera: " + name);
        std::optional<pxPoint> hit;
        const auto centerRay = navigation.Camera().ScreenRay(center->pixel);
        const auto centerPick = centerRay ? renderer.PickVertex(*centerRay, browser.Hierarchy()) : std::nullopt;
        // The same camera can hide the center of a marker behind a nearer node.
        for (int reach : {0, 3, 6, 10, 15}) {
            for (int dy : {0, -reach, reach}) {
                for (int dx : {0, -reach, reach}) {
                    pxPoint point{center->pixel.x + dx, center->pixel.y + dy};
                    const auto ray = navigation.Camera().ScreenRay(point);
                    if (!hit && ray && !renderer.Target(point) &&
                        renderer.PickVertex(*ray, browser.Hierarchy()) == selected) hit = point;
                }
            }
            if (hit) break;
        }
        markers();
        const auto resting = read();
        if (spec.value("measure", false))
            result["gpuRestMs"] = {{"markerPassWithClear", timeDraw(markers)}, {"productFrame", timeDraw(draw)}};
        if (hit) {
            pixie::Input input;
            input.SyncCursor(*hit);
            input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
            ApplyInput(graph, map, renderer, navigation, browser, input, size, 0.0);
            check(browser.View().node == selected, "The viewport click did not select the canonical vertex: " + name);
        } else {
            check(spec.value("allowInspectorSelection", false), "The vertex has no stock picking witness: " + name);
            browser.Apply(map, graph, {ActionKind::Select, selected}, &navigation);
        }
        check(navigation.Pose() == pose, "Selection changed the camera: " + name);
        draw();
        CaptureFrame(output / (name + ".ppm"), size);
        const auto& node = graph.At(selected);
        check(renderer.IncidentRelationCount() == node.relations.size(), "Selection omitted a canonical relation: " + name);
        result["incidentRelations"] = renderer.IncidentRelationCount();
        result["incidentStrokes"] = renderer.IncidentStrokeCount();
        std::size_t anchored = 0;
        for (const auto& corridor : renderer.BundleCorridors(EdgeLayer::Incident)) anchored += corridor.count;
        result["anchoredRelations"] = anchored;
        if (hiddenOverview) {
            const auto selectedFrame = read();
            press(pixie::Key::F2);
            check(renderer.OverviewEdgesVisible() && read() == selectedFrame && navigation.Pose() == pose,
                  "F2 changed the selected graph instead of the overview state");
            press(pixie::Key::F2);
        }
        markers();
        const auto active = read();
        check(resting.second == active.second, "The selected marker changed scene depth: " + name);
        result["depthIdentical"] = true;
        result["id"] = graph.At(selected).id;
        result["selection"] = hit ? "viewport click" : "canonical selection action";
        result["center"] = {center->pixel.x, center->pixel.y};
        result["pickedAtCenter"] = centerPick ? Json(graph.At(*centerPick).id) : Json();
        result["terminal"] = graph.At(selected).children.empty();
        const auto& context = renderer.NodeContext();
        check(context.Current() == selected && context.RolesFor(selected) == NodeSelection::Selected,
              "The canonical selection context is incorrect: " + name);
        for (const auto child : graph.At(selected).children)
            check(context.RolesFor(child) & NodeSelection::Neighbor, "A direct child was dimmed: " + name);
        for (auto parent = graph.At(selected).parent; parent; parent = graph.At(*parent).parent)
            check(context.RolesFor(*parent) & NodeSelection::Ancestor, "An ancestor was dimmed: " + name);
        for (const auto index : graph.At(selected).relations) {
            const auto& edge = graph.edges.at(index);
            const auto other = edge.from == selected ? edge.to : edge.from;
            if (other != selected)
                check(context.RolesFor(other) & NodeSelection::Neighbor, "An incident vertex was dimmed: " + name);
        }
        result["protectedVertices"] = std::ranges::count_if(context.Roles(), [](auto role) { return role != 0; });
        std::size_t amberPixels = 0, dimmedPixels = 0;
        for (std::size_t i = 0; i < pixelCount; ++i) {
            if (active.second[i] >= 1.0f) continue;
            const auto& a = active.first[i];
            const auto& r = resting.first[i];
            if (a[0] > 178 && a[0] - a[1] > 30 && a[1] - a[2] > 45 && a[0] > r[0] + 22) ++amberPixels;
            if (r[0] + r[1] + r[2] > 100 &&
                std::abs(a[0] - 0.45 * r[0]) <= 1 && std::abs(a[1] - 0.45 * r[1]) <= 1 &&
                std::abs(a[2] - 0.45 * r[2]) <= 1) ++dimmedPixels;
        }
        check(amberPixels > 0 && dimmedPixels > 0, "The render lacks exposed gold or dimmed markers: " + name);
        result["amberWitnessPixels"] = amberPixels;
        result["pixelsAt45Percent"] = dimmedPixels;
        if (spec.value("measure", false))
            result["gpuSelectedMs"] = {{"markerPassWithClear", timeDraw(markers)}, {"productFrame", timeDraw(draw)}};
        if (!result.at("terminal").get<bool>()) {
            browser.Apply(map, graph, {ActionKind::ToggleBranch, selected}, &navigation);
            draw();
            check(browser.Hierarchy().Collapsed(selected) && browser.Hierarchy().Visible(selected) &&
                  renderer.NodeContext().Current() == selected, "The folded marker lost its selection: " + name);
            browser.Apply(map, graph, {ActionKind::ToggleBranch, selected}, &navigation);
            result["selectionSurvivesFold"] = true;
        }
        browser.Apply(map, graph, {ActionKind::Overview}, &navigation);
        draw();
        if (hiddenOverview) {
            check(read() == *hiddenOverview && !renderer.OverviewEdgesVisible() && !renderer.IncidentStrokeCount(),
                  "Deselecting the node did not reproduce the saved F2 overview");
            press(pixie::Key::F2);
            checkedOverviewToggle = true;
            result["f2OverviewRestored"] = true;
        }
        markers();
        check(resting == read() && renderer.NodeContext().Current() == NoItem, "Clear left a marker visual change: " + name);
        result["clearRestoresMarkersExactly"] = true;
    }
    check(glGetError() == GL_NO_ERROR, "Node selection smoke encountered an OpenGL error");
    report["status"] = "passed";
    report["windowVisible"] = false;
    report["graphics"] = GraphicsIdentity();
    report["framebuffer"] = {size.width, size.height};
    report["graphViewport"] = {viewport.width, viewport.height};
    report["graph"] = {{"vertices", graph.nodes.size()}, {"edges", graph.edges.size()}};
    WriteJson(output / "node-selection.json", report);
}

int Run(int argc, char** argv) {
    auto identity = RuntimeIdentity();
    identity["catgirlEngine"] = CatgirlEngineIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--identity") {
        std::cout << identity.dump(2) << '\n';
        return 0;
    }
    const auto mode = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
    const auto executable = ModulePath(nullptr);
    const auto sceneData = executable.parent_path() / "data" / "scene25";
    if (mode == "--weighted-replay") {
        if (argc != 4 && (argc != 6 || std::string_view(argv[4]) != "--catalog"))
            throw std::invalid_argument("Usage: --weighted-replay pilot.json output.json [--catalog directory]");
        if (!WeightedSelectionAvailable)
            throw std::runtime_error("The selected CatgirlEngine SDK does not expose weighted selection");
        const auto data = argc == 6 ? std::filesystem::path(argv[5]) : sceneData;
        if (std::filesystem::exists(argv[3])) throw std::invalid_argument("Choose a fresh replay output file");
        const auto cases = LoadWeightedPilot(argv[2]);
        const auto inputIdentity = WeightedInputIdentity(data, argv[2]);
        auto report = ReplayWeightedPilot(EngineCatalog::FromScene(data), cases);
        report["catgirlEngine"] = identity.at("catgirlEngine");
        report["executableSha256"] = FileSha256(executable);
        report["inputs"] = inputIdentity;
        WriteJson(argv[3], report);
        return 0;
    }
    const bool smoke = mode == "--smoke" && argc >= 3;
    const bool capture = mode == "--capture-semantic" && argc >= 3;
    const bool spatialCapture = mode == "--capture-spatial" && argc == 3;
    const bool overviewCapture = mode == "--capture-overview" && argc >= 3;
    const bool clusterSmoke = mode == "--cluster-smoke" && argc >= 3;
    const bool anchorSmoke = mode == "--anchor-smoke" && argc >= 3;
    const bool relationSmoke = mode == "--relation-smoke" && argc >= 3;
    const bool weightedSmoke = mode == "--weighted-smoke" && argc >= 3;
    const bool drawSmoke = mode == "--draw-smoke" && argc >= 3;
    const bool connectionsSmoke = mode == "--connections-smoke" && argc >= 3;
    const bool nodeSelectionSmoke = mode == "--node-selection-smoke" && argc >= 3;
    const bool sidebarSmoke = mode == "--sidebar-smoke" && argc >= 3;
    const bool weightEditSmoke = mode == "--connection-edit-smoke" && argc >= 3;
    const bool authored = mode == "--authored-evidence" && argc == 4;
    auto data = executable.parent_path() / "data";
    std::filesystem::path overlayPath, revisionPath, metricsOutput, qualificationOutput, sceneDraftPath, sceneSmokePath, clusterPath;
    std::filesystem::path weightedPilotPath, nodeViews;
    std::filesystem::path connectionsDraft, preferencesPath;
    std::optional<POINT> windowPosition;
    bool customCatalog = false;
    std::optional<std::string_view> captureFocus;
    bool captureVolumes = true;
    bool headless = false;
    bool referenceLayout = spatialCapture;
    const bool legacyEvidence = spatialCapture || authored;
    if (!legacyEvidence) {
        const bool evidence = smoke || capture || overviewCapture || clusterSmoke || anchorSmoke || relationSmoke ||
            weightedSmoke || drawSmoke || connectionsSmoke || nodeSelectionSmoke || sidebarSmoke || weightEditSmoke;
        for (int index = evidence ? 3 : 1; index < argc; index += 2) {
            if (index + 1 >= argc) throw std::invalid_argument("Each catalog option needs a value");
            const auto flag = std::string_view(argv[index]);
            const std::filesystem::path path(argv[index + 1]);
            if (flag == "--catalog") {
                data = path;
                customCatalog = true;
            }
            else if (nodeSelectionSmoke && flag == "--views") nodeViews = path;
            else if (flag == "--cluster-layout" && !nodeSelectionSmoke) clusterPath = path;
            else if ((weightedSmoke || !evidence) && flag == "--weighted-pilot") weightedPilotPath = path;
            else if ((connectionsSmoke || sidebarSmoke || weightEditSmoke || drawSmoke || !evidence) &&
                     flag == "--connections-draft") connectionsDraft = path;
            else if ((drawSmoke || !evidence) && flag == "--connection-preferences") preferencesPath = path;
            else if (!evidence && flag == "--window-position") {
                const std::string location(argv[index + 1]);
                const auto separator = location.find(',');
                if (separator == std::string::npos) throw std::invalid_argument("Choose a window position as X,Y");
                std::size_t xLength = 0, yLength = 0;
                const long x = std::stol(location.substr(0, separator), &xLength);
                const long y = std::stol(location.substr(separator + 1), &yLength);
                if (xLength != separator || yLength != location.size() - separator - 1)
                    throw std::invalid_argument("Choose a window position as X,Y");
                windowPosition = POINT{x, y};
            }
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
        if (nodeSelectionSmoke) {
            if (nodeViews.empty()) throw std::invalid_argument("Node selection smoke requires --views");
            if (!std::filesystem::create_directories(argv[2]))
                throw std::invalid_argument("Choose a fresh node selection smoke directory");
        }
        if (weightedSmoke && weightedPilotPath.empty())
            throw std::invalid_argument("Weighted smoke requires --weighted-pilot");
        if (drawSmoke) {
            const std::filesystem::path output(argv[2]);
            if (!std::filesystem::create_directories(output)) throw std::invalid_argument("Choose a fresh draw smoke directory");
            overlayPath = output / "isolated-links.json";
            revisionPath = output / "isolated-revisions.json";
        }
        if (connectionsSmoke) {
            if (connectionsDraft.empty()) throw std::invalid_argument("Connection smoke requires --connections-draft");
            if (!ConnectionsAvailable) throw std::runtime_error("Connection authoring requires a compatible SDK");
            if (!std::filesystem::create_directories(argv[2]))
                throw std::invalid_argument("Choose a fresh connection smoke directory");
            preferencesPath = std::filesystem::path(argv[2]) / "isolated-preferences.json";
        }
        if (weightEditSmoke) {
            if (!ConnectionWeightEditingAvailable) throw std::runtime_error("Weight edit smoke requires SDK 0.1.0.4 or newer");
            if (connectionsDraft.empty()) throw std::invalid_argument("Weight edit smoke requires --connections-draft with the fixture");
            if (!std::filesystem::create_directories(argv[2]))
                throw std::invalid_argument("Choose a fresh weight edit smoke directory");
            preferencesPath = std::filesystem::path(argv[2]) / "isolated-preferences.json";
        }
        if (sidebarSmoke) {
            if (!std::filesystem::create_directories(argv[2]))
                throw std::invalid_argument("Choose a fresh sidebar smoke directory");
            if (!connectionsDraft.empty()) preferencesPath = std::filesystem::path(argv[2]) / "isolated-preferences.json";
        }
        if (!connectionsDraft.empty()) {
            if (!ConnectionsAvailable) throw std::runtime_error("Connection authoring requires a compatible SDK");
            if (preferencesPath.empty()) throw std::invalid_argument("Specify --connection-preferences for connection review");
            if (!weightedPilotPath.empty() || !sceneDraftPath.empty() || !sceneSmokePath.empty() ||
                !qualificationOutput.empty() || !metricsOutput.empty())
                throw std::invalid_argument("Connection review uses its own scene draft");
            if (!customCatalog) data = sceneData;
        } else if (!preferencesPath.empty()) throw std::invalid_argument("Connection preferences require --connections-draft");
        else if (!weightedPilotPath.empty()) {
            if (!WeightedSelectionAvailable)
                throw std::runtime_error("The selected CatgirlEngine SDK does not expose weighted selection");
            if (!sceneDraftPath.empty() || !sceneSmokePath.empty() || !qualificationOutput.empty() || !metricsOutput.empty())
                throw std::invalid_argument("Weighted pilot uses its own scene draft and request");
            if (!customCatalog) data = sceneData;
        } else if (!sceneDraftPath.empty()) {
            if (!overlayPath.empty() || !revisionPath.empty() || !qualificationOutput.empty() || !metricsOutput.empty())
                throw std::invalid_argument("The experimental scene uses an isolated runtime directory");
            data = sceneData;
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
    const auto stagedMap = data / "mapa_macros_grafo.json";
    const auto overlay = std::filesystem::exists(newMap) ? newMap :
        (!weightedPilotPath.empty() || !connectionsDraft.empty()) && !std::filesystem::exists(stagedMap) ?
        data / "explorer" / "mapa_macros_grafo.json" : stagedMap;
    const bool qualify = !qualificationOutput.empty();
    if (!headless) ConfigureLocalOpenGl(executable.parent_path());
    const auto start = Clock::now();
    const auto beforeLoad = !qualify && metricsOutput.empty() ? Json{} : Memory();
    const auto catalogStart = Clock::now();
    const auto catalog = sceneDraftPath.empty() && weightedPilotPath.empty() && connectionsDraft.empty() ?
        EngineCatalog::FromGraph(dataset) : EngineCatalog::FromScene(data);
    const auto catalogMs = Milliseconds(catalogStart);
    GraphLoadTimings graphTimings;
    const auto graph = Graph::FromCatalog(catalog, qualify ? &graphTimings : nullptr);
    graphTimings.parseMs += catalogMs;
    const auto graphMs = Milliseconds(start);
    const auto afterLoad = qualify ? Memory() : Json{};
    const auto beforeHash = Clock::now();
    const auto datasetHash = FileSha256(dataset);
    std::optional<Connections> connections;
    if (!connectionsDraft.empty()) {
        const auto storeName = std::filesystem::weakly_canonical(std::filesystem::absolute(preferencesPath)).wstring();
        for (const auto& input : {overlayPath, revisionPath, clusterPath, connectionsDraft, data / "manifest.json",
                                  dataset, data / "scene25.json", overlay}) {
            if (input.empty()) continue;
            const auto inputName = std::filesystem::weakly_canonical(std::filesystem::absolute(input)).wstring();
            if (CompareStringOrdinal(inputName.c_str(), -1, storeName.c_str(), -1, TRUE) == CSTR_EQUAL ||
                (std::filesystem::exists(input) && std::filesystem::exists(preferencesPath) &&
                 std::filesystem::equivalent(input, preferencesPath)))
                throw std::invalid_argument("Use a separate file for connection preferences");
        }
        identity["inputs"] = WeightedInputIdentity(data, connectionsDraft);
        connections.emplace(catalog, graph, connectionsDraft, data / "scene25.json", preferencesPath);
    }
    std::optional<WeightedInspection> weighted;
    if (!weightedPilotPath.empty()) {
        auto cases = LoadWeightedPilot(weightedPilotPath);
        identity["inputs"] = WeightedInputIdentity(data, weightedPilotPath);
        weighted.emplace(catalog, graph, std::move(cases));
    }
    std::optional<Json> sceneProjection;
    std::optional<DrawSimulation> drawSimulation;
    if (WeightedSelectionAvailable && connections)
        drawSimulation.emplace(catalog, graph, connections->Draft(), connections->FieldScopes(), &*connections);
    if (!sceneDraftPath.empty()) {
        const auto manifest = Json::parse(ReadEngineInput(data / "manifest.json"));
        const auto source = data / "scene25.json";
        if (manifest.at("graphSha256") != datasetHash || manifest.at("files").at("scene25.json") != FileSha256(source))
            throw std::runtime_error("Experimental scene catalog checksum mismatch");
        if (std::filesystem::file_size(sceneDraftPath) > 16 * 1024 * 1024)
            throw std::invalid_argument("Scene input is over 16 MiB");
        auto sceneDraft = ReadEngineInput(sceneDraftPath);
        sceneProjection = catalog.Scene(CGE_SCENE_EVALUATE, sceneDraft);
        if (WeightedSelectionAvailable)
            drawSimulation.emplace(catalog, graph, std::move(sceneDraft),
                Json::parse(ReadEngineInput(source)).at("fieldScopes"));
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
    auto windowSize = nodeSelectionSmoke || sidebarSmoke || weightEditSmoke || drawSmoke ?
        pixie::FramebufferSize{Width, Height} : InitialWindowSize();
    if (spatialCapture) {
        // Match the aspect of the historical graph viewport in the current window.
        constexpr double referenceAspect = 1042.0 / 785.0;
        windowSize.height = std::clamp(static_cast<int>(
            (windowSize.width - PanelWidth(windowSize.width)) / referenceAspect), 320, windowSize.height);
    }
    const bool visible = !smoke && !overviewCapture && !clusterSmoke && !anchorSmoke && !relationSmoke &&
        !weightedSmoke && !drawSmoke && !connectionsSmoke && !nodeSelectionSmoke && !sidebarSmoke && !weightEditSmoke && sceneSmokePath.empty();
    if (!window.Create(windowSize.width, windowSize.height,
                       sceneProjection ? "Catgirls Calibrator / Experimental 2.5" : std::string(Title),
                       visible && !windowPosition)) {
        throw std::runtime_error("Cannot open a Pixie OpenGL 4.5 window");
    }
    if (visible && windowPosition) {
        const auto native = NativeWindow(window);
        if (!SetWindowPos(native, nullptr, windowPosition->x, windowPosition->y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
            throw std::runtime_error("Cannot position the Explorer window");
        ShowWindow(native, SW_SHOWNOACTIVATE);
    }
    window.MakeCurrent();
    if (!pixie::LoadGl()) throw std::runtime_error("Cannot initialize Pixie OpenGL");
    window.SetVsync(!smoke && !nodeSelectionSmoke && !qualify && metricsOutput.empty());
    const auto beforeRenderer = Clock::now();
    ScaleRenderTrace trace;
    const auto initialFrame = window.GetFramebufferSize();
    const pixie::FramebufferSize initialViewport{initialFrame.width - PanelWidth(initialFrame.width), initialFrame.height};
    Renderer renderer(graph, map, initialViewport, qualify ? &trace : nullptr, referenceLayout, clusterPath);
    if (sceneProjection) renderer.SetSceneProjection(*sceneProjection);
    if (weighted) renderer.SetWeightedInspection(*weighted);
    if (connections) renderer.SetConnections(*connections);
    if (drawSimulation) renderer.SetDrawSimulation(*drawSimulation);
    if (drawSmoke) {
        identity["datasetSha256"] = datasetHash;
        ValidateDraw(graph, map, window, renderer, catalog, connections ? &*connections : nullptr, preferencesPath,
                     argv[2], std::move(identity));
        return 0;
    }
#if defined(EXPLORER_CONNECTION_WEIGHT_EDIT)
    if (weightEditSmoke) {
        identity["datasetSha256"] = datasetHash;
        identity["executableSha256"] = FileSha256(executable);
        ValidateConnectionEditing(graph, map, window, renderer, *connections, catalog, connectionsDraft,
            data / "scene25.json", preferencesPath, argv[2], std::move(identity));
        return 0;
    }
#endif
    if (sidebarSmoke) {
        identity["datasetSha256"] = datasetHash;
        identity["executableSha256"] = FileSha256(executable);
        ValidateSidebar(graph, map, window, renderer, connections ? &*connections : nullptr, argv[2], std::move(identity));
        return 0;
    }
    if (nodeSelectionSmoke) {
        identity["datasetSha256"] = datasetHash;
        identity["executableSha256"] = FileSha256(executable);
        ValidateNodeSelection(graph, map, window, renderer, argv[2], nodeViews, std::move(identity));
        return 0;
    }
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
    if (relationSmoke) {
        identity["datasetSha256"] = datasetHash;
        identity["executableSha256"] = FileSha256(executable);
        ValidateRelationInspection(graph, map, window, renderer, argv[2], std::move(identity));
        return 0;
    }
    if (weightedSmoke) {
        identity["executableSha256"] = FileSha256(executable);
        ValidateWeightedPilot(graph, map, window, renderer, *weighted, argv[2], std::move(identity));
        return 0;
    }
    if (connectionsSmoke) {
        identity["executableSha256"] = FileSha256(executable);
        ValidateConnections(graph, map, window, renderer, *connections, catalog, connectionsDraft, data / "scene25.json",
                            preferencesPath, argv[2], std::move(identity));
        return 0;
    }
    if (!sceneSmokePath.empty()) {
        auto navigation = renderer.MakeNavigation();
        SemanticBrowser browser;
        const auto size = window.GetFramebufferSize();
        navigation.Update({size.width - PanelWidth(size.width), size.height});
        const auto pose = navigation.Pose();
        browser.SwitchTab(SidebarTab::Inspect, false);
        browser.ShowScene(true);
        renderer.Draw(navigation, browser, size);
        if (!renderer.ControlPoint({ActionKind::SidebarTab, static_cast<std::size_t>(SidebarTab::Inspect)}))
            throw std::runtime_error("Missing scene inspector tab");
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
    if (sceneProjection || weighted) {
        browser.SwitchTab(weighted ? SidebarTab::Calibrate : SidebarTab::Inspect, false);
        browser.ShowScene(true);
    }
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
        std::cerr << "Catgirls Calibrator: " << error.what() << '\n';
        return 1;
    }
}
