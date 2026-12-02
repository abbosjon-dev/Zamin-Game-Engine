#include "Zamin/Renderer/PostProcess.h"
#include "Zamin/Renderer/GraphicsContext.h"
#include "Zamin/Renderer/Quality.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Renderer.h"
#include "Zamin/Renderer/Shader.h"
#include "Zamin/Renderer/Texture.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Renderer/RenderGraph.h"

#include <algorithm>
#include <cmath>
#include <glm/glm.hpp>
#include <memory>
#include <vector>

namespace Zamin {

    namespace {

        const char* s_FullscreenVS = R"(#version 410 core
out vec2 v_UV;
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    v_UV = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";

        // 13-tap downsample (Jimenez 2014) with optional soft threshold on the first pass.
        const char* s_DownsampleFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
uniform vec2 u_TexelSize;
uniform int u_Prefilter;
uniform float u_Threshold;
uniform float u_Knee;

vec3 Prefilter(vec3 c)
{
    float brightness = max(c.r, max(c.g, c.b));
    float soft = brightness - u_Threshold + u_Knee;
    soft = clamp(soft, 0.0, 2.0 * u_Knee);
    soft = soft * soft / (4.0 * u_Knee + 1e-4);
    float contribution = max(soft, brightness - u_Threshold) / max(brightness, 1e-4);
    return c * contribution;
}

void main()
{
    vec2 t = u_TexelSize;
    vec3 a = texture(u_Source, v_UV + t * vec2(-2, 2)).rgb;
    vec3 b = texture(u_Source, v_UV + t * vec2( 0, 2)).rgb;
    vec3 c = texture(u_Source, v_UV + t * vec2( 2, 2)).rgb;
    vec3 d = texture(u_Source, v_UV + t * vec2(-2, 0)).rgb;
    vec3 e = texture(u_Source, v_UV).rgb;
    vec3 f = texture(u_Source, v_UV + t * vec2( 2, 0)).rgb;
    vec3 g = texture(u_Source, v_UV + t * vec2(-2,-2)).rgb;
    vec3 h = texture(u_Source, v_UV + t * vec2( 0,-2)).rgb;
    vec3 i = texture(u_Source, v_UV + t * vec2( 2,-2)).rgb;
    vec3 j = texture(u_Source, v_UV + t * vec2(-1, 1)).rgb;
    vec3 k = texture(u_Source, v_UV + t * vec2( 1, 1)).rgb;
    vec3 l = texture(u_Source, v_UV + t * vec2(-1,-1)).rgb;
    vec3 m = texture(u_Source, v_UV + t * vec2( 1,-1)).rgb;
    vec3 color = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    if (u_Prefilter == 1)
        color = Prefilter(color);
    o_Color = vec4(color, 1.0);
}
)";

        // 3x3 tent upsample, blended additively into the next larger mip.
        const char* s_UpsampleFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
uniform vec2 u_TexelSize;
uniform float u_Radius;
void main()
{
    vec2 t = u_TexelSize * u_Radius;
    vec3 c = texture(u_Source, v_UV + vec2(-t.x, t.y)).rgb
           + texture(u_Source, v_UV + vec2(0.0, t.y)).rgb * 2.0
           + texture(u_Source, v_UV + vec2(t.x, t.y)).rgb
           + texture(u_Source, v_UV + vec2(-t.x, 0.0)).rgb * 2.0
           + texture(u_Source, v_UV).rgb * 4.0
           + texture(u_Source, v_UV + vec2(t.x, 0.0)).rgb * 2.0
           + texture(u_Source, v_UV + vec2(-t.x, -t.y)).rgb
           + texture(u_Source, v_UV + vec2(0.0, -t.y)).rgb * 2.0
           + texture(u_Source, v_UV + vec2(t.x, -t.y)).rgb;
    o_Color = vec4(c / 16.0, 1.0);
}
)";

        const char* s_SSAOFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Depth;
uniform mat4 u_Projection;
// The perspective projection's terms (P00, P11, P22, P32) and its centre offset (P20, P21): a view position from a
// depth in a few operations instead of a matrix inverse per sample (the same result for a perspective matrix).
uniform vec4 u_ProjParams;
uniform vec2 u_ProjOffset;
uniform vec2 u_TexelSize;   // of the depth texture
uniform float u_Radius;
uniform float u_Bias;
uniform float u_Intensity;

float ViewZ(float depth) { return -u_ProjParams.w / ((depth * 2.0 - 1.0) + u_ProjParams.z); }

vec3 ViewPos(vec2 uv)
{
    float z = ViewZ(texture(u_Depth, uv).r);
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(-z * (ndc + u_ProjOffset) / u_ProjParams.xy, z);
}

float Hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }

void main()
{
    float depth = texture(u_Depth, v_UV).r;
    if (depth >= 0.99999) { o_Color = vec4(1.0); return; }
    vec3 P = ViewPos(v_UV);
    // normal from neighbouring depths (choose the smaller difference to avoid edge artifacts)
    vec3 px = ViewPos(v_UV + vec2(u_TexelSize.x, 0)), nx = ViewPos(v_UV - vec2(u_TexelSize.x, 0));
    vec3 py = ViewPos(v_UV + vec2(0, u_TexelSize.y)), ny = ViewPos(v_UV - vec2(0, u_TexelSize.y));
    vec3 dx = abs(px.z - P.z) < abs(P.z - nx.z) ? px - P : P - nx;
    vec3 dy = abs(py.z - P.z) < abs(P.z - ny.z) ? py - P : P - ny;
    vec3 N = normalize(cross(dx, dy));

    float angle = Hash(gl_FragCoord.xy) * 6.2831853;
    vec3 randomVec = vec3(cos(angle), sin(angle), 0.0);
    vec3 T = normalize(randomVec - N * dot(randomVec, N));
    vec3 B = cross(N, T);
    mat3 TBN = mat3(T, B, N);

    const int SAMPLES = 16;
    float occlusion = 0.0;
    for (int i = 0; i < SAMPLES; i++)
    {
        // deterministic hemisphere kernel, denser near the center
        float fi = float(i);
        float r = fract(sin(fi * 91.7) * 4375.85);
        float a = fi * 2.39996;
        float z = fract(sin(fi * 13.1) * 9137.3) * 0.9 + 0.1;
        vec3 k = normalize(vec3(cos(a) * sqrt(1.0 - z * z), sin(a) * sqrt(1.0 - z * z), z));
        float scale = mix(0.1, 1.0, (fi / SAMPLES) * (fi / SAMPLES));
        vec3 S = P + TBN * k * (u_Radius * scale * (0.5 + 0.5 * r));

        vec4 offset = u_Projection * vec4(S, 1.0);
        offset.xy = offset.xy / offset.w * 0.5 + 0.5;
        if (offset.x < 0.0 || offset.x > 1.0 || offset.y < 0.0 || offset.y > 1.0) continue;
        float sceneZ = ViewZ(texture(u_Depth, offset.xy).r); // only its depth is needed
        float range = smoothstep(0.0, 1.0, u_Radius / max(abs(P.z - sceneZ), 1e-4));
        occlusion += (sceneZ >= S.z + u_Bias ? 1.0 : 0.0) * range;
    }
    float ao = 1.0 - occlusion / float(SAMPLES);
    ao = mix(ao, 1.0, smoothstep(25.0, 60.0, -P.z)); // fade out in the distance (noise)
    o_Color = vec4(vec3(pow(clamp(ao, 0.0, 1.0), u_Intensity)), 1.0);
}
)";

        const char* s_BlurFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
