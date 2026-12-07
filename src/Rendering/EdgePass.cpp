#include "EdgePass.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

namespace explorer {
namespace {
constexpr int DistantStepsPerLeg = 6;
constexpr int CloseStepsPerLeg = 12;
constexpr int MaxCurveSegments = 3 * CloseStepsPerLeg;
constexpr float FarStrands = 24.0f;
constexpr float RevealBand = 6.0f;

constexpr std::string_view VertexShader = R"glsl(#version 450 core
layout(location = 0) in vec3 fromPosition;
layout(location = 1) in vec3 toPosition;
layout(location = 2) in vec4 colorWidth;
layout(location = 3) in vec4 treatment;
layout(location = 0) uniform mat4 view;
layout(location = 1) uniform mat4 projection;
layout(location = 2) uniform vec2 pixelSize;
layout(location = 11) uniform float localWidth;

#ifdef DRAW_BUNDLE
layout(location = 4) in vec3 lane;
layout(location = 4) uniform vec3 exitPole;
layout(location = 5) uniform vec3 entryPole;
layout(location = 6) uniform vec2 bundleDetail;
layout(location = 8) uniform int stepsPerLeg;
layout(location = 9) uniform mat4 viewProjection;
layout(location = 10) uniform bool bridgeArrows;

vec3 poleTangent(vec3 terminal, vec3 corridor, float gap) {
    float span = length(terminal);
    // Both neighboring control handles stay in the forward half-space of
    // their own leg. The bisector shrinks as the directions oppose each other.
    return (terminal / max(span, 0.001) + corridor) * (0.5 * min(span * 0.86, gap * 0.62));
}

vec3 bundlePoint(int step) {
    int leg = min(step / stepsPerLeg, 2);
    float u = float(step - leg * stepsPerLeg) / float(stepsPerLeg);
    if (stepsPerLeg > DISTANT_LEG_STEPS) {
        // Refine both sides of each pole, including both ends of the bridge.
        if (leg == 0) {
            float remainder = 1.0 - u;
            u = 1.0 - remainder * (0.3 + 0.7 * remainder);
        } else if (leg == 1) {
            u = mix(u, u * u * (3.0 - 2.0 * u), 0.65);
        } else if (leg == 2) {
            u *= 0.3 + 0.7 * u;
        }
    }
    vec3 axis = entryPole - exitPole;
    float gap = max(length(axis), 0.001);
    vec3 heading = axis / gap;
    vec3 firstTangent = poleTangent(exitPole - fromPosition, heading, gap);
    vec3 lastTangent = poleTangent(toPosition - entryPole, heading, gap);
    vec3 a = leg == 0 ? fromPosition : leg == 1 ? exitPole : entryPole;
    vec3 b = leg == 0 ? exitPole : leg == 1 ? entryPole : toPosition;
    vec3 m = leg == 0 ? exitPole - fromPosition : leg == 1 ? firstTangent : lastTangent;
    vec3 n = leg == 0 ? firstTangent : leg == 1 ? lastTangent : toPosition - entryPole;
    vec3 lateral = vec3(0.0);
    if (leg == 1) {
        vec3 alongStart = heading * dot(m, heading);
        vec3 alongEnd = heading * dot(n, heading);
        // Carry sideways tangency into the bridge near each pole. The
        // lateral correction and its first two derivatives reach zero
        // at the midpoint, where the strands share their original lane.
        float shoulder = abs(1.0 - 2.0 * u);
        lateral = (u < 0.5 ? (m - alongStart) * u : (n - alongEnd) * (u - 1.0)) *
                  (shoulder * shoulder * shoulder);
        m = alongStart;
        n = alongEnd;
    }
    vec3 control1 = a + m / 3.0, control2 = b - n / 3.0;
    vec3 ab = mix(a, control1, u), bc = mix(control1, control2, u), cd = mix(control2, b, u);
    vec3 lo = mix(ab, bc, u), hi = mix(bc, cd, u);
    vec3 point = mix(lo, hi, u) + lateral;
    if (leg == 1) {
        // The lane widens only in the shared corridor, with zero offset and
        // zero slope at the poles so adjacent pieces have the same tangent.
        float spread = u * (1.0 - u);
        point += lane * (16.0 * spread * spread);
    }
    return point;
}

vec2 projectPixel(vec4 position) {
    return position.xy / (max(position.w, 0.001) * pixelSize);
}

float arcPhase(int part, vec2 tangent, vec2 clippedStart, vec4 unclippedStart) {
    vec4 first = viewProjection * vec4(fromPosition, 1.0);
    if (first.w <= 0.001 || unclippedStart.w <= 0.001) return dot(clippedStart, tangent);
    vec2 previous = projectPixel(first);
    float phase = dot(previous, tangent);
    for (int i = 1; i <= part; ++i) {
        vec4 next = viewProjection * vec4(bundlePoint(i), 1.0);
        if (next.w <= 0.001) return dot(clippedStart, tangent);
        vec2 pixel = projectPixel(next);
        phase += length(pixel - previous);
        previous = pixel;
    }
    return phase + length(clippedStart - previous);
}

vec2 screenJoin(vec4 before, vec4 center, vec4 after, vec2 direction) {
    vec2 location = projectPixel(center);
    vec2 incoming = before.w > 0.001 ? location - projectPixel(before) : vec2(0.0);
    vec2 outgoing = after.w > 0.001 ? projectPixel(after) - location : vec2(0.0);
    float previousLength = length(incoming), nextLength = length(outgoing);
    if (previousLength <= 0.05) return nextLength > 0.05 ? outgoing / nextLength : direction;
    if (nextLength <= 0.05) return incoming / previousLength;
    incoming /= previousLength;
    outgoing /= nextLength;
    vec2 sum = incoming + outgoing;
    float sumLength = length(sum);
    vec2 tangent = sumLength > 0.05 ? sum / sumLength : incoming;
    if (dot(tangent, direction) < 0.0) tangent = -tangent;
    // Both incident quads use the same join. Bound the miter at a
    // foreshortened reversal so it cannot make a long screen-space spike.
    return tangent / max(0.78, abs(dot(tangent, incoming)));
}
#endif

flat out vec4 stroke;
flat out vec3 finish;
#ifdef DRAW_BUNDLE
flat out float corridorDistance;
#endif
noperspective out vec2 offsetPx;
out vec3 viewPosition;

bool clipPlane(float a, float b, inout float first, inout float last) {
    if (a < 0.0 && b < 0.0) return false;
    if (a < 0.0) first = max(first, a / (a - b));
    if (b < 0.0) last = min(last, a / (a - b));
    return first < last;
}

void main() {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    bool atEnd = (gl_VertexID & 2) != 0;
    float opacity = 1.0;
    float arrowArm = treatment.w;
#ifdef DRAW_BUNDLE
    int pieces = 3 * stepsPerLeg;
    int part = gl_InstanceID % pieces;
    int endPart = part + 1;
    bool bridgeArrow = bridgeArrows && gl_InstanceID >= pieces;
    if (bridgeArrow) {
        // The two chevrons share the sampled curve with the stroke. Place
        // one on either side of the bridge center so nearby nodes can occlude
        // the middle of a corridor without removing its only arrow.
        int arm = gl_InstanceID - pieces;
        part = stepsPerLeg + (arm < 2 ? stepsPerLeg / 4 : 3 * stepsPerLeg / 4);
        endPart = part - stepsPerLeg / 4;
        arrowArm = (arm & 1) == 0 ? -1.0 : 1.0;
    }
    float rank = bridgeArrow ? 0.0 : float(gl_InstanceID / pieces);
    corridorDistance = bundleDetail.x;
    opacity = clamp((bundleDetail.y - rank) / REVEAL_STRANDS, 0.0, 1.0) * mix(1.0, 0.82, bundleDetail.x);
    vec3 a = (view * vec4(bundlePoint(part), 1.0)).xyz;
    vec3 b = (view * vec4(bundlePoint(endPart), 1.0)).xyz;
#else
    vec3 a = (view * vec4(fromPosition, 1.0)).xyz;
    vec3 b = (view * vec4(toPosition, 1.0)).xyz;
#endif
    vec4 p = projection * vec4(a, 1.0);
    vec4 q = projection * vec4(b, 1.0);
    bool arrow = arrowArm != 0.0;
    float halfWidth = colorWidth.w * 0.5;
    float extent = halfWidth + localWidth + (!arrow && treatment.y > 0.0 ? 2.5 : 0.5);
    // Clip before dividing by w. Leave room for stroke coverage and arrow arms.
    vec2 margin = vec2(1.0) + pixelSize * (extent + (arrow ? 9.0 : 0.0));
    float first = 0.0, last = 1.0;
    if (!clipPlane(p.w + p.z, q.w + q.z, first, last) ||
        !clipPlane(p.w - p.z, q.w - q.z, first, last) ||
        !clipPlane(p.w * margin.x + p.x, q.w * margin.x + q.x, first, last) ||
        !clipPlane(p.w * margin.x - p.x, q.w * margin.x - q.x, first, last) ||
        !clipPlane(p.w * margin.y + p.y, q.w * margin.y + q.y, first, last) ||
        !clipPlane(p.w * margin.y - p.y, q.w * margin.y - q.y, first, last) ||
        (arrow && first > 0.0)) return;

    vec4 start = mix(p, q, first), end = mix(p, q, last);
    vec2 startPx = start.xy / (start.w * pixelSize);
    vec2 delta = end.xy / (end.w * pixelSize) - startPx;
    float span = length(delta);
#ifdef DRAW_BUNDLE
    if (span < 0.05) return;
#else
    if (span < 0.35) return;
#endif
    if (arrow) {
        vec2 back = delta / span;
        float arrowLength = min(span, 8.0);
        delta = (back + arrowArm * 0.46 * vec2(-back.y, back.x)) * arrowLength;
        span = length(delta);
        end = vec4((startPx + delta) * pixelSize * start.w, start.zw);
    }

    vec2 direction = delta / span;
    // Use the screen axis for dash phase so clipping cannot restart the pattern.
    float phase = dot(startPx, direction);
    float dash = arrow ? 0.0 : treatment.z * smoothstep(3.0, 11.0, span);
    float side = (gl_VertexID & 1) != 0 ? extent : -extent;
    vec4 position = atEnd ? end : start;
    vec2 join = direction;
#ifdef DRAW_BUNDLE
    if (!arrow && treatment.z > 0.0) {
        vec4 origin = viewProjection * vec4(fromPosition, 1.0);
        vec4 successor = viewProjection * vec4(bundlePoint(1), 1.0);
        vec2 initial = projectPixel(successor) - projectPixel(origin);
        vec2 dashAxis = length(initial) > 0.35 ? normalize(initial) : direction;
        phase = arcPhase(part, dashAxis, startPx, p);
        dash = treatment.z;
    }
    int step = atEnd ? part + 1 : part;
    if (!arrow && step > 0 && step < pieces && (atEnd ? last == 1.0 : first == 0.0)) {
        vec4 before = atEnd ? p : viewProjection * vec4(bundlePoint(step - 1), 1.0);
        vec4 after = atEnd ? viewProjection * vec4(bundlePoint(step + 1), 1.0) : q;
        join = screenJoin(before, atEnd ? q : p, after, direction);
    }
#endif
    position.xy += vec2(-join.y, join.x) * side * pixelSize * position.w;
    gl_Position = position;
    viewPosition = mix(a, b, atEnd && !arrow ? last : first);
    stroke = vec4(colorWidth.rgb, halfWidth);
    finish = vec3(treatment.x * opacity, arrow ? 0.0 : treatment.y * opacity, dash);
    offsetPx = vec2(phase + (atEnd ? span : 0.0), side);
}
)glsl";

constexpr std::string_view FragmentShader = R"glsl(#version 450 core
layout(location = 3) uniform vec4 fadeRange;
layout(location = 7) uniform vec2 corridorGain;
layout(location = 11) uniform float localWidth;

flat in vec4 stroke;
flat in vec3 finish;
#ifdef DRAW_BUNDLE
flat in float corridorDistance;
#endif
noperspective in vec2 offsetPx;
in vec3 viewPosition;
out vec4 fragColor;

void main() {
    float across = abs(offsetPx.y);
    float distance = length(viewPosition);
    float halfWidth = stroke.w + localWidth * (1.0 - smoothstep(8.0, 24.0, distance));
    float core = clamp(halfWidth + 0.5 - across, 0.0, 1.0) * finish.x;
    float halo = finish.y * (1.0 - smoothstep(halfWidth, halfWidth + 2.5, across));
    float dash = 1.0;
    if (finish.z > 0.0) {
        float phase = abs(mod(offsetPx.x + 5.0, 10.0) - 5.0);
        dash = mix(1.0, clamp(3.25 - phase, 0.0, 1.0), finish.z);
    }
    float fade = smoothstep(fadeRange.x, fadeRange.y, distance);
    float distant = fadeRange.z > 0.0 ? smoothstep(fadeRange.z, fadeRange.w, distance) : 0.0;
    // Distant background wires overlap heavily. Reduce their contribution
    // and bound the color that even a fully overlapping bundle can reach.
    float distantOpacity = 0.15;
#ifdef DRAW_BUNDLE
    // The distant pass submits only a small sample of a crowded corridor.
    // Keep that sample legible while retaining the same SDR color ceiling.
    distantOpacity = mix(distantOpacity, 0.56, corridorDistance);
#endif
    fade *= mix(1.0, distantOpacity, distant);
    fragColor = vec4(stroke.rgb * (corridorGain.x * mix(1.0, 0.66, distant)),
                     (core + halo * (1.0 - core)) * dash * fade * corridorGain.y);
}
)glsl";

