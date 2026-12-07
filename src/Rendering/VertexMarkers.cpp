#include "VertexMarkers.hpp"

#include <chrono>
#include <limits>
#include <stdexcept>

namespace explorer {
namespace {
constexpr std::string_view VertexShader = R"glsl(#version 450 core
layout(location = 0) in vec4 sphere;
layout(location = 1) in vec3 color;
layout(location = 2) in uint vertex;
layout(location = 3) in uint markerShape;
layout(location = 0) uniform mat4 view;
layout(location = 1) uniform mat4 projection;
layout(location = 2) uniform vec2 pixelSize;
layout(location = 3) uniform uint selected;
layout(std430, binding = 0) readonly buffer MarkerSelection {
    uint roles[];
};

flat out vec3 center;
flat out float radius;
flat out vec3 tint;
flat out uint highlighted;
flat out uint shape;
flat out uint dimmed;
out vec2 raySlope;

void main() {
    center = (view * vec4(sphere.xyz, 1.0)).xyz;
    radius = sphere.w;
    tint = color;
    shape = markerShape;
    highlighted = uint(vertex == selected);
    dimmed = uint(selected != 0xffffffffu && roles[vertex] == 0u);
    float d = -center.z;
    float r2 = radius * radius;
    vec2 lens = vec2(projection[0][0], projection[1][1]);
    vec2 lo = vec2(-1.0), hi = vec2(1.0);
    float nearClip = projection[3][2] / (projection[2][2] - 1.0);
    if (d + radius <= nearClip) {
        lo = hi = vec2(1.0);
    } else if (d > radius) {
        // Tangent rays give the projected bounds, including off-axis spheres.
        float denom = d * d - r2;
        vec2 tangent = radius * sqrt(center.xy * center.xy + denom);
        lo = max((center.xy * d - tangent) / denom * lens - pixelSize, -1.0);
        hi = min((center.xy * d + tangent) / denom * lens + pixelSize, 1.0);
        hi = max(hi, lo);
    } else {
        // A sphere crossing the eye plane has no finite projected bounds.
        // Reject spheres outside a side plane before using the viewport.
        vec2 side = abs(center.xy) * lens - d;
        if (any(greaterThan(side, radius * sqrt(lens * lens + 1.0)))) lo = hi = vec2(1.0);
    }
    vec2 corner = vec2(gl_VertexID & 1, (gl_VertexID >> 1) & 1);
    vec2 ndc = mix(lo, hi, corner);
    raySlope = ndc / lens;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)glsl";

constexpr std::string_view FragmentShader = R"glsl(#version 450 core
layout(location = 0) uniform mat4 view;
layout(location = 1) uniform mat4 projection;

flat in vec3 center;
flat in float radius;
flat in vec3 tint;
flat in uint highlighted;
flat in uint shape;
flat in uint dimmed;
in vec2 raySlope;
out vec4 fragColor;

float depthAt(float z) {
    return 0.5 - 0.5 * (projection[2][2] * z + projection[3][2]) / z;
}

// World-space unit solids inscribed in the stock marker's bounding sphere.
const float PrismHeight = 0.475;
const float PrismApothem = 0.88 * 0.866025404;

bool ClipPlane(vec3 origin, vec3 direction, vec3 normal, float bound,
               inout float enter, inout float exit, inout vec3 nearNormal, inout vec3 farNormal) {
    float offset = bound - dot(normal, origin);
    float slope = dot(normal, direction);
    if (abs(slope) < 1e-7) return offset >= 0.0;
    float t = offset / slope;
    if (slope < 0.0 && t > enter) { enter = t; nearNormal = normal; }
    if (slope > 0.0 && t < exit) { exit = t; farNormal = normal; }
    return enter <= exit;
}

bool HitPolyhedron(vec2 slope, mat3 basis, vec3 origin, out float depth, out vec3 normal, out vec3 surface) {
    vec3 ray = normalize(vec3(slope, -1.0));
    vec3 direction = transpose(basis) * ray;
    float enter = -1e10, exit = 1e10;
    vec3 nearNormal = vec3(0.0), farNormal = vec3(0.0);
    for (int i = 0; i < 8; ++i) {
        vec3 plane;
        float bound;
        if (shape == 1u) {
            if (i < 6) {
                float angle = (float(i) + 0.5) * 1.047197551;
                plane = vec3(cos(angle), 0.0, sin(angle));
                bound = PrismApothem;
            } else {
                plane = vec3(0.0, i == 6 ? -1.0 : 1.0, 0.0);
                bound = PrismHeight;
            }
        } else {
            plane = vec3(ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1) * 2 - 1);
            bound = 1.0;
        }
        if (!ClipPlane(origin, direction, plane, bound, enter, exit, nearNormal, farNormal)) return false;
    }
    depth = enter > 0.0 ? depthAt(ray.z * radius * enter) : -1.0;
    bool back = depth < 0.0;
    if (back) {
        if (exit <= 0.0) return false;
        depth = depthAt(ray.z * radius * exit);
    }
    normal = normalize(basis * (back ? -farNormal : nearNormal));
    surface = ray * (back ? exit : enter) - center / radius;
    return depth >= 0.0 && depth <= 1.0;
}

bool HitsShape(vec2 slope, mat3 basis, vec3 origin) {
    float depth;
    vec3 normal, surface;
    return HitPolyhedron(slope, basis, origin, depth, normal, surface);
}

float Silhouette(mat3 basis, vec3 origin, vec2 pixelX, vec2 pixelY, float width) {
    const vec2 directions[8] = vec2[8](
        vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0),
        vec2(0.7071, 0.7071), vec2(-0.7071, 0.7071),
        vec2(-0.7071, -0.7071), vec2(0.7071, -0.7071));
    float rim = 0.0;
    // All tests use the plane intersection for the entire solid. An edge
    // between adjacent faces is an interior hit. Only a silhouette can miss.
    for (int i = 0; i < 8; ++i) {
        vec2 offset = width * (directions[i].x * pixelX + directions[i].y * pixelY);
        if (!HitsShape(raySlope + offset, basis, origin)) {
            if (!HitsShape(raySlope + 0.68 * offset, basis, origin)) return 1.0;
            rim = 0.54;
        }
    }
    return rim;
}

