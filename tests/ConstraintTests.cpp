#include "Constraints.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace explorer;

namespace {
void Check(bool condition, const char* label) {
    if (!condition) throw std::runtime_error(label);
}

const std::string Outfit = "outfits#/k:slots/k:";
const std::string Props = "outfits#/k:props/k:";
const std::string Vars = "catalog#/k:vars/k:";
const std::string Mode = "outfits#/k:modes";
const std::string Ready = Mode + "/id:ready";
const std::string Pieces = Mode + "/id:pieces";
const std::string Dress = Mode + "/id:dress";
const std::string Top = Outfit + "top";
const std::string Bottom = Outfit + "bottom";
const std::string Full = Outfit + "full";
const std::string Theme = Vars + "theme";
const std::string Gothic = Theme + "/k:options/id:gothic";
const std::string Idol = Theme + "/k:options/id:idol";
const std::string Fabric = Props + "fabric";
const std::string Beige = "catalog#/k:lists/k:colors/id:beige";
const std::string Blouse = Top + "/k:pieces/id:buildblouse";
const std::string Gown = Top + "/k:pieces/id:nightgownlong";
const std::string Pleated = Bottom + "/k:pieces/id:pleated";
const std::string Wool = Fabric + "/k:options/id:wool";

struct Fixture {
    const Graph& graph;
    ConstraintSession state;
    explicit Fixture(const Graph& graph) : graph(graph), state(graph) {}
    Vertex Id(const std::string& key) const { return graph.ids.at(key); }
    std::size_t Domain(const std::string& axis, const std::string& slot = {}) const {
        return state.Find({Id(axis), slot.empty() ? NoConstraintVertex : Id(slot)}).value();
    }
    const ConstraintDomain& Read(const std::string& axis, const std::string& slot = {}) const {
        return state.Domains()[Domain(axis, slot)];
    }
    void Toggle(const std::string& axis, const std::string& value, const std::string& slot = {}) {
        Check(state.Toggle(Domain(axis, slot), Id(value)), "Canonical value was rejected");
    }
    const EvaluatedOption& Option(const std::string& axis, const std::string& value, const std::string& slot = {}) const {
        const auto& domain = Read(axis, slot);
        const auto row = std::ranges::find(domain.options, Id(value), &EvaluatedOption::value);
        Check(row != domain.options.end(), "Expected option is absent");
        return *row;
    }
};

Vertex AppendField(Graph& graph, Vertex parent, std::string segment, std::string pointer, std::string type, std::string value) {
    const auto& origin = graph.At(parent);
    Node node{origin.id + "/" + segment, "property", segment, origin.source, origin.pointer + "/" + pointer,
              std::move(type), {}, {}, std::move(value), origin.depth + 1, parent, {}, {}};
    const auto index = graph.nodes.size();
    graph.ids.emplace(node.id, index);
    graph.nodes[parent].children.push_back(index);
    graph.nodes.push_back(std::move(node));
    return index;
}

void Themes(const Graph& graph) {
    Fixture f(graph);
    const auto gothicDress = Full + "/k:pieces/id:theme-gothic";
    f.Toggle(Full, gothicDress);
    Check(f.Option(Theme, Idol).state == OptionState::Available, "Hidden choice constrained a partial mode");
    f.Toggle(Mode, Ready);
    Check(f.Option(Theme, Idol).state == OptionState::Blocked &&
          f.Option(Theme, Gothic).state == OptionState::Available && !f.Option(Theme, Gothic).selected &&
          f.state.LastPasses() >= 2, "Theme and piece cycle did not settle without assigning a value");
    f.Toggle(Theme, Idol);
    const auto& piece = f.Option(Full, gothicDress);
    Check(piece.selected && piece.state == OptionState::Blocked && piece.reason &&
          graph.At(piece.reason->declaration).pointer.ends_with("/theme") &&
          std::ranges::find(piece.reason->values, f.Id(Idol)) != piece.reason->values.end(),
          "Theme conflict lost the piece, explicit value, or declaration");
    f.Toggle(Theme, Idol);
    Check(f.state.ConflictCount() == 0 && f.Option(Full, gothicDress).selected, "Retraction erased the explicit piece");
    f.Toggle(Full, gothicDress);
    Check(f.Option(Theme, Idol).state == OptionState::Available &&
          f.Option(Full, gothicDress).state == OptionState::Unknown, "Retraction left an inferred theme behind");
    f.Toggle(Full, Full + "/k:pieces/id:cardigan");
    f.Toggle(Props + "accent", Beige, Full);
    f.Toggle(Full, Full + "/k:pieces/id:cardigan");
    f.Toggle(Full, gothicDress);
    const auto& hidden = f.Option(Props + "accent", Beige, Full);
    Check(hidden.state == OptionState::Inapplicable && hidden.selected &&
          graph.At(f.Read(Props + "accent", Full).context->declaration).type == "null",
          "Removed property lost its latent value or null provenance");
    f.Toggle(Full, gothicDress);
    f.Toggle(Full, Full + "/k:pieces/id:cardigan");
    Check(f.Option(Props + "accent", Beige, Full).state == OptionState::Available,
          "Reappearing property did not reuse the selection");
    std::cout << "PASS theme gating, conditional propagation and retraction, removed property\n";
}

void SlotsAndProperties(const Graph& graph) {
    Fixture f(graph);
    f.Toggle(Mode, Ready);
    f.Toggle(Full, Full + "/k:pieces/id:street");
    const auto feet = Outfit + "feet";
    f.Toggle(feet, feet + "/k:pieces/id:loafers");
    Check(f.Option(feet, feet + "/k:pieces/id:loafers").state == OptionState::Inapplicable &&
          f.Option(feet, feet + "/k:pieces/id:loafers").selected, "Coverage must retain hidden shoe choice");
    f.Toggle(Mode, Ready);
    f.Toggle(Mode, Pieces);
    f.Toggle(Top, Gown);
    f.Toggle(Bottom, Pleated);
    Check(f.Read(Bottom).applicability == OptionState::Inapplicable &&
          f.Read(Outfit + "legs").applicability == OptionState::Inapplicable,
          "A covering main piece must supply the legs flag");
    f.Toggle(Top, Gown);
    f.Toggle(Top, Blouse);
    Check(f.Read(Outfit + "legs").applicability == OptionState::Available, "Restored skirt must expose the legs");
    f.Toggle(Fabric, Wool, Top);
    Check(f.Option(Fabric, Wool, Top).state == OptionState::Blocked &&
          graph.At(f.Option(Fabric, Wool, Top).reason->declaration).pointer.ends_with("/props/fabric/allow"),
          "Piece allow list did not report its source");
    f.Toggle(Top, Blouse);
    f.Toggle(Top, Top + "/k:pieces/id:buildsweater");
    Check(f.Option(Fabric, Wool, Top).selected && f.Option(Fabric, Wool, Top).state == OptionState::Available,
          "Piece change did not restore the fabric domain");
    f.Toggle(Props + "color", Beige, Top);
    Check(!f.Option(Props + "color", Beige, Bottom).selected &&
          !f.Option(Vars + "accentColor", Beige).selected && f.state.LastDomains() == 1,
          "Shared canonical option leaked across scopes");
    const auto outer = Outfit + "outer";
    f.Toggle(outer, outer + "/k:pieces/id:blanket");
    Check(f.Read(Props + "color", outer).suggestion->values.front() == f.Id("catalog#/k:lists/k:colors/id:cream"),
          "Piece default did not replace inherited slot default");
    const auto legs = Outfit + "legs";
    f.Toggle(legs, legs + "/k:pieces/id:striped");
    f.Toggle(Vars + "accentColor", Beige);
    const auto& legColor = f.Option(Props + "color", Beige, legs);
    Check(!legColor.selected && f.Read(Props + "color", legs).suggestion->values == std::vector<Vertex>{f.Id(Beige)},
          "Catalog reference was not an optional scoped suggestion");
    f.Toggle(Vars + "accentColor", Beige);
    Check(f.Read(Props + "color", legs).suggestion->values.empty(), "Removed reference left a stale suggestion");
    std::cout << "PASS mode, cover and legs rules, allow and override, shared scopes, optional defaults\n";
}

void Independent(const Graph& graph) {
    Fixture f(graph);
    const auto hair = Vars + "hairAccessory";
    const auto ribbons = hair + "/k:options/id:ribbons";
    const auto bows = hair + "/k:options/id:bigbows";
    f.Toggle(hair, ribbons);
    Check(f.Option(hair, bows).state == OptionState::Blocked, "Picker exclusion group was ignored");
    f.Toggle(hair, bows);
    Check(f.Option(hair, ribbons).selected && f.Option(hair, bows).selected && f.state.ConflictCount() == 2,
          "An incompatible explicit choice was silently replaced");
    f.Toggle(hair, ribbons);
    Check(f.state.ConflictCount() == 0 && f.Option(hair, bows).selected && f.state.LastDomains() == 1,
          "Removing a conflict did not restore the independent domain");
    const auto camera = Vars + "camera";
    auto knee = camera + "/k:options/id:knees";
    f.Toggle(camera, knee);
    const auto bg = Vars + "background";
    Check(std::ranges::all_of(f.Read(bg).options, [](const auto& row) { return row.state == OptionState::Available; }),
          "Unrelated dimensions were constrained by association or absence");
    Check(f.state.LastDomains() == 1, "An unrelated edit re-evaluated outfit rules");
    std::cout << "PASS multi-picker exclusions and independent invalidation\n";
}

void ConsumerEdgeCases(Graph graph) {
    const auto topFabric = graph.ids.at(Blouse + "/k:props/k:fabric");
    AppendField(graph, topFabric, "k:fixed", "fixed", "string", "wool");
    const auto covers = AppendField(graph, graph.ids.at(Pleated), "k:covers", "covers", "array", "");
    AppendField(graph, covers, "i:0", "0", "string", "top");
    Fixture f(graph);
    f.Toggle(Mode, Pieces);
    f.Toggle(Top, Blouse);
    const auto trousers = Bottom + "/k:pieces/id:trousers";
    f.Toggle(Bottom, trousers);
    Check(f.Option(Fabric, Wool, Top).state == OptionState::Available &&
          f.Option(Fabric, Fabric + "/k:options/id:cotton", Top).state == OptionState::Blocked,
          "Fixed property must override picker allow list");
    f.Toggle(Top, Blouse);
    f.Toggle(Top, Gown);
    f.Toggle(Bottom, trousers);
    f.Toggle(Bottom, Pleated);
    Check(f.Read(Top).applicability == OptionState::Inapplicable && f.Read(Bottom).applicability == OptionState::Inapplicable,
          "Mutual coverage incorrectly discarded the cover from a hidden piece");
    f.Toggle(Bottom, Pleated);
    Check(f.Read(Top).applicability != OptionState::Inapplicable, "Removing reciprocal coverage did not restore the slot");
    f.Toggle(Top, Gown);
    f.Toggle(Top, Top + "/k:pieces/id:none");
    const auto underTop = Outfit + "underTop";
    f.Toggle(underTop, underTop + "/k:pieces/id:none");
    Check(f.Read(Props + "color", underTop).applicability == OptionState::Unknown,
          "A concrete wardrobe fallback was treated as a definite removal");
    std::cout << "PASS fixed precedence and mutual coverage on controlled graph variants\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        Check(argc == 2, "Expected the real graph path");
        const auto graph = Graph::Load(argv[1]);
        Themes(graph);
        SlotsAndProperties(graph);
        Independent(graph);
        ConsumerEdgeCases(graph);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