pxVec3f Tint(pxColorRgba color) {
    return pxVec3f(color.r, color.g, color.b) / 255.0f;
}

bool IsRestriction(std::string_view type) {
    return type == "incompatible" || type == "requires" || type == "requires-theme" ||
        type == "requires-scoped-value" || type == "removes-property";
}

void ConfigureStrokeAttributes(GLuint array, std::size_t start) {
    glVertexArrayBindingDivisor(array, 0, 1);
    glVertexArrayAttribFormat(array, 0, 3, GL_FLOAT, GL_FALSE, static_cast<GLuint>(start + offsetof(EdgeSegment, from)));
    glVertexArrayAttribFormat(array, 1, 3, GL_FLOAT, GL_FALSE, static_cast<GLuint>(start + offsetof(EdgeSegment, to)));
    const auto style = start + offsetof(EdgeSegment, style);
    glVertexArrayAttribFormat(array, 2, 4, GL_FLOAT, GL_FALSE, static_cast<GLuint>(style + offsetof(EdgeStyle, colorWidth)));
    glVertexArrayAttribFormat(array, 3, 4, GL_FLOAT, GL_FALSE, static_cast<GLuint>(style + offsetof(EdgeStyle, treatment)));
    for (GLuint attribute = 0; attribute < 4; ++attribute) {
        glVertexArrayAttribBinding(array, attribute, 0);
        glEnableVertexArrayAttrib(array, attribute);
    }
}
}  // namespace

