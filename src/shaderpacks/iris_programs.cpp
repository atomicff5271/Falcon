#include "falcon/shaderpacks/iris_programs.hpp"

#include "falcon/gfx/glsl_preprocessor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace falcon {
namespace {

struct ProgramSpec {
    std::string name;
    bool shadow = false;
    bool fullscreen = false;
    bool compute = false;
};

std::vector<ProgramSpec> allPrograms() {
    std::vector<ProgramSpec> programs;
    programs.push_back({"prepare", false, true});
    programs.push_back({"setup", false, true});
    programs.push_back({"begin", false, true});
    for (const char* name : {"shadow", "shadow_solid", "shadow_cutout", "shadow_water", "shadow_entities",
                             "shadow_block", "shadow_lightning", "shadow_glint"}) {
        programs.push_back({name, true, false});
    }
    for (int i = 0; i <= 24; ++i) {
        programs.push_back({i == 0 ? "shadowcomp" : "shadowcomp" + std::to_string(i), true, true, true});
    }
    for (const char* name : {"gbuffers_basic", "gbuffers_line", "gbuffers_textured", "gbuffers_textured_lit",
                             "gbuffers_skybasic", "gbuffers_skytextured", "gbuffers_clouds", "gbuffers_terrain",
                             "gbuffers_terrain_solid", "gbuffers_water", "gbuffers_entities",
                             "gbuffers_entities_glowing", "gbuffers_block", "gbuffers_beaconbeam",
                             "gbuffers_spidereyes", "gbuffers_armor_glint", "gbuffers_hand", "gbuffers_hand_water",
                             "gbuffers_weather", "gbuffers_damagedblock", "gbuffers_lightning"}) {
        programs.push_back({name, false, false});
    }
    programs.push_back({"deferred", false, true});
    for (int i = 1; i <= 24; ++i) programs.push_back({"deferred" + std::to_string(i), false, true});
    programs.push_back({"composite", false, true});
    for (int i = 1; i <= 127; ++i) programs.push_back({"composite" + std::to_string(i), false, true});
    programs.push_back({"final", false, true});
    return programs;
}

std::string upperCase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

// "const bool colortex1MipmapEnabled = true;" (a pack asks for mipmaps of a buffer it samples).
bool mipmapOf(const std::string& source, int index) {
    const std::string key = "colortex" + std::to_string(index) + "MipmapEnabled";
    std::size_t pos = source.find(key);
    if (pos == std::string::npos) return false;
    pos = source.find('=', pos);
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < source.size() && std::isspace(static_cast<unsigned char>(source[pos])) != 0) ++pos;
    return source.compare(pos, 4, "true") == 0;
}

// "composite12" is COMPOSITE12, and also COMPOSITE: packs write either, and Iris defines both.
std::string withoutNumber(const std::string& name) {
    std::size_t end = name.size();
    while (end > 0 && std::isdigit(static_cast<unsigned char>(name[end - 1])) != 0) --end;
    return name.substr(0, end);
}

// The macros Iris has already defined when a program is compiled: the game's version, Iris's own,
// the dimension's, the program's name, and which stage is being read.
std::map<std::string, std::string> environment(const ProgramSpec& spec, bool vertex) {
    std::map<std::string, std::string> macros;
    macros["MC_VERSION"] = "260300";  // (Minecraft 26.3, as Iris numbers the game's versions now)
    macros["MC_HAND_DEPTH"] = "0.125";  // (the hand's depth share in Iris: 1/8 of the depth range)
    macros["MC_SHADOW_QUALITY"] = "1.0";
    macros["MC_RENDER_QUALITY"] = "1.0";
    macros["MC_GL_VERSION"] = "330";
    macros["MC_GLSL_VERSION"] = "330";
    macros["IS_IRIS"] = "1";
    macros["IRIS_VERSION"] = "11105";
    macros["IRIS_VERSION_MAJOR"] = "1";
    macros["IRIS_VERSION_MINOR"] = "11";
    macros["IRIS_VERSION_PATCH"] = "5";
    macros["OVERWORLD"] = "1";
#ifdef _WIN32
    macros["MC_OS_WINDOWS"] = "1";
#elif defined(__APPLE__)
    macros["MC_OS_MAC"] = "1";
#else
    macros["MC_OS_LINUX"] = "1";
#endif
    const std::string name = upperCase(spec.name);
    macros[name] = "1";
    const std::string base = upperCase(withoutNumber(spec.name));
    if (base != name) macros[base] = "1";
    if (spec.shadow) macros["SHADOW"] = "1";
    macros[vertex ? "VERTEX_SHADER" : "FRAGMENT_SHADER"] = "1";
    // (the older spelling of the two: packs like BSL split their program files with #ifdef VSH / FSH)
    macros[vertex ? "VSH" : "FSH"] = "1";
    return macros;
}

// Whether the preprocessed text has a main(): a function of that name, not merely a word with it
// in ("mainClouds").
bool hasMain(const std::string& source) {
    std::size_t pos = 0;
    while ((pos = source.find("main", pos)) != std::string::npos) {
        std::size_t after = pos + 4;
        while (after < source.size() && std::isspace(static_cast<unsigned char>(source[after])) != 0) ++after;
        if (after < source.size() && source[after] == '(') {
            std::size_t before = pos;
            while (before > 0 && std::isspace(static_cast<unsigned char>(source[before - 1])) != 0) --before;
            if (before >= 4 && source.compare(before - 4, 4, "void") == 0) return true;
        }
        pos += 4;
    }
    return false;
}

// The /* DRAWBUFFERS:012 */ (or /* RENDERTARGETS: 0,1 */) a program writes its outputs to.
// When conditional blocks override an earlier default, the last directive in the preprocessed
// source is the active one.
std::vector<int> drawBuffersOf(const std::string& text) {
    std::vector<int> last;
    std::size_t bestPos = 0;
    for (const char* key : {"DRAWBUFFERS:", "RENDERTARGETS:"}) {
        const std::size_t keyLen = std::char_traits<char>::length(key);
        const bool singleDigits = key[0] == 'D';
        std::size_t searchFrom = 0;
        while (true) {
            const std::size_t at = text.find(key, searchFrom);
            if (at == std::string::npos) break;
            std::vector<int> buffers;
            std::size_t pos = at + keyLen;
            while (pos < text.size() && text[pos] != '*' && text[pos] != '\n') {
                if (std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
                    if (singleDigits) {
                        buffers.push_back(text[pos] - '0');
                        ++pos;
                    } else {
                        int value = 0;
                        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
                            value = value * 10 + (text[pos] - '0');
                            if (value > 15) value = 15;
                            ++pos;
                        }
                        buffers.push_back(value);
                    }
                } else {
                    ++pos;
                }
            }
            if (!buffers.empty() && at >= bestPos) {
                bestPos = at;
                last = std::move(buffers);
            }
            searchFrom = pos;
        }
    }
    return last.empty() ? std::vector<int>{0} : last;
}

bool identStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool identChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The names the program declares itself at the top level (uniform, in, out, attribute, varying).
// Iris supplies a name only when the pack has not: a pack like Complementary declares its whole
// set, and a second declaration of one is a compile error.
std::set<std::string> declaredNames(const std::string& source) {
    std::set<std::string> names;
    int depth = 0;
    int parens = 0;
    std::size_t i = 0;
    while (i < source.size()) {
        const char c = source[i];
        if (c == '{') {
            ++depth;
            ++i;
            continue;
        }
        if (c == '}') {
            if (depth > 0) --depth;
            ++i;
            continue;
        }
        if (c == '(') {
            ++parens;
            ++i;
            continue;
        }
        if (c == ')') {
            if (parens > 0) --parens;
            ++i;
            continue;
        }
        if (!identStart(c)) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < source.size() && identChar(source[end])) ++end;
        const std::string word = source.substr(i, end - i);
        i = end;
        if (depth != 0 || parens != 0) continue;
        if (word != "uniform" && word != "in" && word != "out" && word != "attribute" && word != "varying") continue;
        // The names of the declaration, up to its ';'.
        while (i < source.size()) {
            const char d = source[i];
            if (d == ';') {
                ++i;
                break;
            }
            if (d == '{') {  // (an interface block: its members are not names Iris supplies; the outer loop counts the brace)
                break;
            }
            if (d == '[') {
                while (i < source.size() && source[i] != ']') ++i;
                if (i < source.size()) ++i;
                continue;
            }
            if (d == '=') {  // (a default value: the names before it are already in)
                while (i < source.size() && source[i] != ';') ++i;
                if (i < source.size()) ++i;
                break;
            }
            if (identStart(d)) {
                std::size_t nameEnd = i;
                while (nameEnd < source.size() && identChar(source[nameEnd])) ++nameEnd;
                names.insert(source.substr(i, nameEnd - i));
                i = nameEnd;
                continue;
            }
            ++i;
        }
    }
    return names;
}

