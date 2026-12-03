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

void ExpansionProfiles(const Graph& graph) {
    Fixture f(graph);
    const auto profile = [&](std::string_view key) { return f.Id("outfits#/k:modesty/k:" + std::string(key)); };
    const auto piece = [](const std::string& slot, std::string_view key) { return slot + "/k:pieces/id:" + std::string(key); };
    const auto legs = Outfit + "legs", feet = Outfit + "feet";
    const auto thighhigh = piece(legs, "thighhigh"), loafers = piece(feet, "loafers");
    const auto classic = piece(Full, "exp2-bikini-classic");
    const auto cardigan = piece(Full, "cardigan"), camijamas = piece(Full, "camijamas");
    const auto checkLegacy = [&](std::string_view key) {
        const auto evaluated = f.state.Profiles();
        Check(evaluated.complete && evaluated.garments.empty() && evaluated.legacy == profile(key),
              "Legacy profile changed for the active outfit");
    };
    f.Toggle(Mode, Ready);
    f.Toggle(Full, cardigan);
    f.Toggle(legs, thighhigh);
    f.Toggle(feet, loafers);
    checkLegacy("default");
    f.Toggle(Full, cardigan);
    f.Toggle(Full, camijamas);
    checkLegacy("relaxed");
    f.Toggle(Full, camijamas);
    f.Toggle(Full, classic);
    const auto ready = f.state.Profiles();
    Check(ready.complete && !ready.legacy && ready.garments.size() == 1 &&
          ready.garments[0].piece == f.Id(classic) && ready.garments[0].slot == f.Id(Full) &&
          ready.garments[0].profile == profile("swimwear") &&
          ready.garments[0].declaration == f.Id(classic + "/k:modestyProfile"),
          "Ready garment profile did not retain its source or precedence");
    for (const auto& [slot, value] : {std::pair{legs, thighhigh}, std::pair{feet, loafers}}) {
        const auto& option = f.Option(slot, value);
        Check(option.selected && option.state == OptionState::Inapplicable, "Coverage erased a ready-outfit draft choice");
    }
    f.Toggle(Full, classic);
    f.Toggle(Full, cardigan);
    Check(f.Option(legs, thighhigh).state == OptionState::Available &&
          f.Option(feet, loafers).state == OptionState::Available, "Legacy legwear or footwear was not restored");
    f.Toggle(Full, cardigan);
    f.Toggle(Full, classic);
    f.Toggle(Mode, Ready);
    f.Toggle(Mode, Pieces);

    const auto underTop = Outfit + "underTop", underBottom = Outfit + "underBottom", outer = Outfit + "outer";
    const auto softbra = piece(underTop, "softbra"), briefs = piece(underBottom, "briefs");
    const auto swimTop = piece(Top, "exp2-swim-top"), swimBottom = piece(Bottom, "exp2-swim-bottom");
    const auto cami = piece(Top, "exp2-satin-cami"), sweater = piece(Top, "oversizedsweater");
    f.Toggle(underTop, softbra);
    f.Toggle(underBottom, briefs);
    f.Toggle(outer, piece(outer, "none"));
    f.Toggle(Top, cami);
    f.Toggle(Bottom, Pleated);
    auto mixed = f.state.Profiles();
    Check(mixed.complete && !mixed.legacy && mixed.garments.size() == 1 &&
          mixed.garments[0].piece == f.Id(cami) && mixed.garments[0].profile == profile("intimate-fashion") &&
          f.Option(Bottom, Pleated).state == OptionState::Available,
          "An explicit top profile leaked to a legacy bottom or came from an inactive outfit");
    f.Toggle(Top, cami);
    f.Toggle(Top, sweater);
    f.Toggle(Bottom, Pleated);
    f.Toggle(Bottom, swimBottom);
    mixed = f.state.Profiles();
    Check(mixed.complete && mixed.garments.size() == 1 && mixed.garments[0].slot == f.Id(Bottom) &&
          mixed.garments[0].profile == profile("swimwear") && f.Option(Top, sweater).state == OptionState::Available,
          "An explicit bottom profile altered a legacy top");
    f.Toggle(Top, sweater);
    f.Toggle(Top, swimTop);
    const auto split = f.state.Profiles();
    Check(split.complete && split.garments.size() == 2 && split.garments[0].slot != split.garments[1].slot &&
          split.garments[0].profile == split.garments[1].profile && f.Option(underTop, softbra).selected &&
          f.Option(underTop, softbra).state == OptionState::Inapplicable && f.Option(underBottom, briefs).selected &&
          f.Option(underBottom, briefs).state == OptionState::Inapplicable, "Split profiles or underslot coverage changed");

    const auto bustier = piece(Top, "exp2-fashion-bustier"), shorts = piece(Bottom, "exp2-linen-shorts");
    f.Toggle(Top, swimTop);
    f.Toggle(Bottom, swimBottom);
    f.Toggle(Top, bustier);
    f.Toggle(Bottom, shorts);
    mixed = f.state.Profiles();
    Check(mixed.complete && !mixed.legacy && mixed.garments.size() == 2 &&
          std::ranges::any_of(mixed.garments, [&](const auto& row) {
              return row.slot == f.Id(Top) && row.piece == f.Id(bustier) && row.profile == profile("intimate-fashion");
          }) && std::ranges::any_of(mixed.garments, [&](const auto& row) {
              return row.slot == f.Id(Bottom) && row.piece == f.Id(shorts) && row.profile == profile("resort");
          }) && f.Read(Props + "pattern", Top).applicability == OptionState::Inapplicable,
          "Mixed profiles lost their scopes or a null override leaked a property");

    // A hidden swimmer still contributes its cover before profile collection.
    Graph reciprocal = graph;
    const auto covers = AppendField(reciprocal, f.Id(shorts), "k:covers", "covers", "array", "");
    AppendField(reciprocal, covers, "i:0", "0", "string", "top");
    const auto topCovers = reciprocal.ids.at(swimTop + "/k:covers");
    AppendField(reciprocal, topCovers, "i:1", "1", "string", "bottom");
    Fixture coupled(reciprocal);
    coupled.Toggle(Mode, Pieces);
    coupled.Toggle(Top, swimTop);
    coupled.Toggle(Bottom, shorts);
    Check(coupled.Option(Top, swimTop).state == OptionState::Inapplicable &&
          coupled.Option(Bottom, shorts).state == OptionState::Inapplicable &&
          coupled.Option(underTop, softbra).state == OptionState::Inapplicable &&
          coupled.state.Profiles().garments.empty(), "Reciprocal coverage was filtered before resolving visible profiles");
    Graph accessory = graph;
    AppendField(accessory, f.Id(loafers), "k:modestyProfile", "modestyProfile", "string", "swimwear");
    Fixture readyWithShoes(accessory);
    readyWithShoes.Toggle(Mode, Ready);
    readyWithShoes.Toggle(Full, cardigan);
    readyWithShoes.Toggle(legs, thighhigh);
    readyWithShoes.Toggle(feet, loafers);
    const auto legacyWithShoes = readyWithShoes.state.Profiles();
    Check(legacyWithShoes.complete && legacyWithShoes.garments.empty() && legacyWithShoes.legacy == profile("default"),
          "An accessory profile took over the legacy garment");
    std::cout << "PASS expansion profile provenance, legacy fallback, mixed outfits and reciprocal coverage\n";
}

