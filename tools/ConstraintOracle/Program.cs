using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using CatgirlStudio.Core;

if (args.Length is < 3 or > 4)
    throw new ArgumentException("Expected source directory, consumer directory, consumer commit, and optional CSP evidence");
string Read(string file) => File.ReadAllText(Path.Combine(args[0], file));
var catalog = Catalog.Load(Read("catalog.json"), Read("prefabs.json"));
var outfitJson = Read("outfits.json");
var outfits = new OutfitEngine(catalog, outfitJson);
var engine = new PromptEngine(catalog, outfits);
var checks = new List<string>();
void Check(string name, bool result)
{
    if (!result) throw new InvalidOperationException(name);
    checks.Add(name);
}
Selection Select(params (string Key, string Value)[] values)
{
    var selection = engine.DefaultSelection();
    foreach (var (key, value) in values) selection.Values[key] = value;
    return selection;
}
string[] Slots(Selection selection, OutfitEngine? provider = null) =>
    (provider ?? outfits).State(selection).Select(s => s.Slot.Id).ToArray();
PieceProp Prop(string slot, string piece, string key, OutfitEngine? provider = null) =>
    (provider ?? outfits).Slots[slot].Find(piece)!.Props.Single(p => p.Key == key);

var gothic = outfits.Slots["full"].Find("theme-gothic")!;
Check("theme offer uses the selected theme",
    outfits.Offered(gothic, Select(("theme", "gothic"))) && !outfits.Offered(gothic, Select(("theme", "idol"))));
Check("theme mismatch in the concrete consumer falls back",
    outfits.PieceIn("full", Select(("theme", "idol"), ("outfit.full", "theme-gothic"))).Id == "cardigan");
Check("null removes an inherited property",
    gothic.Props.All(p => p.Key != "accent") && outfits.Slots["full"].Find("cardigan")!.Props.Any(p => p.Key == "accent"));
var street = Select(("outfit.mode", "ready"), ("outfit.full", "street"), ("outfit.feet", "loafers"));
Check("covers suppresses a slot and retains its selection",
    !Slots(street).Contains("feet") && street.Values["outfit.feet"] == "loafers");
Check("mode membership excludes the other wardrobe slots",
    !Slots(street).Contains("top") && Slots(street).Contains("full"));
var nightgown = Select(("outfit.mode", "pieces"), ("outfit.top", "nightgownlong"), ("outfit.bottom", "pleated"));
var blouse = Select(("outfit.mode", "pieces"), ("outfit.top", "buildblouse"), ("outfit.bottom", "pleated"));
Check("the piece covering main controls legwear",
    !Slots(nightgown).Contains("bottom") && !Slots(nightgown).Contains("legs") && Slots(blouse).Contains("legs"));
var blouseFabric = Prop("top", "buildblouse", "fabric");
var sweaterFabric = Prop("top", "buildsweater", "fabric");
Check("piece allow lists expose different domains",
    !blouseFabric.Options.Any(o => o.Id == "wool") && sweaterFabric.Options.Any(o => o.Id == "wool"));
Check("chosen allowed value takes precedence over a default",
    outfits.PropValue("top", sweaterFabric, Select(("outfit.top.fabric", "wool"))) == "wool");
Check("slot inheritance and local override preserve canonical shared choices",
    Prop("top", "buildblouse", "color").Options.Any(o => o.Id == "beige") &&
    Prop("bottom", "pleated", "color").Options.Any(o => o.Id == "beige") &&
    Prop("outer", "blanket", "color").Default == "cream");
var stripes = Prop("legs", "striped", "color");
Check("catalog reference supplies an optional default",
    outfits.PropValue("legs", stripes, Select(("accentColor", "beige"))) == "beige" &&
    outfits.PropValue("legs", stripes, Select(("accentColor", "beige"), ("outfit.legs.color", "cream"))) == "cream");

var variant = JsonNode.Parse(outfitJson)!;
JsonNode Piece(string slot, string id) => variant["slots"]![slot]!["pieces"]!.AsArray().Single(p => (string?)p!["id"] == id)!;
Piece("top", "buildblouse")["props"]!["fabric"]!["fixed"] = "wool";
Piece("bottom", "pleated")["covers"] = new JsonArray(JsonValue.Create("top"));
var variants = new OutfitEngine(catalog, variant.ToJsonString());
var fixedRule = Prop("top", "buildblouse", "fabric", variants);
Check("fixed value precedes chosen value and allow list in a controlled variant",
    !fixedRule.Options.Any(o => o.Id == "wool") && variants.PropValue("top", fixedRule, Select(("outfit.top.fabric", "cotton"))) == "wool");
Check("mutual coverage includes both hidden pieces in a controlled variant",
    !Slots(nightgown, variants).Contains("top") && !Slots(nightgown, variants).Contains("bottom"));

var workbench = File.ReadAllText(Path.Combine(args[1], "src", "CatgirlStudio.App", "Workbench.cs"));
Check("desktop multi-picker enforces declared exclusion slots",
    catalog.Vars["hairAccessory"].Find("ribbons")!.Slot == catalog.Vars["hairAccessory"].Find("bigbows")!.Slot &&
    workbench.Contains("next = next.Where(id => def.Find(id)?.Slot != slot).ToList();", StringComparison.Ordinal));
var imported = Select();
Check("core import and desktop picker have separate policies",
    engine.Normalize("hairAccessory", new[] { "ribbons", "bigbows" }, imported) && imported.Lists["hairAccessory"].Count == 2);
Check("the concrete consumer has a wardrobe fallback when top and underTop are none",
    outfits.PieceIn("underTop", Select(("outfit.mode", "pieces"), ("outfit.top", "none"), ("outfit.underTop", "none"))).Id == "softbra");