struct Declaration {
    const char* name;
    const char* text;
};

const Declaration kUniforms[] = {
    {"gbufferModelView", "uniform mat4 gbufferModelView;"},
    {"gbufferModelViewInverse", "uniform mat4 gbufferModelViewInverse;"},
    {"gbufferProjection", "uniform mat4 gbufferProjection;"},
    {"gbufferProjectionInverse", "uniform mat4 gbufferProjectionInverse;"},
    {"gbufferPreviousModelView", "uniform mat4 gbufferPreviousModelView;"},
    {"gbufferPreviousProjection", "uniform mat4 gbufferPreviousProjection;"},
    {"shadowModelView", "uniform mat4 shadowModelView;"},
    {"shadowModelViewInverse", "uniform mat4 shadowModelViewInverse;"},
    {"shadowProjection", "uniform mat4 shadowProjection;"},
    {"shadowProjectionInverse", "uniform mat4 shadowProjectionInverse;"},
    {"modelViewMatrix", "uniform mat4 modelViewMatrix;"},
    {"modelViewMatrixInverse", "uniform mat4 modelViewMatrixInverse;"},
    {"projectionMatrix", "uniform mat4 projectionMatrix;"},
    {"projectionMatrixInverse", "uniform mat4 projectionMatrixInverse;"},
    {"textureMatrix", "uniform mat4 textureMatrix;"},
    {"entityColor", "uniform vec4 entityColor;"},
    {"cameraPosition", "uniform vec3 cameraPosition;"},
    {"previousCameraPosition", "uniform vec3 previousCameraPosition;"},
    {"chunkOffset", "uniform vec3 chunkOffset;"},
    {"shadowLightPosition", "uniform vec3 shadowLightPosition;"},
    {"sunPosition", "uniform vec3 sunPosition;"},
    {"moonPosition", "uniform vec3 moonPosition;"},
    {"upPosition", "uniform vec3 upPosition;"},
    {"fogColor", "uniform vec3 fogColor;"},
    {"skyColor", "uniform vec3 skyColor;"},
    {"eyeBrightness", "uniform ivec2 eyeBrightness;"},
    {"eyeBrightnessSmooth", "uniform ivec2 eyeBrightnessSmooth;"},
    {"frameTimeCounter", "uniform float frameTimeCounter;"},
    {"frameTime", "uniform float frameTime;"},
    {"sunAngle", "uniform float sunAngle;"},
    {"shadowAngle", "uniform float shadowAngle;"},
    {"rainStrength", "uniform float rainStrength;"},
    {"wetness", "uniform float wetness;"},
    {"thunderStrength", "uniform float thunderStrength;"},
    {"aspectRatio", "uniform float aspectRatio;"},
    {"viewWidth", "uniform float viewWidth;"},
    {"viewHeight", "uniform float viewHeight;"},
    {"near", "uniform float near;"},
    {"far", "uniform float far;"},
    {"alphaTestRef", "uniform float alphaTestRef;"},
    {"blindness", "uniform float blindness;"},
    {"nightVision", "uniform float nightVision;"},
    {"screenBrightness", "uniform float screenBrightness;"},
    {"darknessFactor", "uniform float darknessFactor;"},
    {"darknessLightFactor", "uniform float darknessLightFactor;"},
    {"centerDepthSmooth", "uniform float centerDepthSmooth;"},
    {"frameCounter", "uniform int frameCounter;"},
    {"isEyeInWater", "uniform int isEyeInWater;"},
    {"heldItemId", "uniform int heldItemId;"},
    {"heldItemId2", "uniform int heldItemId2;"},
    {"heldBlockLightValue", "uniform int heldBlockLightValue;"},
    {"heldBlockLightValue2", "uniform int heldBlockLightValue2;"},
    {"worldTime", "uniform int worldTime;"},
    {"worldDay", "uniform int worldDay;"},
    {"moonPhase", "uniform int moonPhase;"},
    {"entityId", "uniform int entityId;"},
    {"blockEntityId", "uniform int blockEntityId;"},
    {"currentRenderedItemId", "uniform int currentRenderedItemId;"},
    {"colortex0", "uniform sampler2D colortex0;"},
    {"colortex1", "uniform sampler2D colortex1;"},
    {"colortex2", "uniform sampler2D colortex2;"},
    {"colortex3", "uniform sampler2D colortex3;"},
    {"colortex4", "uniform sampler2D colortex4;"},
    {"colortex5", "uniform sampler2D colortex5;"},
    {"colortex6", "uniform sampler2D colortex6;"},
    {"colortex7", "uniform sampler2D colortex7;"},
    {"colortex8", "uniform sampler2D colortex8;"},
    {"colortex9", "uniform sampler2D colortex9;"},
    {"colortex10", "uniform sampler2D colortex10;"},
    {"colortex11", "uniform sampler2D colortex11;"},
    {"colortex12", "uniform sampler2D colortex12;"},
    {"colortex13", "uniform sampler2D colortex13;"},
    {"colortex14", "uniform sampler2D colortex14;"},
    {"colortex15", "uniform sampler2D colortex15;"},
    {"depthtex0", "uniform sampler2D depthtex0;"},
    {"depthtex1", "uniform sampler2D depthtex1;"},
    {"depthtex2", "uniform sampler2D depthtex2;"},
    {"shadowtex0", "uniform sampler2D shadowtex0;"},
    {"shadowtex1", "uniform sampler2D shadowtex1;"},
    {"shadowcolor0", "uniform sampler2D shadowcolor0;"},
    {"shadowcolor1", "uniform sampler2D shadowcolor1;"},
    {"noisetex", "uniform sampler2D noisetex;"},
    // (Not `texture`: a uniform of that name would shadow GLSL's own texture() function, which the
    // packs call. Iris/vanilla packs reach the block atlas by these two names.)
    {"textureAtlas", "uniform sampler2D textureAtlas;"},
    {"gtexture", "uniform sampler2D gtexture;"},
    {"lightmap", "uniform sampler2D lightmap;"},
    {"normals", "uniform sampler2D normals;"},
    {"specular", "uniform sampler2D specular;"},
    {"gaux1", "uniform sampler2D gaux1;"},
    {"gaux2", "uniform sampler2D gaux2;"},
    {"gaux3", "uniform sampler2D gaux3;"},
    {"gaux4", "uniform sampler2D gaux4;"},
    {"gcolor", "uniform sampler2D gcolor;"},
    {"gdepth", "uniform sampler2D gdepth;"},
    {"gnormal", "uniform sampler2D gnormal;"},
};

const char* const kIntroduce = R"GLSL(#version 330 core