BundleDetail BundleDetailAt(const BundleCorridor& corridor, const pixie::View& view, EdgeLayer layer) {
    const auto from = pxVec3(view.ViewMatrix() * glm::dvec4(pxVec3(corridor.exit), 1.0));
    const auto to = pxVec3(view.ViewMatrix() * glm::dvec4(pxVec3(corridor.entry), 1.0));
    const auto segment = to - from;
    const auto lengthSquared = glm::dot(segment, segment);
    const auto closest = std::clamp(-glm::dot(from, segment) / std::max(1e-12, lengthSquared), 0.0, 1.0);
    const auto distance = glm::length(from + segment * closest) /
        (view.ProjectionMatrix()[1][1] * std::tan(glm::radians(26.0)));
    const auto near = static_cast<double>(corridor.fullDetailDistance);
    const float distantFraction = static_cast<float>(glm::smoothstep(near, near * 2.5, distance));
    const auto count = static_cast<float>(corridor.count);
    const auto visible = layer == EdgeLayer::Incident ? count :
        std::lerp(count, std::min(count, FarStrands), distantFraction * (2.0f - distantFraction));
    const auto limit = visible + RevealBand;
    const auto submitted = std::min(corridor.count, static_cast<std::size_t>(std::ceil(limit)));
    // The revealed strands still share their poles. Bound both the
    // per-strand contribution and the color ceiling as the bundle fills.
    const auto crowding = glm::smoothstep(FarStrands + RevealBand, 600.0f, std::min(count, limit));
    const int steps = distantFraction >= 0.82f ? DistantStepsPerLeg : CloseStepsPerLeg;
    return {distantFraction, limit, std::lerp(1.0f, 0.52f, crowding), std::lerp(1.0f, 0.24f, crowding),
            submitted, steps};
}

