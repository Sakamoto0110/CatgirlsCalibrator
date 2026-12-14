using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using CatgirlsStudio.Core;

if (args.Length != 5 && args.Length != 7)
    throw new ArgumentException("Expected Explorer root, fixtures and evaluation, with optional CLI and scene catalog paths");
var root = args[0];
var sources = new Dictionary<string, byte[]>
{
    ["catalog.json"] = File.ReadAllBytes(Path.Combine(root, "data/source/catalog.json")),
    ["outfits.json"] = File.ReadAllBytes(Path.Combine(root, "data/source/outfits.json")),
    ["prefabs.json"] = File.ReadAllBytes(Path.Combine(root, "data/source/prefabs.json")),
    ["scene25.json"] = File.ReadAllBytes(Path.Combine(root, "data/scene25.json"))
};
string Text(string name) => System.Text.Encoding.UTF8.GetString(sources[name]);
var catalog = Catalog.Load(Text("catalog.json"), Text("prefabs.json"));
var outfits = new OutfitEngine(catalog, Text("outfits.json"));
var engine = new PromptEngine(catalog, outfits);
var definitions = SceneCatalog.Load(sources["scene25.json"], catalog);
var hashes = sources.ToDictionary(file => file.Key, file => Convert.ToHexStringLower(SHA256.HashData(file.Value)));
var reference = SceneCatalog.Reference(hashes);
var composer = new SceneComposer(new SceneSelections(engine), definitions, reference);
var checks = new List<string>();
void Check(string description, bool success)
{
    if (!success) throw new InvalidOperationException(description);
    checks.Add(description);
}

var draft = SceneDraft.Parse(File.ReadAllText(args[1]));
var composed = composer.Build(draft);
using var projected = JsonDocument.Parse(File.ReadAllBytes(args[2]));
var view = projected.RootElement.GetProperty("effectiveScene");
var rebased = composer.UpgradeDraft(draft);
var expectedRebase = JsonNode.Parse(draft.Serialize())!;
expectedRebase["catalogRef"] = reference;
expectedRebase["scene"]!["attributes"]!["composition"] = "wallpaper-right";
Check("both consumers derive the same catalog reference and Studio preserves the legacy landscape composition",
    reference == projected.RootElement.GetProperty("catalogRef").GetString() &&
    rebased.CatalogRef == reference && JsonNode.DeepEquals(expectedRebase, JsonNode.Parse(rebased.Serialize())));
Check("Studio accepts the shared scene fixture",
    composed.Valid && draft.ValidateIdentity().Count == 0 && draft.ActiveCharacterIds.Count == 2 && draft.Characters.Count == 3);
Check("effective main actions match",
    composed.EffectiveActions!.SequenceEqual(view.GetProperty("characters").EnumerateObject()
        .Where(actor => actor.Value.TryGetProperty("action", out _))
        .Select(actor => KeyValuePair.Create(actor.Name, actor.Value.GetProperty("action").GetProperty("actionId").GetString()!))));
Check("directional effective interaction IDs match",
    composed.EffectiveInteractions!.Keys.ToHashSet().SetEquals(view.GetProperty("interactions").EnumerateObject().Select(row => row.Name)));
Check("response remains local to its interaction", draft.Interactions.Single(r => r.Id == "address").Response?.TypeId ==
    view.GetProperty("interactions").GetProperty("address").GetProperty("response").GetProperty("typeId").GetString() &&
    draft.Interactions.Single(r => r.Id == "answer").Response is null &&
    composed.EffectiveResponses?.Count == 1 && composed.EffectiveResponses.GetValueOrDefault("address") == "look-toward-source");
Check("reference stays associated with its character",
    composed.References.Count == 1 && composed.References[0].CharacterId == "a");
var original = JsonNode.Parse(draft.Serialize());
draft.SetActive([]);
var zero = composer.Build(draft);
Check("zero mode omits participant data, actions, interactions and references",
    zero.Valid && !zero.Text.Contains("Participant", StringComparison.Ordinal) && zero.References.Count == 0 &&
    zero.EffectiveActions!.Count == 0 && zero.EffectiveInteractions!.Count == 0);
var resumed = SceneDraft.Parse(draft.Serialize());
resumed.SetActive(new[] { "a", "b" });
Check("Studio round-trip restores the scene with the third character suspended", JsonNode.DeepEquals(original, JsonNode.Parse(resumed.Serialize())));
resumed.SetActive(new[] { "a", "b", "c" });
Check("Studio Core reads N" , composer.Build(resumed).Valid && resumed.ActiveCharacterIds.Count == 3);