// Tint the visible face so a cropped or partially hidden marker still reads
// as selected. The brighter silhouette uses the same coverage and depth.
vec3 SelectedColor(vec3 lit, float diffuse, float rim) {
    vec3 amber = vec3(1.0, 0.55, 0.065) * clamp(diffuse, 0.67, 1.0);
    vec3 gold = vec3(1.0, 0.76, 0.22);
    return mix(mix(lit, amber, 0.84), gold, rim);
}

void DrawPolyhedron() {
    mat3 basis = mat3(view);
    vec3 origin = transpose(basis) * (-center / radius);
    vec2 dx = 0.26 * dFdx(raySlope), dy = 0.26 * dFdy(raySlope);
    float depth;
    vec3 normal;
    vec3 surface;
    bool hitCenter = HitPolyhedron(raySlope, basis, origin, depth, normal, surface);
    float coverage = 0.0;
    float nearest = 1.0;
    vec3 closestNormal = vec3(0.0);
    vec3 closestSurface = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        vec2 offset = ((i & 1) == 0 ? -dx : dx) + ((i & 2) == 0 ? -dy : dy);
        float sampleDepth;
        vec3 sampleNormal;
        vec3 sampleSurface;
        if (HitPolyhedron(raySlope + offset, basis, origin, sampleDepth, sampleNormal, sampleSurface)) {
            coverage += 0.25;
            if (sampleDepth <= nearest) {
                nearest = sampleDepth;
                closestNormal = sampleNormal;
                closestSurface = sampleSurface;
            }
        }
    }
    if (coverage == 0.0) discard;
    if (!hitCenter) { depth = nearest; normal = closestNormal; surface = closestSurface; }
    gl_FragDepth = depth;
    vec3 ray = normalize(vec3(raySlope, -1.0));
    // Start with the same key and fill used for terminal spheres.
    const vec3 key = normalize(vec3(-0.52, 0.62, 0.73));
    const vec3 fill = normalize(vec3(0.64, -0.34, 0.41));
    float diffuse = 0.58 + 0.48 * max(dot(normal, key), 0.0)
                         + 0.14 * max(dot(normal, fill), 0.0);
    float sheen = 0.23 * pow(max(dot(normal, normalize(key - ray)), 0.0), 11.0);
    const vec3 softKey = normalize(vec3(-0.62, 0.72, 0.40));
    const vec3 gradientAxis = normalize(vec3(-0.53, 0.76, 0.32));
    float faceLight = max(0.0, dot(normal, softKey));
    float faceGradient = smoothstep(-0.76, 0.83, dot(surface, gradientAxis));
    float faceShade = diffuse * mix(0.87, 1.18, faceLight) * mix(0.81, 1.17, faceGradient);
    vec3 lit = mix(tint * faceShade, vec3(1.0), sheen);

    // Probe within 1.85 framebuffer pixels toward the key light. Only a
    // silhouette misses the entire solid. A transition between faces still hits.
    vec2 keyScreen = normalize(softKey.xy);
    vec2 pixelX = dx / 0.26, pixelY = dy / 0.26;
    vec2 pixelTowardKey = keyScreen.x * pixelX + keyScreen.y * pixelY;
    float directionalRim = 0.0;
    for (int i = 0; i < 3; ++i) {
        float step = 0.65 + 0.60 * float(i);
        if (!HitsShape(raySlope + pixelTowardKey * step, basis, origin))
            directionalRim += i == 0 ? 0.48 : i == 1 ? 0.32 : 0.20;
    }
    vec3 rimTint = mix(tint, vec3(0.94), 0.49);
    lit = clamp(mix(lit, rimTint, 0.57 * directionalRim), 0.0, 1.0);

    bool prism = shape == 1u;
    if (highlighted != 0u) {
        float rim = Silhouette(basis, origin, pixelX, pixelY, 4.3);
        lit = SelectedColor(lit, diffuse, rim);
    } else {
        float rim = Silhouette(basis, origin, pixelX, pixelY, prism ? 3.1 : 1.55);
        rimTint = mix(tint, vec3(0.98), prism ? 0.72 : 0.57);
        lit = mix(lit, rimTint, rim * (prism ? 0.88 : 0.52));
    }
    if (dimmed != 0u) lit *= 0.45;
    fragColor = vec4(lit, coverage);
}