uniform vec2 u_TexelSize;
void main()
{
    float sum = 0.0;
    for (int x = -2; x <= 1; x++)
        for (int y = -2; y <= 1; y++)
            sum += texture(u_Source, v_UV + (vec2(x, y) + 0.5) * u_TexelSize).r;
    o_Color = vec4(vec3(sum / 16.0), 1.0);
}
)";

        // Film grain, shared by the last pass of the picture (the composite, or FXAA after it):
        // value noise of hashed lattice points, a new pattern every frame (u_GrainSeed).
        const char* s_GrainGLSL = R"(
uniform int u_LinearOutput;    // 1: the window's sRGB framebuffer encodes the picture (it is written linear)
uniform float u_FilmGrain;     // 0: no grain
uniform float u_GrainSize;     // output pixels per grain
uniform int u_GrainSeed;

uint GrainHash(uint x)
{
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
float GrainLattice(ivec2 p, uint seed)
{
    return float(GrainHash(uint(p.x) + GrainHash(uint(p.y) + seed)) & 0xffffffU) / 16777215.0;
}
float GrainValue(vec2 p, uint seed)
{
    vec2 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    ivec2 c = ivec2(i);
    float a = GrainLattice(c, seed), b = GrainLattice(c + ivec2(1, 0), seed);
    float d = GrainLattice(c + ivec2(0, 1), seed), e = GrainLattice(c + ivec2(1, 1), seed);
    return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);
}
// The display colour as the target wants it: as it is, or back to linear for an sRGB framebuffer
// (the hardware encodes it with the exact sRGB curve).
vec3 FinalOutput(vec3 color)
{
    return u_LinearOutput == 1 ? pow(color, vec3(2.2)) : color;
}
// Display colour with grain over it: two noise values (a softer, triangular spread), strongest in
// the mid tones (dark and bright parts keep their black and white).
vec3 ApplyGrain(vec3 color, vec2 fragCoord)
{
    if (u_FilmGrain <= 0.0)
        return color;
    vec2 p = (fragCoord - 0.5) / max(u_GrainSize, 1.0);
    uint seed = GrainHash(uint(u_GrainSeed) * 2u + 1u);
    float n = GrainValue(p, seed) + GrainValue(p + vec2(17.31, 41.87), seed ^ 0x9e3779b9U) - 1.0;
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float response = 1.0 - 0.7 * pow(abs(luma * 2.0 - 1.0), 2.0);
    return clamp(color + n * (u_FilmGrain * 0.16 * response), 0.0, 1.0);
}
)";

        // Inserts the grain functions after the #version line of a fragment shader.
        std::string WithGrain(const char* src)
        {
            std::string s(src);
            size_t eol = s.find('\n');
            return s.substr(0, eol + 1) + s_GrainGLSL + s.substr(eol + 1);
        }

        const char* s_CompositeFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Scene;
uniform sampler2D u_Bloom;
uniform sampler2D u_BloomWide;     // a wider level of the glow (what the lens dirt is lit by)
uniform sampler2D u_DirtMap;
uniform sampler2D u_AO;
uniform int u_AOEnabled;
uniform int u_BloomEnabled;
uniform float u_BloomIntensity;
uniform vec3 u_BloomTint;
uniform float u_BloomDirt;
uniform float u_ChromaticAberration;
uniform int u_ApplyGrain;          // 1: this pass writes the final picture (no FXAA after it)
uniform float u_Vignette;
uniform float u_Saturation;
uniform float u_Contrast;
uniform float u_Brightness;
uniform vec3 u_Tint;
uniform int u_Tonemap;
uniform int u_AutoExposure;
uniform sampler2D u_Exposure;      // 1x1: the adapted average brightness (log2 luminance)
uniform float u_ExposureScale;     // key x 2^compensation
uniform int u_PixelZoom;           // > 0: each scene texel covers that many output pixels (sharp)
uniform vec2 u_PixelOffset;        // output pixels the centred picture starts before the view

vec3 ACES(vec3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main()
{
    // Pixel-perfect upscaling: the texel under this output pixel, sampled at its centre.
    vec2 uv = v_UV;
    if (u_PixelZoom > 0)
    {
        vec2 size = vec2(textureSize(u_Scene, 0));
        vec2 texel = floor((gl_FragCoord.xy - 0.5 + u_PixelOffset) / float(u_PixelZoom));
        uv = (texel + 0.5) / size;
    }
    vec3 color;
    if (u_ChromaticAberration > 0.0)
    {
        // red and blue taken from a little further out / further in, more towards the edges
        vec2 d = uv - 0.5;
        vec2 shift = d * dot(d, d) * (0.06 * u_ChromaticAberration);
        color = vec3(texture(u_Scene, uv - shift).r, texture(u_Scene, uv).g, texture(u_Scene, uv + shift).b);
        color = max(color, vec3(0.0));
    }
    else
        color = max(texture(u_Scene, uv).rgb, vec3(0.0));
    if (u_AOEnabled == 1)
        color *= texture(u_AO, uv).r;
    if (u_BloomEnabled == 1)
    {
        vec3 glow = texture(u_Bloom, v_UV).rgb;
        if (u_BloomDirt > 0.0)
            glow += texture(u_BloomWide, v_UV).rgb * texture(u_DirtMap, v_UV).rgb * (u_BloomDirt * 6.0);
        color += glow * u_BloomIntensity * u_BloomTint;
    }
    if (u_AutoExposure == 1)
        color *= u_ExposureScale / exp2(texelFetch(u_Exposure, ivec2(0), 0).r);

    if (u_Tonemap == 1) color = ACES(color);
    else if (u_Tonemap == 2) color = color / (1.0 + color);
    color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2));

    color *= u_Tint;
    color += u_Brightness;
    color = (color - 0.5) * u_Contrast + 0.5;
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3(luma), color, u_Saturation);

    if (u_Vignette > 0.0)
    {
        vec2 d = v_UV - 0.5;
        float v = smoothstep(0.85, 0.25, length(d) * (0.6 + u_Vignette));
        color *= mix(1.0, v, u_Vignette);
    }
    color = clamp(color, 0.0, 1.0);
    if (u_ApplyGrain == 1)
        color = ApplyGrain(color, gl_FragCoord.xy);
    o_Color = vec4(FinalOutput(color), 1.0);
}
)";

        // FXAA (after Timothy Lottes' FXAA 3.11, quality preset): on the tonemapped, gamma
        // encoded picture. Finds edges by the contrast of the luma around each pixel, walks along
        // the edge to both of its ends, and blends across it by how far the pixel is from the
        // nearer end; a subpixel term softens single-pixel detail.
        const char* s_FxaaFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
uniform vec2 u_TexelSize;
uniform float u_Subpixel;

const float EDGE_THRESHOLD_MIN = 0.0312;
const float EDGE_THRESHOLD_MAX = 0.125;
const int ITERATIONS = 12;

float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
float Quality(int i) { return i < 5 ? 1.0 : (i == 5 ? 1.5 : (i < 10 ? 2.0 : (i == 10 ? 4.0 : 8.0))); }