using var legacy = JsonDocument.Parse(File.ReadAllBytes(args[3]));
var migrated = SceneDraft.Parse(File.ReadAllText(args[4]));
var saved = Selection.FromJson(legacy.RootElement, engine);
// Match the 2.0 Workbench.LoadInto path for loading an existing selection.
var originalSelection = engine.DefaultSelection(engine.FindPrefab(saved.PrefabId).Id);
foreach (var (key, value) in saved.Values) originalSelection.Values[key] = value;
foreach (var (key, value) in saved.Lists) originalSelection.Lists[key] = value;
foreach (var (key, value) in saved.Custom) originalSelection.Custom[key] = value;
var legacyPrompt = engine.Build(originalSelection).Text;
var adapted = composer.Build(migrated);
Check("Explorer migration preserves the legacy prompt through Studio's compatibility path",
    adapted.Valid && adapted.Text == legacyPrompt && migrated.Legacy?.Compatibility == true);
if (args.Length == 7)
{
    var fixture = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(args[2]))!, "oracle-fixture.json");
    JsonElement Explore(SceneDraft candidate)
    {
        File.WriteAllText(fixture, candidate.Serialize());
        var start = new ProcessStartInfo(args[5]) { RedirectStandardOutput = true, UseShellExecute = false };
        foreach (var arg in new[] { args[6], "evaluate", fixture }) start.ArgumentList.Add(arg);
        using var process = Process.Start(start) ?? throw new InvalidOperationException("Explorer CLI did not start");
        var output = process.StandardOutput.ReadToEnd();
        process.WaitForExit();
        if (process.ExitCode != 0) throw new InvalidOperationException("Explorer evaluation failed");
        using var parsed = JsonDocument.Parse(output);
        return parsed.RootElement.Clone();
    }

    var scoped = SceneDraft.Parse(composer.New().Serialize());
    while (scoped.ActiveCharacterIds.Count < 3) composer.Selections.AddCharacter(scoped);
    var ids = scoped.ActiveCharacterIds.ToArray();
    var designated = ids[1];
    var bodyFields = BodyMorphology.Fields.Where(field => catalog.Vars[field].SceneOnly);
    foreach (var field in bodyFields)
    {
        foreach (var option in catalog.Vars[field].Options)
        {
            var variant = SceneDraft.Parse(scoped.Serialize());
            variant.Characters[designated].Attributes[field] = JsonSerializer.SerializeToElement(option.Id);
            var native = Explore(variant);
            var projectedActor = native.GetProperty("effectiveScene").GetProperty("characters").GetProperty(designated);
            var otherActors = native.GetProperty("effectiveScene").GetProperty("characters").EnumerateObject()
                .Where(row => row.Name != designated).Select(row => row.Value);
            var built = composer.Build(variant);
            var actors = built.Text.Split("\n\n").Where(block => block.StartsWith("Participant ", StringComparison.Ordinal))
                .ToArray();
            var added = projectedActor.TryGetProperty("bodyMorphology", out var fragments);
            if (option.Id == BodyMorphology.Unspecified)
                Check(field + "/notset is neutral in both consumers",
                    built.Valid && !added && actors.All(row => !row.Contains("Body morphology:", StringComparison.Ordinal)));
            else
                Check(field + "/" + option.Id + " applies only to the designated actor",
                    built.Valid && added && fragments.GetArrayLength() == 1 &&
                    fragments[0].GetProperty("field").GetString() == field &&
                    fragments[0].GetProperty("canonicalValue").GetString() == $"catalog#/k:vars/k:{field}/k:options/id:{option.Id}" &&
                    actors[1].Contains("Body morphology: " + fragments[0].GetProperty("text").GetString()!.TrimEnd('.'), StringComparison.Ordinal) &&
                    actors.Where((_, index) => index != 1).All(row => !row.Contains("Body morphology:", StringComparison.Ordinal)) &&
                    otherActors.All(row => !row.TryGetProperty("bodyMorphology", out _)));
        }
    }

    var bridged = SceneDraft.Parse(migrated.Serialize());
    var actor = bridged.Characters[bridged.ActiveCharacterIds.Single()];
    actor.Attributes["bustSize"] = JsonSerializer.SerializeToElement("medium");
    Check("an explicit new axis promotes only effective legacy composition",
        !Explore(bridged).GetProperty("legacyCompatibility").GetBoolean() &&
        composer.Build(bridged).Text.Contains("Body morphology:", StringComparison.Ordinal) &&
        bridged.Legacy?.Compatibility == true);
    actor.Attributes["bustSize"] = JsonSerializer.SerializeToElement(BodyMorphology.Unspecified);
    Check("a neutral new axis restores the original legacy composition",
        Explore(bridged).GetProperty("legacyCompatibility").GetBoolean() && composer.Build(bridged).Text == legacyPrompt);
}
Console.WriteLine(JsonSerializer.Serialize(new { status = "passed", catalogRef = reference, hashes, checks },
    new JsonSerializerOptions { WriteIndented = true }));