void main() {
    if (shape != 0u) {
        DrawPolyhedron();
        return;
    }
    vec3 ray = normalize(vec3(raySlope, -1.0));
    vec3 across = cross(ray, center) / radius;
    float radial2 = dot(across, across);
    float radial = sqrt(radial2);
    // Antialias only the coverage of the existing world-space radius.
    float pixelSlope = length(vec2(dFdx(radial), dFdy(radial)));
    float edge = clamp(0.5 * fwidth(radial), 0.001, 0.8);
    float coverage = 1.0 - smoothstep(1.0 - edge, 1.0 + edge, radial);
    if (coverage <= 0.0) discard;

    // Intersect the same sphere as the CPU picker and write surface depth so
    // markers occlude one another and intersect the graph wires in 3D.
    float along = dot(ray, center);
    float offset = radius * sqrt(max(0.0, 1.0 - radial2));
    float distance = along - offset;
    float depth = distance > 0.0 ? depthAt(ray.z * distance) : -1.0;
    bool back = depth < 0.0;
    if (back) {
        distance = along + offset;
        if (distance <= 0.0) discard;
        depth = depthAt(ray.z * distance);
    }
    if (depth < 0.0 || depth > 1.0) discard;
    gl_FragDepth = depth;

    vec3 normal = normalize(ray * distance - center);
    if (back) normal = -normal;
    const vec3 key = normalize(vec3(-0.52, 0.62, 0.73));
    const vec3 fill = normalize(vec3(0.64, -0.34, 0.41));
    float diffuse = 0.58 + 0.48 * max(dot(normal, key), 0.0)
                         + 0.14 * max(dot(normal, fill), 0.0);
    float sheen = 0.23 * pow(max(dot(normal, normalize(key - ray)), 0.0), 11.0);
    vec3 lit = mix(tint * diffuse, vec3(1.0), sheen);
    if (highlighted != 0u) {
        float inset = max(0.0, 1.0 - radial) / max(pixelSlope, 1e-5);
        float rim = 1.0 - smoothstep(2.2, 4.0, inset);
        lit = SelectedColor(lit, diffuse, rim);
    }
    if (dimmed != 0u) lit *= 0.45;
    fragColor = vec4(lit, coverage);
}
)glsl";

using Clock = std::chrono::steady_clock;
double Elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
}  // namespace

VertexMarkers::~VertexMarkers() {
    glDeleteVertexArrays(1, &array_);
    glDeleteBuffers(1, &buffer_);
    glDeleteBuffers(1, &selectionBuffer_);
    program_.Destroy();
}

void VertexMarkers::Set(Vertex vertex, const Placement& placement, pxVec3f color, const Node& node) {
    markers_[vertex] = {glm::vec4(pxVec3f(placement.position), static_cast<float>(placement.radius)),
                        color, static_cast<std::uint32_t>(vertex), ShapeOf(node)};
}