pxColorRgba RelationColor(std::string_view type) {
    if (type == "contains") return {100, 138, 180};
    if (type == "co-occurrence") return {248, 210, 133};
    if (type == "association") return {250, 135, 205};
    if (type == "compatible") return {121, 226, 150};
    if (type == "incompatible") return {248, 103, 117};
    if (type == "requires" || type == "requires-theme" || type == "requires-scoped-value") return {250, 204, 94};
    if (type == "prefers") return {186, 147, 255};
    if (type == "preference") return {191, 163, 255};
    if (type == "similar") return {119, 222, 238};
    if (type == "template-condition") return {252, 186, 93};
    if (type == "default" || type == "prefab-default" || type == "fixed") return {111, 223, 179};
    if (type == "allows-value" || type == "allows-interaction-response" || type == "allows-action-complement") return {212, 157, 239};
    if (type == "template-input" || type == "piece-template-property" || type == "uses-property") return {119, 189, 245};
    if (type == "uses-list") return {123, 226, 224};
    if (type == "removes-property") return {252, 145, 159};
    if (type.ends_with("-slot") || type == "member-of" || type == "selects-modesty") return {172, 160, 224};
    return {179, 197, 222};
}

EdgeStyle StructuralEdgeStyle() {
    return {{Tint(RelationColor("contains")), 0.85f}, {0.40f, 0.0f, 0.0f, 0.0f}};
}