void main()
{
    vec3 colorCenter = textureLod(u_Source, v_UV, 0.0).rgb;
    float lumaCenter = Luma(colorCenter);
    float lumaDown = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(0, -1)).rgb);
    float lumaUp = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(0, 1)).rgb);
    float lumaLeft = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(-1, 0)).rgb);
    float lumaRight = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(1, 0)).rgb);
    float lumaMin = min(lumaCenter, min(min(lumaDown, lumaUp), min(lumaLeft, lumaRight)));
    float lumaMax = max(lumaCenter, max(max(lumaDown, lumaUp), max(lumaLeft, lumaRight)));
    float lumaRange = lumaMax - lumaMin;
    // flat area: nothing to smooth
    if (lumaRange < max(EDGE_THRESHOLD_MIN, lumaMax * EDGE_THRESHOLD_MAX))
    {
        o_Color = vec4(FinalOutput(ApplyGrain(colorCenter, gl_FragCoord.xy)), 1.0);
        return;
    }

    float lumaDownLeft = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(-1, -1)).rgb);
    float lumaUpRight = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(1, 1)).rgb);
    float lumaUpLeft = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(-1, 1)).rgb);
    float lumaDownRight = Luma(textureLodOffset(u_Source, v_UV, 0.0, ivec2(1, -1)).rgb);
    float lumaDownUp = lumaDown + lumaUp;
    float lumaLeftRight = lumaLeft + lumaRight;
    float lumaLeftCorners = lumaDownLeft + lumaUpLeft;
    float lumaDownCorners = lumaDownLeft + lumaDownRight;
    float lumaRightCorners = lumaDownRight + lumaUpRight;
    float lumaUpCorners = lumaUpRight + lumaUpLeft;

    // edge direction
    float edgeHorizontal = abs(-2.0 * lumaLeft + lumaLeftCorners) + abs(-2.0 * lumaCenter + lumaDownUp) * 2.0
                         + abs(-2.0 * lumaRight + lumaRightCorners);
    float edgeVertical = abs(-2.0 * lumaUp + lumaUpCorners) + abs(-2.0 * lumaCenter + lumaLeftRight) * 2.0
                       + abs(-2.0 * lumaDown + lumaDownCorners);
    bool isHorizontal = edgeHorizontal >= edgeVertical;

    // which side of the pixel the edge is on
    float luma1 = isHorizontal ? lumaDown : lumaLeft;
    float luma2 = isHorizontal ? lumaUp : lumaRight;
    float gradient1 = luma1 - lumaCenter;
    float gradient2 = luma2 - lumaCenter;
    bool is1Steepest = abs(gradient1) >= abs(gradient2);
    float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));
    float stepLength = isHorizontal ? u_TexelSize.y : u_TexelSize.x;
    float lumaLocalAverage;
    if (is1Steepest)
    {
        stepLength = -stepLength;
        lumaLocalAverage = 0.5 * (luma1 + lumaCenter);
    }
    else
        lumaLocalAverage = 0.5 * (luma2 + lumaCenter);
    vec2 currentUV = v_UV;
    if (isHorizontal) currentUV.y += stepLength * 0.5;
    else currentUV.x += stepLength * 0.5;

    // walk along the edge in both directions until its contrast is gone
    vec2 offset = isHorizontal ? vec2(u_TexelSize.x, 0.0) : vec2(0.0, u_TexelSize.y);
    vec2 uv1 = currentUV - offset, uv2 = currentUV + offset;
    float lumaEnd1 = Luma(textureLod(u_Source, uv1, 0.0).rgb) - lumaLocalAverage;
    float lumaEnd2 = Luma(textureLod(u_Source, uv2, 0.0).rgb) - lumaLocalAverage;
    bool reached1 = abs(lumaEnd1) >= gradientScaled;
    bool reached2 = abs(lumaEnd2) >= gradientScaled;
    if (!reached1) uv1 -= offset;
    if (!reached2) uv2 += offset;
    for (int i = 2; i < ITERATIONS && !(reached1 && reached2); i++)
    {
        if (!reached1) lumaEnd1 = Luma(textureLod(u_Source, uv1, 0.0).rgb) - lumaLocalAverage;
        if (!reached2) lumaEnd2 = Luma(textureLod(u_Source, uv2, 0.0).rgb) - lumaLocalAverage;
        reached1 = abs(lumaEnd1) >= gradientScaled;
        reached2 = abs(lumaEnd2) >= gradientScaled;
        if (!reached1) uv1 -= offset * Quality(i);
        if (!reached2) uv2 += offset * Quality(i);
    }

    float distance1 = isHorizontal ? (v_UV.x - uv1.x) : (v_UV.y - uv1.y);
    float distance2 = isHorizontal ? (uv2.x - v_UV.x) : (uv2.y - v_UV.y);
    bool isDirection1 = distance1 < distance2;
    float distanceFinal = min(distance1, distance2);
    float edgeLength = distance1 + distance2;
    float pixelOffset = -distanceFinal / max(edgeLength, 1e-6) + 0.5;
    bool isLumaCenterSmaller = lumaCenter < lumaLocalAverage;
    bool correctVariation = ((isDirection1 ? lumaEnd1 : lumaEnd2) < 0.0) != isLumaCenterSmaller;
    float finalOffset = correctVariation ? pixelOffset : 0.0;

    // subpixel aliasing
    float lumaAverage = (1.0 / 12.0) * (2.0 * (lumaDownUp + lumaLeftRight) + lumaLeftCorners + lumaRightCorners);
    float subPixel1 = clamp(abs(lumaAverage - lumaCenter) / lumaRange, 0.0, 1.0);
    float subPixel2 = (-2.0 * subPixel1 + 3.0) * subPixel1 * subPixel1;
    finalOffset = max(finalOffset, subPixel2 * subPixel2 * u_Subpixel);

    vec2 finalUV = v_UV;
    if (isHorizontal) finalUV.y += finalOffset * stepLength;
    else finalUV.x += finalOffset * stepLength;
    o_Color = vec4(FinalOutput(ApplyGrain(textureLod(u_Source, finalUV, 0.0).rgb, gl_FragCoord.xy)), 1.0);
}
)";

        // Auto exposure, step 1: the log2 luminance of the picture, four taps per output texel
        // (each a bilinear average of four texels when the picture is larger).
        const char* s_LogLuminanceFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
uniform vec2 u_OutputTexel;   // of the target
float LogLuminance(vec2 uv)
{
    vec3 c = max(textureLod(u_Source, uv, 0.0).rgb, vec3(0.0));
    float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
    if (isnan(lum) || isinf(lum)) lum = 1.0;
    return log2(clamp(lum, 1e-5, 65000.0));
}
void main()
{
    vec2 q = u_OutputTexel * 0.25;
    float sum = LogLuminance(v_UV + vec2(-q.x, -q.y)) + LogLuminance(v_UV + vec2(q.x, -q.y))
              + LogLuminance(v_UV + vec2(-q.x, q.y)) + LogLuminance(v_UV + vec2(q.x, q.y));
    o_Color = vec4(sum * 0.25, 0.0, 0.0, 1.0);
}
)";

        // Step 2: halving downsamples; one bilinear tap on the corner of four texels is their mean.
        const char* s_HalveFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
