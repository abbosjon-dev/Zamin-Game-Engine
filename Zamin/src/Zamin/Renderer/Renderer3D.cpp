#include "Zamin/Renderer/Renderer3D.h"
#include "Zamin/Renderer/TextureStreaming.h"
#include "Zamin/Renderer/Quality.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Renderer/Renderer.h"
#include "Zamin/Renderer/Shader.h"
#include "Zamin/Renderer/Framebuffer.h"
#include "Zamin/Renderer/TerrainSurface.h"
#include "Zamin/Renderer/FoliageBatch.h"
#include "Zamin/Renderer/WorldHLODBatch.h"
#include "Zamin/Renderer/Buffer.h"
#include "Zamin/Renderer/ViewFrame.h"
#include "Zamin/Renderer/LightClusters.h"
#include "Zamin/Renderer/GPULightClusters.h"
#include "Zamin/Renderer/LocalShadows.h"
#include "Zamin/Renderer/OcclusionCulling.h"
#include "Zamin/Renderer/RenderGraph.h"
#include "Zamin/Renderer/Renderer2D.h"
#include "Zamin/Asset/AsyncLoader.h"

#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstddef>
#include <cmath>
#include <functional>
#include <unordered_map>

namespace Zamin {

    namespace {

        const char* s_MeshVS = R"(#version 410 core
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
#ifdef SKINNED
layout(location = 3) in ivec4 a_Joints;
layout(location = 4) in vec4 a_Weights;
uniform mat4 u_Joints[MAX_JOINTS];
#endif

// Instanced draws take the transform, normal matrix and entity ID per instance.
#ifdef INSTANCED
layout(location = 3) in mat4 a_InstanceModel;
layout(location = 7) in mat3 a_InstanceNormalMatrix;
layout(location = 10) in int a_InstanceEntityID;
// Packed foliage: the instance's HLOD crossfade (0 none; the regular instance buffer leaves it at 0).
layout(location = 11) in float a_InstanceFade;
flat out int v_EntityID;
#define MODEL a_InstanceModel
#define NORMAL_MATRIX a_InstanceNormalMatrix
#define LOD_FADE a_InstanceFade
#else
uniform mat4 u_Model;
uniform mat3 u_NormalMatrix;
uniform float u_LODFade; // foliage HLOD proxies: -1 - t of the crossfade (0 otherwise)
#define MODEL u_Model
#define NORMAL_MATRIX u_NormalMatrix
#define LOD_FADE u_LODFade
#endif
flat out float v_LODFade;

// u_ViewProjection, u_View: the ZaminFrame uniform block (FrameBlockGLSL).

out vec3 v_WorldPos;
out vec3 v_Normal;
out vec2 v_TexCoord;
out float v_ViewDepth;

void main()
{
    vec4 localPos = vec4(a_Position, 1.0);
    vec3 localNormal = a_Normal;
#ifdef SKINNED
    mat4 skin = a_Weights.x * u_Joints[a_Joints.x] + a_Weights.y * u_Joints[a_Joints.y]
              + a_Weights.z * u_Joints[a_Joints.z] + a_Weights.w * u_Joints[a_Joints.w];
    localPos = skin * localPos;
    localNormal = mat3(skin) * localNormal;
#endif
    vec4 world = MODEL * localPos;
    v_WorldPos = world.xyz;
    v_Normal = normalize(NORMAL_MATRIX * localNormal);
    v_TexCoord = a_TexCoord;
    v_ViewDepth = -(u_View * world).z;
    v_LODFade = LOD_FADE;
#ifdef INSTANCED
    v_EntityID = a_InstanceEntityID;
#endif
    gl_Position = u_ViewProjection * world;
}
)";

        const char* s_MeshFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;

in vec3 v_WorldPos;
in vec3 v_Normal;
in vec2 v_TexCoord;
in float v_ViewDepth;
flat in float v_LODFade;
#ifdef INSTANCED
flat in int v_EntityID;
#define ENTITY_ID v_EntityID
#else
uniform int u_EntityID;
#define ENTITY_ID u_EntityID
#endif

// The local lights, clustered (LightClusterGrid): texels 0 .. 4 x lights the lights (position + range, radiance + cos inner,
// direction + cos outer, as float bits; x of the fourth its shadow's first view + 1, 0 for none), then one record per cluster (first index, count), then the light indices, four
// to a texel.
uniform usamplerBuffer u_LightClusters;

uniform vec4 u_Albedo;
#ifndef TERRAIN
uniform sampler2D u_AlbedoMap;
uniform sampler2D u_NormalMap;
uniform sampler2D u_MetalRoughMap; // glTF layout: G = roughness, B = metallic
uniform sampler2D u_EmissiveMap;
uniform int u_HasNormalMap;
uniform int u_HasMetalRoughMap;
uniform int u_HasEmissiveMap;
uniform int u_AlbedoSRGB;   // 0: the albedo / emissive map holds linear values (import setting sRGB off)
uniform int u_EmissiveSRGB;
#else
uniform sampler2D u_TerrainWeights;
uniform sampler2D u_LayerAlbedo[4], u_LayerNormal[4], u_LayerMask[4];
uniform vec3 u_LayerColor[4];
uniform vec4 u_LayerPBR[4]; // roughness, metallic, occlusion, normal strength
uniform float u_LayerTiling[4];
uniform int u_LayerSRGB[4];
uniform vec2 u_TerrainSize, u_WeightUV;
#endif
uniform float u_NormalStrength;
uniform vec2 u_Tiling;
uniform vec2 u_Offset;
uniform float u_Metallic;
uniform float u_Roughness;
uniform vec3 u_Emission;
uniform int u_Unlit;          // 1: albedo (x map) + emission only, no lights
uniform int u_BlendMode;      // 0 opaque (alpha ignored), 1 cutout, 2 transparent (premultiplied output)
uniform float u_AlphaCutoff;  // cutout: alpha below this is not drawn
uniform int u_PreserveSpecular; // transparent: highlights, reflections and emission do not fade with alpha
uniform int u_Mirrored;       // the transform has a negative scale: the mesh's front faces wind the other way

// The camera, the lights, the shadows, fog, sky and environment of the frame: the ZaminFrame
// uniform block (FrameBlockGLSL, uploaded once per frame for every mesh shader).
#define MAX_EXTRA_SUNS 3
uniform sampler2DShadow u_ShadowMap;
// Point and spot light shadows (LocalShadowPlanner): each shadowed light's views (a spot light 1, a point light 6: +X -X +Y
// -Y +Z -Z) in the local shadow atlas. A light's cluster record has its first view + 1 (0: no shadow).
uniform sampler2DShadow u_LocalShadowAtlas;
layout(std140) uniform ZaminLocalShadows
{
    mat4 zl_Matrix[96]; // a view's view-projection
    vec4 zl_Tile[96];   // xy the tile's corner in the atlas (uv), z its size (uv), w its texel's world size per metre from the light
    vec4 zl_Params;     // x the atlas texel (uv), y normal bias, z filter (as zf_Shadow.z)
};
uniform sampler2D u_EnvMap;

vec2 EquirectUV(vec3 d)
{
    float c = cos(u_EnvRotation), s = sin(u_EnvRotation);
    d = vec3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
    return vec2(atan(d.z, d.x) / 6.2831853 + 0.5, asin(clamp(d.y, -1.0, 1.0)) / 3.14159265 + 0.5);
}

vec3 EvalSH(vec3 n)
{
    float c = cos(u_EnvRotation), s = sin(u_EnvRotation);
    n = vec3(c * n.x - s * n.z, n.y, s * n.x + c * n.z);
    return max(u_SH[0].xyz * 0.282095
         + u_SH[1].xyz * 0.488603 * n.y + u_SH[2].xyz * 0.488603 * n.z + u_SH[3].xyz * 0.488603 * n.x
         + u_SH[4].xyz * 1.092548 * n.x * n.y + u_SH[5].xyz * 1.092548 * n.y * n.z + u_SH[6].xyz * 0.315392 * (3.0 * n.z * n.z - 1.0)
         + u_SH[7].xyz * 1.092548 * n.x * n.z + u_SH[8].xyz * 0.546274 * (n.x * n.x - n.y * n.y), vec3(0.0));
}

// Point and spot lights (the frame block): point lights have no direction (zero) and a cone that
// lets everything through (cosines -2 / -1).

// Editor view: 0 lit, 1 lighting only, 2 normals, 3 albedo, 4 roughness, 5 metallic,
// 6 a flat color (u_DebugColor: the edges of the shaded wireframe view).
uniform int u_DebugView;
uniform vec4 u_DebugColor;

const float PI = 3.14159265359;

vec3 toLinear(vec3 c) { return pow(c, vec3(2.2)); }

float DistributionGGX(vec3 N, vec3 H, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-5);
}

float GeometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness)
{
    return GeometrySchlickGGX(max(dot(N, V), 0.0), roughness) * GeometrySchlickGGX(max(dot(N, L), 0.0), roughness);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// Direct light from one source, split into its diffuse and specular parts (transparent surfaces
// fade only the diffuse part when they preserve specular).
void AddLight(vec3 N, vec3 V, vec3 L, vec3 radiance, vec3 albedo, float metallic, float roughness, vec3 F0,
              inout vec3 diffuse, inout vec3 specular)
{
    vec3 H = normalize(V + L);
    float NDF = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);
    vec3 spec = (NDF * G * F) / (4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    float NdotL = max(dot(N, L), 0.0);
    diffuse += kD * albedo / PI * radiance * NdotL;
    specular += spec * radiance * NdotL;
}

// 16 points spread evenly over the unit disc (the Poisson filter's sample pattern).
const vec2 c_Poisson[16] = vec2[](
    vec2(-0.94201624, -0.39906216), vec2(0.94558609, -0.76890725), vec2(-0.09418410, -0.92938870), vec2(0.34495938, 0.29387760),
    vec2(-0.91588581, 0.45771432), vec2(-0.81544232, -0.87912464), vec2(-0.38277543, 0.27676845), vec2(0.97484398, 0.75648379),
    vec2(0.44323325, -0.97511554), vec2(0.53742981, -0.47373420), vec2(-0.26496911, -0.41893023), vec2(0.79197514, 0.19090188),
    vec2(-0.24188840, 0.99706507), vec2(-0.81409955, 0.91437590), vec2(0.19984126, 0.78641367), vec2(0.14383161, -0.14100790));

float ShadowFactor(vec3 N, vec3 L)
{
    int cascade = u_CascadeCount - 1;
    for (int i = 0; i < u_CascadeCount; i++)
        if (v_ViewDepth < u_CascadeSplits[i]) { cascade = i; break; }
    if (v_ViewDepth > u_CascadeSplits[u_CascadeCount - 1])
        return 1.0;

    // normal-offset bias scaled by the cascade's texel size
    float NdotL = clamp(dot(N, L), 0.0, 1.0);
    float texelWorld = u_CascadeTexelWorld[cascade];
    vec3 offsetPos = v_WorldPos + N * texelWorld * u_ShadowNormalBias * (1.5 + 2.0 * (1.0 - NdotL));
    vec4 ls = u_LightSpaces[cascade] * vec4(offsetPos, 1.0);
    vec3 proj = ls.xyz / ls.w * 0.5 + 0.5;
    if (proj.z > 1.0 || proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0)
        return 1.0;

    // The cascade's tile of the atlas; the samples stay inside it (a texel and a half beyond the
    // filter's reach from the edge, so the bilinear comparison never reads the neighbour tile).
    float tile = 1.0 / float(u_ShadowAtlasTiles);
    vec2 atlasOffset = vec2(float(cascade % u_ShadowAtlasTiles), float(cascade / u_ShadowAtlasTiles)) * tile;
    float reach = u_ShadowFilter == 0 ? 0.0 : u_ShadowFilter == 1 ? 1.0 : u_ShadowFilter == 2 ? 2.0 : 2.5;
    float margin = u_ShadowTexel * (reach + 0.5);
    vec2 lo = atlasOffset + vec2(margin), hi = atlasOffset + vec2(tile - margin);
    vec2 uv = atlasOffset + proj.xy * tile;
    float depth = proj.z - u_ShadowDepthBias;
    float shadow;
    if (u_ShadowFilter == 0)
        shadow = texture(u_ShadowMap, vec3(clamp(uv, lo, hi), depth));
    else if (u_ShadowFilter == 3)
    {
        float sum = 0.0;
        for (int i = 0; i < 16; i++)
            sum += texture(u_ShadowMap, vec3(clamp(uv + c_Poisson[i] * (2.5 * u_ShadowTexel), lo, hi), depth));
        shadow = sum / 16.0;
    }
    else
    {
        int r = u_ShadowFilter == 1 ? 1 : 2;
        float sum = 0.0;
        for (int x = -r; x <= r; x++)
            for (int y = -r; y <= r; y++)
                sum += texture(u_ShadowMap, vec3(clamp(uv + vec2(x, y) * u_ShadowTexel, lo, hi), depth));
        shadow = sum / float((2 * r + 1) * (2 * r + 1));
    }

    // fade out at the end of the last cascade
    float fadeStart = u_CascadeSplits[u_CascadeCount - 1] * 0.85;
    float fade = clamp((v_ViewDepth - fadeStart) / (u_CascadeSplits[u_CascadeCount - 1] - fadeStart), 0.0, 1.0);
    return mix(shadow, 1.0, fade);
}

// A point / spot light's shadow (1 lit, 0 in shadow): the view the fragment falls in (a point light: the cube face of the
// largest axis from the light), a normal offset and a push towards the light scaled by the tile's texel at this distance
// (instead of a depth bias: the views are perspective), then the scene's filter inside the tile.
float LocalShadowFactor(int first, bool point, vec3 lightPos, vec3 N, vec3 L, float dist)
{
    float NdotL = clamp(dot(N, L), 0.0, 1.0);
    float texelWorld = zl_Tile[first].w * dist;
    vec3 p = v_WorldPos + N * texelWorld * zl_Params.y * (1.5 + 2.0 * (1.0 - NdotL)) + L * texelWorld;
    int view = first;
    if (point)
    {
        vec3 d = p - lightPos;
        vec3 a = abs(d);
        view += a.x >= a.y && a.x >= a.z ? (d.x > 0.0 ? 0 : 1) : a.y >= a.z ? (d.y > 0.0 ? 2 : 3) : (d.z > 0.0 ? 4 : 5);
    }
    vec4 ls = zl_Matrix[view] * vec4(p, 1.0);
    if (ls.w <= 0.0)
        return 1.0;
    vec3 proj = ls.xyz / ls.w * 0.5 + 0.5;
    if (proj.z > 1.0 || proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0)
        return 1.0;
    vec4 tile = zl_Tile[view];
    float texel = zl_Params.x;
    int mode = int(zl_Params.z);
    float reach = mode == 0 ? 0.0 : mode == 1 ? 1.0 : mode == 2 ? 2.0 : 2.5;
    float margin = texel * (reach + 0.5);
    vec2 lo = tile.xy + vec2(margin), hi = tile.xy + vec2(tile.z - margin);
    vec2 uv = tile.xy + proj.xy * tile.z;
    if (mode == 0)
        return texture(u_LocalShadowAtlas, vec3(clamp(uv, lo, hi), proj.z));
    float sum = 0.0;
    if (mode == 3)
    {
        for (int i = 0; i < 16; i++)
            sum += texture(u_LocalShadowAtlas, vec3(clamp(uv + c_Poisson[i] * (2.5 * texel), lo, hi), proj.z));
        return sum / 16.0;
    }
    int r = mode == 1 ? 1 : 2;
    for (int x = -r; x <= r; x++)
        for (int y = -r; y <= r; y++)
            sum += texture(u_LocalShadowAtlas, vec3(clamp(uv + vec2(x, y) * texel, lo, hi), proj.z));
    return sum / float((2 * r + 1) * (2 * r + 1));
}

vec3 FresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness)
{
    return F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// Same gradient as the sky shader, used as a cheap environment map.
vec3 SkyRadiance(vec3 dir, float roughness)
{
    float y = dir.y;
    vec3 top = toLinear(u_SkyColor), horizon = toLinear(u_HorizonColor), ground = toLinear(u_GroundColor);
    vec3 c = y > 0.0 ? mix(horizon, top, pow(clamp(y, 0.0, 1.0), u_SkyCurve))
                     : mix(horizon, ground, pow(clamp(-y * u_GroundFade, 0.0, 1.0), 0.5));
    vec3 avg = (top + horizon * 2.0 + ground) * 0.25;
    return mix(c, avg, roughness * roughness);
}

// A tangent-space normal from a normal map's texel. A two-channel map (BC5 / RG: blue reads 0) has no Z: it is rebuilt from
// X and Y (a unit normal); a valid tangent normal never points below the surface, so z < 0 can only mean that.
vec3 UnpackNormal(vec3 texel)
{
    vec3 n = texel * 2.0 - 1.0;
    if (n.z < 0.0) n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
    return n;
}

// Normal mapping without vertex tangents (cotangent frame from screen-space derivatives).
mat3 CotangentFrame(vec3 N, vec3 p, vec2 uv)
{
    vec3 dp1 = dFdx(p), dp2 = dFdy(p);
    vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-12);
    return mat3(T * invmax, B * invmax, N);
}

// Fog, then the outputs (linear HDR - tonemapping & gamma happen in post-processing). `diffuse`
// fades with alpha on transparent surfaces; `specular` (highlights, reflections, emission) too
// unless the material preserves specular. Transparent output is premultiplied by alpha.
void Finish(vec3 diffuse, vec3 specular, float alpha)
{
    vec3 color;
    if (u_BlendMode == 2)
        color = u_PreserveSpecular == 1 ? diffuse * alpha + specular : (diffuse + specular) * alpha;
    else
    {
        color = diffuse + specular;
        alpha = 1.0; // opaque and cutout surfaces cover what is behind them
    }
    if (u_FogEnabled == 1 && u_DebugView == 0)
    {
        float dist = length(u_CameraPos - v_WorldPos);
        float heightFactor = exp(-u_FogHeightFalloff * max(v_WorldPos.y, 0.0));
        float fog = clamp(1.0 - exp(-dist * u_FogDensity * heightFactor), 0.0, 1.0);
        // premultiplied: the fog covers the surface as much as the surface covers the background
        color = mix(color, toLinear(u_FogColor) * u_Exposure * alpha, fog);
    }
    o_Color = vec4(color, alpha);
    o_EntityID = ENTITY_ID;
}

// A debug view's value (linear; the editor shows it without tonemapping), premultiplied on
// transparent surfaces like the lit picture.
void FinishDebug(vec3 color, float alpha)
{
    if (u_BlendMode == 2)
        color *= alpha;
    else
        alpha = 1.0;
    o_Color = vec4(color, alpha);
    o_EntityID = ENTITY_ID;
}

// The foliage HLOD crossfade as a screen-door dither: an instance at +t drops the 4x4 Bayer cells below t, its
// cell's proxy at -1 - t keeps exactly those - together every pixel is drawn once.
const float k_Bayer[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);

void main()
{
    if (v_LODFade != 0.0)
    {
        ivec2 q = ivec2(gl_FragCoord.xy) & 3;
        float threshold = (k_Bayer[q.y * 4 + q.x] + 0.5) / 16.0;
        if (v_LODFade > 0.0 ? threshold < v_LODFade : threshold >= -v_LODFade - 1.0)
            discard;
    }
    vec2 uv = v_TexCoord * u_Tiling + u_Offset;
#ifdef TERRAIN
    vec4 weights = max(texture(u_TerrainWeights, v_TexCoord * u_WeightUV.x + u_WeightUV.y), vec4(0.0));
    float sum = dot(weights, vec4(1.0));
    weights = sum > 0.000001 ? weights / sum : vec4(1,0,0,0);
    vec3 terrainAlbedo = vec3(0), terrainNormal = vec3(0);
    vec3 terrainPBR = vec3(0);
    // Steep slopes (cliffs): the layers' top-down mapping stretches there, so the albedo and the mask are also read
    // projected from the sides (world X and Z) and blended by the surface's slope; the side projections take no
    // normal map (the cliff's own shape lights it). A gentle slope reads only the top-down mapping, as before.
    vec3 terrainTri = pow(abs(normalize(v_Normal)), vec3(4.0));
    terrainTri /= max(terrainTri.x + terrainTri.y + terrainTri.z, 0.00001);
    bool terrainSides = terrainTri.y < 0.985;
    for (int i = 0; i < 4; ++i)
    {
        vec2 layerUV = v_TexCoord * u_TerrainSize * u_LayerTiling[i];
        vec3 color = texture(u_LayerAlbedo[i], layerUV).rgb;
        vec3 orm = texture(u_LayerMask[i], layerUV).rgb;
        if (terrainSides)
        {
            vec2 sideX = v_WorldPos.zy * u_LayerTiling[i], sideZ = v_WorldPos.xy * u_LayerTiling[i];
            color = color * terrainTri.y + texture(u_LayerAlbedo[i], sideX).rgb * terrainTri.x + texture(u_LayerAlbedo[i], sideZ).rgb * terrainTri.z;
            orm = orm * terrainTri.y + texture(u_LayerMask[i], sideX).rgb * terrainTri.x + texture(u_LayerMask[i], sideZ).rgb * terrainTri.z;
        }
        if (u_LayerSRGB[i] == 1) color = toLinear(color);
        terrainAlbedo += weights[i] * toLinear(u_LayerColor[i]) * color;
        vec3 normal = UnpackNormal(texture(u_LayerNormal[i], layerUV).xyz);
        normal.xy *= u_LayerPBR[i].w;
        normal.z = max(normal.z, 0.0001);
        terrainNormal += weights[i] * normalize(normal);
        terrainPBR += weights[i] * vec3(clamp(u_LayerPBR[i].x * orm.g, 0.04, 1.0),
                                      clamp(u_LayerPBR[i].y * orm.b, 0.0, 1.0),
                                      clamp(u_LayerPBR[i].z * orm.r, 0.0, 1.0));
    }
    float alpha = 1.0;
#else
    vec4 texColor = texture(u_AlbedoMap, uv);
    vec3 texLinear = u_AlbedoSRGB == 1 ? toLinear(texColor.rgb) : texColor.rgb;
    float alpha = clamp(u_Albedo.a * texColor.a, 0.0, 1.0);
    if (u_BlendMode == 1 && alpha < u_AlphaCutoff)
        discard;
    // nothing left to draw (a fully faded surface that does not keep its highlights)
    if (u_BlendMode == 2 && u_PreserveSpecular == 0 && alpha < 0.002)
        discard;
#endif
    if (u_DebugView == 6)
    {
        o_Color = u_DebugColor;
        o_EntityID = ENTITY_ID;
        return;
    }
#ifdef TERRAIN
    vec3 albedo = terrainAlbedo;
#else
    vec3 albedo = toLinear(u_Albedo.rgb) * texLinear;
#endif
    if (u_DebugView == 3)
    {
        FinishDebug(albedo, alpha);
        return;
    }
    vec3 emission = u_Emission;
    #ifndef TERRAIN
    if (u_HasEmissiveMap == 1)
    {
        vec3 emissiveTex = texture(u_EmissiveMap, uv).rgb;
        emission *= u_EmissiveSRGB == 1 ? toLinear(emissiveTex) : emissiveTex;
    }
    #endif
    if (u_Unlit == 1 && u_DebugView != 2)
    {
        if (u_DebugView == 1) // no lights: as if fully lit
            FinishDebug(vec3(u_Exposure), alpha);
        else if (u_DebugView >= 4) // no surface response
            FinishDebug(vec3(0.0), alpha);
        else
            Finish(albedo * u_Exposure, emission * u_Exposure, alpha);
        return;
    }
#ifdef TERRAIN
    float roughness = terrainPBR.x, metallic = terrainPBR.y, occlusion = terrainPBR.z;
#else
    float occlusion = 1.0;
    float metallic = clamp(u_Metallic, 0.0, 1.0);
    float roughness = clamp(u_Roughness, 0.04, 1.0);
    if (u_HasMetalRoughMap == 1)
    {
        vec4 mr = texture(u_MetalRoughMap, uv);
        roughness = clamp(roughness * mr.g, 0.04, 1.0);
        metallic = clamp(metallic * mr.b, 0.0, 1.0);
    }
    #endif
    if (u_DebugView == 4 || u_DebugView == 5)
    {
        FinishDebug(toLinear(vec3(u_DebugView == 4 ? roughness : metallic)), alpha);
        return;
    }

    // Back faces (only drawn on double-sided materials) are lit from their own side.
    bool frontFacing = gl_FrontFacing != (u_Mirrored == 1);
    vec3 N = normalize(v_Normal);
    if (!frontFacing) N = -N;
#ifdef TERRAIN
    vec3 V0 = u_CameraPos - v_WorldPos;
    vec3 surfaceN = N;
    N = normalize(CotangentFrame(N, -V0, v_TexCoord * u_TerrainSize) * normalize(terrainNormal));
    if (terrainSides) N = normalize(mix(surfaceN, N, terrainTri.y)); // no stretched bumps on a cliff
#else
    if (u_HasNormalMap == 1)
    {
        vec3 tn = UnpackNormal(texture(u_NormalMap, uv).xyz);
        tn.xy *= u_NormalStrength;
        vec3 V0 = u_CameraPos - v_WorldPos;
        N = normalize(CotangentFrame(N, -V0, uv) * tn);
    }
    #endif
    if (u_DebugView == 2)
    {
        FinishDebug(toLinear(N * 0.5 + 0.5), alpha);
        return;
    }
    if (u_DebugView == 1) // the light on a plain white, non-metallic surface
    {
        albedo = vec3(1.0);
        metallic = 0.0;
        emission = vec3(0.0);
    }
    vec3 V = normalize(u_CameraPos - v_WorldPos);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    vec3 diffuse = vec3(0.0), specular = vec3(0.0);
    if (u_HasSun == 1)
    {
        float shadow = u_ShadowsEnabled == 1 ? ShadowFactor(N, normalize(-u_SunDirection)) : 1.0;
        AddLight(N, V, normalize(-u_SunDirection), u_SunRadiance * shadow, albedo, metallic, roughness, F0, diffuse, specular);
    }
    for (int i = 0; i < u_ExtraSunCount; i++)
        AddLight(N, V, normalize(-u_ExtraSunDirection[i].xyz), u_ExtraSunRadiance[i].rgb, albedo, metallic, roughness, F0, diffuse, specular);
    if (u_LocalLightCount > 0)
    {
        // This fragment's cluster: its screen tile and its depth slice (a single cluster for a few lights).
        int clusterIndex = 0;
        if (zf_Clusters.x * zf_Clusters.y * zf_Clusters.z > 1)
        {
            vec2 screen = (gl_FragCoord.xy - zf_ClusterViewport.xy) * zf_ClusterViewport.zw;
            ivec2 tile = clamp(ivec2(floor(screen * vec2(zf_Clusters.xy))), ivec2(0), zf_Clusters.xy - 1);
            float sliceDepth = zf_ClusterSlices.z > 0.5 ? log(max(v_ViewDepth, 1e-6)) : v_ViewDepth;
            int slice = clamp(int(floor(sliceDepth * zf_ClusterSlices.x + zf_ClusterSlices.y)), 0, zf_Clusters.z - 1);
            clusterIndex = (slice * zf_Clusters.y + tile.y) * zf_Clusters.x + tile.x;
        }
        uvec4 cluster = texelFetch(u_LightClusters, zf_ClusterBase.x + clusterIndex);
        for (uint k = 0u; k < cluster.y; k++)
        {
            uint at = cluster.x + k;
            int i = int(texelFetch(u_LightClusters, zf_ClusterBase.y + int(at >> 2u))[int(at & 3u)]) * 4;
            vec4 posRange = uintBitsToFloat(texelFetch(u_LightClusters, i));
            vec4 radiance = uintBitsToFloat(texelFetch(u_LightClusters, i + 1));
            vec4 dirCos = uintBitsToFloat(texelFetch(u_LightClusters, i + 2));
            vec3 toLight = posRange.xyz - v_WorldPos;
            float dist = length(toLight);
            float falloff = clamp(1.0 - pow(dist / max(posRange.w, 0.001), 4.0), 0.0, 1.0);
            float attenuation = falloff * falloff / (dist * dist + 1.0);
            vec3 L = toLight / max(dist, 1e-4);
            // spot cone: smooth from the outer angle (0) to the inner one (1)
            attenuation *= smoothstep(dirCos.w, radiance.w, dot(-L, dirCos.xyz));
            if (attenuation <= 0.0)
                continue;
            uint shadow = texelFetch(u_LightClusters, i + 3).x;
            if (shadow != 0u)
            {
                attenuation *= LocalShadowFactor(int(shadow) - 1, dirCos.w < -1.5, posRange.xyz, N, L, dist);
                if (attenuation <= 0.0)
                    continue;
            }
            AddLight(N, V, L, radiance.rgb * attenuation, albedo, metallic, roughness, F0, diffuse, specular);
        }
    }

    // Image-based-ish ambient: hemisphere irradiance + sky reflection.
    float NdotV = max(dot(N, V), 0.0);
    vec3 F = FresnelSchlickRoughness(NdotV, F0, roughness);
    vec3 kD = (1.0 - F) * (1.0 - metallic);
    vec3 R = reflect(-V, N);
    vec3 irradiance, specularEnv;
    if (u_UseIBL == 1)
    {
        irradiance = EvalSH(N) * u_EnvIntensity;
        vec3 prefiltered = textureLod(u_EnvMap, EquirectUV(R), roughness * u_EnvMaxLod * 0.85).rgb * u_EnvIntensity;
        // analytic approximation of the split-sum BRDF term (Karis)
        vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022), c1 = vec4(1.0, 0.0425, 1.04, -0.04);
        vec4 r = roughness * c0 + c1;
        float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
        vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
        specularEnv = prefiltered * (F0 * AB.x + AB.y);
    }
    else
    {
        irradiance = mix(toLinear(u_GroundColor), mix(toLinear(u_HorizonColor), toLinear(u_SkyColor), 0.5), N.y * 0.5 + 0.5);
        specularEnv = SkyRadiance(R, roughness) * F * mix(1.0, 0.35, roughness);
    }
    diffuse += kD * albedo * irradiance * u_Ambient * occlusion;
    specular += specularEnv * u_Ambient * occlusion + emission;
    Finish(diffuse * u_Exposure, specular * u_Exposure, alpha);
}
)";

        const char* s_ShadowVS = R"(#version 410 core