Check("prefab defaults are applied by the desktop action outside the outfit rules",
    workbench.Contains("if (!Locks.Contains(name)) Engine.ApplyDefault(name, value, into);", StringComparison.Ordinal));

var digests = new[] { "catalog.json", "outfits.json", "prefabs.json" }.ToDictionary(
    file => file, file => Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(Path.Combine(args[0], file)))).ToLowerInvariant());
object? configurationSearch = args.Length == 4 ? CheckConfigurationSearch(args[3]) : null;
Console.WriteLine(JsonSerializer.Serialize(new { status = "passed", consumerCommit = args[2], sourceSha256 = digests,
    checks, configurationSearch },
    new JsonSerializerOptions { WriteIndented = true }));

object CheckConfigurationSearch(string path)
{
    using var evidence = JsonDocument.Parse(File.ReadAllText(path));
    var conditional = evidence.RootElement.GetProperty("conditional");
    var shared = evidence.RootElement.GetProperty("scopesAndLimits").GetProperty("shared");
    var consumerKeys = new HashSet<string>();
    var raw = 0;
    var states = 0;
    foreach (var theme in new[] { "idol", "gothic" })
    foreach (var full in new[] { "cardigan", "street", "theme-idol", "theme-gothic" })
    foreach (var legs in new[] { "none", "striped" })
    foreach (var feet in new[] { "none", "loafers" })
    foreach (var accent in new[] { "beige", "cream" })
    {
        ++states;
        var selection = Select(("outfit.mode", "ready"), ("theme", theme), ("outfit.full", full),
            ("outfit.legs", legs), ("outfit.feet", feet), ("outfit.full.accent", accent));
        if (!outfits.Offered(outfits.Slots["full"].Find(full)!, selection)) continue;
        var visible = outfits.State(selection).ToDictionary(s => s.Slot.Id);
        var property = visible["full"].Props.SingleOrDefault(p => p.Key == "accent");
        if (property is not null && outfits.PropValue("full", property, selection) != accent) continue;
        ++raw;
        consumerKeys.Add(string.Join("|", theme, full, visible.GetValueOrDefault("legs")?.Piece.Id ?? "",
            visible.GetValueOrDefault("feet")?.Piece.Id ?? "",
            property is null ? "" : outfits.PropValue("full", property, selection)));
    }

    static string Id(string path) => path[(path.LastIndexOf(':') + 1)..];
    static string Field(string axis, string slot) =>
        slot.Length > 0 ? $"outfit.{Id(slot)}.{Id(axis)}" :
        axis.StartsWith("catalog#") ? Id(axis) :
        axis == "outfits#/k:modes" ? "outfit.mode" : $"outfit.{Id(axis)}";

    var rowsReplayed = 0;
    var witnessesReplayed = 0;
    var witnessKeys = new HashSet<string>();
    foreach (var (result, trackProjection) in new[] { (conditional, true), (shared, false) })
    foreach (var witness in result.GetProperty("witnesses").EnumerateArray())
    {
        var assignments = witness.EnumerateArray().Select(row =>
        {
            var axis = row.GetProperty("axis").GetString()!;
            var slot = row.GetProperty("slot").GetString()!;
            return (Field: Field(axis, slot), Id: Id(row.GetProperty("id").GetString()!),
                Use: row.GetProperty("use").GetString()!, Slot: slot.Length > 0 ? Id(slot) : "");
        }).ToArray();
        var selection = Select(assignments.Select(row => (row.Field, row.Id)).ToArray());
        var visible = outfits.State(selection).ToDictionary(s => s.Slot.Id);
        foreach (var row in assignments)
        {
            if (row.Slot.Length > 0)
            {
                var key = row.Field[(row.Field.LastIndexOf('.') + 1)..];
                var prop = visible.GetValueOrDefault(row.Slot)?.Props.SingleOrDefault(p => p.Key == key);
                if (row.Use == "effective" ? prop is null || outfits.PropValue(row.Slot, prop, selection) != row.Id :
                    prop is not null) throw new InvalidOperationException($"Property witness mismatch: {row.Field}");
            }
            else if (row.Field.StartsWith("outfit.") && row.Field != "outfit.mode")
            {
                var slot = row.Field["outfit.".Length..];
                var piece = visible.GetValueOrDefault(slot)?.Piece;
                if (row.Use == "effective" ? piece?.Id != row.Id : piece is not null)
                    throw new InvalidOperationException($"Piece witness mismatch: {slot}");
            }
            else if (row.Field == "outfit.mode" && outfits.Mode(selection).Id != row.Id)
                throw new InvalidOperationException($"Mode witness mismatch: {row.Id}");
            else if (!row.Field.StartsWith("outfit.") && catalog.Vars[row.Field].Find(row.Id) is null)
                throw new InvalidOperationException($"Unknown catalog witness value: {row.Field}/{row.Id}");
            ++rowsReplayed;
        }
        if (trackProjection)
        {
            var effective = assignments.Where(row => row.Use == "effective").ToDictionary(row => row.Field, row => row.Id);
            witnessKeys.Add(string.Join("|", new[] { "theme", "outfit.full", "outfit.legs", "outfit.feet", "outfit.full.accent" }
                .Select(field => effective.GetValueOrDefault(field, ""))));
        }
        ++witnessesReplayed;
    }
    Check("consumer exhaustive conditional counts and witness projections match",
        consumerKeys.SetEquals(witnessKeys) && conditional.GetProperty("raw").GetString() == raw.ToString() &&
        conditional.GetProperty("effective").GetString() == consumerKeys.Count.ToString());
    return new { exhaustiveStates = states, raw, effective = consumerKeys.Count, witnessesReplayed, rowsReplayed };
}