void ExpansionProperties(const Graph& graph) {
    Fixture f(graph);
    const auto finish = Props + "exp2SwimFinish";
    const auto matte = finish + "/k:options/id:exp2-matte";
    f.Toggle(Mode, Ready);
    f.Toggle(Full, Full + "/k:pieces/id:exp2-bikini-builder");
    f.Toggle(finish, matte, Full);
    Check(f.Option(finish, matte, Full).selected && f.Option(finish, matte, Full).state == OptionState::Available &&
          f.Option(finish, matte, Top).state == OptionState::Inapplicable &&
          !f.Option(finish, matte, Top).selected, "Swim finish lost its shared option or its slot scope");
    f.Toggle(Props + "main", Beige, Full);
    f.Toggle(Vars + "accentColor", Beige);
    Check(f.Option(Props + "main", Beige, Full).state == OptionState::Available &&
          f.Read(Props + "accent", Full).suggestion->values == std::vector<Vertex>{f.Id(Beige)},
          "Inherited colors or the referenced accent default changed");
    f.Toggle(Mode, Ready);
    f.Toggle(Mode, Dress);
    const auto dress = Outfit + "dress";
    f.Toggle(dress, dress + "/k:pieces/id:exp2-evening-builder");
    for (const auto field : {"exp2EveningFabric", "exp2EveningNeckline", "exp2EveningHem"}) {
        const auto& domain = f.Read(Props + field, dress);
        Check(domain.applicability == OptionState::Available && domain.suggestion &&
              domain.suggestion->values.size() == 1, "Evening builder property or its default was not discovered");
    }
    Check(f.Option(finish, matte, Full).selected && f.Option(finish, matte, Full).state == OptionState::Inapplicable,
          "Changing outfit mode reset or exposed a dormant property");
    const auto beach = Vars + "beachProps";
    const auto board = beach + "/k:options/id:exp2-prop-board", paddle = beach + "/k:options/id:exp2-prop-paddleboard";
    f.Toggle(beach, board);
    Check(f.Option(beach, paddle).state == OptionState::Blocked, "Expanded picker did not recognize the board exclusion slot");
    std::cout << "PASS scoped expansion properties, defaults and the beach-prop picker\n";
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
        ExpansionProfiles(graph);
        ExpansionProperties(graph);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