EdgeStyle IncidentStructuralEdgeStyle(std::size_t degree) {
    const float crowding = glm::smoothstep(12.0f, 64.0f, static_cast<float>(degree));
    const auto base = Tint(RelationColor("contains"));
    const auto color = glm::mix(base, pxVec3f{0.82f, 0.87f, 0.96f}, 0.48f * (1.0f - crowding));
    return {{color, std::lerp(1.85f, 1.10f, crowding)}, {std::lerp(0.80f, 0.53f, crowding), 0.0f, 0.0f, 0.0f}};
}

EdgeStyle RelationEdgeStyle(const VisibleRelation& relation, EdgeLayer layer) {
    const bool authored = relation.origin == RelationOrigin::Authored;
    float width = authored ? 1.15f : 0.9f;
    float opacity = authored ? 0.57f : 0.32f;
    float light = authored ? 0.83f : 0.67f;
    if (layer == EdgeLayer::Incident) {
        width = 1.55f;
        opacity = 0.68f;
        light = 0.86f;
    } else if (layer == EdgeLayer::Highlight) {
        width = 2.1f;
        opacity = 0.87f;
        light = 0.98f;
    }
    float halo = 0.0f;
    if (relation.intensity) {
        const float score = static_cast<float>(*relation.intensity);
        width += glm::mix(-0.25f, 0.75f, score);
        light = std::min(1.0f, light * glm::mix(0.60f, 1.29f, score));
        halo = 0.14f * std::clamp((score - 0.75f) * 4.0f, 0.0f, 1.0f);
    }
    return {{Tint(RelationColor(relation.type)) * light, width},
            {opacity, halo, IsRestriction(relation.type) ? 1.0f : 0.0f, 0.0f}};
}

EdgeStyle WeightedEdgeStyle(EdgeStyle style, double weight) {
    const auto strength = static_cast<float>(std::clamp(std::abs(weight), 0.0, 1.0));
    const auto peak = std::max({style.colorWidth.r, style.colorWidth.g, style.colorWidth.b, 0.01f});
    const auto rgb = glm::vec3(style.colorWidth) * std::min(1.0f / peak, 1.0f + 0.12f * strength);
    style.colorWidth = {rgb, std::min(3.0f, style.colorWidth.w + 0.9f * strength)};
    style.treatment.y = std::max(style.treatment.y, 0.24f * strength);
    return style;
}

void AddEdgeArrow(std::vector<EdgeSegment>& segments, pxVec3 approach, pxVec3 target, double radius, EdgeStyle style) {
    const auto axis = approach - target;
    const auto length = glm::length(axis);
    if (length <= radius) return;
    const auto tip = target + axis * (radius / length);
    style.treatment.y = style.treatment.z = 0.0f;
    for (const float arm : {-1.0f, 1.0f}) {
        style.treatment.w = arm;
        segments.push_back({pxVec3f(tip), pxVec3f(approach), style});
    }
}