layout(location = 0) in vec3 a_Position;
#ifdef ALPHA_TEST
layout(location = 2) in vec2 a_TexCoord;
uniform vec2 u_Tiling;
uniform vec2 u_Offset;
out vec2 v_TexCoord;
#endif
#ifdef SKINNED
layout(location = 3) in ivec4 a_Joints;
layout(location = 4) in vec4 a_Weights;
uniform mat4 u_Joints[MAX_JOINTS];
#endif
#ifdef INSTANCED
layout(location = 3) in mat4 a_InstanceModel;
#define MODEL a_InstanceModel
#else
uniform mat4 u_Model;
#define MODEL u_Model
#endif
uniform mat4 u_LightSpace;
void main()
{
    vec4 p = vec4(a_Position, 1.0);
#ifdef SKINNED
    mat4 skin = a_Weights.x * u_Joints[a_Joints.x] + a_Weights.y * u_Joints[a_Joints.y]
              + a_Weights.z * u_Joints[a_Joints.z] + a_Weights.w * u_Joints[a_Joints.w];
    p = skin * p;
#endif
#ifdef ALPHA_TEST
    v_TexCoord = a_TexCoord * u_Tiling + u_Offset;
#endif
    gl_Position = u_LightSpace * MODEL * p;
}
)";

        // Motion vectors of a mesh that moved (temporal AA): where each fragment is this frame and was last frame, in
        // screen UV (unjittered); drawn with the jittered camera so its depth matches the opaque pass. ALPHA_TEST: a
        // transparent mesh - only where its alpha (material x albedo map) is at least the threshold, with its view
        // depth in .b (it writes no depth of its own: the resolve's disocclusion test needs it).
        const char* s_VelocityVS = R"(#version 410 core
layout(location = 0) in vec3 a_Position;
#ifdef ALPHA_TEST
layout(location = 2) in vec2 a_TexCoord;
uniform vec2 u_Tiling;
uniform vec2 u_Offset;
uniform mat4 u_View;
out vec2 v_TexCoord;
out float v_ViewDepth;
#endif
#ifdef SKINNED
layout(location = 3) in ivec4 a_Joints;
layout(location = 4) in vec4 a_Weights;
uniform mat4 u_Joints[MAX_JOINTS];
uniform mat4 u_PrevJoints[MAX_JOINTS];
#endif
uniform mat4 u_Model;
uniform mat4 u_PrevModel;
uniform mat4 u_ViewProjection;
uniform mat4 u_CurrentViewProjection;
uniform mat4 u_PrevViewProjection;
out vec4 v_Current;
out vec4 v_Previous;
void main()
{
    vec4 p = vec4(a_Position, 1.0), q = p;
#ifdef SKINNED
    mat4 skin = a_Weights.x * u_Joints[a_Joints.x] + a_Weights.y * u_Joints[a_Joints.y]
              + a_Weights.z * u_Joints[a_Joints.z] + a_Weights.w * u_Joints[a_Joints.w];
    mat4 prevSkin = a_Weights.x * u_PrevJoints[a_Joints.x] + a_Weights.y * u_PrevJoints[a_Joints.y]
                  + a_Weights.z * u_PrevJoints[a_Joints.z] + a_Weights.w * u_PrevJoints[a_Joints.w];
    p = skin * p;
    q = prevSkin * q;
#endif
    vec4 world = u_Model * p;
    v_Current = u_CurrentViewProjection * world;
    v_Previous = u_PrevViewProjection * (u_PrevModel * q);
#ifdef ALPHA_TEST
    v_TexCoord = a_TexCoord * u_Tiling + u_Offset;
    v_ViewDepth = -(u_View * world).z;
#endif
    gl_Position = u_ViewProjection * world;
}
)";
        const char* s_VelocityFS = R"(#version 410 core
layout(location = 0) out vec4 o_Velocity;
in vec4 v_Current;
in vec4 v_Previous;
#ifdef ALPHA_TEST
in vec2 v_TexCoord;
in float v_ViewDepth;
uniform sampler2D u_AlbedoMap;
uniform float u_AlbedoAlpha;
uniform float u_AlphaThreshold;
#endif
void main()
{
    vec2 current = v_Current.xy / v_Current.w * 0.5 + 0.5;
    vec2 previous = v_Previous.xy / v_Previous.w * 0.5 + 0.5;
#ifdef ALPHA_TEST
    if (u_AlbedoAlpha * texture(u_AlbedoMap, v_TexCoord).a < u_AlphaThreshold)
        discard;
    o_Velocity = vec4(current - previous, max(v_ViewDepth, 1e-4), 1.0);
#else
    o_Velocity = vec4(current - previous, 0.0, 1.0);
#endif
}
)";

        // Shader source with the variant's defines after the #version line.
        std::string Variant(const char* src, bool skinned, bool alphaTest = false, bool instanced = false, bool terrain = false)
        {
            std::string s(src);
            size_t eol = s.find('\n');
            std::string defs = "\n#define MAX_JOINTS " + std::to_string(MaxJoints) + "\n" + (skinned ? "#define SKINNED\n" : "") +
                               (alphaTest ? "#define ALPHA_TEST\n" : "") + (instanced ? "#define INSTANCED\n" : "") + (terrain ? "#define TERRAIN\n" : "");
            return s.substr(0, eol) + defs + s.substr(eol + 1);
        }

        // The per-frame values of the mesh shaders as one std140 uniform block (task 489): uploaded once
        // per EndScene instead of ~50 glUniform calls on each of the three mesh programs. Every
        // member is a vec4 / ivec4 / mat4 (no std140 padding rules to get wrong); the names the
        // shader code always used are kept (arrays as they were, single values through #defines).
        // The same text goes into the vertex and the fragment stage (a block must match in both).
        const char* s_FrameBlockGLSL = R"(
layout(std140) uniform ZaminFrame
{
    mat4 u_ViewProjection;
    mat4 u_View;
    mat4 u_LightSpaces[4];
    vec4 u_CascadeSplits;     // view depth where each cascade ends
    vec4 u_CascadeTexelWorld; // world size of a shadow texel per cascade
    vec4 zf_Camera;           // xyz camera position
    ivec4 zf_Shadow;          // x cascades, y tiles per atlas side (1 or 2), z filter (0 hard, 1 PCF 3x3, 2 PCF 5x5, 3 Poisson), w enabled
    vec4 zf_ShadowParams;     // x depth bias, y normal bias, z atlas texel size (uv)
    ivec4 zf_Lights;          // x has a sun, y extra suns, z local lights
    vec4 zf_SunDirection;     // xyz
    vec4 zf_SunRadiance;      // xyz
    ivec4 zf_Flags;           // x fog, y image based lighting
    vec4 zf_Fog;              // xyz colour, w density
    vec4 zf_Env;              // x max lod, y intensity, z rotation, w fog height falloff
    vec4 zf_Sky;              // xyz zenith colour, w curve (horizon -> zenith exponent)
    vec4 zf_Horizon;          // xyz horizon colour, w ground fade
    vec4 zf_Ground;           // xyz ground colour, w ambient
    vec4 zf_Exposure;         // x exposure
    vec4 u_SH[9];             // irradiance (xyz)
    vec4 u_ExtraSunDirection[3]; // more directional lights (no shadows): the direction they travel
    vec4 u_ExtraSunRadiance[3];
    ivec4 zf_Clusters;        // x tiles across, y tiles up, z depth slices, w local (point + spot) lights (0: none)
    ivec4 zf_ClusterBase;     // texels of u_LightClusters: x the first cluster record, y the first light index
    vec4 zf_ClusterSlices;    // x slice scale, y slice bias, z 1 logarithmic (perspective) / 0 even (orthographic)
    vec4 zf_ClusterViewport;  // xy the viewport's origin, zw 1 / its size (gl_FragCoord -> 0..1)
};
#define u_CameraPos zf_Camera.xyz
#define u_CascadeCount zf_Shadow.x
#define u_ShadowAtlasTiles zf_Shadow.y
#define u_ShadowFilter zf_Shadow.z
#define u_ShadowsEnabled zf_Shadow.w
#define u_ShadowDepthBias zf_ShadowParams.x
#define u_ShadowNormalBias zf_ShadowParams.y
#define u_ShadowTexel zf_ShadowParams.z
#define u_HasSun zf_Lights.x
#define u_ExtraSunCount zf_Lights.y
#define u_LocalLightCount zf_Clusters.w
#define u_SunDirection zf_SunDirection.xyz
#define u_SunRadiance zf_SunRadiance.xyz
#define u_FogEnabled zf_Flags.x
#define u_UseIBL zf_Flags.y
#define u_FogColor zf_Fog.xyz
#define u_FogDensity zf_Fog.w
#define u_EnvMaxLod zf_Env.x
#define u_EnvIntensity zf_Env.y
#define u_EnvRotation zf_Env.z
#define u_FogHeightFalloff zf_Env.w
#define u_SkyColor zf_Sky.xyz
#define u_SkyCurve zf_Sky.w
#define u_HorizonColor zf_Horizon.xyz
#define u_GroundFade zf_Horizon.w
#define u_GroundColor zf_Ground.xyz
#define u_Ambient zf_Ground.w
#define u_Exposure zf_Exposure.x
)";

        // The block's C++ side (the same order and sizes).
        struct FrameUniforms
        {
            glm::mat4 ViewProjection{ 1.0f };
            glm::mat4 View{ 1.0f };
            glm::mat4 LightSpaces[ShadowSettings::MaxCascades]{};
            glm::vec4 CascadeSplits{ 0.0f };
            glm::vec4 CascadeTexelWorld{ 0.0f };
            glm::vec4 Camera{ 0.0f };
            glm::ivec4 Shadow{ 0 };
            glm::vec4 ShadowParams{ 0.0f };
            glm::ivec4 Lights{ 0 };
            glm::vec4 SunDirection{ 0.0f };
            glm::vec4 SunRadiance{ 0.0f };
            glm::ivec4 Flags{ 0 };
            glm::vec4 Fog{ 0.0f };
            glm::vec4 Env{ 0.0f };
            glm::vec4 Sky{ 0.0f };
            glm::vec4 Horizon{ 0.0f };
            glm::vec4 Ground{ 0.0f };
            glm::vec4 Exposure{ 0.0f };
            glm::vec4 SH[9]{};
            glm::vec4 ExtraSunDirection[Renderer3D::MaxDirectionalLights - 1]{};
            glm::vec4 ExtraSunRadiance[Renderer3D::MaxDirectionalLights - 1]{};
            glm::ivec4 Clusters{ 0 };
            glm::ivec4 ClusterBase{ 0 };
            glm::vec4 ClusterSlices{ 0.0f };
            glm::vec4 ClusterViewport{ 0.0f };
        };
        static_assert(ShadowSettings::MaxCascades == 4 && Renderer3D::MaxDirectionalLights - 1 == 3, "s_FrameBlockGLSL has these sizes");
        static_assert(sizeof(FrameUniforms) == 64 * 6 + 16 * (15 + 9 + 3 + 3 + 4), "std140: vec4 / mat4 members only, no padding");
        constexpr uint32_t LightClusterUnit = 15; // the texture unit of u_LightClusters (the terrain shader uses 0 .. 14)
        constexpr uint32_t FrameBlockBinding = 0;

        // The ZaminLocalShadows block (the mesh fragment shader's point / spot light shadows).
        struct LocalShadowUniforms
        {
            glm::mat4 Matrix[LocalShadowPlanner::MaxViews]{};
            glm::vec4 Tile[LocalShadowPlanner::MaxViews]{};
            glm::vec4 Params{ 0.0f };
        };
        static_assert(LocalShadowPlanner::MaxViews == 96, "s_MeshFS's ZaminLocalShadows block has these sizes");
        static_assert(sizeof(LocalShadowUniforms) == 96 * 64 + 96 * 16 + 16, "std140: vec4 / mat4 members only, no padding");
        constexpr uint32_t LocalShadowBlockBinding = 1;
        // The local shadow atlas's texture unit: past the OpenGL 4.1 minimum of 16 (the terrain shader uses 0 .. 15), so
        // local shadows need a GPU with more (every desktop GPU of the 4.x generation has 32); without, lights cast none.
        constexpr uint32_t LocalShadowUnit = 16;

        // `src` with the frame block after its #version line.
        std::string WithFrameBlock(const std::string& src)
        {
            const size_t eol = src.find('\n');
            return src.substr(0, eol + 1) + s_FrameBlockGLSL + src.substr(eol + 1);
        }

        // Depth only; cutout casters drop the texels a cutout surface does not draw (the shadow has
        // the same holes as the surface).
        const char* s_ShadowFS = R"(#version 410 core
#ifdef ALPHA_TEST
in vec2 v_TexCoord;
uniform sampler2D u_AlbedoMap;
uniform float u_AlbedoAlpha;
uniform float u_AlphaCutoff;
#endif
void main()
{
#ifdef ALPHA_TEST
    if (u_AlbedoAlpha * texture(u_AlbedoMap, v_TexCoord).a < u_AlphaCutoff)
        discard;
#endif
}
)";

        const char* s_SkyVS = R"(#version 410 core
uniform mat4 u_InverseViewProjection;
out vec3 v_Direction;
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0;
    vec4 world = u_InverseViewProjection * vec4(pos, 1.0, 1.0);
    v_Direction = world.xyz / world.w;
    gl_Position = vec4(pos, 1.0, 1.0);
}
)";

        const char* s_SkyFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
in vec3 v_Direction;
uniform vec3 u_CameraPos;
uniform vec3 u_Top;
uniform vec3 u_Horizon;
uniform vec3 u_Ground;
uniform int u_HasSun;
uniform vec3 u_SunDirection;
uniform vec3 u_SunColor;
uniform float u_SkyCurve;
uniform float u_GroundFade;
uniform int u_SunDisc;
uniform float u_SunExponent;
uniform float u_SunIntensity;
uniform float u_SunGlow;
uniform int u_FogEnabled;
uniform vec3 u_FogColor;
uniform float u_FogDensity;
uniform int u_UseIBL;
uniform sampler2D u_EnvMap;
uniform float u_EnvIntensity;
uniform float u_EnvRotation;
void main()
{
    vec3 dir = normalize(v_Direction - u_CameraPos);
    if (u_UseIBL == 1)
    {
        float c = cos(u_EnvRotation), s = sin(u_EnvRotation);
        vec3 d = vec3(c * dir.x - s * dir.z, dir.y, s * dir.x + c * dir.z);
        vec2 uv = vec2(atan(d.z, d.x) / 6.2831853 + 0.5, asin(clamp(d.y, -1.0, 1.0)) / 3.14159265 + 0.5);
        vec3 env = textureLod(u_EnvMap, uv, 0.0).rgb * u_EnvIntensity;
        if (u_FogEnabled == 1)
            env = mix(env, pow(u_FogColor, vec3(2.2)), (1.0 - smoothstep(-0.05, 0.35, dir.y)) * clamp(u_FogDensity * 40.0, 0.0, 1.0));
        o_Color = vec4(env, 1.0);
        o_EntityID = -1;
        return;
    }
    float y = dir.y;
    vec3 color = y > 0.0 ? mix(u_Horizon, u_Top, pow(clamp(y, 0.0, 1.0), u_SkyCurve))
                         : mix(u_Horizon, u_Ground, pow(clamp(-y * u_GroundFade, 0.0, 1.0), 0.5));
    // the sun disc and its halo, where the main directional light shines from
    if (u_HasSun == 1 && u_SunDisc == 1)
    {
        float d = max(dot(dir, normalize(-u_SunDirection)), 0.0);
        color += u_SunColor * (pow(d, u_SunExponent) * u_SunIntensity + pow(d, 12.0) * u_SunGlow);
    }
    if (u_FogEnabled == 1)
    {
        float horizon = 1.0 - smoothstep(-0.05, 0.35, dir.y);
        color = mix(color, u_FogColor, horizon * clamp(u_FogDensity * 40.0, 0.0, 1.0));
    }
    o_Color = vec4(pow(color, vec3(2.2)), 1.0);
    o_EntityID = -1;
}
)";

        const char* s_GridVS = R"(#version 410 core
uniform mat4 u_InverseViewProjection;
out vec3 v_Near;
out vec3 v_Far;
vec3 Unproject(vec2 p, float z)
{
    vec4 w = u_InverseViewProjection * vec4(p, z, 1.0);
    return w.xyz / w.w;
}
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2) * 2.0 - 1.0;
    v_Near = Unproject(pos, -1.0);
    v_Far = Unproject(pos, 1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";

        const char* s_GridFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
in vec3 v_Near;
in vec3 v_Far;
uniform mat4 u_ViewProjection;
uniform vec3 u_CameraPos;
uniform int u_Plane;          // 0 = XZ, 1 = XY, 2 = YZ
uniform float u_CellSize;     // world units between minor lines
uniform float u_MajorEvery;   // every Nth line is a major line (<= 1: none)
uniform vec4 u_MinorColor;    // rgb + opacity
uniform vec4 u_MajorColor;
uniform int u_ShowAxes;
uniform float u_FadeScale;

// Coverage of the lines every `spacing` world units (anti-aliased, about one pixel wide).
// Lines closer than a few pixels to each other fade out instead of turning into noise.
float LineAlpha(vec2 coord, float spacing)
{
    vec2 c = coord / spacing;
    vec2 derivative = fwidth(c);
    vec2 grid = abs(fract(c - 0.5) - 0.5) / derivative;
    float line = min(grid.x, grid.y);
    float alpha = 1.0 - min(line, 1.0);
    float cellsPerPixel = max(derivative.x, derivative.y);
    return alpha * (1.0 - smoothstep(0.12, 0.3, cellsPerPixel));
}

void main()
{
    vec3 dir = v_Far - v_Near;
    float t = u_Plane == 0 ? -v_Near.y / dir.y : u_Plane == 1 ? -v_Near.z / dir.z : -v_Near.x / dir.x;
    if (t <= 0.0)
        discard;
    vec3 p = v_Near + t * dir;
    vec2 coord = u_Plane == 0 ? p.xz : u_Plane == 1 ? p.xy : p.zy;

    vec4 clip = u_ViewProjection * vec4(p, 1.0);
    float depth = clip.z / clip.w;
    gl_FragDepth = depth * 0.5 + 0.5;

    float dist = length(p - u_CameraPos);
    float camHeight = abs(u_Plane == 0 ? u_CameraPos.y : u_Plane == 1 ? u_CameraPos.z : u_CameraPos.x);
    float fade = 1.0 - smoothstep((camHeight * 4.0 + 10.0) * u_FadeScale, (camHeight * 12.0 + 40.0) * u_FadeScale, dist);

    float minor = LineAlpha(coord, u_CellSize) * u_MinorColor.a;
    float major = u_MajorEvery > 1.5 ? LineAlpha(coord, u_CellSize * u_MajorEvery) * u_MajorColor.a : 0.0;
    vec4 color = major >= minor ? vec4(u_MajorColor.rgb, major) : vec4(u_MinorColor.rgb, minor);

    if (u_ShowAxes == 1)
    {
        vec2 pixel = min(fwidth(coord), vec2(u_CellSize)); // world units per pixel
        // XZ: x = 0 is the Z axis, z = 0 the X axis; XY: x = 0 the Y axis, y = 0 the X axis;
        // YZ (coord = z, y): z = 0 the Y axis, y = 0 the Z axis.
        if (abs(coord.x) < pixel.x)
            color = vec4(u_Plane == 0 ? vec3(0.25, 0.45, 1.0) : vec3(0.35, 0.85, 0.35), 0.9);
        if (abs(coord.y) < pixel.y)
            color = vec4(u_Plane == 2 ? vec3(0.25, 0.45, 1.0) : vec3(1.0, 0.3, 0.3), 0.9);
    }

    color.a *= fade;
    if (color.a < 0.02)
        discard;
    o_Color = vec4(pow(color.rgb, vec3(2.2)), color.a);
    o_EntityID = -1;
}
)";

        const char* s_FullscreenVS = R"(#version 410 core
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";
        // The light cluster heatmap: each pixel's cluster (from the depth buffer, as the mesh shader finds it) coloured by
        // how many lights it lists - dark blue for one, through cyan, green and yellow, to red at u_MaxLights and more.
        const char* s_HeatmapFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
uniform sampler2D u_Depth;
uniform usamplerBuffer u_LightClusters;
uniform vec4 u_Clusters;      // tiles across, tiles up, slices, the first cluster record (whole numbers)
uniform vec3 u_Slices;        // scale, bias, 1 logarithmic
uniform vec3 u_Projection;    // projection[2][2], projection[3][2], 1 perspective
uniform vec2 u_InverseSize;
uniform float u_MaxLights;
vec3 Ramp(float t)
{
    vec3 c = vec3(0.05, 0.1, 0.6);
    c = mix(c, vec3(0.0, 0.8, 1.0), smoothstep(0.0, 0.25, t));
    c = mix(c, vec3(0.1, 0.9, 0.2), smoothstep(0.25, 0.5, t));
    c = mix(c, vec3(1.0, 0.9, 0.1), smoothstep(0.5, 0.75, t));
    return mix(c, vec3(1.0, 0.1, 0.05), smoothstep(0.75, 1.0, t));
}
void main()
{
    float d = texelFetch(u_Depth, ivec2(gl_FragCoord.xy), 0).r;
    if (d >= 1.0)
    {
        o_Color = vec4(0.0);
        return;
    }
    float ndc = d * 2.0 - 1.0;
    float depth = u_Projection.z > 0.5 ? u_Projection.y / (ndc + u_Projection.x) : -(ndc - u_Projection.y) / u_Projection.x;
    ivec4 dims = ivec4(u_Clusters + 0.5);
    ivec2 tile = clamp(ivec2(floor(gl_FragCoord.xy * u_InverseSize * vec2(dims.xy))), ivec2(0), dims.xy - 1);
    float sliceDepth = u_Slices.z > 0.5 ? log(max(depth, 1e-6)) : depth;
    int slice = clamp(int(floor(sliceDepth * u_Slices.x + u_Slices.y)), 0, dims.z - 1);
    float count = float(texelFetch(u_LightClusters, dims.w + (slice * dims.y + tile.y) * dims.x + tile.x).y);
    o_Color = count < 0.5 ? vec4(0.0, 0.0, 0.0, 0.45) : vec4(Ramp(clamp((count - 1.0) / max(u_MaxLights - 1.0, 1.0), 0.0, 1.0)), 0.7);
}
)";
        // A picture blended over the bound target pixel for pixel (its alpha), dimmed: the target is linear HDR, bloom and
        // tonemapping still follow.
        const char* s_OverlayCompositeFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