void VertexMarkers::Move(Vertex vertex, pxVec3 position) {
    auto& sphere = markers_[vertex].sphere;
    sphere = glm::vec4(pxVec3f(position), sphere.w);
}

void VertexMarkers::Create() {
    if (markers_.size() > static_cast<std::size_t>(std::numeric_limits<GLsizei>::max()) ||
        !program_.Create("Graph vertex markers", VertexShader, FragmentShader)) {
        throw std::runtime_error("Cannot create the graph vertex pass");
    }
    glCreateVertexArrays(1, &array_);
    glCreateBuffers(1, &buffer_);
    glNamedBufferData(buffer_, markers_.size() * sizeof(Marker), markers_.data(), GL_DYNAMIC_DRAW);
    glCreateBuffers(1, &selectionBuffer_);
    glNamedBufferData(selectionBuffer_, markers_.size() * sizeof(std::uint32_t), nullptr, GL_DYNAMIC_DRAW);
    glVertexArrayVertexBuffer(array_, 0, buffer_, 0, sizeof(Marker));
    glVertexArrayBindingDivisor(array_, 0, 1);
    glVertexArrayAttribFormat(array_, 0, 4, GL_FLOAT, GL_FALSE, offsetof(Marker, sphere));
    glVertexArrayAttribFormat(array_, 1, 3, GL_FLOAT, GL_FALSE, offsetof(Marker, color));
    glVertexArrayAttribIFormat(array_, 2, 1, GL_UNSIGNED_INT, offsetof(Marker, vertex));
    glVertexArrayAttribIFormat(array_, 3, 1, GL_UNSIGNED_INT, offsetof(Marker, shape));
    for (GLuint attribute = 0; attribute < 4; ++attribute) {
        glVertexArrayAttribBinding(array_, attribute, 0);
        glEnableVertexArrayAttrib(array_, attribute);
    }
    visible_ = markers_.size();
    if (!array_ || !buffer_ || !selectionBuffer_ || glGetError() != GL_NO_ERROR) {
        throw std::runtime_error("Cannot upload the graph vertex instances");
    }
}

void VertexMarkers::Update(std::span<const Vertex> representatives, ScaleRenderTrace* trace, bool positionsChanged) {
    if (representatives.empty() && visible_ == markers_.size() && !positionsChanged) return;
    const auto begin = Clock::now();
    std::span<const Marker> instances = markers_;
    if (!representatives.empty()) {
        visibleMarkers_.clear();
        for (Vertex vertex = 0; vertex < markers_.size(); ++vertex) {
            if (representatives[vertex] == vertex) visibleMarkers_.push_back(markers_[vertex]);
        }
        instances = visibleMarkers_;
    }
    const auto upload = Clock::now();
    visible_ = instances.size();
    glNamedBufferSubData(buffer_, 0, instances.size_bytes(), instances.data());
    if (trace) {
        trace->markersBuildMs += std::chrono::duration<double, std::milli>(upload - begin).count();
        trace->markersUploadMs += Elapsed(upload);
        trace->uploadedBytes += instances.size_bytes();
        ++trace->uploadedBatches;
    }
}

void VertexMarkers::UpdateSelection(std::span<const std::uint32_t> roles, ScaleRenderTrace* trace) {
    if (roles.empty()) return;
    const auto begin = Clock::now();
    glNamedBufferSubData(selectionBuffer_, 0, roles.size_bytes(), roles.data());
    if (trace) {
        trace->markersUploadMs += Elapsed(begin);
        trace->uploadedBytes += roles.size_bytes();
        ++trace->uploadedBatches;
    }
}

void VertexMarkers::Draw(const pixie::View& view, Vertex selected) const {
    const auto size = view.Viewport();
    if (!visible_ || size.width <= 0 || size.height <= 0) return;
    const glm::mat4 camera(view.ViewMatrix()), projection(view.ProjectionMatrix());
    glProgramUniformMatrix4fv(program_.Id(), 0, 1, GL_FALSE, &camera[0][0]);
    glProgramUniformMatrix4fv(program_.Id(), 1, 1, GL_FALSE, &projection[0][0]);
    glProgramUniform2f(program_.Id(), 2, 2.0f / size.width, 2.0f / size.height);
    glProgramUniform1ui(program_.Id(), 3, static_cast<GLuint>(selected));
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(program_.Id());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, selectionBuffer_);
    glBindVertexArray(array_);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(visible_));
    glBindVertexArray(0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glUseProgram(0);
    glDisable(GL_BLEND);
}
}  // namespace explorer
