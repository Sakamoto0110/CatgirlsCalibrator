using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using CatgirlStudio.Core;

if (args.Length != 3) throw new ArgumentException("Expected source directory, consumer directory, and consumer commit");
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
Console.WriteLine(JsonSerializer.Serialize(new { status = "passed", consumerCommit = args[2], sourceSha256 = digests, checks },
    new JsonSerializerOptions { WriteIndented = true }));