in vec2 v_UV;
uniform sampler2D u_Source;
void main()
{
    o_Color = vec4(textureLod(u_Source, v_UV, 0.0).r, 0.0, 0.0, 1.0);
}
)";

        // Step 3: the adapted brightness moves towards the measured one (held within min..max EV).
        const char* s_AdaptFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
uniform sampler2D u_Average;   // 1x1 mean log2 luminance of this frame
uniform sampler2D u_Previous;  // 1x1 adapted value of the last frame
uniform float u_MinEV;
uniform float u_MaxEV;
uniform float u_Blend;         // 1 - e^(-dt * speed)
uniform int u_Reset;
void main()
{
    float target = clamp(texelFetch(u_Average, ivec2(0), 0).r, u_MinEV, u_MaxEV);
    float previous = texelFetch(u_Previous, ivec2(0), 0).r;
    float adapted = (u_Reset == 1 || isnan(previous) || isinf(previous)) ? target : previous + (target - previous) * u_Blend;
    o_Color = vec4(adapted, 0.0, 0.0, 1.0);
}
)";

        struct PostData
        {
            Ref<Shader> Downsample, Upsample, Composite, SSAO, Blur, Fxaa;
            Ref<Shader> LogLuminance, Halve, Adapt;
            PostProcessHistory OwnHistory;                // views without a history of their own
            Ref<Texture2D> LensDirt;    // made the first time a scene uses it
            Ref<Texture2D> Black;       // bound where a texture is not used
            // Apply's own graphs (one per nesting level: a pass may post-process a picture of its own).
            std::vector<std::unique_ptr<RenderGraph>> Graphs;
            int ApplyDepth = 0;
        };
        PostData* s_Data = nullptr;
        constexpr int s_MipCount = 6;
        constexpr int s_MaxMips = s_MipCount + 2;
        constexpr uint32_t s_LuminanceSize = 256;
        constexpr int s_LuminanceLevels = 9; // 256 x 256 down to 1 x 1
        constexpr uint32_t s_MinMipSize = 8;

        // (Pass and target names are literals: building a frame's graph allocates no strings.)
        const char* s_MipNames[s_MaxMips] = { "Bloom 1/2", "Bloom 1/4", "Bloom 1/8", "Bloom 1/16", "Bloom 1/32", "Bloom 1/64", "Bloom 1/128", "Bloom 1/256" };
        const char* s_DownNames[s_MaxMips] = { "Bloom downsample 1/2", "Bloom downsample 1/4", "Bloom downsample 1/8", "Bloom downsample 1/16",
                                               "Bloom downsample 1/32", "Bloom downsample 1/64", "Bloom downsample 1/128", "Bloom downsample 1/256" };
        const char* s_UpNames[s_MaxMips] = { "Bloom upsample 1/2", "Bloom upsample 1/4", "Bloom upsample 1/8", "Bloom upsample 1/16",
                                             "Bloom upsample 1/32", "Bloom upsample 1/64", "Bloom upsample 1/128", "Bloom upsample 1/256" };
        const char* s_LuminanceNames[s_LuminanceLevels] = { "Luminance 256", "Luminance 128", "Luminance 64", "Luminance 32", "Luminance 16",
                                                            "Luminance 8", "Luminance 4", "Luminance 2", "Luminance 1" };
        const char* s_HalveNames[s_LuminanceLevels] = { "Luminance", "Luminance halve 128", "Luminance halve 64", "Luminance halve 32", "Luminance halve 16",
                                                        "Luminance halve 8", "Luminance halve 4", "Luminance halve 2", "Luminance halve 1" };

        Ref<Framebuffer> CreateColorTarget(uint32_t width, uint32_t height)
        {
            FramebufferSpecification spec;
            spec.Width = width;
            spec.Height = height;
            spec.Attachments = { FramebufferTextureFormat::RGBA16F };
            return Framebuffer::Create(spec);
        }

        // The sizes of a picture's bloom chain: down to `levels` halvings, but not below a few pixels - in a small
        // picture (a material preview) the last levels would spread the glow over all of it.
        int GetBloomMipSizes(uint32_t width, uint32_t height, int levels, glm::uvec2* sizes)
        {
            int count = 0;
            uint32_t w = width, h = height;
            for (int i = 0; i < levels && count < s_MaxMips; i++)
            {
                if (i > 0 && std::min(w, h) / 2 < s_MinMipSize)
                    break;
                w = std::max(1u, w / 2);
                h = std::max(1u, h / 2);
                sizes[count++] = { w, h };
                if (w == 1 && h == 1) break;
            }
            return count;
        }

        // Every post pass draws fullscreen triangles without depth, then leaves the renderers' defaults.
        void BeginPostPass()
        {
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthWrite(false);
        }
        void EndPostPass()
        {
            RenderCommand::SetBlendMode(BlendMode::Alpha);
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthWrite(true);
        }
    }

    void PostProcessor::Init()
    {
        s_Data = new PostData();
        s_Data->Downsample = Shader::Create("Post_Downsample", s_FullscreenVS, s_DownsampleFS);
        s_Data->Upsample = Shader::Create("Post_Upsample", s_FullscreenVS, s_UpsampleFS);
        s_Data->Composite = Shader::Create("Post_Composite", s_FullscreenVS, WithGrain(s_CompositeFS));
        s_Data->SSAO = Shader::Create("Post_SSAO", s_FullscreenVS, s_SSAOFS);
        s_Data->Blur = Shader::Create("Post_Blur", s_FullscreenVS, s_BlurFS);
        s_Data->Fxaa = Shader::Create("Post_FXAA", s_FullscreenVS, WithGrain(s_FxaaFS));
        s_Data->LogLuminance = Shader::Create("Post_LogLuminance", s_FullscreenVS, s_LogLuminanceFS);
        s_Data->Halve = Shader::Create("Post_Halve", s_FullscreenVS, s_HalveFS);
        s_Data->Adapt = Shader::Create("Post_Adapt", s_FullscreenVS, s_AdaptFS);

        TextureSpecification black;
        black.GenerateMips = false;
        black.SRGB = false;
        black.Wrap = TextureWrap::ClampToEdge;
        s_Data->Black = Texture2D::Create(black);
        uint32_t zero = 0xff000000;
        s_Data->Black->SetData(&zero, 4);
    }

    void PostProcessor::Shutdown()
    {
        delete s_Data;
        s_Data = nullptr;
    }

    PostProcessSettings PostProcessSettings::Neutral()
    {
        PostProcessSettings s;
        s.Tonemap = TonemapMode::None;
        s.Bloom = false;
        s.SSAO = false;
        s.Vignette = 0.0f;
        s.Saturation = 1.0f;
        s.Contrast = 1.0f;
        s.Brightness = 0.0f;
        s.Tint = glm::vec3(1.0f);
        s.FXAA = false;
        s.TemporalAA = false;
        s.AutoExposure = false;
        s.ChromaticAberration = 0.0f;
        s.FilmGrain = 0.0f;
        s.BloomTint = glm::vec3(1.0f);
        s.BloomDirt = 0.0f;
        return s;
    }

    void PostProcessSettings::SanitizeLensEffects()
    {
        auto finiteOr = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
        ChromaticAberration = std::clamp(finiteOr(ChromaticAberration, 0.0f), 0.0f, 1.0f);
        FilmGrain = std::clamp(finiteOr(FilmGrain, 0.0f), 0.0f, 1.0f);
        FilmGrainSize = std::clamp(finiteOr(FilmGrainSize, 1.0f), 1.0f, MaxFilmGrainSize);
        BloomDirt = std::clamp(finiteOr(BloomDirt, 0.0f), 0.0f, 1.0f);
        for (int i = 0; i < 3; i++)
            BloomTint[i] = std::clamp(finiteOr(BloomTint[i], 1.0f), 0.0f, 10.0f);
    }

    std::vector<uint8_t> PostProcessor::GenerateLensDirt(uint32_t size, uint32_t seed)
    {
        size = std::clamp(size, 16u, 4096u);
        std::vector<float> value((size_t)size * size, 0.0f);
        uint32_t state = seed ? seed * 747796405u + 2891336453u : 0x9e3779b9u;
        auto next = [&]() { // xorshift32 in 0..1
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            return (state >> 8) * (1.0f / 16777216.0f);
        };
        const float scale = size / 512.0f;
        // A soft disc (or a ring, like an out-of-focus speck) added into the picture.
        auto disc = [&](float cx, float cy, float radius, float alpha, float softness, bool ring) {
            int x0 = std::max(0, (int)std::floor(cx - radius)), x1 = std::min((int)size - 1, (int)std::ceil(cx + radius));
            int y0 = std::max(0, (int)std::floor(cy - radius)), y1 = std::min((int)size - 1, (int)std::ceil(cy + radius));
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++)
                {
                    float d = std::sqrt((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)) / radius;
                    if (d >= 1.0f) continue;
                    float edge = std::clamp((1.0f - d) / std::max(softness, 1e-3f), 0.0f, 1.0f);
                    edge = edge * edge * (3.0f - 2.0f * edge);
                    float shape = ring ? 0.45f + 0.55f * d * d : 1.0f; // brighter rim
                    value[(size_t)y * size + x] += alpha * edge * shape;
                }
        };
        // Each random value is drawn into its own variable in a fixed order: the evaluation order of
        // function arguments is unspecified (GCC and Clang differ), so next() calls inside one argument
        // list would give a different picture per compiler.
        struct Speck { float X, Y, Radius, Alpha; bool Ring; };
        auto speck = [&](float minRadius, float radiusRange, float minAlpha, float alphaRange, float ringChance) {
            Speck s;
            s.X = next() * size;
            s.Y = next() * size;
            s.Radius = minRadius + next() * radiusRange;
            s.Alpha = minAlpha + next() * alphaRange;
            s.Ring = ringChance > 0.0f && next() < ringChance;
            return s;
        };
        // Big faint smudges, out-of-focus specks, then fine dust.
        for (int i = 0; i < 10; i++)
        {
            Speck s = speck(60.0f, 110.0f, 0.04f, 0.06f, 0.0f);
            disc(s.X, s.Y, s.Radius * scale, s.Alpha, 0.9f, false);
        }
        for (int i = 0; i < 36; i++)
        {
            Speck s = speck(8.0f, 24.0f, 0.06f, 0.16f, 0.6f);
            disc(s.X, s.Y, s.Radius * scale, s.Alpha, 0.25f, s.Ring);
        }
        for (int i = 0; i < 160; i++)
        {
            Speck s = speck(0.8f, 2.0f, 0.1f, 0.35f, 0.0f);
            disc(s.X, s.Y, s.Radius * scale + 0.5f, s.Alpha, 0.6f, false);
        }
        std::vector<uint8_t> rgba((size_t)size * size * 4);
        for (size_t i = 0; i < value.size(); i++)
        {
            float v = std::clamp(value[i], 0.0f, 1.0f);
            // a slightly warm grey (dust and grease scatter light a little warmer)
            rgba[i * 4 + 0] = (uint8_t)std::lround(v * 255.0f);
            rgba[i * 4 + 1] = (uint8_t)std::lround(v * 0.96f * 255.0f);
            rgba[i * 4 + 2] = (uint8_t)std::lround(v * 0.9f * 255.0f);
            rgba[i * 4 + 3] = 255;
        }
        return rgba;
    }

    float PostProcessSettings::GetAutoExposureMultiplier(float averageEV) const
    {
        PostProcessSettings s = *this;
        s.SanitizeAutoExposure();
        float ev = std::isfinite(averageEV) ? std::clamp(averageEV, s.AutoExposureMinEV, s.AutoExposureMaxEV)
                                            : 0.0f;
        return AutoExposureKey * std::exp2(s.AutoExposureCompensation) / std::exp2(ev);
    }

    float PostProcessSettings::AdaptExposure(float currentEV, float targetEV, float deltaTime, float speed)
    {
        if (!std::isfinite(currentEV))
            return targetEV;
        if (!(deltaTime > 0.0f) || !(speed > 0.0f) || !std::isfinite(deltaTime) || !std::isfinite(speed))
            return currentEV;
        float blend = 1.0f - std::exp(-deltaTime * speed);
        return currentEV + (targetEV - currentEV) * blend;
    }

    void PostProcessSettings::SanitizeAutoExposure()
    {
        auto finiteOr = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
        AutoExposureMinEV = std::clamp(finiteOr(AutoExposureMinEV, -4.0f), MinAutoExposureEV, MaxAutoExposureEV);
        AutoExposureMaxEV = std::clamp(finiteOr(AutoExposureMaxEV, 4.0f), MinAutoExposureEV, MaxAutoExposureEV);
        if (AutoExposureMinEV > AutoExposureMaxEV)
            std::swap(AutoExposureMinEV, AutoExposureMaxEV);
        AutoExposureCompensation = std::clamp(finiteOr(AutoExposureCompensation, 0.0f), -10.0f, 10.0f);
        AutoExposureSpeed = std::clamp(finiteOr(AutoExposureSpeed, 2.0f), 0.01f, 100.0f);
    }

    bool PostProcessHistory::ReadAdaptedEV(float& outEV) const
    {
        const Ref<Framebuffer>& fb = m_Adapted[m_Current];
        float rgba[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        if (!m_Valid || !fb || !fb->ReadPixelFloat(0, 0, 0, rgba))
            return false;
        outEV = rgba[0];
        return true;
    }

    void PostProcessor::Apply(uint32_t inputTexture, uint32_t width, uint32_t height, const PostProcessSettings& settings,
                              const Ref<Framebuffer>& target, uint32_t depthTexture, const glm::mat4& projection)
    {
        PostProcessInput input;
        input.ColorTexture = inputTexture;
        input.Width = width;
        input.Height = height;
        input.DepthTexture = depthTexture;
        input.Projection = projection;
        Apply(input, settings, target);
    }

    void PostProcessor::Apply(const PostProcessInput& input, const PostProcessSettings& sceneSettings, const Ref<Framebuffer>& target)
    {
        if (!s_Data || input.Width == 0 || input.Height == 0)
            return;
        // A graph of its own (the frame's graph adds the same passes through AddPasses).
        const size_t level = size_t(s_Data->ApplyDepth);
        if (s_Data->Graphs.size() <= level)
            s_Data->Graphs.push_back(std::make_unique<RenderGraph>("Post-processing"));
        RenderGraph& graph = *s_Data->Graphs[level];
        graph.Reset();
        PostProcessGraphInput in;
        in.Color = graph.ImportTexture("Scene color", input.ColorTexture, input.Width, input.Height);
        in.Width = input.Width;
        in.Height = input.Height;
        if (input.DepthTexture)
            in.Depth = graph.ImportTexture("Scene depth", input.DepthTexture, input.Width, input.Height, true);
        in.Projection = input.Projection;
        in.OutputWidth = input.OutputWidth;
        in.OutputHeight = input.OutputHeight;
        in.DeltaTime = input.DeltaTime;
        in.History = input.History;
        in.PixelZoom = input.PixelZoom;
        in.PixelOffset = input.PixelOffset;
        in.OutputOrigin = input.OutputOrigin;
        const uint32_t outWidth = input.OutputWidth ? input.OutputWidth : input.Width;
        const uint32_t outHeight = input.OutputHeight ? input.OutputHeight : input.Height;
        const RenderGraphResource output = target ? graph.Import("Output", target) : graph.ImportBoundTarget("Output", outWidth, outHeight);
        AddPasses(graph, in, sceneSettings, output);
        s_Data->ApplyDepth++;
        graph.Execute();
        s_Data->ApplyDepth--;
    }

    void PostProcessor::AddPasses(RenderGraph& graph, const PostProcessGraphInput& input, const PostProcessSettings& sceneSettings, RenderGraphResource output)
    {
        // The quality level turns off the effects it does not allow (SSAO, bloom, FXAA, auto exposure).
        const PostProcessSettings settings = Quality::GetActive().ApplyTo(sceneSettings);
        const uint32_t width = input.Width, height = input.Height;
        if (!s_Data || width == 0 || height == 0)
            return;
        // The size written: the picture is scaled there by the composite pass (linear filtering).
        const uint32_t outWidth = input.OutputWidth ? input.OutputWidth : width;
        const uint32_t outHeight = input.OutputHeight ? input.OutputHeight : height;
        const RenderGraphResource color = input.Color;

        // ---- SSAO (half resolution + blur), only for perspective projections
        RenderGraphResource aoBlur;
        const bool ssao = settings.SSAO && input.Depth.IsValid() && input.Projection[3][3] == 0.0f;
        if (ssao)
        {
            const uint32_t depthWidth = input.DepthWidth ? input.DepthWidth : width, depthHeight = input.DepthHeight ? input.DepthHeight : height;
            const uint32_t hw = std::max(1u, depthWidth / 2), hh = std::max(1u, depthHeight / 2);
            const RenderGraphResource ao = graph.CreateTarget("SSAO", RenderGraphTargetDesc::Color(hw, hh, FramebufferTextureFormat::RGBA8));
            aoBlur = graph.CreateTarget("SSAO blurred", RenderGraphTargetDesc::Color(hw, hh, FramebufferTextureFormat::RGBA8));
            struct SSAOData
            {
                RenderGraphResource Depth, AO, Blurred;
                glm::mat4 Projection;
                glm::vec2 Texel, BlurTexel;
                float Radius, Bias, Intensity;
            };
            SSAOData& d = graph.AllocateData<SSAOData>();
            d = { input.Depth, ao, aoBlur, input.Projection,
                  // Normals are rebuilt from depths one output pixel apart (at least one texel): with the render
                  // scale above 1, neighbouring texels are so close that the depth buffer's precision would show as
                  // stripes on flat surfaces.
                  { 1.0f / std::min(depthWidth, outWidth), 1.0f / std::min(depthHeight, outHeight) },
                  { 1.0f / hw, 1.0f / hh },
                  settings.SSAORadius,
                  settings.SSAOBias,
                  settings.SSAOIntensity };
            graph.AddPass(
                "SSAO",
                [&](RenderGraphBuilder& b) {
                b.Read(input.Depth);
                b.Write(ao);
            },
                [p = &d](RenderGraphContext& ctx) {
                ZM_PROFILE_SCOPE("SSAO");
                BeginPostPass();
                RenderCommand::SetBlendMode(BlendMode::None);
                ctx.BindTarget(p->AO);
                auto& sh = s_Data->SSAO;
                sh->Bind();
                sh->SetInt("u_Depth", 0);
                RenderCommand::BindTextureUnit(0, ctx.GetDepthTexture(p->Depth));
                sh->SetMat4("u_Projection", p->Projection);
                sh->SetFloat4("u_ProjParams", { p->Projection[0][0], p->Projection[1][1], p->Projection[2][2], p->Projection[3][2] });
                sh->SetFloat2("u_ProjOffset", { p->Projection[2][0], p->Projection[2][1] });
                sh->SetFloat2("u_TexelSize", p->Texel);
                sh->SetFloat("u_Radius", p->Radius);
                sh->SetFloat("u_Bias", p->Bias);
                sh->SetFloat("u_Intensity", p->Intensity);
                RenderCommand::DrawArrays(3);
                Renderer::GetStats().DrawCalls++;
                EndPostPass();
            });
            graph.AddPass(
                "SSAO blur",
                [&](RenderGraphBuilder& b) {
                b.Read(ao);
                b.Write(aoBlur);
            },
                [p = &d](RenderGraphContext& ctx) {
                BeginPostPass();
                RenderCommand::SetBlendMode(BlendMode::None);
                ctx.BindTarget(p->Blurred);
                s_Data->Blur->Bind();
                s_Data->Blur->SetInt("u_Source", 0);
                RenderCommand::BindTextureUnit(0, ctx.GetTexture(p->AO));
                s_Data->Blur->SetFloat2("u_TexelSize", p->BlurTexel);
                RenderCommand::DrawArrays(3);
                Renderer::GetStats().DrawCalls++;
                EndPostPass();
            });
        }

        // ---- bloom: a downsample chain (the first pass with the threshold), then upsampled and added back up
        RenderGraphResource bloom, bloomWide;
        if (settings.Bloom)
        {
            // The same glow at every render scale: one level more for each doubling of the picture over the output
            // size (the widest level stays the same size on screen).
            int levels = s_MipCount;
            if (outWidth != width)
                levels = std::clamp(s_MipCount + (int)std::lround(std::log2((float)width / (float)outWidth)), 2, s_MipCount + 2);
            glm::uvec2 sizes[s_MaxMips];
            const int count = GetBloomMipSizes(width, height, levels, sizes);
            RenderGraphResource mips[s_MaxMips];
            for (int i = 0; i < count; i++)
                mips[i] = graph.CreateTarget(s_MipNames[i], RenderGraphTargetDesc::Color(sizes[i].x, sizes[i].y, FramebufferTextureFormat::RGBA16F));
            struct MipData
            {
                RenderGraphResource Source, Target;
                glm::vec2 SourceTexel;
                float Threshold, Knee, Radius;
                bool Prefilter;
            };
            for (int i = 0; i < count; i++)
            {
                const RenderGraphResource source = i == 0 ? color : mips[i - 1];
                const glm::uvec2 sourceSize = i == 0 ? glm::uvec2(width, height) : sizes[i - 1];
                const MipData d{ source, mips[i], { 1.0f / sourceSize.x, 1.0f / sourceSize.y }, settings.BloomThreshold, std::max(0.001f, settings.BloomKnee), settings.BloomRadius, i == 0 };
                graph.AddPass(
                    s_DownNames[i],
                    [&](RenderGraphBuilder& b) {
                    b.Read(source);
                    b.Write(mips[i]);
                },
                    [d](RenderGraphContext& ctx) {
                    ZM_PROFILE_SCOPE("Bloom");
                    BeginPostPass();
                    RenderCommand::SetBlendMode(BlendMode::None);
                    auto& down = s_Data->Downsample;
                    down->Bind();
                    down->SetInt("u_Source", 0);
                    down->SetFloat("u_Threshold", d.Threshold);
                    down->SetFloat("u_Knee", d.Knee);
                    ctx.BindTarget(d.Target);
                    RenderCommand::BindTextureUnit(0, ctx.GetTexture(d.Source));
                    down->SetFloat2("u_TexelSize", d.SourceTexel);
                    down->SetInt("u_Prefilter", d.Prefilter ? 1 : 0);
                    RenderCommand::DrawArrays(3);
                    Renderer::GetStats().DrawCalls++;
                    EndPostPass();
                });
            }
            for (int i = count - 1; i > 0; i--)
            {
                const MipData d{ mips[i], mips[i - 1], { 1.0f / sizes[i].x, 1.0f / sizes[i].y }, 0.0f, 0.0f, settings.BloomRadius, false };
                graph.AddPass(
                    s_UpNames[i - 1],
                    [&](RenderGraphBuilder& b) {
                    b.Read(mips[i]);
                    b.ReadWrite(mips[i - 1]);
                },
                    [d](RenderGraphContext& ctx) {
                    BeginPostPass();
                    auto& up = s_Data->Upsample;
                    up->Bind();
                    up->SetInt("u_Source", 0);
                    up->SetFloat("u_Radius", d.Radius);
                    RenderCommand::SetBlendMode(BlendMode::Additive);
                    ctx.BindTarget(d.Target);
                    RenderCommand::BindTextureUnit(0, ctx.GetTexture(d.Source));
                    up->SetFloat2("u_TexelSize", d.SourceTexel);
                    RenderCommand::DrawArrays(3);
                    Renderer::GetStats().DrawCalls++;
                    EndPostPass();
                });
            }
            bloom = mips[0];
            bloomWide = mips[std::min(2, count - 1)];
        }

        // ---- auto exposure: this view's adapted brightness (views without a history: measured fresh)
        RenderGraphResource exposure;
        const bool autoExposure = settings.AutoExposure && s_Data->LogLuminance && s_Data->LogLuminance->IsValid() && s_Data->Halve->IsValid() &&
                                  s_Data->Adapt->IsValid();
        PostProcessHistory& history = input.History ? *input.History : s_Data->OwnHistory;
        if (!input.History)
            history.Reset();
        if (autoExposure)
        {
            RenderGraphResource chain[s_LuminanceLevels];
            for (int i = 0; i < s_LuminanceLevels; i++)
            {
                const uint32_t size = s_LuminanceSize >> i;
                chain[i] = graph.CreateTarget(s_LuminanceNames[i], RenderGraphTargetDesc::Color(size, size, FramebufferTextureFormat::RGBA16F));
            }
            for (int i = 0; i < 2; i++)
                if (!history.m_Adapted[i])
                    history.m_Adapted[i] = CreateColorTarget(1, 1);
            // The ping-pong: last frame's value is read, this frame's written.
            const int previous = history.m_Current;
            history.m_Current = 1 - history.m_Current;
            const RenderGraphResource last = graph.Import("Exposure (last frame)", history.m_Adapted[previous]);
            exposure = graph.Import("Exposure", history.m_Adapted[history.m_Current]);
            struct LumData
            {
                RenderGraphResource Source, Target;
                bool First;
            };
            for (int i = 0; i < s_LuminanceLevels; i++)
            {
                const LumData d{ i == 0 ? color : chain[i - 1], chain[i], i == 0 };
                graph.AddPass(
                    s_HalveNames[i],
                    [&](RenderGraphBuilder& b) {
                    b.Read(d.Source);
                    b.Write(d.Target);
                },
                    [d](RenderGraphContext& ctx) {
                    BeginPostPass();
                    RenderCommand::SetBlendMode(BlendMode::None);
                    ctx.BindTarget(d.Target);
                    auto& sh = d.First ? s_Data->LogLuminance : s_Data->Halve;
                    sh->Bind();
                    sh->SetInt("u_Source", 0);
                    if (d.First)
                        sh->SetFloat2("u_OutputTexel", { 1.0f / s_LuminanceSize, 1.0f / s_LuminanceSize });
                    RenderCommand::BindTextureUnit(0, ctx.GetTexture(d.Source));
                    RenderCommand::DrawArrays(3);
                    Renderer::GetStats().DrawCalls++;
                    EndPostPass();
                });
            }
            PostProcessSettings s = settings;
            s.SanitizeAutoExposure();
            struct AdaptData
            {
                RenderGraphResource Average, Last, Target;
                PostProcessHistory* History;
                float MinEV, MaxEV, Blend;
            };
            const AdaptData d{ chain[s_LuminanceLevels - 1], last, exposure, &history, s.AutoExposureMinEV, s.AutoExposureMaxEV,
                               PostProcessSettings::AdaptExposure(0.0f, 1.0f, input.DeltaTime, s.AutoExposureSpeed) };
            graph.AddPass(
                "Exposure adaptation",
                [&](RenderGraphBuilder& b) {
                b.Read(d.Average);
                b.Read(d.Last);
                b.Write(d.Target);
            },
                [d](RenderGraphContext& ctx) {
                BeginPostPass();
                RenderCommand::SetBlendMode(BlendMode::None);
                ctx.BindTarget(d.Target);
                auto& adapt = s_Data->Adapt;
                adapt->Bind();
                adapt->SetInt("u_Average", 0);
                adapt->SetInt("u_Previous", 1);
                RenderCommand::BindTextureUnit(0, ctx.GetTexture(d.Average));
                RenderCommand::BindTextureUnit(1, ctx.GetTexture(d.Last));
                adapt->SetFloat("u_MinEV", d.MinEV);
                adapt->SetFloat("u_MaxEV", d.MaxEV);
                adapt->SetFloat("u_Blend", d.Blend);
                adapt->SetInt("u_Reset", d.History->m_Valid ? 0 : 1);
                RenderCommand::DrawArrays(3);
                Renderer::GetStats().DrawCalls++;
                d.History->m_Valid = true;
                EndPostPass();
            });
        }
        else
            history.Reset(); // switched on later: adapts at once, not from a stale value

        // The lens dirt, made the first time it is used.
        PostProcessSettings lens = settings;
        lens.SanitizeLensEffects();
        const bool dirt = settings.Bloom && lens.BloomDirt > 0.0f;
        if (dirt && !s_Data->LensDirt)
        {
            TextureSpecification spec;
            spec.Width = spec.Height = PostProcessor::LensDirtSize;
            spec.Wrap = TextureWrap::ClampToEdge;
            spec.SRGB = false;
            s_Data->LensDirt = Texture2D::Create(spec);
            std::vector<uint8_t> texels = GenerateLensDirt(PostProcessor::LensDirtSize);
            s_Data->LensDirt->SetData(texels.data(), (uint32_t)texels.size());
        }

        // ---- composite (tonemapping, grading, the scale to the output): straight into the output, or (FXAA) into an
        // LDR picture FXAA reads
        const bool fxaa = settings.FXAA && s_Data->Fxaa && s_Data->Fxaa->IsValid();
        const RenderGraphResource tonemapped = fxaa ? graph.CreateTarget("Tonemapped", RenderGraphTargetDesc::Color(outWidth, outHeight, FramebufferTextureFormat::RGBA8))
                                                    : output;
        struct CompositeData
        {
            RenderGraphResource Color, Bloom, BloomWide, AO, Exposure, Target, FxaaInput, Output;
            PostProcessSettings Settings, Lens;
            bool SSAO, Dirt, FXAA, ToBound;
            uint32_t GrainFrame;
            int PixelZoom;
            glm::ivec2 PixelOffset, OutputOrigin;
            glm::vec2 OutputTexel;
        };
        CompositeData& c = graph.AllocateData<CompositeData>();
        c = { color, bloom, bloomWide, aoBlur, exposure, tonemapped, fxaa ? tonemapped : RenderGraphResource{}, output, settings, lens, ssao, dirt, fxaa, graph.IsBoundTarget(output),
              // Grain: a new pattern every frame of a view with a history (a still one otherwise).
              input.History ? input.History->m_Frame++ : 0u,
              input.PixelZoom,
              input.PixelOffset,
              input.OutputOrigin,
              { 1.0f / outWidth, 1.0f / outHeight } };
        graph.AddPass(
            "Tonemap",
            [&](RenderGraphBuilder& b) {
            b.Read(color);
            if (bloom.IsValid())
                b.Read(bloom);
            if (bloomWide.IsValid() && bloomWide != bloom)
                b.Read(bloomWide);
            if (aoBlur.IsValid())
                b.Read(aoBlur);
            if (exposure.IsValid())
                b.Read(exposure);
            b.Write(tonemapped);
        },
            [p = &c](RenderGraphContext& ctx) {
            BeginPostPass();
            const CompositeData& c = *p;
            ctx.BindTarget(c.Target);
                // The window's framebuffer is sRGB (Project settings > Graphics): the last pass writes linear
                // colours and the hardware encodes them.
            const bool srgbWindow = GraphicsContext::GetInfo().SRGB;
            const bool compositeToSRGB = srgbWindow && !c.FXAA && c.ToBound && RenderCommand::IsDrawingToWindow();
            RenderCommand::SetBlendMode(BlendMode::None);
            auto& comp = s_Data->Composite;
            comp->Bind();
            comp->SetInt("u_Scene", 0);
            comp->SetInt("u_Bloom", 1);
            comp->SetInt("u_AO", 2);
            RenderCommand::BindTextureUnit(0, ctx.GetTexture(c.Color));
            RenderCommand::BindTextureUnit(1, c.Bloom.IsValid() ? ctx.GetTexture(c.Bloom) : 0);
            RenderCommand::BindTextureUnit(2, c.AO.IsValid() ? ctx.GetTexture(c.AO) : 0);
            comp->SetInt("u_AOEnabled", c.SSAO ? 1 : 0);
            comp->SetInt("u_BloomEnabled", c.Settings.Bloom ? 1 : 0);
            comp->SetFloat("u_BloomIntensity", c.Settings.BloomIntensity);
            comp->SetFloat3("u_BloomTint", c.Lens.BloomTint);
            comp->SetInt("u_BloomWide", 4);
            comp->SetInt("u_DirtMap", 5);
            comp->SetFloat("u_BloomDirt", c.Dirt ? c.Lens.BloomDirt : 0.0f);
            RenderCommand::BindTextureUnit(4, c.BloomWide.IsValid() ? ctx.GetTexture(c.BloomWide) : 0);
            (c.Dirt ? s_Data->LensDirt : s_Data->Black)->Bind(5);
            comp->SetFloat("u_ChromaticAberration", c.Lens.ChromaticAberration);
                // Grain on the last pass (FXAA would smooth it away).
            comp->SetInt("u_ApplyGrain", c.FXAA ? 0 : 1);
            comp->SetInt("u_LinearOutput", compositeToSRGB ? 1 : 0);
            for (auto* sh : { comp.get(), s_Data->Fxaa.get() })
            {
                sh->Bind();
                sh->SetFloat("u_FilmGrain", c.Lens.FilmGrain);
                sh->SetFloat("u_GrainSize", c.Lens.FilmGrainSize);
                sh->SetInt("u_GrainSeed", (int)(c.GrainFrame & 0x7fffffff));
            }
            comp->Bind();
            comp->SetFloat("u_Vignette", c.Settings.Vignette);
            comp->SetFloat("u_Saturation", c.Settings.Saturation);
            comp->SetFloat("u_Contrast", c.Settings.Contrast);
            comp->SetFloat("u_Brightness", c.Settings.Brightness);
            comp->SetFloat3("u_Tint", c.Settings.Tint);
            comp->SetInt("u_Tonemap", (int)c.Settings.Tonemap);
            comp->SetInt("u_PixelZoom", c.PixelZoom > 0 ? c.PixelZoom : 0);
                // (FXAA: the composite goes into a picture of its own, from its corner.)
            comp->SetFloat2("u_PixelOffset", glm::vec2(c.PixelOffset - (c.FXAA ? glm::ivec2(0) : c.OutputOrigin)));
            comp->SetInt("u_Exposure", 3);
            comp->SetInt("u_AutoExposure", c.Exposure.IsValid() ? 1 : 0);
            RenderCommand::BindTextureUnit(3, c.Exposure.IsValid() ? ctx.GetTexture(c.Exposure) : 0);
            if (c.Exposure.IsValid())
            {
                PostProcessSettings s = c.Settings;
                s.SanitizeAutoExposure();
                comp->SetFloat("u_ExposureScale", PostProcessSettings::AutoExposureKey * std::exp2(s.AutoExposureCompensation));
            }
            if (compositeToSRGB)
                RenderCommand::SetFramebufferSRGB(true);
            RenderCommand::DrawArrays(3);
            if (compositeToSRGB)
                RenderCommand::SetFramebufferSRGB(false);
            Renderer::GetStats().DrawCalls++;
            EndPostPass();
        });

        // ---- FXAA: the composited picture, anti-aliased into the output
        if (fxaa)
            graph.AddPass(
                "FXAA",
                [&](RenderGraphBuilder& b) {
                b.Read(tonemapped);
                b.Write(output);
            },
                [p = &c](RenderGraphContext& ctx) {
                ZM_PROFILE_SCOPE("FXAA");
                BeginPostPass();
                const CompositeData& c = *p;
                RenderCommand::SetBlendMode(BlendMode::None);
                ctx.BindTarget(c.Output);
                auto& aa = s_Data->Fxaa;
                aa->Bind();
                aa->SetInt("u_Source", 0);
                RenderCommand::BindTextureUnit(0, ctx.GetTexture(c.FxaaInput));
                aa->SetFloat2("u_TexelSize", c.OutputTexel);
                aa->SetFloat("u_Subpixel", std::clamp(c.Settings.FXAASubpixel, 0.0f, 1.0f));
                const bool fxaaToSRGB = GraphicsContext::GetInfo().SRGB && c.ToBound && RenderCommand::IsDrawingToWindow();
                aa->SetInt("u_LinearOutput", fxaaToSRGB ? 1 : 0);
                if (fxaaToSRGB)
                    RenderCommand::SetFramebufferSRGB(true);
                RenderCommand::DrawArrays(3);
                if (fxaaToSRGB)
                    RenderCommand::SetFramebufferSRGB(false);
                Renderer::GetStats().DrawCalls++;
                EndPostPass();
            });
    }

}