// ---- Falcon's Iris/OptiFine environment ----
// The shims for what GLSL 3.30 core took away from old shaders. The texture functions are the
// pack's own replaced by wrappers of another name, not by `texture` itself: a pack like BSL
// declares `uniform sampler2D texture;`, and that variable would hide the function of the name.
vec4 irisTexture2D(sampler2D s, vec2 c) { return texture(s, c); }
vec4 irisTexture2D(sampler2D s, vec2 c, float bias) { return textureLod(s, c, 0.0 + 0.0 * bias); }
vec4 irisTexture3D(sampler3D s, vec3 c) { return texture(s, c); }
vec4 irisTexture3D(sampler3D s, vec3 c, float bias) { return textureLod(s, c, 0.0 + 0.0 * bias); }
vec4 irisTextureCube(samplerCube s, vec3 c) { return texture(s, c); }
vec4 irisTextureCube(samplerCube s, vec3 c, float bias) { return textureLod(s, c, 0.0 + 0.0 * bias); }
vec4 irisTexture2DProj(sampler2D s, vec3 c) { return textureProj(s, c); }
vec4 irisTexture2DProj(sampler2D s, vec4 c) { return textureProj(s, c); }
vec4 irisTexture2DLod(sampler2D s, vec2 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture2DLodARB(sampler2D s, vec2 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture2DGradARB(sampler2D s, vec2 c, vec2 dx, vec2 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisTexture2DProjLodARB(sampler2D s, vec4 c, float lod) { return textureProjLod(s, c, lod); }
vec4 irisTexture2DProjGradARB(sampler2D s, vec4 c, vec2 dx, vec2 dy) { return textureProjGrad(s, c, dx, dy); }
vec4 irisTexture3DLodARB(sampler3D s, vec3 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTexture3DGradARB(sampler3D s, vec3 c, vec3 dx, vec3 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisTextureCubeLodARB(samplerCube s, vec3 c, float lod) { return textureLod(s, c, lod); }
vec4 irisTextureCubeGradARB(samplerCube s, vec3 c, vec3 dx, vec3 dy) { return textureGrad(s, c, dx, dy); }
vec4 irisShadow2D(sampler2DShadow s, vec3 c) { return vec4(texture(s, c)); }
vec4 irisShadow2D(sampler2D s, vec3 c) { return texture(s, c.xy); }
vec4 irisShadow2DProj(sampler2DShadow s, vec4 c) { return vec4(textureProj(s, c)); }
vec4 irisShadow2DProj(sampler2D s, vec4 c) { return textureProj(s, c); }
#define attribute in
#define texture2D irisTexture2D
#define texture3D irisTexture3D
#define textureCube irisTextureCube
#define texture2DLod irisTexture2DLod
#define texture2DProj irisTexture2DProj
#define texture2DLodARB irisTexture2DLodARB
#define texture2DGradARB irisTexture2DGradARB
#define texture2DProjLodARB irisTexture2DProjLodARB
#define texture2DProjGradARB irisTexture2DProjGradARB
#define texture3DLodARB irisTexture3DLodARB
#define texture3DGradARB irisTexture3DGradARB
#define textureCubeLodARB irisTextureCubeLodARB
#define textureCubeGradARB irisTextureCubeGradARB
#define shadow2D(s, c) irisShadow2D(s, c)
#define shadow2DProj(s, c) irisShadow2DProj(s, c)

// Pure functions GLSL 4.x added (Photon and Mellow call fma() in math helpers, and Mellow also
// declares its own fma overloads in one program, so calls are renamed to falconFma instead of
// defining the name fma).
float falconFma(float a, float b, float c) { return a * b + c; }
vec2 falconFma(vec2 a, vec2 b, vec2 c) { return a * b + c; }
vec3 falconFma(vec3 a, vec3 b, vec3 c) { return a * b + c; }
vec4 falconFma(vec4 a, vec4 b, vec4 c) { return a * b + c; }
vec4 irisTextureGatherComponent(vec4 v, int component) {
    if (component == 1) return vec4(v.y);
    if (component == 2) return vec4(v.z);
    if (component == 3) return vec4(v.w);
    return vec4(v.x);
}
vec4 irisTextureGather(sampler2D s, vec2 c) {
    vec2 size = vec2(textureSize(s, 0));
    ivec2 base = ivec2(floor(c * size - 0.5));
    return vec4(texelFetch(s, base, 0).x, texelFetch(s, base + ivec2(1, 0), 0).x,
                texelFetch(s, base + ivec2(0, 1), 0).x, texelFetch(s, base + ivec2(1, 1), 0).x);
}
vec4 irisTextureGather(sampler2D s, vec2 c, int component) {
    vec2 size = vec2(textureSize(s, 0));
    ivec2 base = ivec2(floor(c * size - 0.5));
    return vec4(irisTextureGatherComponent(texelFetch(s, base, 0), component).x,
                irisTextureGatherComponent(texelFetch(s, base + ivec2(1, 0), 0), component).x,
                irisTextureGatherComponent(texelFetch(s, base + ivec2(0, 1), 0), component).x,
                irisTextureGatherComponent(texelFetch(s, base + ivec2(1, 1), 0), component).x);
}
vec4 irisTextureGatherOffsets(sampler2D s, vec2 c, ivec2 offsets[4]) {
    vec2 size = vec2(textureSize(s, 0));
    return vec4(textureLod(s, c + vec2(offsets[0]) / size, 0.0).x,
                textureLod(s, c + vec2(offsets[1]) / size, 0.0).x,
                textureLod(s, c + vec2(offsets[2]) / size, 0.0).x,
                textureLod(s, c + vec2(offsets[3]) / size, 0.0).x);
}
#define textureGather irisTextureGather
#define textureGatherOffsets irisTextureGatherOffsets

// What renderStage is: the game's own list, which packs compare against by name.
#define MC_RENDER_STAGE_NONE 0
#define MC_RENDER_STAGE_SKY 1
#define MC_RENDER_STAGE_SUN 2
#define MC_RENDER_STAGE_MOON 3
#define MC_RENDER_STAGE_STARS 4
#define MC_RENDER_STAGE_VOID 5
#define MC_RENDER_STAGE_TERRAIN_SOLID 6
#define MC_RENDER_STAGE_TERRAIN_CUTOUT_MIPPED 7
#define MC_RENDER_STAGE_TERRAIN_CUTOUT 8
#define MC_RENDER_STAGE_ENTITIES 9
#define MC_RENDER_STAGE_BLOCK_ENTITIES 10
#define MC_RENDER_STAGE_DESTROY 11
#define MC_RENDER_STAGE_OUTLINE 12
#define MC_RENDER_STAGE_DEBUG 13
#define MC_RENDER_STAGE_HAND_SOLID 14
#define MC_RENDER_STAGE_TERRAIN_TRANSLUCENT 15
#define MC_RENDER_STAGE_TRIPWIRE 16
#define MC_RENDER_STAGE_PARTICLES 17
#define MC_RENDER_STAGE_CLOUDS 18
#define MC_RENDER_STAGE_RAIN_SNOW 19
#define MC_RENDER_STAGE_WORLD_BORDER 20
#define MC_RENDER_STAGE_HAND_TRANSLUCENT 21

// gl_Fog of the fixed pipeline: a struct a pack reads start/end/scale/density from.
struct IrisFogParameters {
    vec4 color;
    float start;
    float end;
    float scale;
    float density;
};
uniform IrisFogParameters irisFog;
#define gl_Fog irisFog

// The formats a pack names in its colortex and shadowcolor declarations.
#define R8 33321
#define RG8 33323
#define RGB8 32849
#define RGBA8 32856
#define R16 33322
#define RG16 33324
#define RGB16 32852
#define RGBA16 32859
#define R16F 33325
#define RG16F 33327
#define RGB16F 34843
#define RGBA16F 34842
#define R32F 33326
#define RG32F 33328
#define RGB32F 34837
#define RGBA32F 34836
#define R8_SNORM 36756
#define RG8_SNORM 36757
#define RGB8_SNORM 36758
#define RGBA8_SNORM 36759
#define R16_SNORM 36760
#define RG16_SNORM 36761
#define RGB16_SNORM 36762
#define RGBA16_SNORM 36763
#define RGB10_A2 32857
#define R11F_G11F_B10F 35898
#define RGB565 36194
#define RGBA32UI 36220
#define RGBA16UI 36214
#define RGBA8UI 36220
#define RGBA32I 36226
#define RGBA16I 36232
#define RGBA8I 36238

)GLSL";

// The world's own vertex stream, as the game's mesher makes it: positions in 1/1024 of a block
// inside the section, the texture layer, the per-face tint and shade, the two light levels and
// the face the quad lies square to (see MeshVertex). The fixed-function names a pack writes are
// built from those in the vertex shader, so a pack runs over the game's own chunks.
const char* const kVertexDeclarations = R"GLSL(
#define varying out
// The game's vertex stream, at the locations its own layout uses: the position inside the section
// (1/1024 of a block), the texture coordinates (likewise), the tint and shade, the light levels.
layout(location = 0) in vec4 vaPosition;
layout(location = 1) in vec2 vaUV0;
layout(location = 2) in vec4 vaColor;
layout(location = 3) in vec2 vaUV2;
layout(location = 5) in float falconFace;   // 1 + the face, as the light attribute's third byte
layout(location = 6) in float falconMat;    // (the mesh's material byte, kept for the layout)
layout(location = 7) in float falconBlockId;  // the block's mc_Entity id, from block.properties

// gl_TextureMatrix is an array of four in the fixed pipeline: the atlas is already in the
// coordinates the quads carry, so each of them is the identity.
const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));

// Layers are laid out in a 32-wide grid of the block atlas (see IrisPipeline::ensureAtlas).
// Full-block faces carry section-local UVs in 0..16 blocks (for GL_REPEAT on a 2D texture array);
// wrap each quad back into 0..1 of its tile in the 2D atlas.
uniform float falconAtlasRows;
vec2 falconAtlasUv() {
    vec2 tile = vec2(mod(vaPosition.w, 32.0), floor(vaPosition.w * (1.0 / 32.0)));
    float rows = max(falconAtlasRows, 32.0);
    vec2 uv = fract(vaUV0 * (1.0 / 1024.0));
    int corner = gl_VertexID & 3;
    if (uv.x == 0.0 && corner >= 2) uv.x = 1.0;
    if (uv.y == 0.0 && (corner == 1 || corner == 2)) uv.y = 1.0;
    return vec2((uv.x + tile.x) * (1.0 / 32.0),
                (uv.y + tile.y) / rows);
}
vec2 falconMidUv() {
    vec2 tile = vec2(mod(vaPosition.w, 32.0), floor(vaPosition.w * (1.0 / 32.0)));
    float rows = max(falconAtlasRows, 32.0);
    return vec2((tile.x + 0.5) * (1.0 / 32.0), (tile.y + 0.5) / rows);
}
vec3 falconFaceNormal() {
    int f = int(falconFace * 255.0 + 0.5) - 1;
    if (f < 0) return vec3(0.0, 1.0, 0.0);
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? vec3(s, 0.0, 0.0) : (f < 4 ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s));
}
vec4 falconFaceTangent() {
    int f = int(falconFace * 255.0 + 0.5) - 1;
    return (f >= 0 && f < 2) ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
}
// The id the pack gives this block in its block.properties: what its shaders test to wave leaves,
// to know water and glass and to pick a material of their own (0: the pack names no id for it).
float falconEntityId() { return falconBlockId; }

#define gl_Vertex vec4(vaPosition.xyz * (1.0 / 1024.0) + chunkOffset, 1.0)
#define gl_Color vaColor
#define gl_Normal falconFaceNormal()
#define gl_MultiTexCoord0 vec4(falconAtlasUv(), 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(vaUV2.y * 0.9375 + 0.03125, vaUV2.x * 0.9375 + 0.03125, 0.0, 1.0)
#define mc_Entity vec4(falconEntityId(), 0.0, 0.0, 0.0)
#define mc_midTexCoord vec4(falconMidUv(), 0.0, 1.0)
#define at_tangent falconFaceTangent()
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)

)GLSL";

