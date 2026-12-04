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
    Navigation camera;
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
    const auto apply = [&] {
        ApplyInput(graph, map, renderer, camera, browser, input, size, 1.0 / 60.0, activeEditor, {}, activeConstraints, activeSearch);
    };
    const auto mouse = [&](pxPoint point) {
        input.SyncCursor(point);
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
        apply();
        input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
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

    save("01_overview", "Open the spatial overview");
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

    click({ActionKind::Raw});
    select(graph.At(graph.root).children.front());
    if (browser.View().node != graph.At(graph.root).children.front()) throw std::runtime_error("Original source tree did not remain navigable");
    press(pixie::Key::Home);
    press(pixie::Key::W);
    if (glm::distance(start, camera.Camera().Position()) <= 0.1) throw std::runtime_error("W tap did not zoom");
    press(pixie::Key::S);
    still();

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
    const auto foldPose = camera.Pose();
    click({ActionKind::ToggleBranch, hood});
    if (hierarchy.Visible(hoodOptions) || hierarchy.HiddenDescendants(hood) < 2 || camera.Pose() != foldPose) {
        throw std::runtime_error("Folding Hood did not only change its local visibility");
    }
    click({ActionKind::Relation, outfitEdge});
    if (browser.View().relation != outfitEdge) throw std::runtime_error("Folded source relation could not be inspected");
    click({ActionKind::Back});
    click({ActionKind::ToggleBranch, hood});
    pick(hoodOptions);
    click({ActionKind::Focus});
    click({ActionKind::ToggleBranch, hoodOptions});
    if (hierarchy.Visible(hoodOption) || hierarchy.Representative(hoodText) != hoodOptions) {
        throw std::runtime_error("Folding a nested branch did not hide its descendants");
    }
    if (scenePoint(hoodOption)) throw std::runtime_error("A folded marker was still pickable");
    click({ActionKind::ToggleBranch, hoodOptions});
    pick(hoodOption);
    click({ActionKind::Focus});
    for (int step = 0; step < 18 && !scenePoint(hoodText); ++step) press(pixie::Key::S);
    pick(hoodText);
    (void)relation(hoodText, species);
    const auto beforeFollow = camera.Pose();
    const auto sourceView = browser.View();
    click({ActionKind::FollowScene, species});
    if (browser.View().node != species || !hierarchy.Visible(species) ||
        hierarchy.Collapsed(catalogRoot) || hierarchy.Collapsed(catalogVars) || camera.Pose() == beforeFollow) {
        throw std::runtime_error("Scene follow did not reveal and focus the cross-source endpoint");
    }
    click({ActionKind::Back});
    if (browser.View() != sourceView || camera.Pose() != beforeFollow || hierarchy.Visible(species) ||
        !hierarchy.Collapsed(catalogRoot) || !hierarchy.Collapsed(catalogVars) ||
        renderer.Place(prefab).position != prefabPosition || !hierarchy.Visible(prefab)) {
        throw std::runtime_error("Back failed to restore the view or changed an unrelated region");
    }
    save("06_spatial_branch_return", "Return to the Outfit relation and restore the folded Catalog and previous camera");
    identity["spatialTraversal"] = {{"pickedDescendants", {graph.At(hoodOptions).id, graph.At(hoodOption).id, graph.At(hoodText).id}},
                                    {"source", graph.At(hoodText).id}, {"destination", graph.At(species).id},
                                    {"restoredSelectionCameraAndFolds", true}, {"unrelatedRegionPreserved", true}};
    if (const auto added = graph.ids.find("prefabs#/k:prefabs/id:ed-lapel"); added != graph.ids.end()) {
        press(pixie::Key::Home);
        expose(prefabs);
        select(added->second);
        click({ActionKind::Focus});
        click({ActionKind::Overview});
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
                                "inspect-relation", "follow-destination", "back", "stationary-selection", "focus", "reset", "keyboard-zoom"};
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
    Navigation camera;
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
    Navigation navigation;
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

int Run(int argc, char** argv) {
    auto identity = RuntimeIdentity();
    identity["graphEngine"] = GraphEngineIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--identity") {
        std::cout << identity.dump(2) << '\n';
        return 0;
    }
    const auto mode = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
    const bool smoke = mode == "--smoke" && argc == 3;
    const bool capture = mode == "--capture-semantic" && argc == 3;
    const bool spatialCapture = mode == "--capture-spatial" && argc == 3;
    const bool authored = mode == "--authored-evidence" && argc == 4;
    const auto executable = ModulePath(nullptr);
    auto data = executable.parent_path() / "data";
    std::filesystem::path overlayPath, revisionPath, metricsOutput, qualificationOutput, sceneDraftPath, sceneSmokePath;
    bool headless = false;
    const bool legacyEvidence = smoke || capture || spatialCapture || authored;
    if (!legacyEvidence) {
        for (int index = 1; index < argc; index += 2) {
            if (index + 1 >= argc) throw std::invalid_argument("Each catalog option needs a path");
            const auto flag = std::string_view(argv[index]);
            const std::filesystem::path path(argv[index + 1]);
            if (flag == "--catalog") data = path;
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
        if (overlayPath.empty()) overlayPath = metricsOutput.empty() ? DefaultOverlayPath() : metricsOutput / "isolated-links.json";
        if (revisionPath.empty()) revisionPath = overlayPath.parent_path() / "catalog-revisions.json";
        if (overlayPath == DefaultOverlayPath()) std::filesystem::create_directories(overlayPath.parent_path());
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
                       !smoke && sceneSmokePath.empty())) {
        throw std::runtime_error("Cannot open a Pixie OpenGL 4.5 window");
    }
    window.MakeCurrent();
    if (!pixie::LoadGl()) throw std::runtime_error("Cannot initialize Pixie OpenGL");
    window.SetVsync(!smoke && !qualify && metricsOutput.empty());
    const auto beforeRenderer = Clock::now();
    ScaleRenderTrace trace;
    Renderer renderer(graph, map, qualify ? &trace : nullptr);
    if (sceneProjection) renderer.SetSceneProjection(*sceneProjection);
    if (!sceneSmokePath.empty()) {
        Navigation navigation;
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
    if (spatialCapture) {
        window.PollEvents();
        const auto size = window.GetFramebufferSize();
        Navigation camera;
        camera.Update({size.width - PanelWidth(size.width), size.height});
        SemanticBrowser browser;
        auto links = LinkOverlay::Open(DefaultOverlayPath(), datasetHash, graph);
        const ManualEditor manual(links, graph);
        renderer.Draw(camera, browser, size, &manual);
        CaptureFrame(argv[2], size);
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
    Navigation navigation;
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
