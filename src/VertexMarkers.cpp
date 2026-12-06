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
layout(location = 0) uniform mat4 view;
layout(location = 1) uniform mat4 projection;
layout(location = 2) uniform vec2 pixelSize;
layout(location = 3) uniform uint selected;

flat out vec3 center;
flat out float radius;
flat out vec3 tint;
flat out uint highlighted;
out vec2 raySlope;

void main() {
    center = (view * vec4(sphere.xyz, 1.0)).xyz;
    radius = sphere.w;
    tint = color;
    highlighted = uint(vertex == selected);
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
layout(location = 1) uniform mat4 projection;

flat in vec3 center;
flat in float radius;
flat in vec3 tint;
flat in uint highlighted;
in vec2 raySlope;
out vec4 fragColor;

float depthAt(float z) {
    return 0.5 - 0.5 * (projection[2][2] * z + projection[3][2]) / z;
}

void main() {
    vec3 ray = normalize(vec3(raySlope, -1.0));
    vec3 across = cross(ray, center) / radius;
    float radial2 = dot(across, across);
    float radial = sqrt(radial2);
    // Antialias only the coverage of the existing world-space radius.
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
        float limb = 1.0 - smoothstep(0.18, 0.48, max(dot(normal, -ray), 0.0));
        lit = mix(lit, vec3(1.0, 0.82, 0.46), 0.84 * limb);
    }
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
    program_.Destroy();
}

void VertexMarkers::Set(Vertex vertex, const Placement& placement, pxVec3f color) {
    markers_[vertex] = {glm::vec4(pxVec3f(placement.position), static_cast<float>(placement.radius)),
                        color, static_cast<std::uint32_t>(vertex)};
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
    glNamedBufferData(buffer_, BufferBytes(), markers_.data(), GL_DYNAMIC_DRAW);
    glVertexArrayVertexBuffer(array_, 0, buffer_, 0, sizeof(Marker));
    glVertexArrayBindingDivisor(array_, 0, 1);
    glVertexArrayAttribFormat(array_, 0, 4, GL_FLOAT, GL_FALSE, offsetof(Marker, sphere));
    glVertexArrayAttribFormat(array_, 1, 3, GL_FLOAT, GL_FALSE, offsetof(Marker, color));
    glVertexArrayAttribIFormat(array_, 2, 1, GL_UNSIGNED_INT, offsetof(Marker, vertex));
    for (GLuint attribute = 0; attribute < 3; ++attribute) {
        glVertexArrayAttribBinding(array_, attribute, 0);
        glEnableVertexArrayAttrib(array_, attribute);
    }
    visible_ = markers_.size();
    if (!array_ || !buffer_ || glGetError() != GL_NO_ERROR) {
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
    glBindVertexArray(array_);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(visible_));
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_BLEND);
}
}  // namespace explorer