// The standard Iris vertex stream for the geometry that is not the game's chunks: the clouds, the
// weather and the other gbuffers a pack can draw over the world. Positions are camera-relative, as
// the game's sprites are, and the colours, normals and light map are the pack's own.
const char* const kSpriteVertexDeclarations = R"GLSL(
#define varying out
layout(location = 0) in vec3 at_pos;
layout(location = 1) in vec2 at_uv;
layout(location = 2) in vec4 at_color;
layout(location = 3) in vec3 at_normal;
layout(location = 4) in vec2 at_light;

const mat4 irisTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));

#define vaPosition at_pos
#define vaNormal at_normal
#define vaColor at_color
#define vaUV0 at_uv
#define vaUV2 at_light
#define gl_Vertex vec4(at_pos, 1.0)
#define gl_Color at_color
#define gl_Normal at_normal
#define gl_MultiTexCoord0 vec4(at_uv, 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(at_light * 0.9375 + 0.03125, 0.0, 1.0)
#define mc_Entity vec4(0.0)
#define mc_midTexCoord vec4(at_uv, 0.0, 1.0)
#define at_tangent vec4(1.0, 0.0, 0.0, 1.0)
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix projectionMatrix
#define gl_ProjectionMatrixInverse projectionMatrixInverse
#define gl_ModelViewProjectionMatrix (projectionMatrix * modelViewMatrix)
#define gl_TextureMatrix irisTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (projectionMatrix * modelViewMatrix * gl_Vertex)

)GLSL";

// The vertex stage of an old OptiFine full-screen program (composite/deferred/final .vsh): the
// fixed-function names it writes are fed the same full-screen triangle the generated vertex shader
// draws. gl_Vertex.xy and gl_MultiTexCoord0.xy are the quad coordinate in 0..1 over the visible
// screen (and 0..2 over the oversized triangle, so the clipped edges interpolate cleanly), and
// gl_ModelViewProjectionMatrix / ftransform() map 0..1 to the NDC square.
const char* const kFullscreenVertexDeclarations = R"GLSL(
#define varying out
const mat4 irisFullscreenTextureMatrices[4] = mat4[4](mat4(1.0), mat4(1.0), mat4(1.0), mat4(1.0));
const mat4 irisFullscreenMvp = mat4(2.0, 0.0, 0.0, 0.0,
                                    0.0, 2.0, 0.0, 0.0,
                                    0.0, 0.0, 1.0, 0.0,
                                    -1.0, -1.0, 0.0, 1.0);
vec2 irisFullscreenCoord() {
    return vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
}
#define gl_Vertex vec4(irisFullscreenCoord(), 0.0, 1.0)
#define gl_Color vec4(1.0)
#define gl_Normal vec3(0.0, 0.0, 1.0)
#define gl_MultiTexCoord0 vec4(irisFullscreenCoord(), 0.0, 1.0)
#define gl_MultiTexCoord1 vec4(0.0, 0.0, 0.0, 1.0)
#define mc_Entity vec4(0.0)
#define mc_midTexCoord vec4(irisFullscreenCoord(), 0.0, 1.0)
#define at_tangent vec4(1.0, 0.0, 0.0, 1.0)
#define gl_ModelViewMatrix modelViewMatrix
#define gl_ModelViewMatrixInverse modelViewMatrixInverse
#define gl_ProjectionMatrix irisFullscreenMvp
#define gl_ProjectionMatrixInverse irisFullscreenMvp
#define gl_ModelViewProjectionMatrix irisFullscreenMvp
#define gl_TextureMatrix irisFullscreenTextureMatrices
#define gl_NormalMatrix mat3(gbufferModelView)
#define ftransform() (irisFullscreenMvp * gl_Vertex)

)GLSL";

const char* const kFragmentDeclarations = R"GLSL(
#define gl_FragData irisFragData
#define gl_FragColor irisFragData[0]
layout(location = 0) out vec4 irisFragData[8];
#define varying in

)GLSL";