pxVec3 AddEdgeLoop(std::vector<EdgeSegment>& segments, pxVec3 center, double radius, EdgeStyle style) {
    constexpr int steps = 16;
    constexpr pxVec3 up(0, 0.8, 0.6);
    constexpr pxVec3 right(1, 0, 0);
    const auto loopRadius = std::max(1.25, radius * 1.65);
    auto previous = center, approach = center;
    for (int step = 1; step <= steps; ++step) {
        const auto angle = step * (2.0 * std::numbers::pi / steps);
        const auto point = step == steps ? center :
            center + loopRadius * (right * std::sin(angle) + up * (1.0 - std::cos(angle)));
        segments.push_back({pxVec3f(previous), pxVec3f(point), style});
        if (step == steps - 2) approach = point;
        previous = point;
    }
    return approach;
}

EdgeBuffer::~EdgeBuffer() { Reset(); }

void EdgeBuffer::Reset() {
    if (buffer_) glDeleteBuffers(1, &buffer_);
    buffer_ = 0;
    count_ = 0;
}

void EdgeBuffer::Upload(std::span<const EdgeSegment> segments) {
    if (segments.empty()) {
        Reset();
        return;
    }
    if (segments.size() > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max()))
        throw std::runtime_error("Too many graph edge segments");
    if (!buffer_) glCreateBuffers(1, &buffer_);
    glNamedBufferData(buffer_, segments.size_bytes(), segments.data(), GL_STATIC_DRAW);
    if (!buffer_ || glGetError() != GL_NO_ERROR) throw std::runtime_error("Cannot upload graph edges");
    count_ = static_cast<GLsizei>(segments.size());
}

EdgePass::EdgePass() {
    if (!program_.Create("Graph edge strokes", VertexShader, FragmentShader))
        throw std::runtime_error("Cannot create the graph edge pass");
    std::string vertex(VertexShader);
    vertex.insert(vertex.find('\n') + 1, "#define DRAW_BUNDLE\n#define DISTANT_LEG_STEPS " + std::to_string(DistantStepsPerLeg) +
        "\n#define REVEAL_STRANDS " + std::to_string(RevealBand) + "\n");
    std::string fragment(FragmentShader);
    fragment.insert(fragment.find('\n') + 1, "#define DRAW_BUNDLE\n");
    if (!bundleProgram_.Create("Bundled graph edges", vertex, fragment))
        throw std::runtime_error("Cannot create the graph bundle pass");
    glCreateVertexArrays(1, &array_);
    ConfigureStrokeAttributes(array_, 0);
    glCreateVertexArrays(1, &bundleArray_);
    ConfigureStrokeAttributes(bundleArray_, offsetof(BundleStrand, edge));
    glVertexArrayAttribFormat(bundleArray_, 4, 3, GL_FLOAT, GL_FALSE, offsetof(BundleStrand, lane));
    glVertexArrayAttribBinding(bundleArray_, 4, 0);
    glEnableVertexArrayAttrib(bundleArray_, 4);
}

EdgePass::~EdgePass() {
    glDeleteVertexArrays(1, &array_);
    glDeleteVertexArrays(1, &bundleArray_);
    program_.Destroy();
    bundleProgram_.Destroy();
}

EdgeBundles::~EdgeBundles() {
    if (buffer_) glDeleteBuffers(1, &buffer_);
}

void EdgeBundles::Upload(std::span<const BundleStrand> strands, std::vector<BundleCorridor> corridors) {
    if (strands.empty()) {
        if (buffer_) glDeleteBuffers(1, &buffer_);
        buffer_ = 0;
    } else {
        if (strands.size() > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max() / MaxCurveSegments))
            throw std::runtime_error("Too many graph bundle strands");
        if (!buffer_) glCreateBuffers(1, &buffer_);
        glNamedBufferData(buffer_, strands.size_bytes(), strands.data(), GL_STATIC_DRAW);
        if (!buffer_ || glGetError() != GL_NO_ERROR) throw std::runtime_error("Cannot upload graph bundles");
    }
    corridors_ = std::move(corridors);
}