uniform sampler2D u_Overlay;
void main()
{
    vec4 c = texelFetch(u_Overlay, ivec2(gl_FragCoord.xy), 0);
    o_Color = vec4(c.rgb * 0.3, c.a);
}
)";

        struct DrawItem
        {
            Ref<Mesh> MeshRef;
            glm::mat4 Transform;
            Material Mat;
            int EntityID;
            bool CastShadows;
            std::vector<glm::mat4> Joints; // skinned meshes only
            AABB WorldBounds;              // what frustum culling tests
            Ref<TerrainSurface> Surface;
            Ref<FoliageBatch> Foliage;
            uint32_t FoliageLOD=0;
            Ref<WorldHLODBatch> WorldHLOD; // a world's HLOD proxies (one multi-draw per crossfade step)
        };

        // What an instanced draw takes per instance (the instance buffer's layout).
        struct InstanceData
        {
            glm::mat4 Model;
            glm::mat3 NormalMatrix;
            int EntityID;
        };
        static_assert(sizeof(InstanceData) == 104, "the instance buffer layout expects tightly packed data");
        static_assert(sizeof(InstanceData) == OcclusionDrawList::InstanceFloats * sizeof(float), "the occlusion test packs these records");

        struct Renderer3DData
        {
            Ref<Shader> MeshShader, SkinnedMeshShader, InstancedMeshShader, TerrainShader;
            Ref<UniformBuffer> FrameUniformBuffer; // the ZaminFrame block of the mesh shaders
            FrameUniforms Frame;                   // what it holds
            Ref<Shader> ShadowShader, SkinnedShadowShader, InstancedShadowShader;
            Ref<Shader> CutoutShadowShader, SkinnedCutoutShadowShader, InstancedCutoutShadowShader; // alpha tested casters
            Ref<Shader> SkyShader;
            Ref<Shader> GridShader;
            Ref<Shader> VelocityShader, SkinnedVelocityShader; // temporal AA's motion vectors
            Ref<Shader> TransparentVelocityShader, SkinnedTransparentVelocityShader; // ... of transparent meshes (alpha threshold)
            Ref<Texture2D> WhiteTexture;
            Ref<Framebuffer> ShadowMap;
            uint32_t ShadowMapSize = 4096; // ShadowSettings::AtlasSize of the last frame with shadows
            Ref<VertexBuffer> InstanceBuffer;
            std::vector<InstanceData> InstanceScratch;
            Ref<VertexBuffer> OcclusionInstances; // occlusion culling's packed phase-two instances (GPU test)
            uint32_t OcclusionInstanceCapacity = 0;

            glm::mat4 View{ 1.0f }, Projection{ 1.0f };
            glm::vec3 CameraPosition{ 0.0f };
            SceneEnvironment Environment;
            std::vector<DrawItem> Queue;

            bool GridSubmitted = false;
            int GridPlane = 0;
            GridSettings Grid;

            std::vector<Renderer3D::TransparentDrawRecord> LastTransparent;
            glm::mat4 LastTransparentViewProjection{ 1.0f };
            uint64_t EndSceneCount = 0;
            bool FrustumCulling = true;
            bool Instancing = true;
            bool MaterialWarmUp = true;
            uint32_t WarmUpStep = 0; // 0: none; 1: the next frame with the loads done, instanced; 2: the frame after it, not
            uint32_t WarmUpWaited = 0;
            uint64_t WarmUpCount = 0;

            bool Capturing = false;
            std::unordered_set<int> CaptureIDs;
            std::vector<Renderer3D::CapturedDraw> Captured;

            Ref<RenderGraphBufferObject> ImmediateClusters; // the light clusters of scenes drawn outside a frame graph
            // Point / spot light shadows: the atlas (made when a scene first needs it), the shader's block, the planner
            // (its static cache is what the atlas holds), and what the last scene with shadowed lights did.
            bool LocalShadowsSupported = false;
            Ref<Framebuffer> LocalShadowMap;
            uint32_t LocalShadowMapSize = 0;
            Ref<UniformBuffer> LocalShadowUniformBuffer;
            LocalShadowPlanner LocalPlanner;
            std::vector<Renderer3D::LocalShadowInfo> LastLocalShadows;
            uint32_t LastLocalShadowAtlas = 0;
            Ref<Shader> HeatmapShader, OverlayCompositeShader; // the editor's light cluster heatmap
        };

        Renderer3DData* s_Data = nullptr;
    }

    void Renderer3D::Init()
    {
        s_Data = new Renderer3DData();
        if (const char* env = std::getenv("ZAMIN_MATERIAL_WARMUP"); env && std::string_view(env) == "0")
            s_Data->MaterialWarmUp = false; // to measure a game without it
        s_Data->TerrainShader = Shader::Create("Renderer3D_Terrain", WithFrameBlock(Variant(s_MeshVS, false)), WithFrameBlock(Variant(s_MeshFS, false, false, false, true)));
        s_Data->MeshShader = Shader::Create("Renderer3D_PBR", WithFrameBlock(Variant(s_MeshVS, false)), WithFrameBlock(s_MeshFS));
        s_Data->SkinnedMeshShader = Shader::Create("Renderer3D_PBR_Skinned", WithFrameBlock(Variant(s_MeshVS, true)), WithFrameBlock(s_MeshFS));
        s_Data->ShadowShader = Shader::Create("Renderer3D_Shadow", Variant(s_ShadowVS, false), s_ShadowFS);
        s_Data->SkinnedShadowShader = Shader::Create("Renderer3D_Shadow_Skinned", Variant(s_ShadowVS, true), s_ShadowFS);
        s_Data->CutoutShadowShader = Shader::Create("Renderer3D_Shadow_Cutout", Variant(s_ShadowVS, false, true),
                                                    Variant(s_ShadowFS, false, true));
        s_Data->SkinnedCutoutShadowShader = Shader::Create("Renderer3D_Shadow_Cutout_Skinned", Variant(s_ShadowVS, true, true),
                                                           Variant(s_ShadowFS, true, true));
        s_Data->InstancedMeshShader = Shader::Create("Renderer3D_PBR_Instanced", WithFrameBlock(Variant(s_MeshVS, false, false, true)),
                                                     WithFrameBlock(Variant(s_MeshFS, false, false, true)));
        s_Data->InstancedShadowShader = Shader::Create("Renderer3D_Shadow_Instanced", Variant(s_ShadowVS, false, false, true), s_ShadowFS);
        s_Data->InstancedCutoutShadowShader = Shader::Create("Renderer3D_Shadow_Cutout_Instanced", Variant(s_ShadowVS, false, true, true),
                                                             Variant(s_ShadowFS, false, true));
        s_Data->SkyShader = Shader::Create("Renderer3D_Sky", s_SkyVS, s_SkyFS);
        s_Data->GridShader = Shader::Create("Editor_Grid", s_GridVS, s_GridFS);
        s_Data->VelocityShader = Shader::Create("Renderer3D_Velocity", Variant(s_VelocityVS, false), s_VelocityFS);
        s_Data->SkinnedVelocityShader = Shader::Create("Renderer3D_Velocity_Skinned", Variant(s_VelocityVS, true), s_VelocityFS);
        s_Data->TransparentVelocityShader =
            Shader::Create("Renderer3D_Velocity_Transparent", Variant(s_VelocityVS, false, true), Variant(s_VelocityFS, false, true));
        s_Data->SkinnedTransparentVelocityShader =
            Shader::Create("Renderer3D_Velocity_Transparent_Skinned", Variant(s_VelocityVS, true, true), Variant(s_VelocityFS, false, true));

        // The mesh shaders read the frame's values from one uniform buffer; their texture units never change.
        s_Data->FrameUniformBuffer = UniformBuffer::Create((uint32_t)sizeof(FrameUniforms), FrameBlockBinding);
        GLint fragmentUnits = 0;
        glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragmentUnits);
        s_Data->LocalShadowsSupported = fragmentUnits > GLint(LocalShadowUnit);
        if (!s_Data->LocalShadowsSupported)
            ZM_CORE_WARN("Renderer3D: {} fragment texture units - point and spot lights cast no shadows (they need {})", fragmentUnits,
                         LocalShadowUnit + 1);
        s_Data->LocalShadowUniformBuffer = UniformBuffer::Create((uint32_t)sizeof(LocalShadowUniforms), LocalShadowBlockBinding);
        for (auto& shader : { s_Data->MeshShader, s_Data->SkinnedMeshShader, s_Data->InstancedMeshShader, s_Data->TerrainShader })
        {
            if (!shader->BindUniformBlock("ZaminFrame", FrameBlockBinding))
                ZM_CORE_ERROR("Shader '{}': the ZaminFrame uniform block was not found", shader->GetName());
            if (!shader->BindUniformBlock("ZaminLocalShadows", LocalShadowBlockBinding))
                ZM_CORE_ERROR("Shader '{}': the ZaminLocalShadows uniform block was not found", shader->GetName());
            shader->Bind();
            shader->SetInt("u_AlbedoMap", 0);
            shader->SetInt("u_ShadowMap", 1);
            shader->SetInt("u_NormalMap", 2);
            shader->SetInt("u_MetalRoughMap", 3);
            shader->SetInt("u_EmissiveMap", 4);
            shader->SetInt("u_EnvMap", 5);
            shader->SetInt("u_LightClusters", (int)LightClusterUnit);
            // (Without the unit the sampler shares the sun's atlas unit - the same sampler type - and is never read.)
            shader->SetInt("u_LocalShadowAtlas", s_Data->LocalShadowsSupported ? (int)LocalShadowUnit : 1);
        }

        TextureSpecification spec;
        spec.GenerateMips = false;
        s_Data->WhiteTexture = Texture2D::Create(spec);
        uint32_t white = 0xffffffff;
        s_Data->WhiteTexture->SetData(&white, 4);

        FramebufferSpecification fbSpec;
        fbSpec.Width = fbSpec.Height = s_Data->ShadowMapSize;
        fbSpec.Attachments = { FramebufferTextureFormat::DEPTH32F };
        s_Data->ShadowMap = Framebuffer::Create(fbSpec);

        s_Data->InstanceBuffer = VertexBuffer::Create(MaxInstancesPerDraw * (uint32_t)sizeof(InstanceData));
        BufferLayout instanceLayout({
            { ShaderDataType::Mat4, "a_InstanceModel" },
            { ShaderDataType::Mat3, "a_InstanceNormalMatrix" },
            { ShaderDataType::Int, "a_InstanceEntityID" },
        });
        s_Data->InstanceBuffer->SetLayout(instanceLayout.SetPerInstance(true));
        s_Data->InstanceScratch.reserve(MaxInstancesPerDraw);
    }

    static void ReleaseScenePackets();

    void Renderer3D::Shutdown()
    {
        ReleaseScenePackets(); // (they hold textures and meshes of the last frame: freed while the context lives)
        WorldHLODBatch::OnRendererShutdown(); // a batch that outlives the renderer frees nothing of the GL context
        HiZBuilder::Shutdown();
        if (s_Data->ImmediateClusters)
            RenderBufferPool::Release(s_Data->ImmediateClusters);
        delete s_Data;
        s_Data = nullptr;
    }

    uint32_t Renderer3D::GetShadowMapRendererID() { return s_Data->ShadowMap->GetDepthAttachmentRendererID(); }

    const std::vector<Renderer3D::LocalShadowInfo>& Renderer3D::GetLastLocalShadows()
    {
        static const std::vector<LocalShadowInfo> s_None;
        return s_Data ? s_Data->LastLocalShadows : s_None;
    }

    uint32_t Renderer3D::GetLocalShadowAtlasRendererID()
    {
        return s_Data && s_Data->LocalShadowMap ? s_Data->LocalShadowMap->GetDepthAttachmentRendererID() : 0;
    }

    uint32_t Renderer3D::GetLocalShadowAtlasSize() { return s_Data && s_Data->LocalShadowMap ? s_Data->LocalShadowMapSize : 0; }

    bool Renderer3D::AreLocalShadowsSupported() { return s_Data && s_Data->LocalShadowsSupported; }

    void Renderer3D::BeginScene(const glm::mat4& view, const glm::mat4& projection, const glm::vec3& cameraPosition,
                                const SceneEnvironment& environment)
    {
        s_Data->View = view;
        s_Data->Projection = projection;
        s_Data->CameraPosition = cameraPosition;
        s_Data->Environment = environment;
        // The quality level limits the scene's shadows (atlas, filter, cascades, distance, on / off).
        const QualityLevel& quality = Quality::GetActive();
        s_Data->Environment.Shadows = quality.ApplyTo(environment.Shadows);
        s_Data->Environment.ShadowDistance = quality.ApplyShadowDistance(environment.ShadowDistance);
        s_Data->Environment.Sun.CastShadows = quality.AllowsSunShadows(environment.Sun.CastShadows);
        s_Data->Queue.clear();
        s_Data->GridSubmitted = false;
    }

    void Renderer3D::SubmitGrid(int plane, const GridSettings& settings)
    {
        s_Data->GridSubmitted = true;
        s_Data->GridPlane = plane;
        s_Data->Grid = settings;
    }

    SurfaceState Renderer3D::GetSurfaceState(const Material& material, const glm::mat4& transform, bool castShadows)
    {
        SurfaceState state;
        state.Mirrored = glm::determinant(glm::mat3(transform)) < 0.0f;
        state.Cull = material.DoubleSided ? CullMode::None : (state.Mirrored ? CullMode::Front : CullMode::Back);
        switch (material.BlendMode)
        {
            case MaterialBlendMode::Opaque:
                state.Queue = SurfaceState::Pass::Opaque;
                break;
            case MaterialBlendMode::Cutout:
                state.Queue = SurfaceState::Pass::Cutout;
                state.AlphaTestedShadow = true;
                break;
            case MaterialBlendMode::Transparent:
                state.Queue = SurfaceState::Pass::Transparent;
                state.Blend = BlendMode::Premultiplied;
                state.DepthWrite = false;
                state.TwoSidedBlend = material.DoubleSided;
                castShadows = false;
                break;
        }
        state.CastsShadow = castShadows;
        if (!castShadows)
            state.AlphaTestedShadow = false;
        return state;
    }

    void Renderer3D::SubmitMesh(const Ref<Mesh>& mesh, const glm::mat4& transform, const Material& material, int entityID, bool castShadows,
                                const std::vector<glm::mat4>* joints)
    {
        if (!mesh) return;
        DrawItem item{ mesh, transform, material, entityID, castShadows, {}, {} };
        if (mesh->IsSkinned())
        {
            if (joints && !joints->empty()) item.Joints = *joints;
            item.Joints.resize(MaxJoints, glm::mat4(1.0f));
        }
        item.WorldBounds = GetWorldBounds(*mesh, transform, mesh->IsSkinned() ? &item.Joints : nullptr);
        s_Data->Queue.push_back(std::move(item));
    }

    void Renderer3D::SubmitTerrain(const Ref<Mesh>& mesh, const glm::mat4& transform,
                                   const Ref<TerrainSurface>& surface, int entityID, bool castShadows)
    {
        if (!mesh || mesh->IsSkinned() || !surface || !surface->Weights) return;
        SubmitMesh(mesh, transform, Material{}, entityID, castShadows);
        s_Data->Queue.back().Surface = surface;
    }

    static bool s_FoliageLODDebug = false;
    void Renderer3D::SetFoliageLODDebugView(bool enabled) { s_FoliageLODDebug = enabled; }
    bool Renderer3D::IsFoliageLODDebugView() { return s_FoliageLODDebug; }

    void Renderer3D::SubmitFoliage(const Ref<FoliageBatch>& batch)
    {
        if(!batch||!batch->GetStats().Instances)return;
        auto debug=[](Material m,glm::vec3 color){
            if(!s_FoliageLODDebug)return m;
            Material flat;flat.Albedo=glm::vec4(color,1);flat.Roughness=.85f;flat.BlendMode=m.BlendMode;flat.AlphaCutoff=m.AlphaCutoff;
            if(m.BlendMode==MaterialBlendMode::Cutout){flat.AlbedoMap=m.AlbedoMap;flat.Tiling=m.Tiling;flat.Offset=m.Offset;}
            return flat;
        };
        static const glm::vec3 lodColors[3]{{.2f,.85f,.25f},{.95f,.8f,.1f},{.85f,.2f,.75f}};
        for(uint32_t lod=0;lod<2;++lod)for(const auto& part:batch->Parts[lod])
        {
            if(!part.Geometry||part.Geometry->IsSkinned())continue;
            DrawItem item{part.Geometry,glm::mat4(1),debug(part.Mat,lodColors[lod]),batch->EntityID,batch->CastShadows,{},{}};
            if(batch->Mirrored)item.Transform[0][0]=-1;
            item.WorldBounds=batch->Bounds;item.Foliage=batch;item.FoliageLOD=lod;s_Data->Queue.push_back(std::move(item));
        }
        // The HLOD proxies (world-space clumps, one multi-draw per crossfade step); they cast no shadow.
        if(const auto& proxy=batch->GetHLODMesh())
        {
            DrawItem item{proxy,glm::mat4(1),debug(batch->GetHLODMaterial(),lodColors[2]),batch->EntityID,false,{},{}};
            item.WorldBounds=batch->Bounds;item.Foliage=batch;item.FoliageLOD=2;s_Data->Queue.push_back(std::move(item));
        }
    }

    void Renderer3D::SubmitWorldHLOD(const Ref<WorldHLODBatch>& batch)
    {
        if (!batch) return;
        // The per-proxy frustum test now (the camera is BeginScene's); the batch as a whole is culled by its bounds.
        batch->Cull(Frustum::FromViewProjection(s_Data->Projection * s_Data->View));
        const AABB bounds = batch->GetBounds();
        if (!bounds.IsValid() || !batch->GetStats().Drawn) return;
        // (the queue needs a mesh: the cached cube stands in, never drawn; the library owns it, not a static here)
        DrawItem item{ MeshLibrary::GetPrimitive(PrimitiveMesh::Cube), batch->GetModel(), batch->GetMaterial(), batch->EntityID, false, {}, bounds };
        if (s_FoliageLODDebug)
        {
            Material flat;
            flat.Albedo = glm::vec4(.2f, .55f, .95f, 1);
            flat.Roughness = .85f;
            item.Mat = flat;
        }
        item.WorldHLOD = batch;
        s_Data->Queue.push_back(std::move(item));
    }

    AABB Renderer3D::GetWorldBounds(const Mesh& mesh, const glm::mat4& transform, const std::vector<glm::mat4>* joints)
    {
        AABB local = mesh.GetBounds();
        if (mesh.IsSkinned())
            local = SkinnedBounds(local, joints && !joints->empty() ? joints->data() : nullptr, joints ? joints->size() : 0);
        return TransformAABB(local, transform);
    }

    bool Renderer3D::DebugViewUsesPostProcessing(RenderDebugView view)
    {
        return view == RenderDebugView::Lit || view == RenderDebugView::LightingOnly;
    }

    static bool s_ShadowReceiverCulling = true;
    static bool s_OcclusionCulling = true, s_LightClusterOverlay = false, s_OcclusionOverlay = false;
    static bool s_GPUOcclusion = true, s_OcclusionValidation = false, s_ClusterValidation = false;
    void Renderer3D::SetLightClusterValidation(bool enabled) { s_ClusterValidation = enabled; }
    void Renderer3D::SetGPULightClusters(bool enabled) { GPULightClusters::SetEnabled(enabled); }
    bool Renderer3D::IsGPULightClustersEnabled() { return GPULightClusters::IsEnabled(); }
    bool Renderer3D::IsGPULightClustersActive() { return GPULightClusters::IsActive(); }
    bool Renderer3D::IsGPULightClustersSupported() { return GPULightClusters::IsSupported(); }

    void Renderer3D::SetGPUOcclusion(bool enabled) { s_GPUOcclusion = enabled; }
    bool Renderer3D::IsGPUOcclusionEnabled() { return s_GPUOcclusion; }
    bool Renderer3D::IsGPUOcclusionActive() { return s_GPUOcclusion && GPUOcclusion::IsSupported(); }
    bool Renderer3D::IsGPUOcclusionSupported() { return GPUOcclusion::IsSupported(); }
    void Renderer3D::SetOcclusionValidation(bool enabled) { s_OcclusionValidation = enabled; }

    void Renderer3D::SetOcclusionCulling(bool enabled) { s_OcclusionCulling = enabled; }
    bool Renderer3D::IsOcclusionCullingEnabled() { return s_OcclusionCulling; }
    void Renderer3D::SetLightClusterOverlay(bool enabled) { s_LightClusterOverlay = enabled; }
    bool Renderer3D::IsLightClusterOverlay() { return s_LightClusterOverlay; }
    void Renderer3D::SetOcclusionOverlay(bool enabled) { s_OcclusionOverlay = enabled; }
    bool Renderer3D::IsOcclusionOverlay() { return s_OcclusionOverlay; }

    void Renderer3D::SetShadowReceiverCulling(bool enabled) { s_ShadowReceiverCulling = enabled; }
    bool Renderer3D::IsShadowReceiverCullingEnabled() { return s_ShadowReceiverCulling; }

    Frustum Renderer3D::GetShadowReceiverVolume(const glm::mat4& view, const glm::mat4& viewProjection, float nearDepth, float farDepth,
                                                float margin)
    {
        Frustum volume = Frustum::FromViewProjection(viewProjection);
        for (glm::vec4& plane : volume.Planes)
            plane.w += margin;
        // View depth = -(view * p).z; the view matrix is rigid, its third row a unit vector.
        const glm::vec3 row(view[0][2], view[1][2], view[2][2]);
        const float length = glm::length(row);
        if (length > 1e-6f)
        {
            const glm::vec3 n = row / length;
            const float w = view[3][2] / length;
            // depth - near >= 0  and  far - depth >= 0 (both pushed out by the margin too)
            volume.Planes[4] = glm::vec4(-n, -w - nearDepth + margin);
            volume.Planes[5] = glm::vec4(n, w + farDepth + margin);
        }
        return volume;
    }

    bool Renderer3D::ShadowReachesVolume(const AABB& caster, const glm::vec3& lightDirection, float reach, const Frustum& receivers)
    {
        if (caster.Min.x > caster.Max.x || caster.Min.y > caster.Max.y || caster.Min.z > caster.Max.z)
            return false;
        const glm::vec3 sweep = lightDirection * std::max(0.0f, reach);
        for (const glm::vec4& plane : receivers.Planes)
        {
            // The box's corner furthest along the normal, then the sweep's end if it goes further.
            const glm::vec3 n(plane);
            const glm::vec3 corner(n.x >= 0.0f ? caster.Max.x : caster.Min.x, n.y >= 0.0f ? caster.Max.y : caster.Min.y,
                                   n.z >= 0.0f ? caster.Max.z : caster.Min.z);
            if (glm::dot(n, corner) + std::max(0.0f, glm::dot(n, sweep)) + plane.w < 0.0f)
                return false;
        }
        return true;
    }

    void Renderer3D::SetFrustumCulling(bool enabled)
    {
        if (s_Data) s_Data->FrustumCulling = enabled;
    }

    bool Renderer3D::IsFrustumCullingEnabled() { return !s_Data || s_Data->FrustumCulling; }

    void Renderer3D::SetMaterialWarmUp(bool enabled)
    {
        if (!s_Data) return;
        s_Data->MaterialWarmUp = enabled;
        if (!enabled) s_Data->WarmUpStep = 0;
    }

    bool Renderer3D::IsMaterialWarmUpEnabled() { return s_Data && s_Data->MaterialWarmUp; }

    void Renderer3D::RequestMaterialWarmUp()
    {
        if (!s_Data || !s_Data->MaterialWarmUp) return;
        s_Data->WarmUpStep = 1;
        s_Data->WarmUpWaited = 0;
    }

    bool Renderer3D::IsMaterialWarmUpPending() { return s_Data && s_Data->WarmUpStep != 0; }
    uint64_t Renderer3D::GetMaterialWarmUpCount() { return s_Data ? s_Data->WarmUpCount : 0; }

    void Renderer3D::SetInstancing(bool enabled)
    {
        if (s_Data) s_Data->Instancing = enabled;
    }

    bool Renderer3D::IsInstancingEnabled() { return !s_Data || s_Data->Instancing; }

    bool Renderer3D::SameInstanceMaterial(const Material& a, const Material& b)
    {
        // Every value DrawQueued hands the mesh shader (the emission as the product it sends).
        return a.AlbedoMap == b.AlbedoMap && a.NormalMap == b.NormalMap && a.MetalRoughMap == b.MetalRoughMap &&
               a.EmissiveMap == b.EmissiveMap && a.Albedo == b.Albedo && a.Tiling == b.Tiling && a.Offset == b.Offset &&
               a.Metallic == b.Metallic && a.Roughness == b.Roughness && a.GetEmissionRadiance() == b.GetEmissionRadiance() &&
               a.NormalStrength == b.NormalStrength && a.Shader == b.Shader && a.BlendMode == b.BlendMode &&
               a.AlphaCutoff == b.AlphaCutoff && a.PreserveSpecular == b.PreserveSpecular && a.DoubleSided == b.DoubleSided;
    }

    static size_t HashCombine(size_t seed, size_t value)
    {
        return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2));
    }

    // Batches of instances, flat: Items[Offsets[b] .. Offsets[b + 1]) is batch b. Kept between frames with
    // its scratch (the passes group every frame: no allocations once they have grown).
    struct FlatBatches
    {
        std::vector<size_t> Items, Offsets;
        std::vector<size_t> Next, Head, Tail, Size; // a linked list of items per batch while grouping
        std::vector<std::pair<size_t, size_t>> Table; // open addressing: (hash, batch + 1), 0 = empty

        size_t Count() const { return Offsets.empty() ? 0 : Offsets.size() - 1; }
        std::span<const size_t> Batch(size_t b) const { return { Items.data() + Offsets[b], Offsets[b + 1] - Offsets[b] }; }
    };

    // Groups of `count` items: items that `same` says draw alike (and `canGroup` allows) join the
    // first open group of their kind; `hash` must be equal for items `same` accepts. Batches come in
    // the order of their first item, their items in order.
    template<typename CanGroup, typename Hash, typename Same>
    static void GroupInstances(size_t count, uint32_t maxPerDraw, CanGroup canGroup, Hash hash, Same same, FlatBatches& out)
    {
        constexpr size_t None = ~size_t(0);
        maxPerDraw = std::max(maxPerDraw, 1u);
        out.Next.assign(count, None);
        out.Head.clear();
        out.Tail.clear();
        out.Size.clear();
        size_t tableSize = 16;
        while (tableSize < count * 2)
            tableSize *= 2;
        out.Table.assign(tableSize, { 0, 0 });
        const size_t mask = tableSize - 1;
        auto newBatch = [&](size_t i) {
            out.Head.push_back(i);
            out.Tail.push_back(i);
            out.Size.push_back(1);
            return out.Head.size() - 1;
        };
        for (size_t i = 0; i < count; i++)
        {
            if (!canGroup(i))
            {
                newBatch(i);
                continue;
            }
            const size_t h = hash(i);
            // The batches of this hash in the order they were made (linear probing keeps it): the first
            // that is not full and draws alike takes it; an empty slot ends the chain - a new batch.
            for (size_t slot = h & mask;; slot = (slot + 1) & mask)
            {
                auto& entry = out.Table[slot];
                if (entry.second == 0)
                {
                    entry = { h, newBatch(i) + 1 };
                    break;
                }
                const size_t b = entry.second - 1;
                if (entry.first == h && out.Size[b] < maxPerDraw && same(out.Head[b], i))
                {
                    out.Next[out.Tail[b]] = i;
                    out.Tail[b] = i;
                    out.Size[b]++;
                    break;
                }
            }
        }
        out.Items.clear();
        out.Offsets.clear();
        out.Offsets.push_back(0);
        for (size_t b = 0; b < out.Head.size(); b++)
        {
            for (size_t i = out.Head[b]; i != None; i = out.Next[i])
                out.Items.push_back(i);
            out.Offsets.push_back(out.Items.size());
        }
    }

    // Off for the view being drawn while the material warm-up draws every mesh on its own (its second frame).
    static bool s_WarmUpWithoutInstancing = false;

    static void BuildInstanceBatchesFlat(const std::vector<Renderer3D::InstanceCandidate>& items, uint32_t maxPerDraw, FlatBatches& out)
    {
        const bool instancing = Renderer3D::IsInstancingEnabled() && !s_WarmUpWithoutInstancing;
        GroupInstances(
            items.size(), maxPerDraw,
            [&](size_t i) {
                const Renderer3D::InstanceCandidate& c = items[i];
                return instancing && c.MeshKey && c.Mat && !c.Skinned && c.Mat->BlendMode != MaterialBlendMode::Transparent;
            },
            [&](size_t i) {
                const Renderer3D::InstanceCandidate& c = items[i];
                size_t h = std::hash<const void*>()(c.MeshKey);
                h = HashCombine(h, std::hash<const void*>()(c.Mat->AlbedoMap.get()));
                h = HashCombine(h, (size_t)c.Mat->BlendMode * 2 + (c.Mirrored ? 1 : 0));
                return h;
            },
            [&](size_t a, size_t b) {
                const Renderer3D::InstanceCandidate& x = items[a];
                const Renderer3D::InstanceCandidate& y = items[b];
                return x.MeshKey == y.MeshKey && x.Mirrored == y.Mirrored && Renderer3D::SameInstanceMaterial(*x.Mat, *y.Mat);
            },
            out);
    }

    std::vector<std::vector<size_t>> Renderer3D::BuildInstanceBatches(const std::vector<InstanceCandidate>& items, uint32_t maxPerDraw)
    {
        FlatBatches flat;
        BuildInstanceBatchesFlat(items, maxPerDraw, flat);
        std::vector<std::vector<size_t>> batches;
        batches.reserve(flat.Count());
        for (size_t b = 0; b < flat.Count(); b++)
        {
            std::span<const size_t> batch = flat.Batch(b);
            batches.emplace_back(batch.begin(), batch.end());
        }
        return batches;
    }

    void ShadowSettings::Sanitize()
    {
        if (AtlasSize < 1536) AtlasSize = 1024;
        else if (AtlasSize < 3072) AtlasSize = 2048;
        else AtlasSize = 4096;
        if ((int)Filter >= ShadowFilterCount)
            Filter = ShadowFilter::PCF3x3;
        CascadeCount = std::clamp(CascadeCount, 1, MaxCascades);
        CascadeSplit = std::isfinite(CascadeSplit) ? std::clamp(CascadeSplit, 0.0f, 1.0f) : 0.75f;
        DepthBias = std::isfinite(DepthBias) ? std::clamp(DepthBias, 0.0f, MaxDepthBias) : 0.0005f;
        NormalBias = std::isfinite(NormalBias) ? std::clamp(NormalBias, 0.0f, MaxNormalBias) : 1.0f;
        LocalLights = std::min(LocalLights, LocalShadowPlanner::MaxLights);
        if (LocalAtlasSize < 1536) LocalAtlasSize = 1024;
        else if (LocalAtlasSize < 3072) LocalAtlasSize = 2048;
        else LocalAtlasSize = 4096;
    }

    void SkySettings::Sanitize()
    {
        auto finiteOr = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
        Curve = std::clamp(finiteOr(Curve, 0.6f), 0.05f, 5.0f);
        GroundFade = std::clamp(finiteOr(GroundFade, 3.0f), 0.1f, 50.0f);
        SunSize = std::clamp(finiteOr(SunSize, DefaultSunSize), MinSunSize, MaxSunSize);
        SunIntensity = std::clamp(finiteOr(SunIntensity, 4.0f), 0.0f, 100.0f);
        SunGlow = std::clamp(finiteOr(SunGlow, 0.18f), 0.0f, 10.0f);
    }

    float SkySettings::GetSunDiscExponent() const
    {
        // pow(cos a, e) is about exp(-e a^2 / 2): a disc twice as wide needs a quarter of the exponent.
        float size = std::isfinite(SunSize) ? std::clamp(SunSize, MinSunSize, MaxSunSize) : DefaultSunSize;
        float ratio = DefaultSunSize / size;
        return 900.0f * ratio * ratio;
    }

    float SkySettings::GetSunBrightness(float angleDegrees) const
    {
        if (!SunDisc)
            return 0.0f;
        SkySettings s = *this;
        s.Sanitize();
        float d = std::max(std::cos(glm::radians(std::clamp(angleDegrees, 0.0f, 180.0f))), 0.0f);
        return std::pow(d, s.GetSunDiscExponent()) * s.SunIntensity + std::pow(d, 12.0f) * s.SunGlow;
    }

    std::vector<float> Renderer3D::GetCascadeSplits(float nearDepth, float farDepth, int count, float split)
    {
        count = std::clamp(count, 1, ShadowSettings::MaxCascades);
        float n = std::max(nearDepth, 1e-4f), f = std::max(farDepth, n * 1.001f);
        float lambda = std::isfinite(split) ? std::clamp(split, 0.0f, 1.0f) : 0.75f;
        std::vector<float> splits((size_t)count);
        for (int i = 0; i < count; i++)
        {
            float p = (i + 1) / (float)count;
            float uniformSplit = n + (f - n) * p;
            float logSplit = n * std::pow(f / n, p);
            splits[(size_t)i] = glm::mix(uniformSplit, logSplit, lambda);
        }
        return splits;
    }

    struct CascadeData
    {
        int Count = 1;
        int AtlasTiles = 2;       // cascade tiles per atlas side
        uint32_t TileSize = 2048; // texels per side of a tile
        glm::mat4 LightSpace[ShadowSettings::MaxCascades]{ glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
        float Splits[ShadowSettings::MaxCascades]{ 0.0f, 0.0f, 0.0f, 0.0f };
        float TexelWorld[ShadowSettings::MaxCascades]{ 0.05f, 0.05f, 0.05f, 0.05f };
        float Depth[ShadowSettings::MaxCascades]{ 0.0f, 0.0f, 0.0f, 0.0f }; // the light-space box's depth (how far a shadow can reach)
    };

    namespace {
    // What the passes of one 3D scene share (Renderer3D::EndScene's stages): worked out once by PrepareStages.
        struct StageState
        {
            glm::mat4 ViewProj{ 1.0f };
            ShadowSettings Shadow;
            SkySettings Sky;
            bool Shadows = false, WireOnly = false, Culling = true, FoliageCulled = false;
            CascadeData Cascades;
            std::vector<SurfaceState> States;  // per queued mesh
            std::vector<uint8_t> Visible;      // per queued mesh: inside the camera's frustum
            std::vector<size_t> Transparent;   // the transparent meshes in drawing order
            // Clustered lights: the grid of this camera, the buffer texture's contents (lights, cluster records, indices)
            // and, while a pass draws, the buffer texture holding them.
            LightClusterGrid Clusters;
            std::vector<glm::uvec4> ClusterData;
            uint32_t ClusterLights = 0, ClusterBase = 0, IndexBase = 0;
            uint32_t ClusterTexture = 0;
            // The GPU build (a compute pass of the frame graph): ClusterData holds only the lights, the pass writes the
            // records and indices into a buffer of ClusterTexels texels from ClusterInput (LightClusterGrid::PackGPUInput).
            bool ClusterGPU = false;
            uint64_t ClusterTexels = 0;
            std::vector<glm::uvec4> ClusterInput;
            GPULightClusters::Layout ClusterLayout;
            // Occlusion culling: per queued mesh 0 = phase one (drawn untested), 1 = phase two (tested first).
            bool Occlusion = false;
            uint32_t Candidates = 0;             // meshes inside the frustum when the phases ran
            std::vector<uint8_t> Phase;
            OcclusionHistory* History = nullptr; // the view's (the first scene of a frame graph)
            HiZBuffer Pyramid;                    // this frame's (the first phase's depth)
            std::vector<AABB> OverlayCulled, OverlayDrawn; // the occlusion overlay's boxes
            // The GPU test: phase two as indirect draws - the batches in drawing order (first into PhaseTwoItems, count,
            // command), each transparent mesh's command (-1: drawn untested), and while a pass draws the command buffer.
            bool GPUOcclusion = false;
            OcclusionDrawList DrawList;
            std::vector<size_t> PhaseTwoItems;
            std::vector<glm::uvec3> PhaseTwoBatches;
            std::vector<int32_t> TransparentCommand;
            uint32_t CommandBuffer = 0;
            // Point / spot light shadows: whether this scene has any, the planner's candidates and slots (its shadowed
            // lights), each view's matrix and atlas tile (as the shader's block), and per local light its first view + 1
            // (0: none; the cluster records).
            bool LocalShadows = false;
            std::vector<LocalShadowCandidate> LocalCandidates;
            std::vector<LocalShadowSlot> LocalSlots;
            std::vector<glm::mat4> LocalViews;
            std::vector<glm::vec4> LocalTiles;
            std::vector<uint32_t> LightShadowView;
        };
        StageState s_Stage;

    // A 3D scene recorded into a view's frame graph: its camera, environment, queue and stage state, waiting for its
    // passes. Each pass swaps it into the renderer, runs its stage and swaps it back out (the lists move, nothing is
    // copied); packets are reused frame after frame.
        struct ScenePacket
        {
            glm::mat4 View{ 1.0f }, Projection{ 1.0f };
            glm::vec3 CameraPosition{ 0.0f };
            SceneEnvironment Environment;
            std::vector<DrawItem> Queue;
            bool GridSubmitted = false;
            int GridPlane = 0;
            GridSettings Grid;
            StageState Stage;
        // Temporal AA: the meshes that moved since the last frame (queue index, last frame's transform and joints).
            struct Moved
            {
                size_t Item;
                glm::mat4 PrevModel;
                uint32_t JointOffset, JointCount;
            };
            std::vector<Moved> Velocity;
            std::vector<Moved> VelocityTransparent; // transparent meshes that moved, in their drawing order (back to front)
            std::vector<glm::mat4> VelocityJoints;
            bool InUse = false;
        };
        std::vector<std::unique_ptr<ScenePacket>> s_Packets;

        void SwapPacket(ScenePacket& packet)
        {
            std::swap(s_Data->View, packet.View);
            std::swap(s_Data->Projection, packet.Projection);
            std::swap(s_Data->CameraPosition, packet.CameraPosition);
            std::swap(s_Data->Environment, packet.Environment);
            std::swap(s_Data->Queue, packet.Queue);
            std::swap(s_Data->GridSubmitted, packet.GridSubmitted);
            std::swap(s_Data->GridPlane, packet.GridPlane);
            std::swap(s_Data->Grid, packet.Grid);
            std::swap(s_Stage, packet.Stage);
        }
    }

    static void ReleaseScenePackets()
    {
        s_Packets.clear();
        s_Stage = StageState{};
    }

    static glm::mat4 FitLightToSphere(const glm::vec3& dir, const glm::vec3& center, float radius, float cascadeSize, float& texelWorld)
    {
        glm::vec3 up = std::abs(dir.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        float back = radius + 60.0f; // include casters between the light and the slice
        glm::mat4 lightView = glm::lookAt(center - dir * back, center, up);
        texelWorld = (radius * 2.0f) / cascadeSize;
        // snap to the texel grid to avoid shimmering while the camera moves
        glm::vec4 origin = lightView * glm::vec4(0, 0, 0, 1);
        glm::vec2 snapped = glm::floor(glm::vec2(origin) / texelWorld) * texelWorld;
        glm::mat4 snap = glm::translate(glm::mat4(1.0f), glm::vec3(snapped - glm::vec2(origin), 0.0f));
        glm::mat4 lightProj = glm::ortho(-radius, radius, -radius, radius, 0.1f, back + radius * 2.0f);
        return lightProj * snap * lightView;
    }

    static CascadeData ComputeCascades(const SceneEnvironment& env, const glm::vec3& cameraPos, const glm::mat4& view, const glm::mat4& proj)
    {
        CascadeData c;
        ShadowSettings settings = env.Shadows;
        settings.Sanitize();
        glm::vec3 dir = glm::normalize(env.Sun.Direction);
        const bool perspective = proj[3][3] == 0.0f;
        // 2x2 tiles of the atlas; a single cascade (always the case for an orthographic camera)
        // has all of it.
        c.Count = settings.GetCascadeCount(perspective);
        c.AtlasTiles = settings.GetAtlasTiles(perspective);
        c.TileSize = settings.GetTileSize(perspective);
        const float cascadeSize = (float)c.TileSize;
        if (!perspective)
        {
            // orthographic cameras: a single cascade around the view center
            glm::vec3 forward = -glm::vec3(glm::inverse(view)[2]);
            float half = env.ShadowDistance * 0.5f;
            c.LightSpace[0] = FitLightToSphere(dir, cameraPos + forward * half, half, cascadeSize, c.TexelWorld[0]);
            c.Depth[0] = half * 3.0f + 60.0f; // (FitLightToSphere: back + 2 radii)
            c.Splits[0] = env.ShadowDistance * 2.0f;
            return c;
        }

        float camNear = proj[3][2] / (proj[2][2] - 1.0f);
        float camFar = proj[3][2] / (proj[2][2] + 1.0f);
        float n = std::max(0.05f, camNear), f = std::min(camFar, env.ShadowDistance);
        glm::mat4 invViewProj = glm::inverse(proj * view);
        glm::vec3 nearCorners[4], farCorners[4];
        const glm::vec2 ndc[4] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
        for (int i = 0; i < 4; i++)
        {
            glm::vec4 a = invViewProj * glm::vec4(ndc[i], -1.0f, 1.0f);
            glm::vec4 b = invViewProj * glm::vec4(ndc[i], 1.0f, 1.0f);
            nearCorners[i] = glm::vec3(a) / a.w;
            farCorners[i] = glm::vec3(b) / b.w;
        }

        const std::vector<float> splits = Renderer3D::GetCascadeSplits(n, f, c.Count, settings.CascadeSplit);
        float prev = n;
        for (int i = 0; i < c.Count; i++)
        {
            float split = splits[(size_t)i];

            glm::vec3 corners[8];
            for (int k = 0; k < 4; k++)
            {
                float t0 = (prev - camNear) / (camFar - camNear), t1 = (split - camNear) / (camFar - camNear);
                corners[k] = glm::mix(nearCorners[k], farCorners[k], t0);
                corners[k + 4] = glm::mix(nearCorners[k], farCorners[k], t1);
            }
            glm::vec3 center(0.0f);
            for (auto& v : corners) center += v;
            center /= 8.0f;
            float radius = 0.0f;
            for (auto& v : corners) radius = std::max(radius, glm::length(v - center));
            radius = std::ceil(radius * 16.0f) / 16.0f;

            c.LightSpace[i] = FitLightToSphere(dir, center, radius, cascadeSize, c.TexelWorld[i]);
            c.Depth[i] = radius * 3.0f + 60.0f;
            c.Splits[i] = split;
            prev = split;
        }
        return c;
    }

    // The point + spot lights (point lights first, as the scene gave them) clustered for this camera, and the buffer
    // texture's contents: 4 texels a light (the fourth: its shadow's first view + 1, st.LightShadowView), one record per
    // cluster (first index, count), the indices four to a texel.
    static void PackLightClusters(StageState& st, const SceneEnvironment& env, const glm::mat4& view, const glm::mat4& projection)
    {
        auto& stats = Renderer::GetStats();
        st.ClusterData.clear();
        st.ClusterLights = 0;
        st.ClusterTexture = 0;
        st.ClusterGPU = false;
        st.ClusterTexels = 0;
        st.ClusterInput.clear();
        const size_t total = std::min<size_t>(env.PointLights.size() + env.SpotLights.size(), Renderer3D::MaxLocalLights);
        if (total == 0)
            return;
        static std::vector<ClusterLight> spheres;
        spheres.clear();
        auto emit = [&](const glm::vec3& position, float range, const glm::vec4& radiance, const glm::vec4& dirCos) {
            const glm::vec4 posRange(position, range);
            for (const glm::vec4& v : { posRange, radiance, dirCos })
                st.ClusterData.push_back(glm::floatBitsToUint(v));
            const size_t light = spheres.size();
            st.ClusterData.push_back({ light < st.LightShadowView.size() ? st.LightShadowView[light] : 0u, 0u, 0u, 0u });
            spheres.push_back({ position, range });
        };
        for (const PointLight& pl : env.PointLights)
        {
            if (spheres.size() == total) break;
            emit(pl.Position, pl.Radius, glm::vec4(pl.Color * pl.Intensity, -1.0f), glm::vec4(0.0f, 0.0f, 0.0f, -2.0f)); // no cone
        }
        for (const SpotLight& sl : env.SpotLights)
        {
            if (spheres.size() == total) break;
            const glm::vec2 cosines = Renderer3D::GetSpotCosines(sl.InnerAngle, sl.OuterAngle);
            const float len = glm::length(sl.Direction);
            const glm::vec3 dir = len > 1e-6f ? sl.Direction / len : glm::vec3(0.0f, -1.0f, 0.0f);
            emit(sl.Position, sl.Range, glm::vec4(sl.Color * sl.Intensity, cosines.x), glm::vec4(dir, cosines.y));
        }
        // The indices take what the buffer texture has left after the lights and the cluster records.
        LightClusterGrid& grid = st.Clusters;
        const glm::uvec3 defaults(LightClusterGrid::DefaultTilesX, LightClusterGrid::DefaultTilesY, LightClusterGrid::DefaultSlices);
        const bool few = spheres.size() <= LightClusterGrid::SingleClusterLights && LightClusterGrid::GetRendererDimensions() == defaults;
        const glm::uvec3 dimensions = few ? glm::uvec3(1u) : LightClusterGrid::GetRendererDimensions();
        grid.SetDimensions(dimensions.x, dimensions.y, dimensions.z);
        const uint64_t fixedTexels = uint64_t(spheres.size()) * 4 + grid.GetClusterCount();
        const uint64_t maxTexels = RenderCommand::GetMaxBufferTextureTexels();
        grid.SetMaxReferences(uint32_t(std::min<uint64_t>(maxTexels > fixedTexels ? (maxTexels - fixedTexels) * 4 : 0, LightClusterGrid::MaxReferences)));
        st.ClusterLights = uint32_t(spheres.size());
        // A grid of more than one cluster in a view's frame graph on GL 4.3: the CPU prepares it, a compute pass lists the
        // lights (GPULightClusters). Otherwise (one cluster, drawn at once, no compute shaders) the CPU builds it all.
        if (grid.GetClusterCount() > 1 && FrameRecording::GetActive() && GPULightClusters::IsActive())
        {
            grid.Prepare(view, projection, spheres);
            st.ClusterGPU = true;
            st.ClusterBase = uint32_t(st.ClusterData.size());
            st.IndexBase = st.ClusterBase + grid.GetClusterCount();
            st.ClusterTexels = uint64_t(st.IndexBase) + (grid.GetReferenceBound() + 3) / 4;
            grid.PackGPUInput(st.ClusterInput);
            st.ClusterInput.push_back(glm::uvec4(0u)); // the statistics
            st.ClusterInput.push_back(glm::uvec4(0u));
            GPULightClusters::Layout& layout = st.ClusterLayout;
            layout.SliceBase = uint32_t(st.ClusterInput.size());
            layout.SliceListBase = layout.SliceBase + grid.GetSlices();
            grid.PackGPUSliceLists(st.ClusterInput);
            layout.Clusters = grid.GetClusterCount();
            layout.TilesX = grid.GetTilesX();
            layout.TilesY = grid.GetTilesY();
            layout.Lights = st.ClusterLights;
            layout.ClusterBase = st.ClusterBase;
            layout.IndexBase = st.IndexBase;
            layout.MaxReferences = grid.GetMaxReferences();
            // The numbers of the last GPU build that came back (a frame or two late; validated: the validation's, exact).
            GPULightClusters::Stats late;
            if (!GPULightClusters::PollStats(late) || s_ClusterValidation)
                late = {};
            stats.LocalLights += st.ClusterLights;
            stats.ClusteredLights += late.VisibleLights;
            stats.LightClusterReferences += late.References;
            stats.LightClusterMax = std::max(stats.LightClusterMax, late.MaxPerCluster);
            stats.LightClusterOverflow += late.Overflow;
            stats.LightClusterMilliseconds += float(grid.GetStats().CPUMilliseconds);
            stats.LightClusterGPUBuilds++;
            return;
        }
        grid.Build(view, projection, spheres);
        st.ClusterBase = uint32_t(st.ClusterData.size());
        for (uint32_t k = 0; k < grid.GetClusterCount(); k++)
            st.ClusterData.push_back({ grid.GetOffsets()[k], grid.GetCounts()[k], 0u, 0u });
        st.IndexBase = uint32_t(st.ClusterData.size());
        const std::vector<uint32_t>& indices = grid.GetIndices();
        for (size_t i = 0; i < indices.size(); i += 4)
        {
            glm::uvec4 texel(0u);
            for (size_t k = 0; k < 4 && i + k < indices.size(); k++)
                texel[int(k)] = indices[i + k];
            st.ClusterData.push_back(texel);
        }
        const LightClusterStats& cs = grid.GetStats();
        stats.LocalLights += cs.Lights;
        stats.ClusteredLights += cs.VisibleLights;
        stats.LightClusterReferences += cs.References;
        stats.LightClusterMax = std::max(stats.LightClusterMax, cs.MaxPerCluster);
        stats.LightClusterOverflow += cs.Overflow;
        stats.LightClusterMilliseconds += float(cs.CPUMilliseconds);
    }

    // The bytes of the clusters' buffer (a size that changes every frame keeps one description).
    static RenderGraphBufferDesc LightClusterBufferDesc(const StageState& st)
    {
        const uint64_t texels = st.ClusterGPU ? st.ClusterTexels : uint64_t(st.ClusterData.size());
        return { RenderGraphBufferDesc::RoundUp(texels * sizeof(glm::uvec4)), RenderGraphBufferFormat::RGBA32UI };
    }

    // The directional lights besides the sun as the shader's uniform arrays (no shadows).
    struct ExtraSunArrays
    {
        uint32_t Count = 0;
        glm::vec4 Direction[Renderer3D::MaxDirectionalLights - 1];
        glm::vec4 Radiance[Renderer3D::MaxDirectionalLights - 1];
    };

    static ExtraSunArrays PackExtraSuns(const SceneEnvironment& env)
    {
        ExtraSunArrays out;
        for (const DirectionalLight& light : env.ExtraSuns)
        {
            if (out.Count == Renderer3D::MaxDirectionalLights - 1) break;
            float len = glm::length(light.Direction);
            glm::vec3 dir = len > 1e-6f ? light.Direction / len : glm::vec3(0.0f, -1.0f, 0.0f);
            out.Direction[out.Count] = glm::vec4(dir, 0.0f);
            out.Radiance[out.Count] = glm::vec4(light.Color * light.Intensity, 0.0f);
            out.Count++;
        }
        return out;
    }

    // The material's uniforms of the mesh shader (and its textures bound).
    // A material's map that can be sampled: nullptr for none, and for one still loading in the
    // background (AsyncLoader) - the material looks as it would without it until it is there.
    static const Texture2D* ReadyMap(const Ref<Texture2D>& map) { return map && map->IsReady() ? map.get() : nullptr; }

    static void ApplyMaterial(Shader& shader, const Material& m, bool mirrored)
    {
        const Texture2D* albedo = ReadyMap(m.AlbedoMap);
        const Texture2D* normal = ReadyMap(m.NormalMap);
        const Texture2D* metalRough = ReadyMap(m.MetalRoughMap);
        const Texture2D* emissive = ReadyMap(m.EmissiveMap);
        (albedo ? albedo : s_Data->WhiteTexture.get())->Bind(0);
        (normal ? normal : s_Data->WhiteTexture.get())->Bind(2);
        (metalRough ? metalRough : s_Data->WhiteTexture.get())->Bind(3);
        (emissive ? emissive : s_Data->WhiteTexture.get())->Bind(4);
        shader.SetInt("u_HasNormalMap", normal ? 1 : 0);
        shader.SetInt("u_HasMetalRoughMap", metalRough ? 1 : 0);
        shader.SetInt("u_HasEmissiveMap", emissive ? 1 : 0);
        shader.SetInt("u_AlbedoSRGB", !albedo || albedo->GetSpecification().SRGB ? 1 : 0);
        shader.SetInt("u_EmissiveSRGB", !emissive || emissive->GetSpecification().SRGB ? 1 : 0);
        shader.SetFloat("u_NormalStrength", m.NormalStrength);
        shader.SetFloat4("u_Albedo", m.Albedo);
        shader.SetFloat2("u_Tiling", m.Tiling);
        shader.SetFloat2("u_Offset", m.Offset);
        shader.SetFloat("u_Metallic", m.Metallic);
        shader.SetFloat("u_Roughness", m.Roughness);
        shader.SetFloat3("u_Emission", m.Emission * m.EmissionStrength);
        shader.SetInt("u_Unlit", m.Shader == MaterialShader::Unlit ? 1 : 0);
        shader.SetInt("u_BlendMode", (int)m.BlendMode);
        shader.SetFloat("u_AlphaCutoff", m.AlphaCutoff);
        shader.SetInt("u_PreserveSpecular", m.PreserveSpecular ? 1 : 0);
        shader.SetInt("u_Mirrored", mirrored ? 1 : 0);
    }

    // Fifteen texture units including the shared shadow atlas (1) and environment (5),
    // within the OpenGL 4.1 minimum of sixteen fragment texture units.
    static void ApplyTerrain(Shader& shader, const TerrainSurface& surface)
    {
        surface.Weights->Bind(0);
        shader.SetInt("u_TerrainWeights", 0);
        shader.SetFloat2("u_TerrainSize", surface.LocalSize);
        shader.SetFloat2("u_WeightUV", surface.WeightUV);
        constexpr int albedoUnits[] = { 2, 3, 4, 6 };
        for (size_t i = 0; i < 4; ++i)
        {
            auto suffix = "[" + std::to_string(i) + "]";
            auto bind = [&](const Ref<Texture2D>& texture, const char* uniform, int unit) {
                (texture ? texture : s_Data->WhiteTexture)->Bind(unit);
                shader.SetInt(std::string(uniform) + suffix, unit);
            };
            bind(surface.Albedo[i], "u_LayerAlbedo", albedoUnits[i]);
            bind(surface.Normal[i], "u_LayerNormal", int(7 + i));
            bind(surface.Mask[i], "u_LayerMask", int(11 + i));
            const auto& layer = surface.Layers[i];
            shader.SetFloat3("u_LayerColor" + suffix, layer.Color);
            shader.SetFloat("u_LayerTiling" + suffix, layer.Tiling);
            shader.SetInt("u_LayerSRGB" + suffix, !surface.Albedo[i] || surface.Albedo[i]->GetSpecification().SRGB ? 1 : 0);
            shader.SetFloat4("u_LayerPBR" + suffix, { layer.Roughness, layer.Metallic, layer.Occlusion,
                                                      surface.Normal[i] ? layer.NormalStrength : 0.0f });
        }
    }

    static glm::mat3 NormalMatrix(const glm::mat4& transform) { return glm::transpose(glm::inverse(glm::mat3(transform))); }

    // One queued mesh with its material (the main pass shader's per-frame uniforms are set).
    // `countMesh`: false for the second draw of a two-sided transparent surface.
    // `indirect` >= 0: a plain mesh's draw is that command of the occlusion test's buffer (its instance count 0 or 1).
    static void DrawQueued(const DrawItem& item, bool mirrored, bool countMesh = true, int32_t indirect = -1)
    {
        auto& stats = Renderer::GetStats();
        if (item.WorldHLOD)
        {
            auto& proxyShader = s_Data->MeshShader;
            proxyShader->Bind();
            ApplyMaterial(*proxyShader, item.Mat, false);
            proxyShader->SetMat4("u_Model", item.Transform);
            proxyShader->SetMat3("u_NormalMatrix", glm::mat3(1));
            proxyShader->SetInt("u_EntityID", item.EntityID);
            const uint32_t draws = item.WorldHLOD->Draw(*proxyShader);
            stats.DrawCalls += draws;
            if (countMesh && draws)
            {
                stats.MeshCount += item.WorldHLOD->GetStats().Drawn;
                stats.TriangleCount += item.WorldHLOD->GetStats().Triangles;
                stats.WorldHLODProxies += item.WorldHLOD->GetStats().Drawn;
                stats.WorldHLODTriangles += item.WorldHLOD->GetStats().Triangles;
                stats.WorldHLODDraws += draws;
            }
            return;
        }
        bool skinned = item.MeshRef->IsSkinned();
        auto& shader = item.Foliage ? s_Data->InstancedMeshShader : item.Surface ? s_Data->TerrainShader : (skinned ? s_Data->SkinnedMeshShader : s_Data->MeshShader);
        shader->Bind();
        if (skinned) shader->SetMat4Array("u_Joints", item.Joints.data(), (uint32_t)item.Joints.size());
        ApplyMaterial(*shader, item.Mat, mirrored);
        if (item.Surface) ApplyTerrain(*shader, *item.Surface);
        if(item.Foliage&&item.FoliageLOD==2)
        {
            // HLOD proxies: world-space geometry through the non-instanced shader.
            auto& proxyShader=s_Data->MeshShader;
            proxyShader->Bind();
            ApplyMaterial(*proxyShader,item.Mat,false);
            proxyShader->SetMat4("u_Model",glm::mat4(1));
            proxyShader->SetMat3("u_NormalMatrix",glm::mat3(1));
            proxyShader->SetInt("u_EntityID",item.EntityID);
            const uint32_t draws=item.Foliage->DrawHLOD(*proxyShader);
            stats.DrawCalls+=draws;
            if(countMesh&&draws)
            {
                const auto& counts=item.Foliage->GetStats();
                stats.MeshCount+=counts.HLODCellsDrawn;stats.TriangleCount+=counts.HLODTriangles;
            }
            return;
        }
        if(item.Foliage)
        {
            if(!item.Foliage->Draw(item.MeshRef,item.FoliageLOD))return;
            stats.DrawCalls++;stats.InstancedDrawCount++;
            // The GPU path's counts are the last completed asynchronous readback (a frame or two late).
            const auto& counts=item.Foliage->GetStats();
            if(countMesh&&counts.CountsAvailable)
            {
                auto count=item.FoliageLOD?counts.Far:counts.Near;
                stats.MeshCount+=count;stats.InstancedMeshCount+=count;stats.TriangleCount+=count*item.MeshRef->GetTriangleCount();
            }
            return;
        }
        shader->SetMat4("u_Model", item.Transform);
        shader->SetMat3("u_NormalMatrix", NormalMatrix(item.Transform));
        shader->SetInt("u_EntityID", item.EntityID);
        if (indirect >= 0)
            GPUOcclusion::DrawIndirect(item.MeshRef->GetVertexArray(), s_Stage.CommandBuffer, uint32_t(indirect));
        else
            RenderCommand::DrawIndexed(item.MeshRef->GetVertexArray(), item.MeshRef->GetIndexCount());
        stats.DrawCalls++;
        if (!countMesh)
            return;
        stats.MeshCount++;
        stats.TriangleCount += item.MeshRef->GetIndexCount() / 3;
    }

    // The per-instance data of these queued meshes into the instance buffer.
    static void UploadInstances(std::span<const size_t> queueIndices, const std::vector<size_t>* indexMap)
    {
        auto& data = s_Data->InstanceScratch;
        data.clear();
        for (size_t k : queueIndices)
        {
            const DrawItem& item = s_Data->Queue[indexMap ? (*indexMap)[k] : k];
            data.push_back({ item.Transform, NormalMatrix(item.Transform), item.EntityID });
        }
        s_Data->InstanceBuffer->StreamData(data.data(), (uint32_t)(data.size() * sizeof(InstanceData)));
    }

    // Queued meshes that share the mesh, the material and the facing, with one instanced call
    // (`group` indexes `indexMap`, which holds queue indices).
    static void DrawInstancedGroup(std::span<const size_t> group, const std::vector<size_t>& indexMap, bool mirrored)
    {
        auto& stats = Renderer::GetStats();
        const DrawItem& first = s_Data->Queue[indexMap[group[0]]];
        auto& shader = s_Data->InstancedMeshShader;
        shader->Bind();
        ApplyMaterial(*shader, first.Mat, mirrored);
        UploadInstances(group, &indexMap);
        RenderCommand::DrawIndexedInstanced(first.MeshRef->GetInstancedVertexArray(s_Data->InstanceBuffer), first.MeshRef->GetIndexCount(),
                                            (uint32_t)group.size());
        stats.DrawCalls++;
        stats.InstancedDrawCount++;
        stats.MeshCount += (uint32_t)group.size();
        stats.InstancedMeshCount += (uint32_t)group.size();
        stats.TriangleCount += first.MeshRef->GetIndexCount() / 3 * (uint32_t)group.size();
    }

    // A phase-two batch of the GPU occlusion test: its instances as the test packed them (`command`'s instance count).
    static void DrawInstancedIndirect(const DrawItem& first, uint32_t count, bool mirrored, uint32_t command)
    {
        auto& stats = Renderer::GetStats();
        auto& shader = s_Data->InstancedMeshShader;
        shader->Bind();
        ApplyMaterial(*shader, first.Mat, mirrored);
        GPUOcclusion::DrawIndirect(first.MeshRef->GetInstancedVertexArray(s_Data->OcclusionInstances), s_Stage.CommandBuffer, command);
        stats.DrawCalls++;
        stats.InstancedDrawCount++;
        stats.MeshCount += count;
        stats.InstancedMeshCount += count;
        stats.TriangleCount += first.MeshRef->GetIndexCount() / 3 * count;
    }

    // Whether two shadow casters draw the same depth (the mesh; for alpha tested ones also what
    // the cutout reads from the material).
    static bool SameShadowCaster(const DrawItem& a, const DrawItem& b, bool alphaTested)
    {
        if (a.MeshRef != b.MeshRef)
            return false;
        if (!alphaTested)
            return true;
        return a.Mat.AlbedoMap == b.Mat.AlbedoMap && a.Mat.Albedo.a == b.Mat.Albedo.a && a.Mat.AlphaCutoff == b.Mat.AlphaCutoff &&
               a.Mat.Tiling == b.Mat.Tiling && a.Mat.Offset == b.Mat.Offset;
    }

    static void PlanLocalShadows(StageState& st, const SceneEnvironment& env, const glm::mat4& viewProj);
    static void UploadLocalShadows(const StageState& st, RenderStatistics& stats);

    // The frame's values for every mesh shader: one upload of the ZaminFrame block.
    static void UploadFrameUniforms(const SceneEnvironment& env, const glm::mat4& viewProj, const CascadeData& cascades,
                                    const ShadowSettings& shadowSettings, const SkySettings& skySettings, bool shadows,
                                    const StageState& st, const ExtraSunArrays& extraSuns, RenderStatistics& stats)
    {
        FrameUniforms& f = s_Data->Frame;
        f.ViewProjection = viewProj;
        f.View = s_Data->View;
        for (int c = 0; c < ShadowSettings::MaxCascades; c++)
            f.LightSpaces[c] = cascades.LightSpace[c];
        f.CascadeSplits = { cascades.Splits[0], cascades.Splits[1], cascades.Splits[2], cascades.Splits[3] };
        f.CascadeTexelWorld = { cascades.TexelWorld[0], cascades.TexelWorld[1], cascades.TexelWorld[2], cascades.TexelWorld[3] };
        f.Camera = glm::vec4(s_Data->CameraPosition, 0.0f);
        f.Shadow = { cascades.Count, cascades.AtlasTiles, (int)shadowSettings.Filter, shadows ? 1 : 0 };
        f.ShadowParams = { shadowSettings.DepthBias, shadowSettings.NormalBias, 1.0f / (float)s_Data->ShadowMapSize, 0.0f };
        f.Lights = { env.HasSun ? 1 : 0, (int)extraSuns.Count, (int)st.ClusterLights, 0 };
        f.SunDirection = glm::vec4(glm::normalize(env.Sun.Direction), 0.0f);
        f.SunRadiance = glm::vec4(env.Sun.Color * env.Sun.Intensity, 0.0f);
        f.Flags = { env.FogEnabled ? 1 : 0, env.EnvMap ? 1 : 0, 0, 0 };
        f.Fog = glm::vec4(env.FogColor, env.FogDensity);
        f.Env.w = env.FogHeightFalloff;
        if (env.EnvMap)
        {
            // (Without a map the shader does not read these: they keep what they had.)
            f.Env.x = env.EnvMap->GetMaxLod();
            f.Env.y = env.EnvIntensity;
            f.Env.z = env.EnvRotation;
            const auto& sh = env.EnvMap->GetSH();
            for (int i = 0; i < 9; i++)
                f.SH[i] = glm::vec4(sh[i], 0.0f);
        }
        f.Sky = glm::vec4(env.SkyTopColor, skySettings.Curve);
        f.Horizon = glm::vec4(env.SkyHorizonColor, skySettings.GroundFade);
        f.Ground = glm::vec4(env.GroundColor, env.AmbientIntensity);
        f.Exposure = glm::vec4(env.Exposure, 0.0f, 0.0f, 0.0f);
        for (uint32_t i = 0; i < extraSuns.Count; i++)
        {
            f.ExtraSunDirection[i] = extraSuns.Direction[i];
            f.ExtraSunRadiance[i] = extraSuns.Radiance[i];
        }
        // The clusters: the shader finds a fragment's from gl_FragCoord (relative to this viewport) and its view depth.
        const LightClusterGrid& grid = st.Clusters;
        const bool lights = st.ClusterLights > 0 && st.ClusterTexture != 0;
        f.Clusters = { (int)grid.GetTilesX(), (int)grid.GetTilesY(), (int)grid.GetSlices(), lights ? (int)st.ClusterLights : 0 };
        f.ClusterBase = { (int)st.ClusterBase, (int)st.IndexBase, 0, 0 };
        f.ClusterSlices = glm::vec4(grid.GetSliceParameters(), 0.0f);
        const glm::ivec4 viewport = RenderCommand::GetViewport();
        f.ClusterViewport = { float(viewport.x), float(viewport.y), 1.0f / float(std::max(1, viewport.z)), 1.0f / float(std::max(1, viewport.w)) };
        RenderCommand::BindBufferTexture(LightClusterUnit, lights ? st.ClusterTexture : 0);
        const size_t used = sizeof(FrameUniforms);
        s_Data->FrameUniformBuffer->SetData(&f, (uint32_t)used);
        stats.UniformBufferUploads++;
        stats.UniformBufferBytes += (uint32_t)used;
        UploadLocalShadows(st, stats);
    }

    // How many texels of each streamed texture of the visible surfaces fall on a screen pixel at their nearest point: a
    // mesh from its UV density and material tiling, a terrain layer from its metre tiling (TextureStreaming).
    static void NoteStreamedTextures(const std::vector<uint8_t>& visible)
    {
        const glm::ivec4 viewport = RenderCommand::GetViewport();
        const float width = float(std::max(1, viewport.z)), height = float(std::max(1, viewport.w));
        const glm::mat4& p = s_Data->Projection;
        const bool perspective = p[3][3] == 0.0f;
        const float scaleY = p[1][1];
        const glm::vec3 camera = s_Data->CameraPosition;
        for (size_t i = 0; i < s_Data->Queue.size(); i++)
        {
            const DrawItem& item = s_Data->Queue[i];
            if (!visible[i] || (!item.MeshRef && !item.Surface))
                continue;
            const AABB& b = item.WorldBounds;
            const float distance = glm::length(camera - glm::clamp(camera, b.Min, b.Max));
            const float pixelsPerUnit = 0.5f * height * std::abs(scaleY) / (perspective ? std::max(distance, 0.05f) : 1.0f);
            const float extent = glm::length(b.Max - b.Min) * pixelsPerUnit;
            const float coverage = std::min(1.0f, extent * extent / (width * height));
            const float scale = std::max({ glm::length(glm::vec3(item.Transform[0])), glm::length(glm::vec3(item.Transform[1])),
                                           glm::length(glm::vec3(item.Transform[2])), 1e-6f });
            auto note = [&](const Ref<Texture2D>& texture, float uvPerWorld) {
                if (!texture || texture->GetStreamIndex() < 0)
                    return;
                const uint32_t size = std::max(texture->GetWidth(), texture->GetHeight());
                TextureStreaming::NoteTexelRatio(texture.get(), TextureStreaming::WorldTexelRatio(size, uvPerWorld, distance, scaleY, height, perspective),
                                                 coverage);
            };
            if (item.Surface)
            {
                for (size_t l = 0; l < item.Surface->Layers.size(); l++)
                {
                    const float uv = item.Surface->Layers[l].Tiling / scale;
                    note(item.Surface->Albedo[l], uv);
                    note(item.Surface->Normal[l], uv);
                    note(item.Surface->Mask[l], uv);
                }
                continue;
            }
            const Material& m = item.Mat;
            if (!m.AlbedoMap && !m.NormalMap && !m.MetalRoughMap && !m.EmissiveMap)
                continue;
            float density = item.MeshRef->GetUVDensity();
            if (density <= 0.0f)
            {
                // No UV area (a line, a point cloud): one texture repeat across the mesh.
                const glm::vec3 size = item.MeshRef->GetBounds().Max - item.MeshRef->GetBounds().Min;
                density = 1.0f / std::max({ size.x, size.y, size.z, 1e-3f });
            }
            const float uv = density * std::max(std::abs(m.Tiling.x), std::abs(m.Tiling.y)) / scale;
            note(m.AlbedoMap, uv);
            note(m.NormalMap, uv);
            note(m.MetalRoughMap, uv);
            note(m.EmissiveMap, uv);
        }
    }

    // Packed foliage culling (each batch once per scene): CPU or GPU compute, per LOD, minus the HLOD cells.
    static void CullFoliage(StageState& st, std::span<const Frustum> shadowVolumes)
    {
        auto& stats = Renderer::GetStats();
        const glm::mat4& viewProj = st.ViewProj;
        const bool culling = st.Culling;
        st.FoliageCulled = true;
        ZM_PROFILE_SCOPE("Foliage culling");
        const Frustum cameraFrustum = Frustum::FromViewProjection(viewProj);
        static std::unordered_set<FoliageBatch*> prepared;
        prepared.clear();
        for (const auto& item : s_Data->Queue)
        {
            if (!item.Foliage || !prepared.insert(item.Foliage.get()).second) continue;
            item.Foliage->Cull(cameraFrustum, s_Data->CameraPosition, culling, shadowVolumes);
            const auto& f = item.Foliage->GetStats();
            stats.FoliageBatches++;
            stats.FoliageGPUBatches += f.GPU ? 1 : 0;
            stats.FoliageInstances += f.Instances;
            if (f.CountsAvailable)
            {
                stats.FoliageNear += f.Near;
                stats.FoliageFar += f.Far;
                stats.FoliageShadowInstances += f.ShadowNear + f.ShadowFar;
            }
            stats.FoliageHLODInstances += f.HLODInstances;
            stats.FoliageHLODCells += f.HLODCellsDrawn;
            stats.FoliageHLODFadingCells += f.HLODCellsFading;
            stats.FoliageCullCPUMilliseconds += float(f.CullCPUMilliseconds);
            if (f.GPU && f.GPUTimeAvailable) stats.FoliageCullGPUMilliseconds += float(f.CullGPUMilliseconds);
        }
    }

    // What every pass of a 3D scene needs, worked out before any of them draws: the surface states, frustum culling,
    // the textures' wanted mips, the transparent order (and the editor's records of it), the selection's silhouettes.
    static void PrepareStages()
    {
        StageState& st = s_Stage;
        auto& env = s_Data->Environment;
        auto& stats = Renderer::GetStats();
        st.ViewProj = s_Data->Projection * s_Data->View;
        const glm::mat4& viewProj = st.ViewProj;
        st.Shadow = env.Shadows;
        st.Shadow.Sanitize();
        st.Sky = env.Sky;
        st.Sky.Sanitize();
        st.Shadows = env.HasSun && env.Sun.CastShadows && !s_Data->Queue.empty();
        st.Cascades = CascadeData{};
        st.FoliageCulled = false;

        // Editor view: meshes drawn as their triangle edges only (see the ID pass below).
        st.WireOnly = env.Wireframe == WireframeMode::Wire && !s_Data->Queue.empty();
        // How each queued mesh is drawn (pass, culling, shadow), once for every pass below.
        // (These lists are kept between frames: a frame allocates nothing once they have grown.)
        std::vector<SurfaceState>& states = st.States;
        states.clear();
        states.reserve(s_Data->Queue.size());
        for (const DrawItem& item : s_Data->Queue)
            states.push_back(Renderer3D::GetSurfaceState(item.Mat, item.Transform, item.CastShadows));

        // Frustum culling: what the camera sees (the shadow casters are culled per cascade below).
        // The material warm-up (RequestMaterialWarmUp) draws everything for two frames: it waits for the asynchronous loads,
        // so the textures bound are the ones the game will draw with, not their placeholders. The first frame draws the
        // meshes as usual (copies of a mesh as one instanced draw), the second one by one: a mesh the camera later sees
        // alone is drawn by the other program.
        bool warmUp = false;
        s_WarmUpWithoutInstancing = false;
        if (s_Data->WarmUpStep == 2)
        {
            warmUp = true;
            s_WarmUpWithoutInstancing = true;
            s_Data->WarmUpStep = 0;
            s_Data->WarmUpCount++;
        }
        else if (s_Data->WarmUpStep == 1 && !s_Data->Queue.empty() && !st.WireOnly)
        {
            const bool loading = AsyncLoader::GetPendingCount() > 0 || AsyncLoader::GetPendingUploadCount() > 0;
            if (!loading || ++s_Data->WarmUpWaited >= Renderer3D::MaxMaterialWarmUpWait)
            {
                warmUp = true;
                s_Data->WarmUpStep = 2;
                ZM_CORE_INFO("Material warm-up: {} meshes drawn without culling (frame {}, {} frames waited for loads{})", s_Data->Queue.size(),
                             s_Data->EndSceneCount, s_Data->WarmUpWaited, loading ? ", still loading" : "");
            }
        }
        st.Culling = s_Data->FrustumCulling && !warmUp;
        const bool culling = st.Culling;
        std::vector<uint8_t>& visible = st.Visible;
        visible.assign(s_Data->Queue.size(), 1);
        if (culling)
        {
            const Frustum cameraFrustum = Frustum::FromViewProjection(viewProj);
            for (size_t i = 0; i < s_Data->Queue.size(); i++)
                if (!cameraFrustum.Intersects(s_Data->Queue[i].WorldBounds))
                {
                    visible[i] = 0;
                    stats.CulledMeshCount++;
                }
        }

        // Texture residency: the mip level the visible surfaces' textures need (TextureStreaming).
        NoteStreamedTextures(visible);

        // The point and spot lights into this camera's clusters (uploaded by the "Light clusters" pass), with their
        // shadows' views.
        PlanLocalShadows(st, env, viewProj);
        PackLightClusters(st, env, s_Data->View, s_Data->Projection);
        st.Occlusion = false;
        st.History = nullptr;

        // Transparent surfaces: the order they are drawn in (by priority, back to front), known before anything is drawn.
        std::vector<Renderer3D::TransparentSortItem> sortItems;
        static std::vector<size_t> transparent;
        transparent.clear();
        st.Transparent.clear();
        s_Data->LastTransparent.clear();
        s_Data->LastTransparentViewProjection = viewProj;
        for (size_t i = 0; i < s_Data->Queue.size(); i++)
        {
            const DrawItem& item = s_Data->Queue[i];
            if (item.Mat.BlendMode != MaterialBlendMode::Transparent || !visible[i]) continue;
            const AABB& bounds = item.MeshRef->GetBounds();
            transparent.push_back(i);
            sortItems.push_back({ glm::vec3(item.Transform * glm::vec4((bounds.Min + bounds.Max) * 0.5f, 1.0f)), item.Mat.SortPriority });
        }
        if (!transparent.empty())
        {
            const bool perspective = s_Data->Projection[3][3] == 0.0f;
            const glm::vec3 eye = glm::vec3(glm::inverse(s_Data->View)[3]);
            for (size_t order : Renderer3D::SortTransparent(s_Data->View, perspective, sortItems))
            {
                const DrawItem& item = s_Data->Queue[transparent[order]];
                const Renderer3D::TransparentSortItem& key = sortItems[order];
                const float distance = perspective ? glm::length(key.Center - eye) : -(s_Data->View * glm::vec4(key.Center, 1.0f)).z;
                s_Data->LastTransparent.push_back({ item.EntityID, key.Center, key.Priority, distance });
                st.Transparent.push_back(transparent[order]);
            }
        }
        if (s_Data->Capturing && !s_Data->CaptureIDs.empty())
            for (const DrawItem& item : s_Data->Queue)
            {
                if (!s_Data->CaptureIDs.contains(item.EntityID))
                    continue;
                // Visible packed selection comes from the exact entity-ID attachment. Avoid
                // thousands of CPU-expanded silhouette draws; occluded packed outlines are omitted.
                if (item.Foliage || item.WorldHLOD) continue;
                Renderer3D::CapturedDraw draw;
                draw.MeshRef = item.MeshRef;
                draw.Transform = item.Transform;
                draw.EntityID = item.EntityID;
                draw.Joints = item.Joints;
                if (item.Mat.BlendMode == MaterialBlendMode::Cutout)
                {
                    draw.AlphaMap = item.Mat.AlbedoMap;
                    draw.AlbedoAlpha = item.Mat.Albedo.a;
                    draw.AlphaCutoff = item.Mat.AlphaCutoff;
                    draw.Tiling = item.Mat.Tiling;
                    draw.Offset = item.Mat.Offset;
                }
                s_Data->Captured.push_back(std::move(draw));
            }
        s_Data->EndSceneCount++;
    }

    // Draws shadow casters (queue indices; the shadow shaders' u_LightSpace is set): the casters with the same mesh (and
    // cutout material) in one instanced draw. `local`: a point / spot light's view - packed foliage is not drawn (its
    // shadow set is culled for the sun's cascades) and the sun's caster statistics are left alone.
    static void DrawShadowCasters(const std::vector<size_t>& casters, bool local)
    {
        StageState& st = s_Stage;
        auto& stats = Renderer::GetStats();
        std::vector<SurfaceState>& states = st.States;
        // Casters with the same mesh (and cutout material) in one instanced draw: depth
        // only, so the order does not change the result.
        const bool instancing = s_Data->Instancing && !s_WarmUpWithoutInstancing;
        static FlatBatches batches; // (kept between frames: no allocations)
        GroupInstances(
            casters.size(), Renderer3D::MaxInstancesPerDraw,
            [&](size_t k) { return instancing && !s_Data->Queue[casters[k]].MeshRef->IsSkinned() && !s_Data->Queue[casters[k]].Foliage; },
            [&](size_t k) {
            const DrawItem& item = s_Data->Queue[casters[k]];
            size_t h = std::hash<const void*>()(item.MeshRef.get());
            return HashCombine(h, states[casters[k]].AlphaTestedShadow ? std::hash<const void*>()(item.Mat.AlbedoMap.get()) : 0);
        },
            [&](size_t x, size_t y) {
            bool alpha = states[casters[x]].AlphaTestedShadow;
            return alpha == states[casters[y]].AlphaTestedShadow &&
                   SameShadowCaster(s_Data->Queue[casters[x]], s_Data->Queue[casters[y]], alpha);
        },
            batches);
        for (size_t b = 0; b < batches.Count(); b++)
        {
            const std::span<const size_t> batch = batches.Batch(b);
            const DrawItem& item = s_Data->Queue[casters[batch[0]]];
            const SurfaceState& state = states[casters[batch[0]]];
            bool skinned = item.MeshRef->IsSkinned();
            bool instanced = batch.size() > 1 || bool(item.Foliage);
            auto& sh = instanced                 ? (state.AlphaTestedShadow ? s_Data->InstancedCutoutShadowShader : s_Data->InstancedShadowShader)
                       : state.AlphaTestedShadow ? (skinned ? s_Data->SkinnedCutoutShadowShader : s_Data->CutoutShadowShader)
                                                 : (skinned ? s_Data->SkinnedShadowShader : s_Data->ShadowShader);
            sh->Bind();
            if (skinned) sh->SetMat4Array("u_Joints", item.Joints.data(), (uint32_t)item.Joints.size());
            if (!instanced) sh->SetMat4("u_Model", item.Transform);
            if (state.AlphaTestedShadow)
            {
                (item.Mat.AlbedoMap ? item.Mat.AlbedoMap : s_Data->WhiteTexture)->Bind(0);
                sh->SetInt("u_AlbedoMap", 0);
                sh->SetFloat("u_AlbedoAlpha", item.Mat.Albedo.a);
                sh->SetFloat("u_AlphaCutoff", item.Mat.AlphaCutoff);
                sh->SetFloat2("u_Tiling", item.Mat.Tiling);
                sh->SetFloat2("u_Offset", item.Mat.Offset);
            }
            if (instanced)
            {
                if (item.Foliage)
                {
                    // The batch's shadow set (culled against the cascades' volumes) for this LOD.
                    stats.ShadowCasterCount--;
                    if (!item.Foliage->Draw(item.MeshRef, item.FoliageLOD, true)) continue;
                    const auto& counts = item.Foliage->GetStats();
                    auto count = counts.CountsAvailable ? (item.FoliageLOD ? counts.ShadowFar : counts.ShadowNear) : 0u;
                    stats.ShadowCasterCount += count;
                    stats.InstancedShadowDrawCount++;
                    stats.InstancedShadowCasterCount += count;
                    stats.DrawCalls++;
                    continue;
                }
                UploadInstances(batch, &casters);
                RenderCommand::DrawIndexedInstanced(item.MeshRef->GetInstancedVertexArray(s_Data->InstanceBuffer),
                                                    item.MeshRef->GetIndexCount(), (uint32_t)batch.size());
                if (!local)
                {
                    stats.InstancedShadowDrawCount++;
                    stats.InstancedShadowCasterCount += (uint32_t)batch.size();
                }
            }
            else
                RenderCommand::DrawIndexed(item.MeshRef->GetVertexArray(), item.MeshRef->GetIndexCount());
            stats.DrawCalls++;
        }
    }

    // The frame graph's "Foliage culling" pass: packed foliage's camera set and (with the sun's shadows) shadow set -
    // the compute dispatches (or the CPU loop) the shadow and opaque passes used to start with.
    static void StageFoliageCulling()
    {
        StageState& st = s_Stage;
        if (st.Shadows)
        {
            const CascadeData cascades = ComputeCascades(s_Data->Environment, s_Data->CameraPosition, s_Data->View, s_Data->Projection);
            Frustum volumes[ShadowSettings::MaxCascades];
            for (int c = 0; c < cascades.Count; c++)
                volumes[c] = Frustum::FromViewProjection(cascades.LightSpace[c]);
            CullFoliage(st, std::span<const Frustum>(volumes, size_t(cascades.Count)));
        }
        else
            CullFoliage(st, {});
    }

    static void StageShadows()
    {
        StageState& st = s_Stage;
        [[maybe_unused]] auto& env = s_Data->Environment;
        [[maybe_unused]] auto& stats = Renderer::GetStats();
        [[maybe_unused]] const glm::mat4& viewProj = st.ViewProj;
        [[maybe_unused]] const ShadowSettings& shadowSettings = st.Shadow;
        [[maybe_unused]] const SkySettings& skySettings = st.Sky;
        [[maybe_unused]] const bool shadows = st.Shadows;
        [[maybe_unused]] CascadeData& cascades = st.Cascades;
        [[maybe_unused]] const bool wireOnly = st.WireOnly;
        [[maybe_unused]] const bool culling = st.Culling;
        [[maybe_unused]] std::vector<SurfaceState>& states = st.States;
        [[maybe_unused]] std::vector<uint8_t>& visible = st.Visible;
        // ---------------- shadow pass (cascades rendered into tiles of the atlas)
        if (shadows)
        {
            ZM_PROFILE_SCOPE("Shadows");
            // Resize recreates and unbinds the atlas FBO. Save the caller target first.
            RenderCommand::SaveRenderTarget();
            if (s_Data->ShadowMapSize != shadowSettings.AtlasSize)
            {
                s_Data->ShadowMapSize = shadowSettings.AtlasSize;
                s_Data->ShadowMap->Resize(s_Data->ShadowMapSize, s_Data->ShadowMapSize);
            }
            cascades = ComputeCascades(env, s_Data->CameraPosition, s_Data->View, s_Data->Projection);
            if (!st.FoliageCulled) // (a frame graph culls it in a compute pass of its own: "Foliage culling")
            {
                // Packed foliage: the camera and shadow sets in one pass, before the cascades draw the shadow set.
                Frustum volumes[ShadowSettings::MaxCascades];
                for (int c = 0; c < cascades.Count; c++)
                    volumes[c] = Frustum::FromViewProjection(cascades.LightSpace[c]);
                CullFoliage(st, std::span<const Frustum>(volumes, size_t(cascades.Count)));
            }
            s_Data->ShadowMap->Bind();
            RenderCommand::SetDepthWrite(true);
            RenderCommand::Clear();
            const uint32_t tile = cascades.TileSize;
            static std::vector<size_t> casters;
            casters.clear();
            for (int c = 0; c < cascades.Count; c++)
            {
                RenderCommand::SetViewport((c % cascades.AtlasTiles) * tile, (c / cascades.AtlasTiles) * tile, tile, tile);
                for (auto& sh : { s_Data->ShadowShader, s_Data->SkinnedShadowShader, s_Data->CutoutShadowShader,
                                  s_Data->SkinnedCutoutShadowShader, s_Data->InstancedShadowShader, s_Data->InstancedCutoutShadowShader })
                {
                    sh->Bind();
                    sh->SetMat4("u_LightSpace", cascades.LightSpace[c]);
                }
                // The cascade's box (the light's orthographic view): casters outside it would be clipped.
                const Frustum cascadeFrustum = Frustum::FromViewProjection(cascades.LightSpace[c]);
                // What the camera sees where the shader reads this cascade (its depth range; the
                // margin covers the normal offset and the filter's reach): a caster whose shadow
                // cannot get there draws nothing anyone sees.
                const bool byView = culling && s_ShadowReceiverCulling;
                const float margin = cascades.TexelWorld[c] * (shadowSettings.NormalBias * 3.5f + 4.0f);
                const Frustum receivers = byView ? Renderer3D::GetShadowReceiverVolume(s_Data->View, viewProj, c == 0 ? 0.0f : cascades.Splits[c - 1],
                                                                                       cascades.Splits[c], margin)
                                                 : Frustum{};
                const glm::vec3 lightDir = glm::normalize(env.Sun.Direction);
                const uint32_t culledBefore = stats.CulledShadowCasterCount;
                casters.clear();
                for (size_t i = 0; i < s_Data->Queue.size(); i++)
                {
                    // Transparent surfaces let the light through (no shadow of their own); cutout
                    // ones only where they are drawn.
                    if (!states[i].CastsShadow) continue;
                    if (culling && !cascadeFrustum.Intersects(s_Data->Queue[i].WorldBounds))
                    {
                        stats.CulledShadowCasterCount++;
                        continue;
                    }
                    if (byView && !Renderer3D::ShadowReachesVolume(s_Data->Queue[i].WorldBounds, lightDir, cascades.Depth[c], receivers))
                    {
                        stats.CulledShadowCasterCount++;
                        stats.CulledShadowByViewCount++;
                        continue;
                    }
                    casters.push_back(i);
                }
                stats.ShadowCasterCount += (uint32_t)casters.size();
                stats.CascadeShadowCasters[c] += (uint32_t)casters.size();
                stats.CascadeCulledShadowCasters[c] += stats.CulledShadowCasterCount - culledBefore;
                DrawShadowCasters(casters, false);
            }
            RenderCommand::RestoreRenderTarget();
        }
    }

    // Which point / spot lights get a shadow in this scene (LocalShadowPlanner: the budget, the atlas, the static cache),
    // their views' matrices and tiles, and per local light its first view + 1 (PackLightClusters puts it in the light's
    // record). The atlas is made or resized now (recording: nothing draws yet).
    static void PlanLocalShadows(StageState& st, const SceneEnvironment& env, const glm::mat4& viewProj)
    {
        st.LocalShadows = false;
        st.LocalCandidates.clear();
        st.LocalSlots.clear();
        st.LocalViews.clear();
        st.LocalTiles.clear();
        st.LightShadowView.clear();
        const size_t total = std::min<size_t>(env.PointLights.size() + env.SpotLights.size(), Renderer3D::MaxLocalLights);
        if (!s_Data->LocalShadowsSupported || s_Data->Queue.empty() || total == 0)
            return;
        const Frustum frustum = Frustum::FromViewProjection(viewProj);
        uint32_t light = 0;
        auto add = [&](bool point, const glm::vec3& position, const glm::vec3& direction, float range, float outer, const LocalShadowRequest& r) {
            const uint32_t index = light++;
            if (!r.Cast)
                return;
            LocalShadowCandidate c;
            c.Key = r.Key;
            c.Point = point;
            c.Position = position;
            c.Direction = direction;
            c.Range = range;
            c.OuterAngle = outer;
            c.Priority = r.Priority;
            c.Static = r.Static;
            c.Visible = range > 0.0f && frustum.Intersects(Sphere{ position, range });
            c.Light = index;
            st.LocalCandidates.push_back(c);
        };
        for (const PointLight& pl : env.PointLights)
        {
            if (light == total) break;
            add(true, pl.Position, glm::vec3(0.0f, -1.0f, 0.0f), pl.Radius, 90.0f, pl.Shadow);
        }
        for (const SpotLight& sl : env.SpotLights)
        {
            if (light == total) break;
            const float len = glm::length(sl.Direction);
            add(false, sl.Position, len > 1e-6f ? sl.Direction / len : glm::vec3(0.0f, -1.0f, 0.0f), sl.Range, sl.OuterAngle, sl.Shadow);
        }
        s_Data->LastLocalShadows.clear();
        if (st.LocalCandidates.empty())
            return;
        auto& stats = Renderer::GetStats();
        stats.LocalShadowCandidates += uint32_t(st.LocalCandidates.size());
        const LocalShadowPlanner::Settings settings = LocalShadowPlanner::Settings::ForAtlas(st.Shadow.LocalAtlasSize, st.Shadow.LocalLights);
        if (settings.Budget > 0 && (!s_Data->LocalShadowMap || s_Data->LocalShadowMapSize != settings.AtlasSize))
        {
            RenderCommand::SaveRenderTarget();
            if (s_Data->LocalShadowMap)
                s_Data->LocalShadowMap->Resize(settings.AtlasSize, settings.AtlasSize);
            else
            {
                FramebufferSpecification spec;
                spec.Width = spec.Height = settings.AtlasSize;
                spec.Attachments = { FramebufferTextureFormat::DEPTH32F };
                s_Data->LocalShadowMap = Framebuffer::Create(spec);
            }
            RenderCommand::RestoreRenderTarget();
            s_Data->LocalShadowMapSize = settings.AtlasSize;
            s_Data->LocalPlanner.Invalidate(); // (a new texture holds nothing)
        }
        LocalShadowPlanner& planner = s_Data->LocalPlanner;
        const std::vector<LocalShadowSlot>& slots = planner.Plan(st.LocalCandidates, s_Data->CameraPosition, settings);
        const LocalShadowStats& ps = planner.GetStats();
        stats.LocalShadowLights += ps.Selected;
        stats.LocalShadowSkipped += ps.OverBudget + ps.NoRoom;
        stats.LocalShadowCached += ps.Cached;

        // The editor's view of it: every light that asked, with its tiles when it got them.
        for (const LocalShadowCandidate& c : st.LocalCandidates)
            s_Data->LastLocalShadows.push_back({ c.Key, c.Point, false, c.Visible, false, 0, {} });
        for (const LocalShadowSlot& slot : slots)
        {
            Renderer3D::LocalShadowInfo& info = s_Data->LastLocalShadows[slot.Candidate];
            info.Shadowed = true;
            info.Cached = !slot.Render;
            info.TileSize = slot.TileSize;
            info.Block = slot.Block;
        }
        s_Data->LastLocalShadowAtlas = settings.AtlasSize;
        if (slots.empty())
            return;

        st.LocalSlots.assign(slots.begin(), slots.end());
        st.LightShadowView.assign(total, 0u);
        const float atlas = float(settings.AtlasSize);
        for (const LocalShadowSlot& slot : st.LocalSlots)
        {
            const LocalShadowCandidate& c = st.LocalCandidates[slot.Candidate];
            st.LightShadowView[c.Light] = slot.FirstView + 1;
            // A texel's world size per metre from the light (the shader's normal offset).
            const float texelPerMetre = 2.0f * std::tan(0.5f * LocalShadowPlanner::GetFieldOfView(c)) / float(slot.TileSize);
            for (uint32_t v = 0; v < slot.ViewCount; v++)
            {
                const LocalShadowRect tile = slot.GetTile(v);
                st.LocalViews.push_back(LocalShadowPlanner::GetViewProjection(c, v));
                st.LocalTiles.push_back({ float(tile.X) / atlas, float(tile.Y) / atlas, float(tile.Width) / atlas, texelPerMetre });
            }
        }
        st.LocalShadows = true;
    }

    // The local shadows' block and atlas for the mesh shaders (a scene without them: the block is not read).
    static void UploadLocalShadows(const StageState& st, RenderStatistics& stats)
    {
        if (!st.LocalShadows || !s_Data->LocalShadowMap)
            return;
        static LocalShadowUniforms u;
        const size_t views = std::min<size_t>(st.LocalViews.size(), LocalShadowPlanner::MaxViews);
        std::copy_n(st.LocalViews.begin(), views, u.Matrix);
        std::copy_n(st.LocalTiles.begin(), views, u.Tile);
        u.Params = { 1.0f / float(s_Data->LocalShadowMapSize), st.Shadow.NormalBias, float(int(st.Shadow.Filter)), 1.0f };
        s_Data->LocalShadowUniformBuffer->SetData(&u, (uint32_t)sizeof(u));
        stats.UniformBufferUploads++;
        stats.UniformBufferBytes += (uint32_t)sizeof(u);
    }

    static void BindLocalShadowAtlas(const StageState& st)
    {
        if (st.LocalShadows && s_Data->LocalShadowMap)
            RenderCommand::BindTextureUnit(LocalShadowUnit, s_Data->LocalShadowMap->GetDepthAttachmentRendererID());
    }

    // The point / spot light shadows (PlanLocalShadows' slots): each view of a light drawn this frame (a static light
    // the atlas still holds is not) into its tile of the local shadow atlas, cleared first, with the casters inside the
    // view (its far plane is the light's range).
    static void StageLocalShadows()
    {
        StageState& st = s_Stage;
        if (!st.LocalShadows || !s_Data->LocalShadowMap)
            return;
        ZM_PROFILE_SCOPE("Local shadows");
        auto& stats = Renderer::GetStats();
        const auto start = std::chrono::steady_clock::now();
        RenderCommand::SaveRenderTarget();
        GLint scissorBox[4];
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        s_Data->LocalShadowMap->Bind();
        RenderCommand::SetDepthWrite(true);
        glEnable(GL_SCISSOR_TEST);
        static std::vector<size_t> casters;
        for (const LocalShadowSlot& slot : st.LocalSlots)
        {
            if (!slot.Render)
                continue;
            for (uint32_t v = 0; v < slot.ViewCount; v++)
            {
                const LocalShadowRect tile = slot.GetTile(v);
                RenderCommand::SetViewport(tile.X, tile.Y, tile.Width, tile.Height);
                glScissor(GLint(tile.X), GLint(tile.Y), GLsizei(tile.Width), GLsizei(tile.Height));
                glClear(GL_DEPTH_BUFFER_BIT);
                const glm::mat4& lightSpace = st.LocalViews[slot.FirstView + v];
                for (auto& sh : { s_Data->ShadowShader, s_Data->SkinnedShadowShader, s_Data->CutoutShadowShader, s_Data->SkinnedCutoutShadowShader,
                                  s_Data->InstancedShadowShader, s_Data->InstancedCutoutShadowShader })
                {
                    sh->Bind();
                    sh->SetMat4("u_LightSpace", lightSpace);
                }
                const Frustum view = Frustum::FromViewProjection(lightSpace);
                casters.clear();
                for (size_t i = 0; i < s_Data->Queue.size(); i++)
                    if (st.States[i].CastsShadow && !s_Data->Queue[i].Foliage && view.Intersects(s_Data->Queue[i].WorldBounds))
                        casters.push_back(i);
                stats.LocalShadowCasters += uint32_t(casters.size());
                stats.LocalShadowViews++;
                DrawShadowCasters(casters, true);
            }
        }
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
        if (!scissor)
            glDisable(GL_SCISSOR_TEST);
        RenderCommand::RestoreRenderTarget();
        stats.LocalShadowMilliseconds += float(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    static void StageOpaqueMeshes(int phase);
    static void StageOpaque() { StageOpaqueMeshes(-1); }
    static void StageOpaqueOccluders() { StageOpaqueMeshes(0); }
    static void StageOpaqueTested() { StageOpaqueMeshes(1); }

    // The opaque and cutout surfaces: all of them (`phase` -1), or with occlusion culling the ones of one phase (0: drawn
    // untested, 1: those of the tested ones the depth pyramid did not hide).
    static void StageOpaqueMeshes(int phase)
    {
        StageState& st = s_Stage;
        [[maybe_unused]] auto& env = s_Data->Environment;
        [[maybe_unused]] auto& stats = Renderer::GetStats();
        [[maybe_unused]] const glm::mat4& viewProj = st.ViewProj;
        [[maybe_unused]] const ShadowSettings& shadowSettings = st.Shadow;
        [[maybe_unused]] const SkySettings& skySettings = st.Sky;
        [[maybe_unused]] const bool shadows = st.Shadows;
        [[maybe_unused]] CascadeData& cascades = st.Cascades;
        [[maybe_unused]] const bool wireOnly = st.WireOnly;
        [[maybe_unused]] const bool culling = st.Culling;
        [[maybe_unused]] std::vector<SurfaceState>& states = st.States;
        [[maybe_unused]] std::vector<uint8_t>& visible = st.Visible;
        if (!st.FoliageCulled)
            CullFoliage(st, {});

        // ---------------- main pass
        if (!s_Data->Queue.empty())
        {
            ZM_PROFILE_SCOPE("Main pass (opaque)");
            const ExtraSunArrays extraSuns = PackExtraSuns(env);
            if (phase == 1) // (phase one uploaded the frame's values; only the clusters' buffer is bound again)
                RenderCommand::BindBufferTexture(LightClusterUnit, st.ClusterLights > 0 ? st.ClusterTexture : 0);
            else
                UploadFrameUniforms(env, viewProj, cascades, shadowSettings, skySettings, shadows, st, extraSuns, stats);
            for (auto& shader : { s_Data->MeshShader, s_Data->SkinnedMeshShader, s_Data->InstancedMeshShader, s_Data->TerrainShader })
            {
                shader->Bind();
                shader->SetInt("u_DebugView", (int)env.DebugView);
            }
            RenderCommand::BindTextureUnit(1, s_Data->ShadowMap->GetDepthAttachmentRendererID());
            BindLocalShadowAtlas(st);
            (env.EnvMap ? env.EnvMap->GetTexture() : s_Data->WhiteTexture)->Bind(5);

            // Editor "edges only" view: the edges would write the entity IDs only on their own
            // pixels, so a click inside a face would pick what is behind it. The IDs come from a
            // filled pass first (colour masked, the cheap flat debug output; the same IDs as the
            // filled picture), its depth is cleared again (the edges stay see-through), and the ID
            // attachment is kept as it is while the edges, the sky and the grid are drawn.
            if (wireOnly && phase <= 0)
            {
                for (auto& shader : { s_Data->MeshShader, s_Data->SkinnedMeshShader, s_Data->TerrainShader, s_Data->InstancedMeshShader })
                {
                    shader->Bind();
                    shader->SetInt("u_DebugView", 6);
                }
                RenderCommand::SetBlendMode(BlendMode::None);
                RenderCommand::SetColorWrite(0, false);
                RenderCommand::SetDepthWrite(true);
                for (size_t i = 0; i < s_Data->Queue.size(); i++)
                {
                    if (!visible[i]) continue;
                    RenderCommand::SetCullMode(states[i].TwoSidedBlend ? CullMode::None : states[i].Cull);
                    DrawQueued(s_Data->Queue[i], states[i].Mirrored, false);
                }
                RenderCommand::SetColorWrite(0, true);
                RenderCommand::ClearDepth();
                RenderCommand::SetColorWrite(1, false);
                for (auto& shader : { s_Data->MeshShader, s_Data->SkinnedMeshShader, s_Data->TerrainShader, s_Data->InstancedMeshShader })
                {
                    shader->Bind();
                    shader->SetInt("u_DebugView", (int)env.DebugView);
                }
            }

            // Opaque, then cutout surfaces: they cover what is behind them (no blending needed).
            RenderCommand::SetBlendMode(BlendMode::None);
            RenderCommand::SetWireframe(wireOnly);
            // Meshes that share the mesh, the material and the facing are drawn as instances of one
            // call (in the order of the first of them; alone they are drawn as before).
            static std::vector<size_t> passItems;
            static std::vector<Renderer3D::InstanceCandidate> candidates;
            if (phase == 1 && st.GPUOcclusion)
            {
                // The GPU test's indirect draws, in the order they were built (every tested batch, whatever it hid).
                for (const glm::uvec3& b : st.PhaseTwoBatches)
                {
                    const size_t first = st.PhaseTwoItems[b.x];
                    const SurfaceState& state = states[first];
                    RenderCommand::SetCullMode(state.Cull);
                    if (b.y == 1)
                        DrawQueued(s_Data->Queue[first], state.Mirrored, true, int32_t(b.z));
                    else
                        DrawInstancedIndirect(s_Data->Queue[first], b.y, state.Mirrored, b.z);
                }
            }
            for (SurfaceState::Pass pass : { SurfaceState::Pass::Opaque, SurfaceState::Pass::Cutout })
            {
                if (phase == 1 && st.GPUOcclusion)
                    break;
                passItems.clear();
                candidates.clear();
                const bool phased = phase >= 0 && st.Occlusion;
                for (size_t i = 0; i < s_Data->Queue.size(); i++)
                {
                    if (!visible[i] || states[i].Queue != pass || (phased && st.Phase[i] != uint8_t(phase))) continue;
                    const DrawItem& item = s_Data->Queue[i];
                    passItems.push_back(i);
                    candidates.push_back({ item.MeshRef.get(), &item.Mat, item.MeshRef->IsSkinned() || bool(item.Surface) || bool(item.Foliage) || bool(item.WorldHLOD), states[i].Mirrored });
                }
                static FlatBatches batches;
                BuildInstanceBatchesFlat(candidates, Renderer3D::MaxInstancesPerDraw, batches);
                for (size_t b = 0; b < batches.Count(); b++)
                {
                    const std::span<const size_t> batch = batches.Batch(b);
                    const SurfaceState& state = states[passItems[batch[0]]];
                    RenderCommand::SetCullMode(state.Cull);
                    if (batch.size() == 1)
                        DrawQueued(s_Data->Queue[passItems[batch[0]]], state.Mirrored);
                    else
                        DrawInstancedGroup(batch, passItems, state.Mirrored);
                }
            }
            RenderCommand::SetWireframe(false);
            RenderCommand::SetCullMode(CullMode::None);
        }
    }

    static void StageSky()
    {
        StageState& st = s_Stage;
        [[maybe_unused]] auto& env = s_Data->Environment;
        [[maybe_unused]] auto& stats = Renderer::GetStats();
        [[maybe_unused]] const glm::mat4& viewProj = st.ViewProj;
        [[maybe_unused]] const ShadowSettings& shadowSettings = st.Shadow;
        [[maybe_unused]] const SkySettings& skySettings = st.Sky;
        [[maybe_unused]] const bool shadows = st.Shadows;
        [[maybe_unused]] CascadeData& cascades = st.Cascades;
        [[maybe_unused]] const bool wireOnly = st.WireOnly;
        [[maybe_unused]] const bool culling = st.Culling;
        [[maybe_unused]] std::vector<SurfaceState>& states = st.States;
        [[maybe_unused]] std::vector<uint8_t>& visible = st.Visible;
        // ---------------- sky (drawn behind everything, depth = far plane)
        if (env.DrawSky)
        {
            ZM_PROFILE_SCOPE("Sky");
            RenderCommand::SetDepthWrite(false);
            auto& sky = s_Data->SkyShader;
            sky->Bind();
            sky->SetMat4("u_InverseViewProjection", glm::inverse(viewProj));
            sky->SetFloat3("u_CameraPos", s_Data->CameraPosition);
            sky->SetFloat3("u_Top", env.SkyTopColor);
            sky->SetFloat3("u_Horizon", env.SkyHorizonColor);
            sky->SetFloat3("u_Ground", env.GroundColor);
            sky->SetInt("u_HasSun", env.HasSun ? 1 : 0);
            sky->SetFloat3("u_SunDirection", glm::normalize(env.Sun.Direction));
            sky->SetFloat3("u_SunColor", env.Sun.Color);
            sky->SetFloat("u_SkyCurve", skySettings.Curve);
            sky->SetFloat("u_GroundFade", skySettings.GroundFade);
            sky->SetInt("u_SunDisc", skySettings.SunDisc ? 1 : 0);
            sky->SetFloat("u_SunExponent", skySettings.GetSunDiscExponent());
            sky->SetFloat("u_SunIntensity", skySettings.SunIntensity);
            sky->SetFloat("u_SunGlow", skySettings.SunGlow);
            sky->SetInt("u_UseIBL", env.EnvMap ? 1 : 0);
            sky->SetInt("u_EnvMap", 5);
            if (env.EnvMap)
            {
                env.EnvMap->GetTexture()->Bind(5);
                sky->SetFloat("u_EnvIntensity", env.EnvIntensity);
                sky->SetFloat("u_EnvRotation", env.EnvRotation);
            }
            sky->SetInt("u_FogEnabled", env.FogEnabled ? 1 : 0);
            sky->SetFloat3("u_FogColor", env.FogColor);
            sky->SetFloat("u_FogDensity", env.FogDensity);
            RenderCommand::DrawArrays(3);
            RenderCommand::SetDepthWrite(true);
            stats.DrawCalls++;
        }
    }

    static void StageGrid()
    {
        StageState& st = s_Stage;
        [[maybe_unused]] auto& env = s_Data->Environment;
        [[maybe_unused]] auto& stats = Renderer::GetStats();
        [[maybe_unused]] const glm::mat4& viewProj = st.ViewProj;
        [[maybe_unused]] const ShadowSettings& shadowSettings = st.Shadow;
        [[maybe_unused]] const SkySettings& skySettings = st.Sky;
        [[maybe_unused]] const bool shadows = st.Shadows;
        [[maybe_unused]] CascadeData& cascades = st.Cascades;
        [[maybe_unused]] const bool wireOnly = st.WireOnly;
        [[maybe_unused]] const bool culling = st.Culling;
        [[maybe_unused]] std::vector<SurfaceState>& states = st.States;
        [[maybe_unused]] std::vector<uint8_t>& visible = st.Visible;
        // ---------------- editor grid (blended over the opaque scene, under the transparent one)
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        if (s_Data->GridSubmitted)
        {
            // Only a guide: the grid keeps the entity IDs as they are (a click on a line over the
            // ground still picks the ground).
            RenderCommand::SetColorWrite(1, false);
            Renderer3D::DrawGrid(s_Data->View, s_Data->Projection, s_Data->CameraPosition, s_Data->GridPlane, s_Data->Grid);
            if (!wireOnly)
                RenderCommand::SetColorWrite(1, true);
        }
    }

    static void StageTransparent()
    {
        StageState& st = s_Stage;
        [[maybe_unused]] auto& env = s_Data->Environment;
        [[maybe_unused]] auto& stats = Renderer::GetStats();
        [[maybe_unused]] const glm::mat4& viewProj = st.ViewProj;
        [[maybe_unused]] const ShadowSettings& shadowSettings = st.Shadow;
        [[maybe_unused]] const SkySettings& skySettings = st.Sky;
        [[maybe_unused]] const bool shadows = st.Shadows;
        [[maybe_unused]] CascadeData& cascades = st.Cascades;
        [[maybe_unused]] const bool wireOnly = st.WireOnly;
        [[maybe_unused]] const bool culling = st.Culling;
        [[maybe_unused]] std::vector<SurfaceState>& states = st.States;
        [[maybe_unused]] std::vector<uint8_t>& visible = st.Visible;
        ZM_PROFILE_SCOPE("Transparent surfaces");
        const std::vector<size_t>& transparent = st.Transparent;
        RenderCommand::BindBufferTexture(LightClusterUnit, st.ClusterLights > 0 ? st.ClusterTexture : 0);
        BindLocalShadowAtlas(st);
        if (!transparent.empty())
        {
            RenderCommand::SetBlendMode(BlendMode::Premultiplied);
            RenderCommand::SetDepthWrite(false);
            RenderCommand::SetWireframe(wireOnly);
            for (size_t index : transparent)
            {
                if (!visible[index])
                    continue; // hidden by occlusion culling
                const DrawItem& item = s_Data->Queue[index];
                const SurfaceState& state = states[index];
                // The GPU occlusion test's verdict, when it tested the mesh: an indirect draw.
                const int32_t indirect = st.GPUOcclusion && index < st.TransparentCommand.size() ? st.TransparentCommand[index] : -1;
                stats.TransparentCount++;
                if (state.TwoSidedBlend)
                {
                    // the far (inner) side first, then the near one over it
                    RenderCommand::SetCullMode(state.Mirrored ? CullMode::Back : CullMode::Front);
                    DrawQueued(item, state.Mirrored, true, indirect);
                    RenderCommand::SetCullMode(state.Mirrored ? CullMode::Front : CullMode::Back);
                    DrawQueued(item, state.Mirrored, false, indirect);
                }
                else
                {
                    RenderCommand::SetCullMode(state.Cull);
                    DrawQueued(item, state.Mirrored, true, indirect);
                }
            }
            RenderCommand::SetWireframe(false);
            RenderCommand::SetCullMode(CullMode::None);
            RenderCommand::SetDepthWrite(true);
        }


        // ---------------- editor: the triangle edges over the shaded picture (pulled a little
        // towards the camera so they win the depth test against their own surfaces)
        if (env.Wireframe == WireframeMode::ShadedWire && !s_Data->Queue.empty())
        {
            for (auto& shader : { s_Data->MeshShader, s_Data->SkinnedMeshShader, s_Data->TerrainShader, s_Data->InstancedMeshShader })
            {
                shader->Bind();
                shader->SetInt("u_DebugView", 6);
                shader->SetFloat4("u_DebugColor", { 0.0f, 0.0f, 0.0f, 0.6f });
            }
            RenderCommand::SetBlendMode(BlendMode::Alpha);
            RenderCommand::SetDepthWrite(false);
            RenderCommand::SetWireframe(true, true);
            for (size_t i = 0; i < s_Data->Queue.size(); i++)
            {
                if (!visible[i]) continue;
                RenderCommand::SetCullMode(states[i].Cull);
                DrawQueued(s_Data->Queue[i], states[i].Mirrored, false);
            }
            RenderCommand::SetWireframe(false);
            RenderCommand::SetDepthWrite(true);
        }
    }

    // The defaults everything else (2D, overlays, ImGui) expects; the queue is done.
    static void FinishStages()
    {
        const bool wireOnly = s_Stage.WireOnly;
        if (wireOnly)
            RenderCommand::SetColorWrite(1, true);
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        RenderCommand::SetCullMode(CullMode::None);
        RenderCommand::SetDepthWrite(true);
        s_Data->Queue.clear();
        s_Data->GridSubmitted = false;
    }

    // Temporal AA: this frame's mesh transforms into the view's motion history, and the meshes that moved since the
    // last frame (with where they were) into the packet. A mesh is known by its entity (and the scene's number in the
    // frame), its mesh and its n-th draw of that pair.
    static void RecordMotion(ScenePacket& packet, MotionHistory& motion, uint32_t sceneIndex)
    {
        static std::vector<std::pair<uint64_t, size_t>> order; // (key, queue index), kept between frames
        order.clear();
        const auto& queue = s_Data->Queue;
        const StageState& st = s_Stage;
        auto keyOf = [&](const DrawItem& item) {
            return (uint64_t(uint32_t(item.EntityID ^ int(sceneIndex << 24))) << 32) ^ uint64_t(uint32_t(reinterpret_cast<uintptr_t>(item.MeshRef.get()) >> 4));
        };
        for (size_t i = 0; i < queue.size(); i++)
        {
            const DrawItem& item = queue[i];
            if (item.Foliage || item.Surface || item.WorldHLOD)
                continue;
            order.push_back({ keyOf(item), i });
        }
        std::sort(order.begin(), order.end()); // by key, then queue order (a stable order without stable_sort's buffer)
        packet.Velocity.clear();
        packet.VelocityTransparent.clear();
        packet.VelocityJoints.clear();
        // Transparent meshes write motion vectors too (where their alpha reaches TemporalAA::SurfaceMotionAlpha).
        const bool surfaces = TemporalAA::AreSurfaceMotionVectorsEnabled();
        static std::vector<std::pair<size_t, size_t>> movedTransparent; // (queue index, VelocityTransparent index)
        movedTransparent.clear();
        for (size_t k = 0; k < order.size(); k++)
        {
            const DrawItem& item = queue[order[k].second];
            uint32_t ordinal = 0;
            while (ordinal < k && order[k - ordinal - 1].first == order[k].first && queue[order[k - ordinal - 1].second].MeshRef == item.MeshRef &&
                   queue[order[k - ordinal - 1].second].EntityID == item.EntityID)
                ordinal++;
            const int entity = item.EntityID ^ int(sceneIndex << 24);
            const std::vector<glm::mat4>* joints = item.MeshRef->IsSkinned() ? &item.Joints : nullptr;
            const bool transparent = st.States[order[k].second].Queue == SurfaceState::Pass::Transparent;
            if (st.Visible[order[k].second] && (!transparent || surfaces) && motion.HasMoved(entity, item.MeshRef.get(), ordinal, item.Transform, joints))
            {
                const MotionHistory::Entry* previous = motion.FindPrevious(entity, item.MeshRef.get(), ordinal);
                ScenePacket::Moved moved{ order[k].second, previous->Model, uint32_t(packet.VelocityJoints.size()), 0 };
                if (joints)
                    if (const glm::mat4* data = motion.GetPreviousJointData(*previous))
                    {
                        moved.JointCount = std::min<uint32_t>(previous->JointCount, uint32_t(MaxJoints));
                        packet.VelocityJoints.insert(packet.VelocityJoints.end(), data, data + moved.JointCount);
                    }
                if (transparent)
                {
                    movedTransparent.push_back({ order[k].second, packet.VelocityTransparent.size() });
                    packet.VelocityTransparent.push_back(moved);
                }
                else
                    packet.Velocity.push_back(moved);
            }
            motion.Record(entity, item.MeshRef.get(), item.Transform, joints);
        }
        if (movedTransparent.size() > 1)
        {
            // In the transparent pass's order (back to front): where two overlap, the front one's vector is kept.
            static std::vector<uint32_t> rank;
            rank.assign(queue.size(), 0);
            for (size_t r = 0; r < st.Transparent.size(); r++)
                rank[st.Transparent[r]] = uint32_t(r);
            std::sort(movedTransparent.begin(), movedTransparent.end(), [](const auto& a, const auto& b) { return rank[a.first] < rank[b.first]; });
            static std::vector<ScenePacket::Moved> sorted;
            sorted.clear();
            for (const auto& [item, index] : movedTransparent)
                sorted.push_back(packet.VelocityTransparent[index]);
            packet.VelocityTransparent.swap(sorted);
        }
    }

    // The velocity pass of one scene: the moved meshes' motion vectors, depth tested against the opaque pass's depth.
    static void DrawVelocity(ScenePacket& packet, RenderGraphContext& ctx, RenderGraphResource scene, RenderGraphResource velocity, bool first,
                             const TemporalAAState& temporal)
    {
        Framebuffer* target = ctx.GetFramebuffer(velocity);
        Framebuffer* source = ctx.GetFramebuffer(scene);
        if (!target || !source)
            return;
        ctx.BindTarget(velocity);
        if (first)
        {
            RenderCommand::SetColorWrite(0, true);
            target->ClearAttachment(0, 0);
        }
        if (packet.Velocity.empty() && packet.VelocityTransparent.empty())
            return; // nothing moved: the camera's motion comes from the depth (and the depth copy, a sync on some drivers, is skipped)
        // The opaque depth (the scene's so far), so hidden parts of a moved mesh write nothing.
        const auto& spec = target->GetSpecification();
        RenderCommand::CopyDepth(source->GetRendererID(), target->GetRendererID(), spec.Width, spec.Height);
        ctx.BindTarget(velocity);
        auto& stats = Renderer::GetStats();
        RenderCommand::SetBlendMode(BlendMode::None);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthWrite(false);
        RenderCommand::SetDepthBias(-1.0f, -1.0f);
        const glm::mat4 jittered = packet.Projection * packet.View;
        const glm::mat4 current = temporal.GetProjection() * temporal.GetView();
        for (const ScenePacket::Moved& moved : packet.Velocity)
        {
            const DrawItem& item = packet.Queue[moved.Item];
            const bool skinned = item.MeshRef->IsSkinned() && moved.JointCount > 0;
            const Ref<Shader>& sh = skinned ? s_Data->SkinnedVelocityShader : s_Data->VelocityShader;
            if (!sh || !sh->IsValid())
                continue;
            sh->Bind();
            sh->SetMat4("u_Model", item.Transform);
            sh->SetMat4("u_PrevModel", moved.PrevModel);
            sh->SetMat4("u_ViewProjection", jittered);
            sh->SetMat4("u_CurrentViewProjection", current);
            sh->SetMat4("u_PrevViewProjection", temporal.GetPreviousViewProjection());
            if (skinned)
            {
                sh->SetMat4Array("u_Joints", item.Joints.data(), (uint32_t)std::min<size_t>(item.Joints.size(), MaxJoints));
                sh->SetMat4Array("u_PrevJoints", packet.VelocityJoints.data() + moved.JointOffset, moved.JointCount);
            }
            RenderCommand::SetCullMode(packet.Stage.States[moved.Item].Cull);
            RenderCommand::DrawIndexed(item.MeshRef->GetVertexArray(), item.MeshRef->GetIndexCount());
            stats.DrawCalls++;
        }
        // The transparent meshes that moved, back to front, depth tested against the opaque surfaces (no bias: they
        // never wrote that depth), where their alpha reaches the threshold - with their view depth.
        RenderCommand::SetDepthBias(0.0f, 0.0f);
        for (const ScenePacket::Moved& moved : packet.VelocityTransparent)
        {
            const DrawItem& item = packet.Queue[moved.Item];
            const bool skinned = item.MeshRef->IsSkinned() && moved.JointCount > 0;
            const Ref<Shader>& sh = skinned ? s_Data->SkinnedTransparentVelocityShader : s_Data->TransparentVelocityShader;
            if (!sh || !sh->IsValid())
                continue;
            sh->Bind();
            sh->SetMat4("u_Model", item.Transform);
            sh->SetMat4("u_PrevModel", moved.PrevModel);
            sh->SetMat4("u_ViewProjection", jittered);
            sh->SetMat4("u_CurrentViewProjection", current);
            sh->SetMat4("u_PrevViewProjection", temporal.GetPreviousViewProjection());
            sh->SetMat4("u_View", temporal.GetView());
            sh->SetFloat2("u_Tiling", item.Mat.Tiling);
            sh->SetFloat2("u_Offset", item.Mat.Offset);
            const Texture2D* albedo = ReadyMap(item.Mat.AlbedoMap);
            (albedo ? albedo : s_Data->WhiteTexture.get())->Bind(0);
            sh->SetInt("u_AlbedoMap", 0);
            sh->SetFloat("u_AlbedoAlpha", item.Mat.Albedo.a);
            sh->SetFloat("u_AlphaThreshold", TemporalAA::SurfaceMotionAlpha);
            if (skinned)
            {
                sh->SetMat4Array("u_Joints", item.Joints.data(), (uint32_t)std::min<size_t>(item.Joints.size(), MaxJoints));
                sh->SetMat4Array("u_PrevJoints", packet.VelocityJoints.data() + moved.JointOffset, moved.JointCount);
            }
            RenderCommand::SetCullMode(packet.Stage.States[moved.Item].TwoSidedBlend ? CullMode::None : packet.Stage.States[moved.Item].Cull);
            RenderCommand::DrawIndexed(item.MeshRef->GetVertexArray(), item.MeshRef->GetIndexCount());
            stats.DrawCalls++;
            stats.TransparentMotionMeshes++;
        }
        RenderCommand::SetCullMode(CullMode::None);
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        RenderCommand::SetDepthWrite(true);
    }

    // Occlusion culling, at recording: whether this scene runs the two phases, and each queued mesh's phase - 0 drawn
    // first without a test (the occluders: what the view's last depth pyramid shows, or without one the meshes that are
    // big on the screen and terrain), 1 tested against this frame's pyramid first (foliage, HLOD proxies, transparent
    // surfaces and what the last pyramid hid). Any split is correct (phase two's test decides); a good one culls more.
    static void ClassifyOcclusion(StageState& st, OcclusionHistory* history)
    {
        st.Occlusion = false;
        st.GPUOcclusion = false;
        st.History = nullptr;
        st.OverlayCulled.clear();
        st.OverlayDrawn.clear();
        if (!s_OcclusionCulling || !st.Culling || st.WireOnly)
            return;
        const bool gpu = Renderer3D::IsGPUOcclusionActive();
        if (history)
        {
            // The GPU path's readbacks that have arrived (never waited for): the pyramid of a frame or a few ago, the counts,
            // and whether that test hid enough to go on.
            history->PollReadback();
            if (history->Arrived)
            {
                history->Arrived = false;
                history->SkipFrames = float(history->LastCulled) < Renderer3D::MinOcclusionCulledShare * float(history->LastCandidates)
                                          ? Renderer3D::OcclusionRetryFrames
                                          : 0;
            }
        }
        const auto& queue = s_Data->Queue;
        uint32_t candidates = 0;
        for (size_t i = 0; i < queue.size(); i++)
            candidates += st.Visible[i] ? 1 : 0;
        if (candidates < Renderer3D::MinOcclusionCandidates)
            return;
        // The last test hid little: a while without (an open view pays neither the second pass nor the readback).
        if (history && history->SkipFrames > 0)
        {
            history->SkipFrames--;
            return;
        }
        st.Occlusion = true;
        st.GPUOcclusion = gpu;
        st.Candidates = candidates;
        st.History = history;
        auto& stats = Renderer::GetStats();
        stats.OcclusionCandidates += candidates;
        const bool previous = history && history->Previous.IsValid();
        const glm::mat4& projection = s_Data->Projection;
        const bool perspective = projection[3][3] == 0.0f;
        const float scaleY = std::abs(projection[1][1]);
        const glm::vec3 eye = s_Data->CameraPosition;
        st.Phase.assign(queue.size(), 1);
        for (size_t i = 0; i < queue.size(); i++)
        {
            if (!st.Visible[i])
                continue;
            const DrawItem& item = queue[i];
            if (item.Foliage || item.WorldHLOD)
            {
                // Tested one proxy / cell at a time on the readback path; the GPU test has no draws for them: drawn first.
                st.Phase[i] = gpu ? 0 : 1;
                continue;
            }
            if (st.States[i].Queue == SurfaceState::Pass::Transparent)
                continue; // tested
            // The last pyramid's answer; where it has none (off its picture: after a turn, or none at all) the size on the screen.
            const HiZBuffer::Result last = previous ? history->Previous.Test(item.WorldBounds, history->ViewProjection) : HiZBuffer::Result::Unknown;
            bool occluder;
            if (item.Surface)
                occluder = true;
            else if (last != HiZBuffer::Result::Unknown)
                occluder = last == HiZBuffer::Result::Visible;
            else
            {
                const glm::vec3 center = item.WorldBounds.GetCenter();
                const float radius = glm::length(item.WorldBounds.GetExtents());
                const float distance = glm::length(center - eye);
                occluder = distance < radius * 1.5f || radius * scaleY / (perspective ? distance : 1.0f) > 0.1f;
            }
            st.Phase[i] = occluder ? 0 : 1;
            stats.OcclusionOccluders += occluder ? 1 : 0;
        }
    }

    // The GPU test's draw list, at recording: phase two's opaque and cutout meshes batched as StageOpaqueMeshes would (one
    // indirect draw per batch, its meshes the instances), then each tested transparent mesh as a draw of its own.
    static void BuildOcclusionDraws(StageState& st)
    {
        const auto& queue = s_Data->Queue;
        OcclusionDrawList& list = st.DrawList;
        list.Clear();
        st.PhaseTwoItems.clear();
        st.PhaseTwoBatches.clear();
        st.TransparentCommand.assign(queue.size(), -1);
        static std::vector<size_t> passItems;
        static std::vector<Renderer3D::InstanceCandidate> candidates;
        static FlatBatches batches;
        for (SurfaceState::Pass pass : { SurfaceState::Pass::Opaque, SurfaceState::Pass::Cutout })
        {
            passItems.clear();
            candidates.clear();
            for (size_t i = 0; i < queue.size(); i++)
            {
                if (!st.Visible[i] || st.States[i].Queue != pass || st.Phase[i] != 1)
                    continue;
                const DrawItem& item = queue[i];
                passItems.push_back(i);
                candidates.push_back({ item.MeshRef.get(), &item.Mat, item.MeshRef->IsSkinned() || bool(item.Surface) || bool(item.Foliage) || bool(item.WorldHLOD),
                                       st.States[i].Mirrored });
            }
            BuildInstanceBatchesFlat(candidates, Renderer3D::MaxInstancesPerDraw, batches);
            for (size_t b = 0; b < batches.Count(); b++)
            {
                const std::span<const size_t> batch = batches.Batch(b);
                const uint32_t first = uint32_t(st.PhaseTwoItems.size());
                const DrawItem& lead = queue[passItems[batch[0]]];
                const bool instanced = batch.size() > 1;
                const uint32_t command = list.AddDraw(lead.MeshRef->GetIndexCount(), instanced);
                for (size_t k : batch)
                {
                    const DrawItem& item = queue[passItems[k]];
                    st.PhaseTwoItems.push_back(passItems[k]);
                    if (instanced)
                    {
                        const InstanceData data{ item.Transform, NormalMatrix(item.Transform), item.EntityID };
                        list.AddInstance(item.WorldBounds, reinterpret_cast<const float*>(&data));
                    }
                    else
                        list.AddInstance(item.WorldBounds);
                }
                st.PhaseTwoBatches.push_back({ first, uint32_t(batch.size()), command });
            }
        }
        for (size_t index : st.Transparent)
        {
            if (!st.Visible[index] || st.Phase[index] != 1 || queue[index].Foliage || queue[index].WorldHLOD)
                continue;
            st.TransparentCommand[index] = int32_t(list.AddDraw(queue[index].MeshRef->GetIndexCount(), false));
            list.AddInstance(queue[index].WorldBounds);
        }
        auto& stats = Renderer::GetStats();
        stats.OcclusionGPUScenes++;
        stats.OcclusionTested += list.GetRecordCount();
        stats.OcclusionIndirectDraws += list.GetDrawCount();
        if (st.History)
        {
            stats.OcclusionCulled += st.History->LastCulled;
            stats.OcclusionLatency = std::max(stats.OcclusionLatency, st.History->LastLatency);
        }
    }

    // The packed instance buffer (a vertex buffer the test writes) holds at least `floats` floats.
    static void EnsureOcclusionInstances(size_t floats)
    {
        const uint32_t records = uint32_t(std::max<size_t>(1, floats / OcclusionDrawList::InstanceFloats));
        if (s_Data->OcclusionInstances && s_Data->OcclusionInstanceCapacity >= records)
            return;
        uint32_t capacity = std::max(1024u, s_Data->OcclusionInstanceCapacity);
        while (capacity < records)
            capacity *= 2;
        s_Data->OcclusionInstances = VertexBuffer::Create(capacity * (uint32_t)sizeof(InstanceData));
        s_Data->OcclusionInstances->SetLayout(s_Data->InstanceBuffer->GetLayout());
        s_Data->OcclusionInstanceCapacity = capacity;
    }

    // Phase two's test, after the depth pyramid of phase one was made (`pyramid`: it could be).
    static void TestOcclusion(StageState& st, bool pyramid)
    {
        auto& stats = Renderer::GetStats();
        const auto& queue = s_Data->Queue;
        const bool overlay = s_OcclusionOverlay;
        struct Context
        {
            const HiZBuffer* Pyramid;
            const glm::mat4* ViewProjection;
            std::vector<AABB>* Culled;
        };
        const Context context{ &st.Pyramid, &st.ViewProj, overlay ? &st.OverlayCulled : nullptr };
        uint32_t hiddenCount = 0; // meshes (and whole HLOD batches) left out
        auto hidden = [](const AABB& box, const void* data) {
            const Context& c = *static_cast<const Context*>(data);
            const bool occluded = c.Pyramid->IsOccluded(box, *c.ViewProjection);
            if (occluded && c.Culled)
                c.Culled->push_back(box);
            return occluded;
        };
        for (size_t i = 0; i < queue.size(); i++)
        {
            if (!st.Visible[i] || st.Phase[i] != 1)
                continue;
            const DrawItem& item = queue[i];
            if (!pyramid)
                continue; // no pyramid this frame: everything is drawn
            if (item.WorldHLOD)
            {
                stats.OcclusionCulledProxies += item.WorldHLOD->RemoveHidden(hidden, &context);
                if (item.WorldHLOD->GetStats().Drawn == 0)
                {
                    st.Visible[i] = 0;
                    hiddenCount++;
                }
                continue;
            }
            if (item.Foliage && item.FoliageLOD == 2)
            {
                stats.OcclusionCulledProxies += item.Foliage->RemoveHiddenHLODCells(hidden, &context);
                continue;
            }
            stats.OcclusionTested++;
            if (st.Pyramid.IsOccluded(item.WorldBounds, st.ViewProj))
            {
                st.Visible[i] = 0;
                stats.OcclusionCulled++;
                hiddenCount++;
                if (overlay)
                    st.OverlayCulled.push_back(item.WorldBounds);
            }
            else if (overlay)
                st.OverlayDrawn.push_back(item.WorldBounds);
        }
        // The next frame's first phase uses this pyramid; a test that hid little pauses occlusion culling for a while.
        if (pyramid && st.History)
        {
            st.History->SkipFrames = float(hiddenCount) < Renderer3D::MinOcclusionCulledShare * float(st.Candidates) ? Renderer3D::OcclusionRetryFrames : 0;
            std::swap(st.History->Previous, st.Pyramid);
            st.History->ViewProjection = st.ViewProj;
            st.History->Frame++;
        }
    }

    // The "Occlusion pyramid" pass: phase one's depth into the pyramid (GPU, read back), then phase two's test.
    static void RunOcclusionPyramid(RenderGraphContext& ctx, RenderGraphResource scene, RenderGraphResource target)
    {
        ZM_PROFILE_SCOPE("Occlusion culling");
        const auto start = std::chrono::steady_clock::now();
        StageState& st = s_Stage;
        Framebuffer* pyramidTarget = ctx.GetFramebuffer(target);
        const bool built = pyramidTarget &&
                           HiZBuilder::Build(ctx.GetDepthTexture(scene), ctx.GetWidth(scene), ctx.GetHeight(scene), *pyramidTarget, st.Pyramid);
        TestOcclusion(st, built);
        Renderer::GetStats().OcclusionMilliseconds += float(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    // The "Occlusion test" pass (GPU path): the draw list tested against the pyramid's levels - its commands, visibility
    // and packed instances written on the GPU; the view's readback of this frame's pyramid and counts queued. Validation
    // (tests) reads it all back and compares it with the CPU's resolution of the same pyramid.
    struct GPUTestResources
    {
        RenderGraphResource Scene, Pyramid, Levels, Boxes, Draws, Commands, Visible;
    };

    static void RunGPUOcclusionTest(RenderGraphContext& ctx, const GPUTestResources& r)
    {
        ZM_PROFILE_SCOPE("Occlusion test (GPU)");
        const auto start = std::chrono::steady_clock::now();
        StageState& st = s_Stage;
        const OcclusionDrawList& list = st.DrawList;
        const uint32_t width = ctx.GetWidth(r.Scene), height = ctx.GetHeight(r.Scene);
        EnsureOcclusionInstances(list.GetInstances().size());
        GPUOcclusion::TestBuffers buffers;
        buffers.Levels = ctx.GetBuffer(r.Levels);
        buffers.Boxes = ctx.GetBuffer(r.Boxes);
        buffers.Draws = ctx.GetBuffer(r.Draws);
        buffers.Commands = ctx.GetBuffer(r.Commands);
        buffers.Visible = ctx.GetBuffer(r.Visible);
        s_Data->OcclusionInstances->Bind();
        GLint packed = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &packed);
        buffers.Packed = GLuint(packed);
        const bool tested = !list.IsEmpty() && GPUOcclusion::Test(list, st.ViewProj, width, height, buffers);
        if (st.History)
        {
            // This frame's pyramid and counts for the next frames (asynchronous).
            if (Framebuffer* target = ctx.GetFramebuffer(r.Pyramid))
                st.History->QueueReadback(target->GetRendererID(), width, height, st.ViewProj, st.Candidates, list.GetRecordCount());
            st.History->Frame++;
        }
        if (tested && s_OcclusionValidation)
        {
            glMemoryBarrier(GL_ALL_BARRIER_BITS); // (the graph's barrier comes after this pass)
            // Tests: what the GPU wrote against the CPU's resolution of the same level 0.
            auto& stats = Renderer::GetStats();
            const glm::uvec2 base = HiZBuffer::GetBaseSize(width, height);
            std::vector<float> level0(size_t(base.x) * base.y);
            GLint read = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, ctx.GetFramebuffer(r.Pyramid)->GetRendererID());
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glReadPixels(0, 0, GLsizei(base.x), GLsizei(base.y), GL_RED, GL_FLOAT, level0.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
            HiZBuffer pyramid;
            pyramid.Build(width, height, level0);
            std::vector<OcclusionDrawCommand> expected, gpuCommands(list.GetDrawCount());
            std::vector<uint8_t> visible;
            std::vector<float> expectedPacked, gpuPacked(list.GetInstances().size());
            list.Resolve(pyramid, st.ViewProj, expected, visible, &expectedPacked);
            std::vector<uint32_t> gpuVisible(list.GetRecordCount());
            GPUOcclusion::ReadBuffer(buffers.Commands, gpuCommands.data(), gpuCommands.size() * sizeof(OcclusionDrawCommand));
            GPUOcclusion::ReadBuffer(buffers.Visible, gpuVisible.data(), gpuVisible.size() * sizeof(uint32_t));
            if (!gpuPacked.empty())
                GPUOcclusion::ReadBuffer(buffers.Packed, gpuPacked.data(), gpuPacked.size() * sizeof(float));
            uint32_t mismatches = 0, culled = 0;
            for (size_t k = 0; k < visible.size(); k++)
            {
                mismatches += (gpuVisible[k] != 0) != (visible[k] != 0) ? 1 : 0;
                culled += visible[k] ? 0 : 1;
            }
            for (size_t d = 0; d < expected.size(); d++)
                mismatches += expected[d] == gpuCommands[d] ? 0 : 1;
            // The packed records: only the visible ones of each instanced draw count.
            for (size_t d = 0; d < expected.size(); d++)
                if (list.GetDraws()[d].z != 0)
                {
                    const size_t from = size_t(expected[d].BaseInstance) * OcclusionDrawList::InstanceFloats;
                    const size_t count = size_t(expected[d].InstanceCount) * OcclusionDrawList::InstanceFloats;
                    mismatches += std::memcmp(expectedPacked.data() + from, gpuPacked.data() + from, count * sizeof(float)) == 0 ? 0 : 1;
                }
            stats.OcclusionValidated += list.GetRecordCount();
            stats.OcclusionMismatches += mismatches;
            // (Exact this frame: replaces the asynchronous count.)
            stats.OcclusionCulled = stats.OcclusionCulled - std::min(stats.OcclusionCulled, st.History ? st.History->LastCulled : 0u) + culled;
        }
        Renderer::GetStats().OcclusionMilliseconds += float(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    // The overlay's boxes on the GPU path: the test's visibility read back (a wait - a debug view).
    static void CollectGPUOverlay(StageState& st, uint32_t visibleBuffer)
    {
        st.OverlayCulled.clear();
        st.OverlayDrawn.clear();
        const OcclusionDrawList& list = st.DrawList;
        static std::vector<uint32_t> visible;
        visible.assign(list.GetRecordCount(), 1u);
        if (visible.empty() || !GPUOcclusion::ReadBuffer(visibleBuffer, visible.data(), visible.size() * sizeof(uint32_t)))
            return;
        const auto& boxes = list.GetBoxes();
        for (size_t k = 0; k < visible.size(); k++)
        {
            const AABB box{ glm::vec3(boxes[k * 2]), glm::vec3(boxes[k * 2 + 1]) };
            (visible[k] ? st.OverlayDrawn : st.OverlayCulled).push_back(box);
        }
    }

    // The editor's occlusion overlay: the tested boxes, red where culled, green where drawn (no depth test).
    static void DrawOcclusionOverlay(const StageState& st)
    {
        RenderCommand::SetColorWrite(1, false);
        RenderCommand::SetDepthTest(false);
        Renderer2D::BeginScene(st.ViewProj);
        auto box = [](const AABB& b, const glm::vec4& color) {
            for (int k = 0; k < 8; k++)
                for (int axis : { 1, 2, 4 })
                    if (!(k & axis))
                        Renderer2D::DrawLine(b.GetCorner(k), b.GetCorner(k | axis), color);
        };
        for (const AABB& b : st.OverlayDrawn)
            box(b, { 0.1f, 1.0f, 0.2f, 1.0f });
        for (const AABB& b : st.OverlayCulled)
            box(b, { 1.0f, 0.1f, 0.05f, 1.0f });
        Renderer2D::EndScene();
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetColorWrite(1, true);
    }

    // What the heatmap pass needs (copied: it may run after the scene's packet went back).
    struct HeatmapData
    {
        RenderGraphResource Scene, Clusters, Target;
        glm::ivec4 Dimensions;     // tiles across, up, slices, the first cluster record
        glm::vec3 Slices, Projection;
    };

    static void DrawHeatmap(RenderGraphContext& ctx, const HeatmapData& d)
    {
        if (!s_Data->HeatmapShader)
            s_Data->HeatmapShader = Shader::Create("Renderer3D_LightClusterHeatmap", s_FullscreenVS, s_HeatmapFS);
        const Ref<Shader>& shader = s_Data->HeatmapShader;
        if (!shader || !shader->IsValid())
            return;
        ctx.BindTarget(d.Target);
        RenderCommand::SetBlendMode(BlendMode::None);
        RenderCommand::SetDepthTest(false);
        RenderCommand::SetCullMode(CullMode::None);
        shader->Bind();
        shader->SetInt("u_Depth", 0);
        shader->SetInt("u_LightClusters", (int)LightClusterUnit);
        shader->SetFloat2("u_InverseSize", { 1.0f / float(std::max(1u, ctx.GetWidth(d.Target))), 1.0f / float(std::max(1u, ctx.GetHeight(d.Target))) });
        shader->SetFloat3("u_Slices", d.Slices);
        shader->SetFloat3("u_Projection", d.Projection);
        shader->SetFloat("u_MaxLights", float(Renderer3D::MaxHeatmapLights));
        shader->SetFloat4("u_Clusters", glm::vec4(d.Dimensions));
        RenderCommand::BindTextureUnit(0, ctx.GetDepthTexture(d.Scene));
        RenderCommand::BindBufferTexture(LightClusterUnit, ctx.GetBufferTexture(d.Clusters));
        RenderCommand::DrawArrays(3);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetBlendMode(BlendMode::Alpha);
    }

    // The heatmap blended over the scene's colour (the entity IDs untouched).
    static void CompositeOverlay(RenderGraphContext& ctx, RenderGraphResource scene, RenderGraphResource overlay)
    {
        if (!s_Data->OverlayCompositeShader)
            s_Data->OverlayCompositeShader = Shader::Create("Renderer3D_OverlayComposite", s_FullscreenVS, s_OverlayCompositeFS);
        const Ref<Shader>& shader = s_Data->OverlayCompositeShader;
        if (!shader || !shader->IsValid())
            return;
        ctx.BindTarget(scene);
        RenderCommand::SetColorWrite(1, false);
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        RenderCommand::SetDepthTest(false);
        RenderCommand::SetDepthWrite(false);
        shader->Bind();
        shader->SetInt("u_Overlay", 0);
        RenderCommand::BindTextureUnit(0, ctx.GetTexture(overlay));
        RenderCommand::DrawArrays(3);
        RenderCommand::SetDepthWrite(true);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetColorWrite(1, true);
    }

    // Tests: the GPU build's records and indices read back (a wait) and compared with the CPU build of the same grid
    // (LightClusterGrid::Assign, the oracle) - every cluster's list must be identical.
    // The GPU light cluster build checked against the CPU's (LightClusterGrid::Assign on the same prepared grid, the
    // oracle): every cluster's record and list, and the build's statistics. Reads back and waits (tests only); with it on
    // the frame's statistics are this build's, exact (not the late asynchronous ones).
    static void ValidateGPUClusters(const StageState& st, uint32_t buffer, uint32_t input)
    {
        auto& stats = Renderer::GetStats();
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        LightClusterGrid cpu = st.Clusters; // (prepared: the same slices, boxes and candidates)
        cpu.Assign();
        const uint32_t clusters = cpu.GetClusterCount();
        std::vector<glm::uvec4> records(clusters);
        glBindBuffer(GL_COPY_READ_BUFFER, buffer);
        glGetBufferSubData(GL_COPY_READ_BUFFER, GLintptr(uint64_t(st.ClusterBase) * 16), GLsizeiptr(uint64_t(clusters) * 16), records.data());
        uint64_t references = 0;
        for (const glm::uvec4& r : records)
            references = std::max<uint64_t>(references, uint64_t(r.x) + r.y);
        std::vector<uint32_t> indices(std::max<uint64_t>(references, 1));
        if (references)
            glGetBufferSubData(GL_COPY_READ_BUFFER, GLintptr(uint64_t(st.IndexBase) * 16), GLsizeiptr(references * 4), indices.data());
        glm::uvec4 gpuStats[2];
        glBindBuffer(GL_COPY_READ_BUFFER, input);
        glGetBufferSubData(GL_COPY_READ_BUFFER, GLintptr(GPULightClusters::GetStatsTexel(st.ClusterLayout) * 16), sizeof(gpuStats), gpuStats);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        uint32_t mismatches = 0;
        for (uint32_t k = 0; k < clusters; k++)
        {
            const std::span<const uint32_t> expected = cpu.GetLights(k);
            bool same = records[k].x == cpu.GetOffsets()[k] && records[k].y == cpu.GetCounts()[k];
            for (uint32_t i = 0; same && i < records[k].y; i++)
                same = indices[records[k].x + i] == expected[i];
            mismatches += same ? 0 : 1;
        }
        const LightClusterStats& cs = cpu.GetStats();
        if (gpuStats[0] != glm::uvec4(cs.References, cs.MaxPerCluster, cs.Overflow, cs.UsedClusters) || gpuStats[1].x != cs.VisibleLights)
            mismatches++;
        stats.ClusteredLights += gpuStats[1].x;
        stats.LightClusterReferences += gpuStats[0].x;
        stats.LightClusterMax = std::max(stats.LightClusterMax, gpuStats[0].y);
        stats.LightClusterOverflow += gpuStats[0].z;
        stats.LightClusterValidated += clusters;
        stats.LightClusterMismatches += mismatches;
        stats.LightClusterValidatedReferences += cpu.GetStats().References;
    }

    // A view's frame graph is recording (ViewFrame): the scene's passes go into it - its light clusters, shadows, opaque
    // surfaces (in two phases around the occlusion pyramid when occlusion culling runs), motion vectors, sky, the editor
    // grid, its transparent surfaces and the editor's debug overlays - and draw when the graph runs. False: draw now.
    static bool RecordScenePasses()
    {
        FrameRecording* rec = FrameRecording::GetActive();
        if (!rec || !rec->Graph || !rec->SceneTarget.IsValid())
            return false;
        RenderGraph& graph = *rec->Graph;
        ScenePacket* packet = nullptr;
        for (auto& p : s_Packets)
            if (!p->InUse)
            {
                packet = p.get();
                break;
            }
        if (!packet)
            packet = s_Packets.emplace_back(std::make_unique<ScenePacket>()).get();
        packet->InUse = true;
        const uint32_t sceneIndex = rec->Scenes++;
        const StageState& st = s_Stage;
        const bool hasQueue = !s_Data->Queue.empty();
        const bool sky = s_Data->Environment.DrawSky, grid = s_Data->GridSubmitted, shadows = st.Shadows;
        const bool velocity = rec->Velocity.IsValid() && rec->Temporal && hasQueue;
        if (velocity)
            RecordMotion(*packet, rec->Temporal->GetMotion(), sceneIndex);
        else
        {
            packet->Velocity.clear();
            packet->VelocityJoints.clear();
        }
        if (hasQueue)
            ClassifyOcclusion(s_Stage, sceneIndex == 0 ? rec->Occlusion : nullptr);
        const bool occlusion = hasQueue && st.Occlusion;
        const bool gpuOcclusion = occlusion && st.GPUOcclusion;
        if (gpuOcclusion)
            BuildOcclusionDraws(s_Stage);
        RenderGraphResource atlas;
        if (shadows)
        {
            // (The atlas is resized now, so the graph sees its real size; nothing draws while recording.)
            if (s_Data->ShadowMapSize != st.Shadow.AtlasSize)
            {
                RenderCommand::SaveRenderTarget();
                s_Data->ShadowMapSize = st.Shadow.AtlasSize;
                s_Data->ShadowMap->Resize(s_Data->ShadowMapSize, s_Data->ShadowMapSize);
                RenderCommand::RestoreRenderTarget();
            }
            atlas = graph.Import(sceneIndex == 0 ? std::string_view("Shadow atlas") : std::string_view("Shadow atlas (more scenes)"), s_Data->ShadowMap);
        }
        // Point / spot light shadows: their atlas (planned while the scene was prepared; drawn by "Local shadows").
        RenderGraphResource localAtlas;
        const bool localShadows = st.LocalShadows && s_Data->LocalShadowMap;
        if (localShadows)
            localAtlas = graph.Import(sceneIndex == 0 ? std::string_view("Local shadow atlas") : std::string_view("Local shadow atlas (more scenes)"),
                                      s_Data->LocalShadowMap);
        const bool more = sceneIndex > 0;
        // The light clusters: a buffer the opaque and transparent passes (and the heatmap) read.
        RenderGraphResource clusters;
        HeatmapData heatmap{};
        if (hasQueue && st.ClusterLights > 0)
        {
            clusters = graph.CreateBuffer(more ? "Light clusters (more scenes)" : "Light clusters", LightClusterBufferDesc(st));
            const LightClusterGrid& g = st.Clusters;
            heatmap.Dimensions = { (int)g.GetTilesX(), (int)g.GetTilesY(), (int)g.GetSlices(), (int)st.ClusterBase };
            heatmap.Slices = g.GetSliceParameters();
            heatmap.Projection = { s_Data->Projection[2][2], s_Data->Projection[3][2], s_Data->Projection[3][3] == 0.0f ? 1.0f : 0.0f };
        }
        const bool clusterOverlay = clusters.IsValid() && !more && s_LightClusterOverlay;
        const bool occlusionOverlay = occlusion && !more && s_OcclusionOverlay;
        // The GPU test's buffers (sizes known now): boxes, draws, commands, visibility.
        RenderGraphBufferDesc boxesDesc, drawsDesc, commandsDesc, visibleDesc;
        if (gpuOcclusion)
        {
            const OcclusionDrawList& list = st.DrawList;
            boxesDesc = { RenderGraphBufferDesc::RoundUp(list.GetBoxes().size() * sizeof(glm::vec4)), RenderGraphBufferFormat::None };
            drawsDesc = { RenderGraphBufferDesc::RoundUp(list.GetDraws().size() * sizeof(glm::uvec4)), RenderGraphBufferFormat::None };
            commandsDesc = { RenderGraphBufferDesc::RoundUp(list.GetCommands().size() * sizeof(OcclusionDrawCommand)), RenderGraphBufferFormat::None };
            visibleDesc = { RenderGraphBufferDesc::RoundUp(size_t(list.GetRecordCount()) * sizeof(uint32_t)), RenderGraphBufferFormat::None };
        }
        // Packed foliage: culled by a compute pass of its own before the passes that draw it (a stand-in resource for the
        // batches' instance and command buffers orders them and places the barrier).
        bool foliage = false;
        for (const DrawItem& item : s_Data->Queue)
            if (item.Foliage)
            {
                foliage = true;
                break;
            }
        SwapPacket(*packet); // the scene moves into the packet; the renderer is free for the next one
        const RenderGraphResource scene = rec->SceneTarget;
        if (clusters.IsValid())
        {
            struct UploadData
            {
                ScenePacket* Packet;
                RenderGraphResource Buffer;
            };
            const UploadData d{ packet, clusters };
            graph.AddPass(
                more ? "Light clusters (more scenes)" : "Light clusters", [&](RenderGraphBuilder& b) { b.Write(d.Buffer); },
                [d](RenderGraphContext& ctx) {
                const std::vector<glm::uvec4>& data = d.Packet->Stage.ClusterData;
                ctx.UploadBuffer(d.Buffer, data.data(), data.size() * sizeof(glm::uvec4));
            });
            if (packet->Stage.ClusterGPU)
            {
                // The GPU build: its input (boxes, spheres, candidates) uploaded, then the compute pass writes the records
                // and indices after the lights; the barrier after it makes them visible to the buffer texture's readers.
                const RenderGraphResource input = graph.CreateBuffer(
                    more ? "Light cluster input (more scenes)" : "Light cluster input",
                    { RenderGraphBufferDesc::RoundUp(packet->Stage.ClusterInput.size() * sizeof(glm::uvec4)), RenderGraphBufferFormat::None });
                struct BuildData
                {
                    ScenePacket* Packet;
                    RenderGraphResource Input, Clusters;
                };
                const BuildData c{ packet, input, clusters };
                graph.AddComputePass(
                    more ? "Light cluster build (more scenes)" : "Light cluster build",
                    [&](RenderGraphBuilder& b) {
                    b.Write(c.Input, RenderGraphUsage::Transfer | RenderGraphUsage::Storage);
                    b.ReadWrite(c.Clusters, RenderGraphUsage::Storage);
                },
                    [c](RenderGraphContext& ctx) {
                    ZM_PROFILE_SCOPE("Light cluster build (GPU)");
                    const StageState& stage = c.Packet->Stage;
                    ctx.UploadBuffer(c.Input, stage.ClusterInput.data(), stage.ClusterInput.size() * sizeof(glm::uvec4));
                    if (GPULightClusters::Build(stage.ClusterLayout, ctx.GetBuffer(c.Input), ctx.GetBuffer(c.Clusters)))
                        GPULightClusters::QueueStatsReadback(stage.ClusterLayout, ctx.GetBuffer(c.Input));
                    if (s_ClusterValidation)
                        ValidateGPUClusters(stage, ctx.GetBuffer(c.Clusters), ctx.GetBuffer(c.Input));
                });
            }
        }
        RenderGraphResource foliageInstances;
        if (foliage)
        {
            foliageInstances = graph.ImportBuffer(more ? "Foliage instances (more scenes)" : "Foliage instances", 0, 0, {});
            struct CullData
            {
                ScenePacket* Packet;
                RenderGraphResource Instances;
            };
            const CullData f{ packet, foliageInstances };
            graph.AddComputePass(
                more ? "Foliage culling (more scenes)" : "Foliage culling", [&](RenderGraphBuilder& b) { b.Write(f.Instances, RenderGraphUsage::Storage); },
                [f](RenderGraphContext&) {
                SwapPacket(*f.Packet);
                StageFoliageCulling();
                SwapPacket(*f.Packet);
            });
        }
        constexpr RenderGraphUsage drawsFoliage = RenderGraphUsage::Vertex | RenderGraphUsage::Indirect;
        struct Stage
        {
            ScenePacket* Packet;
            void (*Run)();
            RenderGraphResource Clusters, Commands;
        };
        auto stagePass = [&](const char* name, const char* moreName, void (*run)(), bool readsAtlas, bool readsClusters,
                             RenderGraphResource after = {}, RenderGraphResource commands = {}) {
            const Stage d{ packet, run, readsClusters ? clusters : RenderGraphResource{}, commands };
            graph.AddPass(
                more ? moreName : name,
                [&](RenderGraphBuilder& b) {
                if (readsAtlas && atlas.IsValid())
                    b.Read(atlas);
                if (readsAtlas && localAtlas.IsValid())
                    b.Read(localAtlas);
                if (d.Clusters.IsValid())
                    b.Read(d.Clusters, RenderGraphUsage::Texture); // (a buffer texture)
                if (after.IsValid())
                    b.Read(after);
                if (d.Commands.IsValid())
                    b.Read(d.Commands, RenderGraphUsage::Indirect | RenderGraphUsage::Vertex);
                if (readsClusters && foliageInstances.IsValid())
                    b.Read(foliageInstances, drawsFoliage);
                b.ReadWrite(scene);
            },
                [d, scene](RenderGraphContext& ctx) {
                ctx.BindTarget(scene);
                SwapPacket(*d.Packet);
                s_Stage.ClusterTexture = d.Clusters.IsValid() ? ctx.GetBufferTexture(d.Clusters) : 0;
                s_Stage.CommandBuffer = d.Commands.IsValid() ? ctx.GetBuffer(d.Commands) : 0;
                d.Run();
                SwapPacket(*d.Packet);
            });
        };
        if (shadows)
        {
            const Stage d{ packet, &StageShadows, {} };
            graph.AddPass(
                more ? "Shadows (more scenes)" : "Shadows",
                [&](RenderGraphBuilder& b) {
                if (foliageInstances.IsValid())
                    b.Read(foliageInstances, drawsFoliage);
                b.Write(atlas);
            },
                [d](RenderGraphContext&) {
                    // (The cascades bind the atlas themselves and come back to whatever was bound.)
                SwapPacket(*d.Packet);
                d.Run();
                SwapPacket(*d.Packet);
            });
        }
        if (localShadows)
        {
            const Stage d{ packet, &StageLocalShadows, {} };
            graph.AddPass(
                more ? "Local shadows (more scenes)" : "Local shadows", [&](RenderGraphBuilder& b) { b.Write(localAtlas); },
                [d](RenderGraphContext&) {
                // (The lights' views bind the atlas themselves and come back to whatever was bound.)
                SwapPacket(*d.Packet);
                d.Run();
                SwapPacket(*d.Packet);
            });
        }
        RenderGraphResource gpuCommands, gpuVisible; // the GPU test's (the transparent pass and the overlay read them)
        if (occlusion)
        {
            // Phase one, the depth pyramid of what it drew (and phase two's test), phase two.
            stagePass("Opaque", "Opaque (more scenes)", &StageOpaqueOccluders, true, true);
            const RenderGraphTargetDesc& sceneDesc = graph.GetDesc(scene);
            const glm::uvec2 size = HiZBuffer::GetBaseSize(sceneDesc.Width, sceneDesc.Height);
            const RenderGraphResource pyramid = graph.CreateTarget(more ? "Occlusion pyramid (more scenes)" : "Occlusion pyramid",
                                                                   RenderGraphTargetDesc::Color(std::max(1u, size.x), std::max(1u, size.y), FramebufferTextureFormat::R32F));
            if (gpuOcclusion)
            {
                // The GPU path: the pyramid's levels and the test are compute passes; phase two's draws read the commands
                // they wrote (no wait). The pyramid and the counts go back to the view asynchronously.
                const RenderGraphResource levels = graph.CreateBuffer(
                    more ? "Occlusion pyramid levels (more scenes)" : "Occlusion pyramid levels",
                    { RenderGraphBufferDesc::RoundUp(GPUOcclusion::GetPyramidBytes(sceneDesc.Width, sceneDesc.Height)), RenderGraphBufferFormat::None });
                struct GPUPyramidData
                {
                    RenderGraphResource Scene, Target, Levels;
                };
                const GPUPyramidData p{ scene, pyramid, levels };
                graph.AddComputePass(
                    more ? "Occlusion pyramid (more scenes)" : "Occlusion pyramid",
                    [&](RenderGraphBuilder& b) {
                    b.Read(p.Scene, RenderGraphUsage::Texture);
                    b.Write(p.Target, RenderGraphUsage::Attachment);
                    b.Write(p.Levels, RenderGraphUsage::Storage);
                },
                    [p](RenderGraphContext& ctx) {
                    ZM_PROFILE_SCOPE("Occlusion pyramid (GPU)");
                    const auto start = std::chrono::steady_clock::now();
                    Framebuffer* target = ctx.GetFramebuffer(p.Target);
                    const uint32_t width = ctx.GetWidth(p.Scene), height = ctx.GetHeight(p.Scene);
                    if (target && HiZBuilder::Reduce(ctx.GetDepthTexture(p.Scene), width, height, *target))
                        GPUOcclusion::BuildPyramid(ctx.GetTexture(p.Target), width, height, ctx.GetBuffer(p.Levels));
                    Renderer::GetStats().OcclusionMilliseconds += float(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                });
                const RenderGraphResource boxes = graph.CreateBuffer(more ? "Occlusion boxes (more scenes)" : "Occlusion boxes", boxesDesc);
                const RenderGraphResource draws = graph.CreateBuffer(more ? "Occlusion draws (more scenes)" : "Occlusion draws", drawsDesc);
                gpuCommands = graph.CreateBuffer(more ? "Occlusion draw commands (more scenes)" : "Occlusion draw commands", commandsDesc);
                gpuVisible = graph.CreateBuffer(more ? "Occlusion visibility (more scenes)" : "Occlusion visibility", visibleDesc);
                struct TestData
                {
                    ScenePacket* Packet;
                    RenderGraphResource Scene, Pyramid, Levels, Boxes, Draws, Commands, Visible;
                };
                const TestData t{ packet, scene, pyramid, levels, boxes, draws, gpuCommands, gpuVisible };
                graph.AddComputePass(
                    more ? "Occlusion test (more scenes)" : "Occlusion test",
                    [&](RenderGraphBuilder& b) {
                    // (The commands, visibility and packed instances it stores: the barrier after it covers the opaque
                    // pass's indirect draws and instance attributes and the overlay's readback.)
                    b.Read(t.Pyramid, RenderGraphUsage::Texture | RenderGraphUsage::Transfer);
                    b.Read(t.Levels, RenderGraphUsage::Storage);
                    b.Write(t.Boxes, RenderGraphUsage::Transfer | RenderGraphUsage::Storage);
                    b.Write(t.Draws, RenderGraphUsage::Transfer | RenderGraphUsage::Storage);
                    b.Write(t.Commands, RenderGraphUsage::Transfer | RenderGraphUsage::Storage);
                    b.Write(t.Visible, RenderGraphUsage::Storage);
                },
                    [t](RenderGraphContext& ctx) {
                    SwapPacket(*t.Packet);
                    RunGPUOcclusionTest(ctx, { t.Scene, t.Pyramid, t.Levels, t.Boxes, t.Draws, t.Commands, t.Visible });
                    SwapPacket(*t.Packet);
                });
                stagePass("Opaque (occlusion tested)", "Opaque (occlusion tested, more scenes)", &StageOpaqueTested, true, true, {}, gpuCommands);
            }
            else
            {
                struct PyramidData
                {
                    ScenePacket* Packet;
                    RenderGraphResource Scene, Target;
                };
                const PyramidData d{ packet, scene, pyramid };
                graph.AddPass(
                    more ? "Occlusion pyramid (more scenes)" : "Occlusion pyramid",
                    [&](RenderGraphBuilder& b) {
                    b.Read(d.Scene);
                    b.Write(d.Target);
                },
                    [d](RenderGraphContext& ctx) {
                    SwapPacket(*d.Packet);
                    RunOcclusionPyramid(ctx, d.Scene, d.Target);
                    SwapPacket(*d.Packet);
                });
                stagePass("Opaque (occlusion tested)", "Opaque (occlusion tested, more scenes)", &StageOpaqueTested, true, true, pyramid);
            }
        }
        else if (hasQueue)
            stagePass("Opaque", "Opaque (more scenes)", &StageOpaque, true, true);
        if (velocity)
        {
            struct VelocityData
            {
                ScenePacket* Packet;
                RenderGraphResource Scene, Target;
                bool First;
                const TemporalAAState* Temporal;
            };
            const VelocityData d{ packet, scene, rec->Velocity, !rec->VelocityWritten, rec->Temporal };
            graph.AddPass(
                more ? "Velocity (more scenes)" : "Velocity",
                [&](RenderGraphBuilder& b) {
                b.Read(scene);
                if (d.First)
                    b.Write(d.Target);
                else
                    b.ReadWrite(d.Target);
            },
                [d](RenderGraphContext& ctx) { DrawVelocity(*d.Packet, ctx, d.Scene, d.Target, d.First, *d.Temporal); });
            rec->VelocityWritten = true;
        }
        if (sky)
            stagePass("Sky", "Sky (more scenes)", &StageSky, false, false);
        if (grid)
            stagePass("Editor grid", "Editor grid (more scenes)", &StageGrid, false, false);
        // The transparent pass also hands the packet back (unless the occlusion overlay, which reads it, comes after).
        struct Last
        {
            ScenePacket* Packet;
            RenderGraphResource Clusters, Commands;
            bool Release;
        };
        const Last last{ packet, clusters, gpuCommands, !occlusionOverlay };
        graph.AddPass(
            more ? "Transparent (more scenes)" : "Transparent",
            [&](RenderGraphBuilder& b) {
            if (atlas.IsValid())
                b.Read(atlas);
            if (last.Clusters.IsValid())
                b.Read(last.Clusters, RenderGraphUsage::Texture);
            if (last.Commands.IsValid())
                b.Read(last.Commands, RenderGraphUsage::Indirect | RenderGraphUsage::Vertex);
            b.ReadWrite(scene);
        },
            [last, scene](RenderGraphContext& ctx) {
            ctx.BindTarget(scene);
            SwapPacket(*last.Packet);
            s_Stage.ClusterTexture = last.Clusters.IsValid() ? ctx.GetBufferTexture(last.Clusters) : 0;
            s_Stage.CommandBuffer = last.Commands.IsValid() ? ctx.GetBuffer(last.Commands) : 0;
            StageTransparent();
            FinishStages();
            SwapPacket(*last.Packet);
            if (last.Release)
                last.Packet->InUse = false;
        });
        // The editor's debug views (the first scene only): the light cluster heatmap - a target of its own, there while the
        // overlay is on or the Render Graph window's viewer shows it - and the occlusion overlay.
        const bool heatmapViewed = RenderGraphDebug::HasView() && RenderGraphDebug::GetViewResource() == "Light cluster heatmap";
        if (clusters.IsValid() && !more && (clusterOverlay || heatmapViewed))
        {
            heatmap.Scene = scene;
            heatmap.Clusters = clusters;
            const RenderGraphTargetDesc& sceneDesc = graph.GetDesc(scene);
            heatmap.Target = graph.CreateTarget("Light cluster heatmap", RenderGraphTargetDesc::Color(std::max(1u, sceneDesc.Width), std::max(1u, sceneDesc.Height),
                                                                                                      FramebufferTextureFormat::RGBA8));
            graph.AddPass(
                "Light cluster heatmap",
                [&](RenderGraphBuilder& b) {
                b.Read(heatmap.Scene);
                b.Read(heatmap.Clusters, RenderGraphUsage::Texture);
                b.Write(heatmap.Target);
            },
                [heatmap](RenderGraphContext& ctx) { DrawHeatmap(ctx, heatmap); });
            if (clusterOverlay)
            {
                const RenderGraphResource overlay = heatmap.Target;
                graph.AddPass(
                    "Light cluster overlay",
                    [&](RenderGraphBuilder& b) {
                    b.Read(overlay);
                    b.ReadWrite(scene);
                },
                    [scene, overlay](RenderGraphContext& ctx) { CompositeOverlay(ctx, scene, overlay); });
            }
        }
        if (occlusionOverlay)
        {
            struct OverlayData
            {
                ScenePacket* Packet;
                RenderGraphResource Visible;
            };
            const OverlayData o{ packet, gpuVisible };
            graph.AddPass(
                "Occlusion overlay",
                [&](RenderGraphBuilder& b) {
                if (o.Visible.IsValid())
                    b.Read(o.Visible, RenderGraphUsage::Transfer); // (read back)
                b.ReadWrite(scene);
            },
                [o, scene](RenderGraphContext& ctx) {
                ctx.BindTarget(scene);
                if (o.Visible.IsValid())
                    CollectGPUOverlay(o.Packet->Stage, ctx.GetBuffer(o.Visible));
                DrawOcclusionOverlay(o.Packet->Stage);
                o.Packet->InUse = false;
            });
        }
        return true;
    }

    void Renderer3D::EndScene()
    {
        PrepareStages();
        if (RecordScenePasses())
            return; // a view's frame graph draws it (ViewFrame)
        // Drawn at once (no frame graph): the light clusters into the renderer's own buffer.
        StageState& st = s_Stage;
        if (st.ClusterLights > 0)
        {
            const RenderGraphBufferDesc desc = LightClusterBufferDesc(st);
            if (!s_Data->ImmediateClusters || !(s_Data->ImmediateClusters->Desc == desc))
            {
                if (s_Data->ImmediateClusters)
                    RenderBufferPool::Release(s_Data->ImmediateClusters);
                s_Data->ImmediateClusters = RenderBufferPool::Acquire(desc);
            }
            s_Data->ImmediateClusters->Upload(st.ClusterData.data(), st.ClusterData.size() * sizeof(glm::uvec4));
            st.ClusterTexture = s_Data->ImmediateClusters->Texture;
        }
        StageShadows();
        StageLocalShadows();
        StageOpaque();
        StageSky();
        StageGrid();
        StageTransparent();
        FinishStages();
    }

    void Renderer3D::BeginCapture(std::vector<int> entityIDs)
    {
        if (!s_Data) return;
        s_Data->Captured.clear();
        s_Data->CaptureIDs = std::unordered_set<int>(entityIDs.begin(), entityIDs.end());
        s_Data->Capturing = true;
    }

    void Renderer3D::EndCapture()
    {
        if (!s_Data) return;
        s_Data->Capturing = false;
        s_Data->CaptureIDs.clear();
    }

    const std::vector<Renderer3D::CapturedDraw>& Renderer3D::GetCapturedDraws()
    {
        static const std::vector<CapturedDraw> s_None;
        return s_Data ? s_Data->Captured : s_None;
    }

    uint64_t Renderer3D::GetEndSceneCount() { return s_Data ? s_Data->EndSceneCount : 0; }

    float Renderer3D::GetLightImportance(const LightCandidate& light, const glm::vec3& viewPosition)
    {
        float strength = std::max(light.Strength, 0.0f);
        float range = std::max(light.Range, 0.0f);
        glm::vec3 d = light.Position - viewPosition;
        float dist2 = glm::dot(d, d);
        // Inside the lit sphere: everything around the viewer is lit, full strength.
        if (dist2 <= range * range)
            return strength;
        return strength * (range * range) / dist2;
    }

    std::vector<size_t> Renderer3D::SelectLights(const std::vector<LightCandidate>& lights, const glm::vec3& viewPosition, uint32_t maxCount)
    {
        std::vector<size_t> order(lights.size());
        for (size_t i = 0; i < order.size(); i++)
            order[i] = i;
        if (lights.size() <= maxCount)
            return order;
        std::vector<float> importance(lights.size()), dist2(lights.size());
        for (size_t i = 0; i < lights.size(); i++)
        {
            importance[i] = GetLightImportance(lights[i], viewPosition);
            glm::vec3 d = lights[i].Position - viewPosition;
            dist2[i] = glm::dot(d, d);
        }
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (importance[a] != importance[b])
                return importance[a] > importance[b];
            return dist2[a] < dist2[b];
        });
        order.resize(maxCount);
        return order;
    }

    glm::vec2 Renderer3D::GetSpotCosines(float innerAngleDegrees, float outerAngleDegrees)
    {
        float outer = std::clamp(outerAngleDegrees, 0.1f, 89.0f);
        float inner = std::clamp(innerAngleDegrees, 0.0f, outer);
        float cosOuter = std::cos(glm::radians(outer));
        float cosInner = std::max(std::cos(glm::radians(inner)), cosOuter + 1e-4f);
        return { cosInner, cosOuter };
    }

    float Renderer3D::GetSpotConeFactor(float innerAngleDegrees, float outerAngleDegrees, float angleDegrees)
    {
        glm::vec2 c = GetSpotCosines(innerAngleDegrees, outerAngleDegrees);
        float cd = std::cos(glm::radians(std::clamp(angleDegrees, 0.0f, 180.0f)));
        float t = std::clamp((cd - c.y) / (c.x - c.y), 0.0f, 1.0f); // GLSL smoothstep
        return t * t * (3.0f - 2.0f * t);
    }

    const std::vector<Renderer3D::TransparentDrawRecord>& Renderer3D::GetLastTransparentOrder()
    {
        static const std::vector<TransparentDrawRecord> s_None;
        return s_Data ? s_Data->LastTransparent : s_None;
    }

    const glm::mat4& Renderer3D::GetLastTransparentViewProjection()
    {
        static const glm::mat4 s_Identity(1.0f);
        return s_Data ? s_Data->LastTransparentViewProjection : s_Identity;
    }

    std::vector<size_t> Renderer3D::SortBackToFront(const glm::mat4& view, const std::vector<glm::vec3>& positions)
    {
        std::vector<TransparentSortItem> items(positions.size());
        for (size_t i = 0; i < positions.size(); i++)
            items[i].Center = positions[i];
        return SortTransparent(view, false, items);
    }

    std::vector<size_t> Renderer3D::SortTransparent(const glm::mat4& view, bool perspective, const std::vector<TransparentSortItem>& items)
    {
        // How far behind the camera's near side each surface is (larger = farther = drawn earlier).
        std::vector<float> depth(items.size());
        glm::vec3 eye = glm::vec3(glm::inverse(view)[3]);
        for (size_t i = 0; i < items.size(); i++)
        {
            float along = -(view * glm::vec4(items[i].Center, 1.0f)).z; // distance in front of the camera
            if (!perspective)
                depth[i] = along;
            else
                // Behind the camera counts as nearest (negative), like along the view direction.
                depth[i] = along < 0.0f ? along : glm::length(items[i].Center - eye);
        }
        std::vector<size_t> order(items.size());
        for (size_t i = 0; i < order.size(); i++)
            order[i] = i;
        // Lower priority first; then the farthest first; equal keys keep the submission order (stable).
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (items[a].Priority != items[b].Priority)
                return items[a].Priority < items[b].Priority;
            return depth[a] > depth[b];
        });
        return order;
    }

    void Renderer3D::DrawGrid(const glm::mat4& view, const glm::mat4& projection, const glm::vec3& cameraPosition, int plane,
                              const GridSettings& settings)
    {
        GridSettings gs = settings;
        gs.Sanitize();
        glm::mat4 viewProj = projection * view;
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        RenderCommand::SetDepthWrite(false);
        auto& grid = s_Data->GridShader;
        grid->Bind();
        grid->SetMat4("u_ViewProjection", viewProj);
        grid->SetMat4("u_InverseViewProjection", glm::inverse(viewProj));
        grid->SetFloat3("u_CameraPos", cameraPosition);
        grid->SetInt("u_Plane", plane);
        grid->SetFloat("u_CellSize", gs.CellSize);
        grid->SetFloat("u_MajorEvery", (float)gs.MajorEvery);
        grid->SetFloat4("u_MinorColor", gs.Color);
        grid->SetFloat4("u_MajorColor", gs.MajorColor);
        grid->SetInt("u_ShowAxes", gs.ShowAxes ? 1 : 0);
        grid->SetFloat("u_FadeScale", gs.FadeDistance);
        RenderCommand::DrawArrays(3);
        RenderCommand::SetDepthWrite(true);
        Renderer::GetStats().DrawCalls++;
    }

}