// GLSL 1.40 cannot use layout(location) and has no output arrays: the compatibility path rewrites
// gl_FragData[n]/gl_FragColor to these separate outputs and binds each one before linking.
const char* const kFragmentDeclarationsCompat = R"GLSL(
#define gl_FragColor irisFragData0
#define varying in
out vec4 irisFragData0;
out vec4 irisFragData1;
out vec4 irisFragData2;
out vec4 irisFragData3;
out vec4 irisFragData4;
out vec4 irisFragData5;
out vec4 irisFragData6;
out vec4 irisFragData7;

)GLSL";

// "colortex3", "gcolor", "gaux1": the colortex index a blend line names, or -1 when it names none.
int bufferIndexOf(const std::string& name) {
    if (name.rfind("colortex", 0) == 0) {
        const int index = std::atoi(name.c_str() + 8);
        return index >= 0 && index < 16 ? index : -1;
    }
    if (name == "gcolor") return 0;
    if (name == "gaux1") return 4;
    if (name == "gaux2") return 5;
    if (name == "gaux3") return 6;
    if (name == "gaux4") return 7;
    return -1;
}

std::string trimText(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

bool readOnOff(const std::string& value, bool& out) {
    if (value == "on" || value == "true" || value == "1") {
        out = true;
        return true;
    }
    if (value == "off" || value == "false" || value == "0") {
        out = false;
        return true;
    }
    return false;
}

// A pack's `//sRGB` line: the buffer that program writes is sRGB. Read from the file as the pack
// wrote it — the preprocessor blanks every comment it does not keep (DRAWBUFFERS, RENDERTARGETS), so
// this cannot be asked of the source that comes out of it.
bool wantsSrgb(const std::string& source) {
    std::size_t pos = 0;
    while ((pos = source.find("//", pos)) != std::string::npos) {
        std::size_t end = source.find('\n', pos);
        if (end == std::string::npos) end = source.size();
        const std::string comment = trimText(source.substr(pos + 2, end - pos - 2));
        // (case-insensitive, as Iris reads it: `//sRGB` and `//srgb`)
        if (comment.size() == 4 && (comment[0] == 's' || comment[0] == 'S') && (comment[1] == 'r' || comment[1] == 'R') &&
            (comment[2] == 'g' || comment[2] == 'G') && (comment[3] == 'b' || comment[3] == 'B')) {
            return true;
        }
        pos = end;
    }
    return false;
}

}  // namespace