void EdgePass::Draw(const pixie::View& view, std::span<const EdgeBuffer* const> base,
                    const EdgeBuffer& incident, const EdgeBuffer& highlight,
                    std::span<const EdgeBuffer* const> outlines, const EdgeBuffer* selectedOutline,
                    EdgeBundles::DrawBuffer bundles, EdgeBundles::DrawBuffer incidentBundles,
                    EdgeBundles::DrawBuffer highlightBundle, bool directedHighlight) const {
    const auto size = view.Viewport();
    if (size.width <= 0 || size.height <= 0) return;
    const glm::mat4 camera(view.ViewMatrix()), projection(view.ProjectionMatrix());
    const auto id = program_.Id();
    const auto setView = [&](GLuint program) {
        glProgramUniformMatrix4fv(program, 0, 1, GL_FALSE, &camera[0][0]);
        glProgramUniformMatrix4fv(program, 1, 1, GL_FALSE, &projection[0][0]);
        glProgramUniform2f(program, 2, 2.0f / size.width, 2.0f / size.height);
    };
    setView(id);
    glProgramUniform2f(id, 7, 1.0f, 1.0f);
    glProgramUniform1f(id, 11, 0.0f);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(id);
    glBindVertexArray(array_);
    const auto draw = [this](const EdgeBuffer& buffer) {
        glVertexArrayVertexBuffer(array_, 0, buffer.buffer_, 0, sizeof(EdgeSegment));
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, buffer.count_);
    };
    if (!outlines.empty() || (selectedOutline && !selectedOutline->Empty())) {
        glProgramUniform4f(id, 3, -1.0f, 0.0f, 0.0f, 0.0f);
        for (const auto* buffer : outlines) draw(*buffer);
        if (selectedOutline && !selectedOutline->Empty()) draw(*selectedOutline);
    }
    const bool inspecting = !highlight.Empty() || !highlightBundle.corridors.empty();
    const auto drawBundles = [&](EdgeBundles::DrawBuffer group, const glm::vec4& fade, EdgeLayer layer) {
        if (group.corridors.empty()) return;
        const auto curved = bundleProgram_.Id();
        setView(curved);
        const glm::mat4 viewProjection(view.ViewProjection());
        glProgramUniformMatrix4fv(curved, 9, 1, GL_FALSE, &viewProjection[0][0]);
        glProgramUniform4fv(curved, 3, 1, &fade.x);
        const bool selected = layer == EdgeLayer::Highlight;
        const bool arrows = selected && directedHighlight;
        glProgramUniform1i(curved, 10, arrows);
        glUseProgram(curved);
        glBindVertexArray(bundleArray_);
        for (const auto& corridor : group.corridors) {
            const auto detail = selected ? BundleDetail{0.0f, RevealBand, 1.0f, 1.0f,
                corridor.count, CloseStepsPerLeg} : BundleDetailAt(corridor, view, layer);
            const int segments = 3 * detail.stepsPerLeg + (arrows ? 4 : 0);
            glVertexArrayVertexBuffer(bundleArray_, 0, group.buffer,
                static_cast<GLintptr>(corridor.first * sizeof(BundleStrand)), sizeof(BundleStrand));
            glVertexArrayBindingDivisor(bundleArray_, 0, segments);
            glProgramUniform2f(curved, 7, detail.colorScale, detail.opacityScale);
            glProgramUniform3fv(curved, 4, 1, &corridor.exit.x);
            glProgramUniform3fv(curved, 5, 1, &corridor.entry.x);
            glProgramUniform2f(curved, 6, detail.distantFraction, detail.strandLimit);
            glProgramUniform1i(curved, 8, detail.stepsPerLeg);
            glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(detail.submitted * segments));
        }
        glBindVertexArray(array_);
        glUseProgram(id);
    };
    if (!inspecting) {
        if (!base.empty()) {
            glProgramUniform1f(id, 11, 0.225f);
            glProgramUniform4f(id, 3, 1.1f, 12.0f, 64.0f, 158.0f);
            for (const auto* buffer : base) draw(*buffer);
            glProgramUniform1f(id, 11, 0.0f);
        }
        drawBundles(bundles, {3.0f, 24.0f, 64.0f, 158.0f}, EdgeLayer::Base);
        if (!incident.Empty()) {
            glProgramUniform4f(id, 3, 0.8f, 6.0f, 0.0f, 0.0f);
            draw(incident);
        }
        drawBundles(incidentBundles, {1.5f, 15.0f, 0.0f, 0.0f}, EdgeLayer::Incident);
    }
    drawBundles(highlightBundle, {0.55f, 7.0f, 0.0f, 0.0f}, EdgeLayer::Highlight);
    if (!highlight.Empty()) {
        glProgramUniform2f(id, 7, 1.0f, 1.0f);
        glProgramUniform4f(id, 3, 0.55f, 7.0f, 0.0f, 0.0f);
        draw(highlight);
    }
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}
}  // namespace explorer