IrisProperties readIrisProperties(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    IrisProperties props;
    const std::optional<std::string> properties = packs.readShaderFile(pack, "shaders/shaders.properties");
    if (!properties) return props;
    std::size_t start = 0;
    while (start < properties->size()) {
        std::size_t end = properties->find('\n', start);
        if (end == std::string::npos) end = properties->size();
        std::string line = properties->substr(start, end - start);
        start = end + 1;
        if (const std::size_t hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        line = trimText(line);
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        std::string key = trimText(line.substr(0, equals));
        const std::string value = trimText(line.substr(equals + 1));

        // (a "world0/" prefix is this overworld; world-1 and world1 are the other dimensions)
        if (key.rfind("world", 0) == 0) {
            const std::size_t slash = key.find('/');
            if (slash == std::string::npos || key.substr(0, slash) != "world0") continue;
            key = key.substr(slash + 1);
        }

        if (key.rfind("program.", 0) == 0 && key.size() > 16 && key.compare(key.size() - 8, 8, ".enabled") == 0) {
            bool on = true;
            if (readOnOff(value, on)) props.enabled[key.substr(8, key.size() - 16)] = on;
            continue;
        }
        if (key.rfind("blend.", 0) == 0) {
            std::string name = key.substr(6);
            int buffer = -1;
            if (const std::size_t dot = name.find_last_of('.'); dot != std::string::npos) {
                const std::string last = name.substr(dot + 1);
                if (last == "all") {
                    name.erase(dot);
                } else if (const int index = bufferIndexOf(last); index >= 0) {
                    buffer = index;
                    name.erase(dot);
                }
            }
            bool on = false;
            if (!name.empty() && readOnOff(value, on)) props.blend[name][buffer] = on;
            continue;
        }
        if (key.rfind("alphaTest.", 0) == 0) {
            const std::string name = key.substr(10);
            if (name.empty()) continue;
            IrisProperties::AlphaTest test;
            if (value == "off") {
                test.off = true;
            } else {
                char* stop = nullptr;
                const float number = std::strtof(value.c_str(), &stop);
                if (stop == value.c_str()) continue;
                test.value = std::clamp(number, 0.0f, 1.0f);
            }
            props.alphaTest[name] = test;
            continue;
        }
        // const.<int|float|bool>.<name>=<value>: a number the pack's own shaders read as a uniform
        // (OptiFine and Iris both give it to them that way, so no source is rewritten).
        if (key.rfind("const.", 0) == 0) {
            const std::size_t dot = key.find('.', 6);
            if (dot == std::string::npos) continue;
            const std::string type = key.substr(6, dot - 6);
            const std::string name = key.substr(dot + 1);
            if (name.empty()) continue;
            IrisProperties::Constant constant;
            if (type == "bool") {
                bool on = false;
                if (!readOnOff(value, on)) continue;
                constant.integer = true;
                constant.value = on ? 1.0 : 0.0;
            } else if (type == "int") {
                char* stop = nullptr;
                const long number = std::strtol(value.c_str(), &stop, 10);
                if (stop == value.c_str()) continue;
                constant.integer = true;
                constant.value = static_cast<double>(number);
            } else if (type == "float") {
                char* stop = nullptr;
                const float number = std::strtof(value.c_str(), &stop);
                if (stop == value.c_str()) continue;
                constant.value = static_cast<double>(number);
            } else {
                continue;
            }
            props.constants[name] = constant;
            continue;
        }
        // size.buffer.<name>=<scale> | <width>x<height> | <width> <height>
        if (key.rfind("size.buffer.", 0) == 0) {
            const std::string name = key.substr(12);
            if (name.empty()) continue;
            IrisBufferSize size;
            int width = 0;
            int height = 0;
            char separator = 0;
            char* stop = nullptr;
            if (std::sscanf(value.c_str(), "%d%c%d", &width, &separator, &height) == 3 && width > 0 && height > 0 &&
                (separator == 'x' || separator == 'X' || std::isspace(static_cast<unsigned char>(separator)) != 0)) {
                size.absolute = true;
                size.width = width;
                size.height = height;
            } else {
                const float scale = std::strtof(value.c_str(), &stop);
                if (stop == value.c_str() || !(scale > 0.0f)) continue;
                size.scale = std::clamp(scale, 0.05f, 8.0f);
            }
            props.sizes[name] = size;
            continue;
        }
        // A geometry switch (sun=false, clouds=off, ...): a bare key. A condition ("clouds=sunAngle > 0")
        // is not a flag and leaves the geometry on, as a value this renderer cannot work out must.
        if (key.find('.') == std::string::npos) {
            bool on = false;
            if (readOnOff(value, on)) props.switches[key] = on;
        }
    }
    return props;
}

std::vector<IrisProgram> readIrisPrograms(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    // shaders/world0/ overrides shaders/ for the overworld, as it does in Iris and OptiFine: packs
    // like MakeUp and Mellow keep their overworld programs there and the generic ones at the root.
    const auto readFile = [&packs, &pack](const std::string& path) -> std::optional<std::string> {
        if (auto world = packs.readShaderFile(pack, "shaders/world0/" + path)) return world;
        return packs.readShaderFile(pack, "shaders/" + path);
    };

    // shaders.properties can switch a program off ("program.world0/composite7.enabled=false"),
    // turn blending on or off per output ("blend.gbuffers_water.colortex3=off") and set the alpha
    // test each program draws cutouts with ("alphaTest.gbuffers_terrain=0.5"). Only flags are
    // followed: a condition (BSL's "shadow.enabled=SHADOW") leaves the program on, which is what a
    // pack expects when it asks for a switch this renderer does not implement.
    const IrisProperties properties = readIrisProperties(packs, pack);

    std::vector<IrisProgram> programs;
    for (const ProgramSpec& spec : allPrograms()) {
        IrisProgram program;
        program.name = spec.name;
        program.shadow = spec.shadow;
        program.fullscreen = spec.fullscreen;
        program.compute = spec.compute;
        // The chunks and the shadow map are drawn from the game's packed chunk stream; every other
        // gbuffer (entities, the hand, the weather, the sky, the clouds, ...) from Iris's standard
        // at_pos/at_uv/... stream.
        program.sprite = !spec.shadow && spec.name != "gbuffers_water" && spec.name.rfind("gbuffers_terrain", 0) != 0;
        if (const auto it = properties.enabled.find(spec.name); it != properties.enabled.end()) program.enabled = it->second;
        if (const auto it = properties.blend.find(spec.name); it != properties.blend.end()) program.blend = it->second;
        if (const auto it = properties.alphaTest.find(spec.name); it != properties.alphaTest.end()) {
            program.alphaTest = it->second.value;
            program.alphaTestOff = it->second.off;
        }
        // The current layout: one file for the program, each stage inside its own #ifdef (of
        // VERTEX_SHADER or VSH, and FRAGMENT_SHADER or FSH).
        const std::string programFile = "program/" + spec.name + ".glsl";
        if (const auto text = readFile(programFile)) {
            // (the pack's own //sRGB, from the file as it wrote it: the preprocessor turns comments
            // into spaces, so it is not in what comes out of the two runs below)
            program.srgb = wantsSrgb(*text);
            {
                GlslPreprocessor preprocessor(readFile, environment(spec, true));
                auto result = preprocessor.run(programFile);
                program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
                if (hasMain(result.source)) {
                    program.vertexFile = "shaders/" + programFile;
                    program.vertexSource = std::move(result.source);
                }
            }
            GlslPreprocessor preprocessor(readFile, environment(spec, false));
            auto result = preprocessor.run(programFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.drawBuffers = drawBuffersOf(result.source);
                program.fragmentFile = "shaders/" + programFile;
                program.fragmentSource = std::move(result.source);
            }
            if (!program.vertexSource.empty() || !program.fragmentSource.empty()) {
                for (int i = 0; i < 16; ++i) {
                    if (mipmapOf(program.vertexSource, i) || mipmapOf(program.fragmentSource, i)) program.mipmaps.push_back(i);
                }
                programs.push_back(std::move(program));
            }
            continue;
        }

        // The older layout: shaders/<name>.vsh and shaders/<name>.fsh.
        const std::string vertexFile = spec.name + ".vsh";
        if (readFile(vertexFile)) {
            GlslPreprocessor preprocessor(readFile, environment(spec, true));
            auto result = preprocessor.run(vertexFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.vertexFile = "shaders/" + vertexFile;
                program.vertexSource = std::move(result.source);
            }
        }
        const std::string fragmentFile = spec.name + ".fsh";
        if (const auto text = readFile(fragmentFile)) {
            program.srgb = wantsSrgb(*text);  // (from the file, not from the preprocessed source)
            GlslPreprocessor preprocessor(readFile, environment(spec, false));
            auto result = preprocessor.run(fragmentFile);
            program.errors.insert(program.errors.end(), result.errors.begin(), result.errors.end());
            if (hasMain(result.source)) {
                program.drawBuffers = drawBuffersOf(result.source);
                program.fragmentFile = "shaders/" + fragmentFile;
                program.fragmentSource = std::move(result.source);
            }
        }
        if (!program.vertexSource.empty() || !program.fragmentSource.empty()) {
            for (int i = 0; i < 16; ++i) {
                if (mipmapOf(program.vertexSource, i) || mipmapOf(program.fragmentSource, i)) program.mipmaps.push_back(i);
            }
            programs.push_back(std::move(program));
        }
    }
    return programs;
}

// Takes out the pack's own declaration of one of the attributes the environment builds, so that
// its name can be a macro over the game's vertex stream instead (a second declaration is a compile
// error: `attribute vec4 vec4(0.0);`).
std::string stripAttributeDeclaration(std::string source, const std::string& name) {
    std::size_t start = 0;
    while (start < source.size()) {
        std::size_t end = source.find('\n', start);
        if (end == std::string::npos) end = source.size();
        const std::string line = source.substr(start, end - start);
        const bool declares = line.find(name) != std::string::npos && line.find(';') != std::string::npos &&
                              (line.find("attribute") != std::string::npos || line.find("in ") != std::string::npos) &&
                              line.find('(') == std::string::npos;
        if (declares) {
            source.erase(start, std::min(end + 1, source.size()) - start);
            continue;
        }
        start = end + 1;
    }
    return source;
}

namespace {

bool isCompatIdentStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; }
bool isCompatIdentChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

// Drops #extension directives from a pack body: they are emitted after the declarations this
// environment prepends (GLSL requires them before any tokens), and GLSL 1.40 has the texture
// lookup functions the old ARB_shader_texture_lod extension provided.
std::string stripExtensionDirectives(const std::string& source) {
    std::string out;
    out.reserve(source.size());
    std::size_t start = 0;
    while (start <= source.size()) {
        const std::size_t end = source.find('\n', start);
        const std::size_t lineEnd = end == std::string::npos ? source.size() : end;
        const std::string line = source.substr(start, lineEnd - start);
        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line.compare(first, 10, "#extension") != 0) {
            out += line;
            if (end != std::string::npos) out.push_back('\n');
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

// Rewrites gl_FragData[n] and gl_FragColor to the separate GLSL 1.40 outputs. Returns the highest
// output index written (-1 when the program uses none).
int rewriteLegacyFragmentOutputs(std::string& source) {
    std::string out;
    out.reserve(source.size() + 32);
    int highest = -1;
    std::size_t i = 0;
    while (i < source.size()) {
        const char c = source[i];
        if (!isCompatIdentStart(c)) {
            out.push_back(c);
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < source.size() && isCompatIdentChar(source[end])) ++end;
        const std::string word = source.substr(i, end - i);
        if (word == "gl_FragColor") {
            out += "irisFragData0";
            highest = std::max(highest, 0);
            i = end;
            continue;
        }
        if (word == "gl_FragData" || word == "irisFragData") {
            std::size_t p = end;
            while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p])) != 0) ++p;
            if (p < source.size() && source[p] == '[') {
                ++p;
                while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p])) != 0) ++p;
                int index = -1;
                while (p < source.size() && std::isdigit(static_cast<unsigned char>(source[p])) != 0) {
                    index = (index < 0 ? 0 : index) * 10 + (source[p] - '0');
                    ++p;
                }
                while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p])) != 0) ++p;
                if (index >= 0 && p < source.size() && source[p] == ']') {
                    ++p;
                    if (index > 7) index = 7;
                    out += "irisFragData" + std::to_string(index);
                    highest = std::max(highest, index);
                    i = p;
                    continue;
                }
            }
        }
        out += word;
        i = end;
    }
    source = std::move(out);
    return highest;
}

// GLSL 1.40 requires a switch's case labels to have the switch expression's own integer type,
// whereas GLSL 4.x allows uint case labels under an int expression and vice versa. Mellow writes
// `switch(uint(id)) { case 10021: ... }`: make it an int switch so the int case labels match.
void rewriteSwitchTypes(std::string& source) {
    std::string out;
    out.reserve(source.size());
    std::size_t i = 0;
    while (i < source.size()) {
        if (!isCompatIdentStart(source[i])) {
            out.push_back(source[i]);
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < source.size() && isCompatIdentChar(source[end])) ++end;
        const std::string word = source.substr(i, end - i);
        out += word;
        i = end;
        if (word != "switch") continue;
        std::size_t p = i;
        while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p])) != 0) out.push_back(source[p++]);
        i = p;
        if (p >= source.size() || source[p] != '(') continue;
        out.push_back('(');
        i = p + 1;
        while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i])) != 0) out.push_back(source[i++]);
        if (i + 4 <= source.size() && source.compare(i, 4, "uint") == 0 &&
            (i + 4 == source.size() || !isCompatIdentChar(source[i + 4]))) {
            std::size_t q = i + 4;
            while (q < source.size() && std::isspace(static_cast<unsigned char>(source[q])) != 0) ++q;
            if (q < source.size() && source[q] == '(') {
                out += "int";
                i += 4;
            }
        }
    }
    source = std::move(out);
}

// Renames calls to fma() (added in GLSL 4.x) to falconFma() from the environment; a function
// definition in the pack (Mellow's composite10 has its own float/vec2/vec4 fma overloads) is left
// alone, so it does not clash with the shim's signatures.
void rewriteFmaCalls(std::string& source) {
    std::string out;
    out.reserve(source.size());
    std::size_t i = 0;
    while (i < source.size()) {
        if (!isCompatIdentStart(source[i])) {
            out.push_back(source[i]);
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < source.size() && isCompatIdentChar(source[end])) ++end;
        const std::string word = source.substr(i, end - i);
        if (word == "fma") {
            std::size_t open = end;
            while (open < source.size() && std::isspace(static_cast<unsigned char>(source[open])) != 0) ++open;
            if (open < source.size() && source[open] == '(') {
                int depth = 0;
                bool definition = false;
                for (std::size_t q = open; q < source.size(); ++q) {
                    if (source[q] == '(') {
                        ++depth;
                    } else if (source[q] == ')') {
                        --depth;
                        if (depth == 0) {
                            std::size_t after = q + 1;
                            while (after < source.size() && std::isspace(static_cast<unsigned char>(source[after])) != 0) ++after;
                            definition = after < source.size() && source[after] == '{';
                            break;
                        }
                    }
                }
                if (!definition) {
                    out += "falconFma";
                    i = end;
                    continue;
                }
            }
        }
        out += word;
        i = end;
    }
    source = std::move(out);
}

// Removes `layout(location = N)` qualifiers from declarations (including ones written over several
// lines) and records the binding, for a driver whose GLSL has no layout qualifiers. Other
// layout(...) qualifiers are left as they are (a pack feature that needs them fails to compile and
// is skipped as a pass).
void stripLayoutLocations(std::string& source, bool vertex, IrisShaderBindings& bindings) {
    std::string out;
    out.reserve(source.size());
    std::size_t i = 0;
    while (i < source.size()) {
        if (source[i] == '/' && i + 1 < source.size() && (source[i + 1] == '/' || source[i + 1] == '*')) {
            if (source[i + 1] == '/') {
                const std::size_t end = source.find('\n', i);
                const std::size_t stop = end == std::string::npos ? source.size() : end;
                out.append(source, i, stop - i);
                i = stop;
            } else {
                const std::size_t end = source.find("*/", i + 2);
                const std::size_t stop = end == std::string::npos ? source.size() : end + 2;
                out.append(source, i, stop - i);
                i = stop;
            }
            continue;
        }
        if (!isCompatIdentStart(source[i])) {
            out.push_back(source[i]);
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < source.size() && isCompatIdentChar(source[end])) ++end;
        const std::string word = source.substr(i, end - i);
        if (word != "layout") {
            out += word;
            i = end;
            continue;
        }
        std::size_t p = end;
        while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p])) != 0) ++p;
        if (p >= source.size() || source[p] != '(') {
            out += word;
            i = end;
            continue;
        }
        int nesting = 0;
        std::size_t close = std::string::npos;
        for (std::size_t q = p; q < source.size(); ++q) {
            if (source[q] == '(') {
                ++nesting;
            } else if (source[q] == ')') {
                --nesting;
                if (nesting == 0) {
                    close = q;
                    break;
                }
            }
        }
        if (close == std::string::npos) {
            out += word;
            i = end;
            continue;
        }
        const std::string inside = source.substr(p + 1, close - p - 1);
        unsigned location = 0;
        bool haveLocation = false;
        std::size_t pos = 0;
        while ((pos = inside.find("location", pos)) != std::string::npos) {
            const bool leftOk = pos == 0 || !isCompatIdentChar(inside[pos - 1]);
            const bool rightOk = pos + 8 >= inside.size() || !isCompatIdentChar(inside[pos + 8]);
            if (!leftOk || !rightOk) {
                pos += 8;
                continue;
            }
            const std::size_t eq = inside.find('=', pos + 8);
            if (eq == std::string::npos) break;
            unsigned value = 0;
            bool digits = false;
            std::size_t q = eq + 1;
            while (q < inside.size() && std::isspace(static_cast<unsigned char>(inside[q])) != 0) ++q;
            while (q < inside.size() && std::isdigit(static_cast<unsigned char>(inside[q])) != 0) {
                value = value * 10 + static_cast<unsigned>(inside[q] - '0');
                digits = true;
                ++q;
            }
            if (digits) {
                location = value;
                haveLocation = true;
            }
            break;
        }
        if (!haveLocation) {
            out += word;
            i = end;
            continue;
        }
        // Tokenize the declaration that follows the qualifier, up to its ';', to find its in/out
        // keyword and declared variable names (it may be on the next line).
        std::size_t semi = close + 1;
        while (semi < source.size() && source[semi] != ';') ++semi;
        const std::size_t declEnd = semi < source.size() ? semi : source.size();
        struct Token {
            bool ident = false;
            std::string text;
        };
        std::vector<Token> tokens;
        for (std::size_t q = close + 1; q < declEnd;) {
            const char c = source[q];
            if (c == '/' && q + 1 < declEnd && (source[q + 1] == '/' || source[q + 1] == '*')) {
                if (source[q + 1] == '/') {
                    while (q < declEnd && source[q] != '\n') ++q;
                } else {
                    const std::size_t e = source.find("*/", q + 2);
                    q = e == std::string::npos || e + 2 > declEnd ? declEnd : e + 2;
                }
                continue;
            }
            if (isCompatIdentStart(c)) {
                std::size_t e = q + 1;
                while (e < declEnd && isCompatIdentChar(source[e])) ++e;
                tokens.push_back(Token{true, source.substr(q, e - q)});
                q = e;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(c)) == 0) {
                tokens.push_back(Token{false, std::string(1, c)});
            }
            ++q;
        }
        std::size_t keyword = tokens.size();
        for (std::size_t k = 0; k < tokens.size(); ++k) {
            if (tokens[k].ident && (tokens[k].text == "in" || tokens[k].text == "out")) {
                keyword = k;
                break;
            }
        }
        if (keyword < tokens.size()) {
            const bool isIn = tokens[keyword].text == "in";
            const bool isOut = tokens[keyword].text == "out";
            std::size_t k = keyword + 1;
            while (k < tokens.size() && tokens[k].ident &&
                   (tokens[k].text == "highp" || tokens[k].text == "mediump" || tokens[k].text == "lowp")) {
                ++k;
            }
            if (k < tokens.size() && tokens[k].ident) {
                ++k;  // the type
                int brackets = 0;
                while (k < tokens.size()) {
                    if (!tokens[k].ident && tokens[k].text == "[") {
                        ++brackets;
                    } else if (!tokens[k].ident && tokens[k].text == "]") {
                        if (brackets > 0) --brackets;
                    } else if (brackets == 0 && tokens[k].ident) {
                        const std::string& name = tokens[k].text;
                        if (vertex && isIn) bindings.attributes.emplace_back(location, name);
                        else if (!vertex && isOut) bindings.fragmentOutputs.emplace_back(location, name);
                    }
                    ++k;
                }
            }
        }
        i = close + 1;
    }
    source = std::move(out);
}

}  // namespace

std::string irisProgramSource(const IrisProgram& program, bool vertex, bool sprite, bool compatibility, IrisShaderBindings* bindings,
                              bool fullscreenVertex) {
    std::string body = vertex ? program.vertexSource : program.fragmentSource;
    if (vertex) {
        for (const char* name : {"mc_Entity", "mc_midTexCoord", "at_tangent", "vaPosition", "vaUV0", "vaColor", "vaUV2", "falconBlockId",
                                 "at_pos", "at_uv", "at_color", "at_normal", "at_light", "at_midBlock"}) {
            body = stripAttributeDeclaration(body, name);
        }
    }
    rewriteSwitchTypes(body);
    rewriteFmaCalls(body);
    int legacyOutput = -1;
    if (compatibility) {
        body = stripExtensionDirectives(body);
        if (!vertex) legacyOutput = rewriteLegacyFragmentOutputs(body);
    }
    const std::set<std::string> declared = declaredNames(body);
    // A uniform one stage declares is left to both: two stages of one program must agree on a name's
    // type, so a declaration Falcon supplies to the other stage would fight the pack's (BSL declares
    // `sampler2DShadow shadowtex0`, and a `sampler2D` of the name will not link with it).
    const std::set<std::string> otherStage = declaredNames(vertex ? stripExtensionDirectives(program.fragmentSource)
                                                                 : stripExtensionDirectives(program.vertexSource));

    std::string source;
    if (compatibility) {
        source = kIntroduce;
        const std::size_t version = source.find("#version 330 core");
        if (version != std::string::npos) source.replace(version, 17, "#version 140");
    } else {
        source = kIntroduce;
    }
    for (const Declaration& declaration : kUniforms) {
        if (declared.contains(declaration.name) || otherStage.contains(declaration.name)) continue;
        source += std::string(declaration.text) + "\n";
    }
    if (vertex) {
        source += fullscreenVertex ? kFullscreenVertexDeclarations : (sprite ? kSpriteVertexDeclarations : kVertexDeclarations);
    } else {
        source += compatibility ? kFragmentDeclarationsCompat : kFragmentDeclarations;
    }
    source += body;

    if (compatibility) {
        IrisShaderBindings collected;
        stripLayoutLocations(source, vertex, collected);
        if (!vertex && legacyOutput >= 0) {
            for (int i = 0; i <= legacyOutput; ++i) {
                const std::string name = "irisFragData" + std::to_string(i);
                bool exists = false;
                for (const auto& entry : collected.fragmentOutputs) {
                    if (entry.second == name) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) collected.fragmentOutputs.emplace_back(static_cast<unsigned>(i), name);
            }
        }
        if (bindings != nullptr) *bindings = std::move(collected);
    }
    return source;
}

std::string irisFullscreenVertexSource(const std::string& fragmentSource, bool compatibility) {
    // Collect the interpolation qualifier of every `in`/`varying` the fragment shader declares: a
    // declaration can list several names ("flat in vec3 upVec, sunVec, eastVec;"), and a GLSL 1.40
    // linker requires the vertex output to carry the same qualifier as the fragment input.
    std::map<std::string, std::string> qualifiers;
    {
        std::size_t start = 0;
        while (start <= fragmentSource.size()) {
            const std::size_t end = fragmentSource.find('\n', start);
            const std::size_t lineEnd = end == std::string::npos ? fragmentSource.size() : end;
            std::string line = fragmentSource.substr(start, lineEnd - start);
            if (end == std::string::npos) start = fragmentSource.size() + 1;
            else start = end + 1;
            const std::size_t first = line.find_first_not_of(" \t\r");
            if (first == std::string::npos || line[first] == '#' || line.compare(first, 2, "//") == 0) continue;
            const std::size_t comment = line.find("//");
            if (comment != std::string::npos) line.resize(comment);
            std::vector<std::string> words;
            for (std::size_t p = 0; p < line.size();) {
                if (!isCompatIdentStart(line[p])) {
                    ++p;
                    continue;
                }
                std::size_t q = p + 1;
                while (q < line.size() && isCompatIdentChar(line[q])) ++q;
                words.push_back(line.substr(p, q - p));
                p = q;
            }
            int keyword = -1;
            for (std::size_t i = 0; i < words.size(); ++i) {
                if (words[i] == "in" || words[i] == "varying") {
                    keyword = static_cast<int>(i);
                    break;
                }
            }
            if (keyword < 0) continue;
            std::string qualifier;
            for (int i = 0; i < keyword; ++i) {
                if (words[static_cast<std::size_t>(i)] == "flat") qualifier = "flat ";
                else if (words[static_cast<std::size_t>(i)] == "noperspective") qualifier = "noperspective ";
                else if (words[static_cast<std::size_t>(i)] == "smooth") qualifier = "";
            }
            // Skip an optional precision qualifier, then the type; the names are the remaining words.
            std::size_t index = static_cast<std::size_t>(keyword) + 1;
            if (index < words.size() && (words[index] == "highp" || words[index] == "mediump" || words[index] == "lowp")) ++index;
            if (index >= words.size()) continue;
            ++index;  // type
            for (; index < words.size(); ++index) {
                if (!qualifiers.contains(words[index])) qualifiers[words[index]] = qualifier;
            }
        }
    }
    const auto qualifierOf = [&qualifiers](const std::string& declaration) {
        const std::size_t space = declaration.rfind(' ');
        const std::string name = space == std::string::npos ? declaration : declaration.substr(space + 1);
        const auto it = qualifiers.find(name);
        return it == qualifiers.end() ? std::string() : it->second;
    };
    std::string source = compatibility ? "#version 140\n" : "#version 330 core\n";
    const std::string tail =
        "uniform mat4 gbufferModelView;\n"
        "uniform vec3 sunPosition;\n";
    source += tail;
    const auto output = [&](const char* declaration) {
        source += qualifierOf(declaration) + "out " + declaration + ";\n";
    };
    output("vec2 texCoord");
    output("vec2 texcoord");
    output("vec3 upVec");
    output("vec3 sunVec");
    output("vec3 eastVec");
    output("float vlFactor");
    source += R"GLSL(void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    texCoord = p;
    texcoord = p;
    upVec = normalize(mat3(gbufferModelView) * vec3(0.0, 1.0, 0.0));
    sunVec = sunPosition;
    eastVec = normalize(mat3(gbufferModelView) * vec3(1.0, 0.0, 0.0));
    vlFactor = 1.0;
}
)GLSL";
    return source;
}

std::vector<IrisTexture> readIrisTextures(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    std::vector<IrisTexture> out;
    const auto props = packs.readShaderFile(pack, "shaders.properties");
    if (!props) return out;

    const auto trim = [](std::string_view s) {
        const auto a = s.find_first_not_of(" \t\r\n");
        if (a == std::string_view::npos) return std::string_view{};
        const auto b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };

    std::size_t pos = 0;
    while (pos < props->size()) {
        const std::size_t nl = props->find('\n', pos);
        const std::string_view line = trim(std::string_view(*props).substr(pos, nl == std::string::npos ? props->size() - pos : nl - pos));
        pos = nl == std::string::npos ? props->size() : nl + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("texture.", 0) != 0) continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = trim(line.substr(8, eq - 8));  // after "texture."
        const std::string_view val = trim(line.substr(eq + 1));
        if (key.empty() || val.empty()) continue;

        std::string stage;
        std::string sampler;
        const std::size_t dot = key.find('.');
        if (dot == std::string_view::npos) {
            sampler = std::string(key);
        } else {
            stage = std::string(key.substr(0, dot));
            sampler = std::string(key.substr(dot + 1));
        }
        if (sampler == "noise") sampler = "noisetex";
        // (a custom image line may name its layout after the path: "/img/x.png RGBA ..."; the
        // 3D/raw .bin textures such as Mellow's worley_perlin.bin are not PNGs and are skipped)
        const std::string path = std::string(trim(std::string_view(val).substr(0, std::string_view(val).find_first_of(" \t"))));
        if (auto img = packs.readShaderImage(pack, path)) {
            out.push_back(IrisTexture{std::move(stage), std::move(sampler), std::move(*img)});
        }
    }
    return out;
}

}  // namespace falcon
