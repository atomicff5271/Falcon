#include "falcon/render/lod_renderer.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <thread>
#include <unordered_set>

namespace falcon {
namespace {

// The shaders: a tile's vertices carry their place in the tile (x and z in cells, y in blocks), the picture of the face (a layer of the block texture array) and its tint, with the
// shade of the face already in it. The picture is laid on the face once a block (the coordinates are in blocks, and the array repeats), the way Distant Horizons and Voxy draw their
// distant blocks, and lit with the sky light of the world's own light map, so it follows the time of day. Fog is the world's, so LODs and chunks melt into the same haze.
// (The Vulkan twins are src/vulkan/shaders/lod.vert and lod.frag.)
constexpr char kVertexShader[] = R"(// vk: lod.vert
#version 330 core
layout(location = 0) in vec4 aPos;     // x and z in cells, y in blocks, inside the tile; w: the layer of the picture
layout(location = 1) in vec4 aColor;   // rgb: the tint with the shade of the face in it; a: the face (0 top, 1 north, 2 south, 3 west, 4 east), from bit 3 which corner of its quad this is (two bits), and bit 5: the picture is read at its smallest size
uniform mat4 uViewProj;
uniform vec3 uOffset;                  // where the tile's corner is, relative to the camera
uniform float uCell;                   // the width of a cell, in blocks
out vec3 vColor;
out float vDist;
out vec2 vUv;
flat out float vLayer;
flat out float vFlat;
out vec2 vXZ;
void main() {
    vec3 block = vec3(aPos.x * uCell, aPos.y, aPos.z * uCell);  // in blocks from the tile's corner, which is a whole number of blocks: a picture lines up from tile to tile
    vec3 p = block + uOffset;
    float dist = length(p);
    int bits = int(aColor.a * 255.0 + 0.5);
    int face = bits & 7;
    int corner = (bits >> 3) & 3;
    vFlat = float((bits >> 5) & 1);
    vXZ = p.xz;
    // Sub-pixel quad growth to seal T-junction cracks without inflating or deforming distant mountains:
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 2 ? 1.0 : -1.0;                    // the corners run (low, low), (low, high), (high, high), (high, low) along the quad's two axes
    float alongZ = (corner == 1 || corner == 2) ? 1.0 : -1.0;
    float down = (corner == 0 || corner == 3) ? -1.0 : 0.0;     // a wall also grows down (never up, so it does not rise over the top it holds)
    vec3 grown = vec3(0.0);
    if (face == 0) grown = vec3(alongX, 0.0, alongZ) * grow;
    else if (face < 3) grown = vec3(alongX * grow, down * grow, 0.0);
    else grown = vec3(0.0, down * grow, alongX * grow);
    gl_Position = uViewProj * vec4(p + grown, 1.0);
    // Smooth ambient occlusion: the base of a cliff/wall (corners 0 and 3) is shaded compared to the top:
    float ao = (face != 0 && (corner == 0 || corner == 3)) ? 0.82 : 1.0;
    vColor = aColor.rgb * ao;
    vDist = dist;
    // A top is laid out along x and z; the sides of north and south along x and up, those of west and east along z and up (v runs down the picture).
    vUv = face == 0 ? block.xz : (face < 3 ? vec2(block.x, -block.y) : vec2(block.z, -block.y));
    vLayer = aPos.w;
}
)";

constexpr char kFragmentShader[] = R"(// vk: lod.frag
#version 330 core
in vec3 vColor;
in float vDist;
in vec2 vUv;
flat in float vLayer;
flat in float vFlat;
in vec2 vXZ;
uniform vec2 uHoleOrigin;              // the corner of the chunk the player is in, relative to the camera
uniform float uHoleRadius2;            // the chunks drawn as chunks: those whose distance (in chunks) from that one is at most this, squared; -1: none
uniform sampler2DArray uTex0;          // the block pictures, in pages of 256 layers, mip-mapped: far away a block is its average colour
uniform sampler2DArray uTex1;
uniform sampler2DArray uTex2;
uniform sampler2DArray uTex3;
uniform sampler2DArray uTex4;
uniform sampler2DArray uTex5;
uniform sampler2DArray uTex6;
uniform sampler2DArray uTex7;
vec4 blockTexture(float layer, vec2 uv, float bias) {
    int page = int(floor(layer * (1.0 / 256.0) + 0.0001));
    float local = layer - float(page * 256);
    if (page == 0) return texture(uTex0, vec3(uv, local), bias);
    if (page == 1) return texture(uTex1, vec3(uv, local), bias);
    if (page == 2) return texture(uTex2, vec3(uv, local), bias);
    if (page == 3) return texture(uTex3, vec3(uv, local), bias);
    if (page == 4) return texture(uTex4, vec3(uv, local), bias);
    if (page == 5) return texture(uTex5, vec3(uv, local), bias);
    if (page == 6) return texture(uTex6, vec3(uv, local), bias);
    return texture(uTex7, vec3(uv, local), bias);
}
uniform sampler2D uLightmap;           // the world's light map: sky light across, block light down
uniform vec3 uFogColor;
uniform vec2 uFogRange;                // the world's fog: start, end (distance from the camera)
uniform vec2 uEnvFog;                  // the fog of the medium the eyes are in (water); far away when there is none
uniform float uCell;                   // the width of a cell in blocks (the same value the vertex shader has): the grain below is one cell at a time
out vec4 frag;
void main() {
    // The chunks are drawn where the LODs are not (see LodRenderer::render): a cell inside the circle of chunks is not drawn, except the sea, which stays there as dark as the sea floor under
    // the chunks' own water: the chunks' water is see-through, and at the edge of the circle the eye looks through it past the last chunk, where nothing else would be behind it.
    vec2 inChunk = (vXZ - uHoleOrigin) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= uHoleRadius2;
    bool atTheEdge = false;
    if (underChunks) {
        // Where the circle ends, a pixel or two of the LOD stays under the edge of the chunks: the LOD's cut and the chunks' edge are rasterized separately, and a pixel that neither had showed
        // as a dotted line (flickering as the camera moves). The chunks are drawn over it.
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(vXZ.x), fwidth(vXZ.y));
        if ((edge.x < margin && dot(chunk - vec2(1.0, 0.0), chunk - vec2(1.0, 0.0)) > uHoleRadius2) || (edge.x > 16.0 - margin && dot(chunk + vec2(1.0, 0.0), chunk + vec2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.y < margin && dot(chunk - vec2(0.0, 1.0), chunk - vec2(0.0, 1.0)) > uHoleRadius2) || (edge.y > 16.0 - margin && dot(chunk + vec2(0.0, 1.0), chunk + vec2(0.0, 1.0)) > uHoleRadius2)) {
            underChunks = false;
            atTheEdge = true;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    // One mip level sharper than the hardware would pick: preserves texture definition on distant terrain
    // (The sea's picture is read at its smallest size, 8 levels on: it is one colour, the same near and far.)
    vec4 t = blockTexture(vLayer, vUv, mix(-1.0, 8.0, vFlat));
    vec3 rgb = t.rgb;
    // Foliage cutouts: darken only actual leaf holes (alpha near 0), not translucent water:
    if (t.a < 0.25) rgb *= 0.45;
    // The grain of the ground, once a cell is wider than a picture: a few per cent of light either way, cell by cell, from the place's own seed. The mip maps of a far
    // picture have averaged it away, and without this a field of 16-block cells is one flat sheet of one colour (Distant Horizons keeps the same grain with its noise pass).
    {
        vec2 cell = floor(vXZ / max(1.0, uCell));
        float h = fract(sin(dot(cell, vec2(12.9898, 78.233))) * 43758.5453);
        float h2 = fract(sin(dot(cell + vec2(3.1, 7.7), vec2(39.3468, 11.135))) * 24634.6345);
        rgb *= 1.0 + (h - 0.5) * 0.14 + (h2 - 0.5) * 0.07;
    }
    vec3 light = texture(uLightmap, vec2(1.0, 0.0) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;  // sky light 15, block light 0
    // Distant Horizons style haze: none at all through the near and the middle distance, where the cells are still sharp enough to be looked at, and then a smooth
    // fade over the last part of the range into the sky's own colour, so the horizon dissolves instead of the whole field wearing a milky veil.
    float d = max(0.0, vDist - uFogRange.x);
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    // Subtle horizon fresnel highlight on water surfaces:
    vec3 col = rgb * vColor;
    if (t.a < 0.85 && t.a > 0.25) {
        float fresnel = pow(clamp(vDist / max(100.0, uFogRange.y), 0.0, 1.0), 3.0) * 0.35;
        col = mix(col, uFogColor, fresnel);
    }
    vec3 lit = col * light;
    if (underChunks) lit = vec3(0.065);
    else if (atTheEdge && vFlat > 0.5) lit = mix(vec3(0.065), lit, 0.5);  // (the sea at the edge: half way, so the chunks' water over it is no lighter line and a gap is no dark one)
    frag = vec4(mix(lit, uFogColor, fog), 1.0);
}
)";

constexpr int kCells = LodRenderer::kCells;
constexpr int kSea = worldgen::LodSurface::kSeaLevel;

// A tile being made: its grid, filled a band of rows at a time by as many jobs as there are threads (LodRenderer::request). The last band to finish meshes it, so a
// tile of the finest cells - about a tenth of a second of noise and density - is made in a tenth of that time on eight cores, which is what makes the horizon fill in
// almost at once. The bands share nothing but the grid (each writes its own rows) and the counter, so there is no lock in the work.
struct TileBuild {
    int level = 0, tx = 0, tz = 0;
    int epoch = 0;
    int cell = 0;
    int originX = 0, originZ = 0;
    double size = 0.0, askedFrom = 0.0, centreX = 0.0, centreZ = 0.0;
    float priority = 0.0f;
    worldgen::LodGrid grid;
    std::atomic<int> bandsLeft{0};
    // The hybrid real data: the chunk summaries the tile can touch (its own chunk span plus a one-cell ring) and the
    // versions they were when it was asked for.
    bool hybrid = false;
    bool fullReal = false;  // every chunk the tile can touch has a summary: the predicted sample is not needed at all
    int baseChunkX = 0, baseChunkZ = 0, realSide = 0;
    std::uint64_t realStamp = 0;
    int realColumns = 0, totalColumns = 0;  // diagnostics: how much of the finished grid came from real summaries
    std::vector<worldgen::LodSummaryPtr> real;
};
// The most quads a tile can hold: a top for every cell and, on each of its four sides, a wall of as many bands as the ground has layers (see wallBands).
constexpr std::uint32_t kMaxQuads = kCells * kCells * LodRenderer::kMaxQuadsPerCell;

// The one index list every tile shares: quad n is vertices 4n..4n+3, drawn as two triangles.
std::vector<std::uint32_t> makeIndices() {
    std::vector<std::uint32_t> out;
    out.reserve(static_cast<std::size_t>(kMaxQuads) * 6);
    for (std::uint32_t q = 0; q < kMaxQuads; ++q) {
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) out.push_back(q * 4 + i);
    }
    return out;
}

using Colour = std::array<std::uint8_t, 3>;
constexpr Colour kWhite{255, 255, 255};

// A band of the side of a cliff: from y = low to y = high, one picture, one tint.
struct Band {
    int low, high;
    std::uint16_t layer;
    Colour tint;
};

// The picture of the top of a column: the leaves of its trees, the sea, or what the ground is made of. A real column
// carries the layer of the block that is really there (set by WorldRenderer from BlockModels), which wins.
std::uint16_t topLayer(const worldgen::LodColumn& c, const LodTextures& t) {
    using worldgen::LodGround;
    if (c.topLayer != 0) return c.topLayer;
    if (c.lava) return t.lava;
    if (c.water) return c.ice ? t.ice : t.water;
    if (c.tree > 0) return t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)];
    switch (c.ground) {
        case LodGround::Grass: return t.grassTop;
        case LodGround::Sand: return t.sand;
        case LodGround::Terracotta: return t.terracotta;
        case LodGround::Snow: return t.snow;
        case LodGround::Stone: return t.stone;
        case LodGround::Mycelium: return t.mycelium;
        case LodGround::Gravel: return t.gravel;
        case LodGround::Water: return t.sand;
    }
    return t.stone;
}

// The bands of the wall of column `c` between `low` and `high` (a wall is made by the higher of two columns; `low` is the top of the lower one), the highest first, each with the
// picture of the block it is: the leaves of a tree on top (they stand over the ground), the topmost block of the ground, the earth under it, then stone, and deepslate under y 4
// (the game mixes the two between y 8 and 0). At most kMaxBands.
constexpr int kMaxBands = LodRenderer::kMaxBands;
int wallBands(const worldgen::LodColumn& c, int low, int high, const LodTextures& t, std::array<Band, kMaxBands>& out, bool useBands) {
    using worldgen::LodGround;
    int n = 0;
    const auto add = [&](int from, int to, std::uint16_t layer, const Colour& tint) {  // the part of [to, from] inside the wall
        const int hi = std::min(from, high), lo = std::max(to, low);
        if (hi <= lo || n >= kMaxBands) return;
        if (n > 0) {
            Band& last = out[static_cast<std::size_t>(n - 1)];
            if (last.layer == layer && last.tint == tint && last.low == hi) {  // the same block as the band above: one band
                last.low = lo;
                return;
            }
        }
        out[static_cast<std::size_t>(n++)] = {lo, hi, layer, tint};
    };
    // A real column carries its own material profile (worldgen/lod_real.hpp): the runs the chunk really has are the
    // wall the chunk would show, holes and all (a run with no picture is a gap of air, and no quad is made across it),
    // and only what lies below the sample falls back to stone and deepslate. A predicted column has no blocks to show
    // and keeps the family layering below.
    if (useBands && c.bandCount > 0) {
        int y = high;
        for (int i = 0; i < c.bandCount && y > low && n < kMaxBands; ++i) {
            const worldgen::LodBand& band = c.bands[static_cast<std::size_t>(i)];
            if (band.thickness == 0) continue;
            const int to = band.thickness >= 255 ? low : y - static_cast<int>(band.thickness);
            if (band.layer != 0) add(y, to, band.layer, Colour{band.r, band.g, band.b});
            y = std::max(to, low);
        }
        if (y > low) {  // below the sample: stone, and deepslate under y 4 (the game mixes the two between y 8 and 0)
            if (y > 4) {
                add(y, 4, t.stone, kWhite);
                y = 4;
            }
            add(y, low, t.deepslate, kWhite);
        }
        return n;
    }
    const Colour top{c.r, c.g, c.b};
    if (c.water) {  // a sea has no layers to show
        add(high, low, c.real && c.sideLayer != 0 ? c.sideLayer : (c.lava ? t.lava : (c.ice ? t.ice : t.water)), top);
        return n;
    }
    const int ground = c.height - c.canopy;
    if (c.canopy > 0)
        add(c.height, ground, c.real && c.sideLayer != 0 ? c.sideLayer : t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)], top);
    // The topmost block, and the layers under it (thickness in blocks): earth, sand over sandstone, and so on.
    struct Layer {
        int thickness;
        std::uint16_t layer;
    };
    std::uint16_t strip = t.stone;
    std::array<Layer, 2> layers{};
    int layerCount = 0;
    switch (c.ground) {
        case LodGround::Grass: strip = t.grassSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Mycelium: strip = t.myceliumSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Sand: strip = t.sand, layers[0] = {3, t.sand}, layers[1] = {6, t.sandstone}, layerCount = 2; break;
        case LodGround::Terracotta: strip = t.terracotta, layers[0] = {10, t.terracotta}, layerCount = 1; break;
        case LodGround::Snow: strip = c.bareSnow ? t.snow : t.snowSide, layers[0] = {3, c.bareSnow ? t.snow : t.dirt}, layerCount = 1; break;
        case LodGround::Gravel: strip = t.gravel, layers[0] = {4, t.gravel}, layerCount = 1; break;
        case LodGround::Stone: strip = t.stone; break;  // bare rock: stone all the way
        case LodGround::Water: strip = t.sand; break;
    }
    // A real column shows the side picture of the block that is really there (a grass block's side, not its top).
    if (c.real && c.sideLayer != 0) strip = c.sideLayer;
    int y = ground;
    add(y, y - 1, strip, kWhite);
    y -= 1;
    for (int i = 0; i < layerCount; ++i) {
        add(y, y - layers[static_cast<std::size_t>(i)].thickness, layers[static_cast<std::size_t>(i)].layer, kWhite);
        y -= layers[static_cast<std::size_t>(i)].thickness;
    }
    if (y > 4) {
        add(y, 4, t.stone, kWhite);
        y = 4;
    }
    add(y, low, t.deepslate, kWhite);
    return n;
}

const worldgen::LodChunkSummary* snapshotAt(const worldgen::LodSummaryPtr* chunks, int side, int baseChunkX, int baseChunkZ, int chunkX, int chunkZ) {
    const int dx = chunkX - baseChunkX, dz = chunkZ - baseChunkZ;
    if (dx < 0 || dx >= side || dz < 0 || dz >= side) return nullptr;
    return chunks[static_cast<std::size_t>(dx + side * dz)].get();
}

// The hand-over from real to predicted columns: a column within two cells of the other kind moves its height part of
// the way to the nearest column of that kind, so the tile's edge is a short ramp instead of a step. Only the height is
// blended; a material or a colour that changes at the edge changes at a wall, where it is supposed to.
void blendHybridGrid(worldgen::LodGrid& grid) {
    constexpr int kBlend = 2;
    constexpr int kLow = -1, kHigh = kCells + 1;
    bool anyReal = false;
    for (const worldgen::LodColumn& c : grid.columns) {
        if (c.real) {
            anyReal = true;
            break;
        }
    }
    if (!anyReal) return;
    for (int j = kLow; j <= kHigh; ++j) {
        for (int i = kLow; i <= kHigh; ++i) {
            worldgen::LodColumn& c = grid.at(i, j);
            int nearestReal = 1 << 30, nearestPredicted = 1 << 30;
            int realHeight = 0, predictedHeight = 0;
            for (int dz = -kBlend; dz <= kBlend; ++dz) {
                for (int dx = -kBlend; dx <= kBlend; ++dx) {
                    const int ni = i + dx, nj = j + dz;
                    if (ni < kLow || ni > kHigh || nj < kLow || nj > kHigh) continue;
                    const worldgen::LodColumn& n = grid.at(ni, nj);
                    const int d = dx * dx + dz * dz;
                    if (n.real) {
                        if (d < nearestReal) nearestReal = d, realHeight = n.height;
                    } else if (d < nearestPredicted) {
                        nearestPredicted = d, predictedHeight = n.height;
                    }
                }
            }
            const int limit = kBlend * kBlend;
            if (c.real && nearestPredicted <= limit) {
                // A real column keeps most of its exact height; it gives only a little at the very edge, so the seam is
                // soft without the real surface drifting away from what the chunk says.
                const float w = 0.5f * static_cast<float>(kBlend - static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestPredicted)))) + 1) / static_cast<float>(kBlend + 1);
                c.height = static_cast<std::int16_t>(std::lround(c.height * (1.0f - w) + predictedHeight * w));
            } else if (!c.real && nearestReal <= limit) {
                const float w = static_cast<float>(kBlend - static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestReal)))) + 1) / static_cast<float>(kBlend + 1);
                c.height = static_cast<std::int16_t>(std::lround(c.height * (1.0f - w) + realHeight * w));
            }
        }
    }
}

LodTextures resolveTextures(const BlockModels& models) {
    const auto layer = [&](const char* name) { return models.layerFor(std::string("minecraft:block/") + name); };
    LodTextures t;
    t.grassTop = layer("grass_block_top");
    t.grassSide = layer("grass_block_side");
    t.dirt = layer("dirt");
    t.stone = layer("stone");
    t.deepslate = layer("deepslate");
    t.sand = layer("sand");
    t.sandstone = layer("sandstone");
    t.snow = layer("snow");
    t.snowSide = layer("grass_block_snow");
    t.terracotta = layer("terracotta");
    t.mycelium = layer("mycelium_top");
    t.myceliumSide = layer("mycelium_side");
    t.gravel = layer("gravel");
    t.water = layer("water_still");
    t.ice = layer("ice");
    t.lava = layer("lava_still");
    t.log = layer("oak_log");
    t.leaves = {layer("oak_leaves"), layer("oak_leaves"), layer("birch_leaves"), layer("spruce_leaves"), layer("acacia_leaves"), layer("jungle_leaves"), layer("cherry_leaves"), layer("dark_oak_leaves")};
    return t;
}

}  // namespace

LodRenderer::Detail LodRenderer::detailOf(int detail) {
    switch (detail) {
        // The five types of Distant Horizons: a cell of 1, 2, 4, 8 or 16 blocks (a block, two blocks, four blocks, half a chunk, a whole chunk), the finest next to the loaded chunks
        // and the next one for every doubling of the distance (a cell at most k times as far as it is wide). Past the fifth the cells keep doubling, only so that a far radius is
        // reachable. Low starts at 8 blocks (types 4 and 5).
        case kLodDetailLow: return {8, 1.0f / 40.0f};
        default: return {1, detail == kLodDetailFull ? 1.0f / 200.0f : 1.0f / 100.0f};
    }
}

worldgen::LodMode LodRenderer::modeFor(double distance, int level) const {
    // The near circle gets the exact surface (the density gallop from a guess), the middle a sparse
    // exact grid with the difference interpolated, and the far end the preliminary surface alone: about
    // 2-4 microseconds a column, so the horizon exists as soon as it is asked for.
    // An exact height costs a gallop through the density (about twenty microseconds a column, ten times the
    // interpolated kind), so it is only spent where a cell is so small that a block of error would show: the
    // tiles of the first few levels. Further out the cells are several blocks across and the corrected
    // surface is the same picture for a quarter of the cost.
    if (distance <= hotBlocks_ && cellOf(level) <= 2) return worldgen::LodMode::Direct;
    // The middle and the far end both read the real height on a sparse grid and spread the difference: the preliminary surface alone (no correction) smooths a mountain
    // into a ridge of mush, which is what "the far terrain looks wrong" was. (The far end reads a node every sixteenth cell, so it stays cheap.)
    return worldgen::LodMode::Residual;
}

std::pair<float, float> LodRenderer::fogRange(int radiusChunks, int nearChunks) {
    const float end = static_cast<float>(radiusChunks) * 16.0f;
    const float start = static_cast<float>(nearChunks) * 16.0f;
    return {start, end};
}

LodRenderer::LodRenderer(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, std::int64_t seed, PriorityPool& pool, BlockModels& models)
    : surface_(std::make_shared<const worldgen::LodSurface>(
          std::move(generator), std::move(trees),
          worldgen::LodColourMaps{[&models](float t, float d) { return models.grassColor(t, d); }, [&models](float t, float d) { return models.foliageColor(t, d); }}, seed)),
      pool_(pool),
      shared_(std::make_shared<Shared>()),
      models_(models),
      textures_(resolveTextures(models)),
      program_("lod", kVertexShader, kFragmentShader) {
    // The default settings (Medium) must set the finest cell here too: setSettings() only replaces detail_ when the
    // requested detail *changes*, and its default is already Medium, so without this detail_ stayed at its {2, ...}
    // member initializer and every "finest" cell was 2 blocks (snapshotReal needs 1, so the real-data path was dead).
    detail_ = detailOf(settings_.detail);
    uViewProj_ = program_.uniform("uViewProj");
    uOffset_ = program_.uniform("uOffset");
    uCell_ = program_.uniform("uCell");
    uFogColor_ = program_.uniform("uFogColor");
    uFogRange_ = program_.uniform("uFogRange");
    uEnvFog_ = program_.uniform("uEnvFog");
    uHoleOrigin_ = program_.uniform("uHoleOrigin");
    uHoleRadius2_ = program_.uniform("uHoleRadius2");
    for (int i = 0; i < BlockModels::kMaxPages; ++i) {
        const std::string name = "uTex" + std::to_string(i);
        uTex_[static_cast<std::size_t>(i)] = program_.uniform(name.c_str());
    }
    uLightmap_ = program_.uniform("uLightmap");

    const std::vector<std::uint32_t> indices = makeIndices();
    gl::GenVertexArrays(1, &vao_);
    gl::BindVertexArray(vao_);
    gl::GenBuffers(1, &indexBuffer_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);  // (part of the vertex array's state)
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::EnableVertexAttribArray(1);
    gl::BindVertexArray(0);
}

LodRenderer::~LodRenderer() {
    shared_->epoch.fetch_add(1);  // jobs that are still queued make nothing
    for (Buffer& b : buffers_) {
        if (b.id != 0) gl::DeleteBuffers(1, &b.id);
    }
    if (indexBuffer_ != 0) gl::DeleteBuffers(1, &indexBuffer_);
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
}

void LodRenderer::releaseAll() {
    for (Buffer& b : buffers_) {
        b.free.clear();
        b.free[0] = kVerticesPerBuffer;
    }
    tiles_.clear();
    wanted_.clear();
    uploadedVertices_ = 0;
    uploadedTiles_ = 0;
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->done.clear();
    shared_->jobMs.store(0.0);
    shared_->jobCount.store(0);
}

void LodRenderer::setSettings(const LodSettings& requested) {
    LodSettings s = requested;
    s.radiusChunks = std::clamp(s.radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(s.detail, kLodDetailLow, kLodDetailFull);
    if (s == settings_) return;
    if (s.detail != settings_.detail) {
        shared_->epoch.fetch_add(1);  // the tiles of the old strength are not wanted any more, in the queue or on the way back
        releaseAll();
        detail_ = detailOf(s.detail);
    }
    settings_ = s;
    if (!settings_.enabled) releaseAll();  // off: give the memory back
    // The top level is the first whose cells are fine enough for the far end.
    const double far = static_cast<double>(settings_.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
}

// ---- which tiles --------------------------------------------------------------------------------------------------------------------------------------------------

void LodRenderer::split(const TileKey& key, double camX, double camZ, double nearBlocks, double maxBlocks) {
    const double size = tileSize(key.level);
    const double x0 = static_cast<double>(key.tx) * size, z0 = static_cast<double>(key.tz) * size;
    const double nx = std::clamp(camX, x0, x0 + size), nz = std::clamp(camZ, z0, z0 + size);
    const double near = std::hypot(camX - nx, camZ - nz);
    if (near >= maxBlocks) return;  // beyond the last LOD
    const double farX = std::max(std::abs(camX - x0), std::abs(camX - (x0 + size))), farZ = std::max(std::abs(camZ - z0), std::abs(camZ - (z0 + size)));
    if (std::hypot(farX, farZ) <= nearBlocks * 0.9) return;  // wholly inside the loaded chunks: they are drawn there
    // A cell is too coarse when it is more than k times as far as it is wide; inside the loaded chunks nothing is drawn, so nothing there asks for detail.
    const double distance = std::max(near, nearBlocks * 0.9);
    if (key.level > 0 && static_cast<double>(cellOf(key.level)) > static_cast<double>(detail_.k) * distance && wanted_.size() < 8000) {
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) split({key.level - 1, key.tx * 2 + a, key.tz * 2 + b}, camX, camZ, nearBlocks, maxBlocks);
        }
        return;
    }
    wanted_.push_back({key, near});
}

void LodRenderer::select(double camX, double camZ, double nearBlocks, double maxBlocks) {
    wanted_.clear();
    const double size = tileSize(topLevel_);
    const auto first = [&](double v) { return static_cast<int>(std::floor((v - maxBlocks) / size)); };
    const auto last = [&](double v) { return static_cast<int>(std::floor((v + maxBlocks) / size)); };
    for (int tz = first(camZ); tz <= last(camZ); ++tz) {
        for (int tx = first(camX); tx <= last(camX); ++tx) split({topLevel_, tx, tz}, camX, camZ, nearBlocks, maxBlocks);
    }
}

// ---- making tiles -------------------------------------------------------------------------------------------------------------------------------------------------

// A tile as columns: for every cell a flat top, and a wall wherever the next cell is lower (walls between the cells of a tile are made by the higher one, so none is made
// twice); a run of cells with the same top, picture and tint is one quad, so flat country (the sea above all) is a few quads. The edge of the tile also gets a wall that hangs a
// good way under it whatever its neighbour is, which hides the gaps where it meets a tile of another level (their cells do not line up).
std::vector<LodRenderer::Vertex> LodRenderer::buildColumns(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY) {
    std::vector<Vertex> out;
    out.reserve(2048);
    // Diagnostic: paint what each column was made from (real red, predicted blue) instead of its texture/tint, so a
    // single capture shows whether the hybrid path is active. Off unless FALCON_LOD_DEBUG_SOURCE is set.
    const bool debugSource = std::getenv("FALCON_LOD_DEBUG_SOURCE") != nullptr;
    // A/B switch: FALCON_LOD_NO_BANDS=1 draws every wall from the biome family's layering, as before the columns
    // carried their own runs, so one build can be compared with the other without changing the world.
    const bool useBands = std::getenv("FALCON_LOD_NO_BANDS") == nullptr;
    const Colour realColour{255, 32, 32}, predictedColour{32, 96, 255};
    int lowest = 100000, highest = -100000;
    const auto top = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        // A predicted sea is the flat sea level; a real one is the water surface the chunk actually has.
        return static_cast<int>(c.water && !c.real ? kSea : c.height);
    };
    const auto colourOf = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        return (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    };
    // Two columns whose walls look the same: the same tint on top, the same kind of ground under it, the same trees, the
    // ground at the same height, and (a real column) the same runs of material down it.
    const auto sameBands = [&](const worldgen::LodColumn& a, const worldgen::LodColumn& b) {
        if (a.bandCount != b.bandCount) return false;
        for (int k = 0; k < a.bandCount; ++k) {
            const worldgen::LodBand& x = a.bands[static_cast<std::size_t>(k)];
            const worldgen::LodBand& y = b.bands[static_cast<std::size_t>(k)];
            if (x.layer != y.layer || x.thickness != y.thickness || x.r != y.r || x.g != y.g || x.b != y.b) return false;
        }
        return true;
    };
    const auto sameStyle = [&](int i, int j, int ni, int nj) {
        const worldgen::LodColumn& a = grid.at(i, j);
        const worldgen::LodColumn& b = grid.at(ni, nj);
        return colourOf(i, j) == colourOf(ni, nj) && a.ground == b.ground && a.bareSnow == b.bareSnow && a.water == b.water && a.ice == b.ice && a.tree == b.tree &&
               a.real == b.real && a.topLayer == b.topLayer && a.sideLayer == b.sideLayer && a.height - a.canopy == b.height - b.canopy && sameBands(a, b);
    };
    const int skirt = std::min(2 * cell + 4, 320);
    // The shade of each way a face looks, as the game gives its blocks: up 1, north and south 0.8, east and west 0.6.
    const auto shaded = [](const Colour& rgb, float shade) {
        const auto channel = [&](std::uint8_t c) { return static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(c) * shade + 0.5f))); };
        return Colour{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])};
    };
    // A real column's own light (0..255): the wall is dimmed by the sky/block light the chunk's light engine gives it.
    const auto lit = [](const Colour& rgb, std::uint8_t light) {
        const auto channel = [&](std::uint8_t c) { return static_cast<std::uint8_t>((static_cast<unsigned>(c) * light + 127u) / 255u); };
        return Colour{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])};
    };
    // The shade of the ground of a cell: the game's own lookup (up 1, north and south 0.8, east and west 0.6) and nothing else. A slope's light is the slope's own colours
    // (the grass of a hill that turns away is darker ground): a light from a fixed sun neither follows the sky's time nor the brightness option, and it painted the fine cells
    // near the chunks (which the real chunks show plainly) with dark speckles.
    // (The tops keep the colour the biome gives them, whichever way the ground leans. What a slope looks like is in the ground's own colours.)
    // The light of a predicted cell, from the ground round it (LodSurface::shadeOf's steps: a cell a neighbour rises
    // above is in the shade, the more neighbours the darker; a cell on top of them is open to the sky). A real column
    // carries the chunk's own sky/block light and uses that instead. This is the relief the predicted surface has: the
    // tops of a pit, the foot of a wall and the floor of a valley are darker than the ridge above them, for nothing but
    // the heights that are already in the grid.
    const auto lightOf = [&](int i, int j) -> std::uint8_t {
        const worldgen::LodColumn& c = grid.at(i, j);
        const int here = top(i, j);
        int higher = 0;
        higher += top(i, j - 1) > here ? 1 : 0;  // north
        higher += top(i, j + 1) > here ? 1 : 0;  // south
        higher += top(i - 1, j) > here ? 1 : 0;  // west
        higher += top(i + 1, j) > here ? 1 : 0;  // east
        const int relief = 255 - higher * 22;
        if (!c.real) return static_cast<std::uint8_t>(relief);
        // A real column has the chunk's own light **and** that relief. The light alone is not enough: it is sampled in the
        // air one block above the top, which on open ground is sky light 15 for every column, so a real forest or a real
        // hillside came out as one flat bright sheet — flatter than the predicted field beside it, which at least has the
        // relief. The two multiply, so a spot the chunk really has in the shade stays shaded and a cell beside a higher
        // wall is darker still.
        return static_cast<std::uint8_t>((static_cast<unsigned>(c.shade) * static_cast<unsigned>(relief) + 127u) / 255u);
    };
    const auto corner = [&](int x, int y, int z, std::uint16_t layer, const Colour& c, std::uint8_t face) {
        // (A quad is always four corners in a row: the vertex shader grows each quad by its corner, see kVertexShader.)
        const auto which = static_cast<std::uint8_t>(out.size() & 3u);
        const std::uint8_t flat = layer == textures.water ? kFlatPictureBit : 0;
        out.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), layer, c[0], c[1], c[2], static_cast<std::uint8_t>(face | (which << kCornerShift) | flat)});
        lowest = std::min(lowest, y);
        highest = std::max(highest, y);
    };

    // The tops: along each row, runs of the same height, picture and tint.
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells;) {
            const int h = top(i, j);
            const std::uint32_t colour = colourOf(i, j);
            const std::uint16_t layer = topLayer(grid.at(i, j), textures);
            // The chunks' smooth lighting: a cell the ground round it rises above is in the shade, a cell on top of its neighbours is open to the sky (lightOf above).
            const std::uint8_t lightByte = lightOf(i, j);
            int e = i + 1;
            while (e < kCells && top(e, j) == h && colourOf(e, j) == colour && topLayer(grid.at(e, j), textures) == layer && lightOf(e, j) == lightByte) ++e;
            const Colour baseColour{grid.at(i, j).r, grid.at(i, j).g, grid.at(i, j).b};
            const auto c = shaded(baseColour, static_cast<float>(lightByte) / 255.0f);
            const Colour paint = debugSource ? (grid.at(i, j).real ? realColour : predictedColour) : c;
            corner(i, h, j, layer, paint, kFaceTop);
            corner(i, h, j + 1, layer, paint, kFaceTop);
            corner(e, h, j + 1, layer, paint, kFaceTop);
            corner(e, h, j, layer, paint, kFaceTop);
            i = e;
        }
    }

    // The walls. `facing` 0..3 is west, east, north, south: a west wall is the face of a cell at x = i that looks to -x, and so on.
    struct Wall {
        bool has;
        int low, high;
    };
    const auto wallOf = [&](int facing, int i, int j) -> Wall {
        static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
        const int h = top(i, j);
        const int neighbour = top(i + kDi[facing], j + kDj[facing]);
        const bool onEdge = (facing == 0 && i == 0) || (facing == 1 && i == kCells - 1) || (facing == 2 && j == 0) || (facing == 3 && j == kCells - 1);
        if (onEdge) return {true, std::min(neighbour, h) - skirt, h};
        return {neighbour < h, neighbour, h};
    };
    static constexpr std::uint8_t kFaceOfFacing[4] = {kFaceWest, kFaceEast, kFaceNorth, kFaceSouth};
    for (int facing = 0; facing < 4; ++facing) {
        const bool alongZ = facing < 2;  // west and east walls run along z (their cells are in a column), north and south ones along x
        const float shade = alongZ ? 0.6f : 0.8f;
        const std::uint8_t face = kFaceOfFacing[facing];
        for (int line = 0; line < kCells; ++line) {  // the column (west, east) or row (north, south) of cells the wall runs along
            for (int t = 0; t < kCells;) {
                const int i = alongZ ? line : t, j = alongZ ? t : line;
                const Wall w = wallOf(facing, i, j);
                if (!w.has) {
                    ++t;
                    continue;
                }
                int e = t + 1;
                while (e < kCells) {
                    const int ni = alongZ ? line : e, nj = alongZ ? e : line;
                    const Wall n = wallOf(facing, ni, nj);
                    if (!n.has || n.low != w.low || n.high != w.high || !sameStyle(i, j, ni, nj)) break;
                    ++e;
                }
                std::array<Band, kMaxBands> bands;
                const int bandCount = wallBands(grid.at(i, j), w.low, w.high, textures, bands, useBands);
                for (int k = 0; k < bandCount; ++k) {
                    Band band = bands[static_cast<std::size_t>(k)];
                    const worldgen::LodColumn& column = grid.at(i, j);
                    const std::uint16_t leafLayer = column.real && column.sideLayer != 0 ? column.sideLayer
                                                                                          : textures.leaves[static_cast<std::size_t>(column.tree & 7)];
                    if (!column.real && column.canopy > 0 && !column.water && band.layer == leafLayer) {
                        // The leaves of a tree stand on its trunk: the lower part of the crown's side is the trunk's own picture, so that the trees of a forest's edge
                        // read as crowns over trunks instead of leafy pillars down to the ground.
                        const int trunkTop = column.height - column.canopy + std::max(1, column.canopy / 3);
                        if (band.low < trunkTop) {
                            const Band trunk{band.low, std::min(band.high, trunkTop), textures.log, kWhite};
                            const auto tc = debugSource ? (column.real ? realColour : predictedColour)
                                                        : (column.real ? lit(shaded(trunk.tint, shade), column.shade) : shaded(trunk.tint, shade));
                            if (alongZ) {
                                const int x = facing == 0 ? line : line + 1;
                                corner(x, trunk.low, t, trunk.layer, tc, face);
                                corner(x, trunk.high, t, trunk.layer, tc, face);
                                corner(x, trunk.high, e, trunk.layer, tc, face);
                                corner(x, trunk.low, e, trunk.layer, tc, face);
                            } else {
                                const int z = facing == 2 ? line : line + 1;
                                corner(t, trunk.low, z, trunk.layer, tc, face);
                                corner(t, trunk.high, z, trunk.layer, tc, face);
                                corner(e, trunk.high, z, trunk.layer, tc, face);
                                corner(e, trunk.low, z, trunk.layer, tc, face);
                            }
                            band.low = trunk.high;
                        }
                    }
                    const auto c = debugSource ? (column.real ? realColour : predictedColour)
                                               : (column.real ? lit(shaded(band.tint, shade), column.shade) : shaded(band.tint, shade));
                    if (alongZ) {
                        const int x = facing == 0 ? line : line + 1;
                        corner(x, band.low, t, band.layer, c, face);
                        corner(x, band.high, t, band.layer, c, face);
                        corner(x, band.high, e, band.layer, c, face);
                        corner(x, band.low, e, band.layer, c, face);
                    } else {
                        const int z = facing == 2 ? line : line + 1;
                        corner(t, band.low, z, band.layer, c, face);
                        corner(t, band.high, z, band.layer, c, face);
                        corner(e, band.high, z, band.layer, c, face);
                        corner(e, band.low, z, band.layer, c, face);
                    }
                }
                t = e;
            }
        }
    }
    minY = static_cast<float>(lowest);
    maxY = static_cast<float>(highest);
    return out;
}

void LodRenderer::blendHybrid(worldgen::LodGrid& grid) { blendHybridGrid(grid); }

void LodRenderer::request(const TileKey& key, double priority, worldgen::LodMode mode, bool replace) {
    const auto found = tiles_.find(key);
    if (found != tiles_.end()) {
        Tile& existing = found->second;
        existing.lastUsed = frame_;
        // A newer copy is on its way (or this is not a rebuild): leave it alone. A rebuild keeps the old vertices
        // drawn until the new ones arrive, so a real/predicted change does not open a hole in the terrain.
        if (!replace || existing.building) return;
        existing.building = true;
    } else {
        Tile tile;
        tile.lastUsed = frame_;
        tile.building = true;
        tiles_.emplace(key, tile);
    }
    shared_->building.fetch_add(1);
    const int cell = cellOf(key.level);
    const double size = tileSize(key.level);
    const int originX = static_cast<int>(std::llround(static_cast<double>(key.tx) * size));
    const int originZ = static_cast<int>(std::llround(static_cast<double>(key.tz) * size));
    auto build = std::make_shared<TileBuild>();
    build->level = key.level;
    build->tx = key.tx;
    build->tz = key.tz;
    build->epoch = shared_->epoch.load();
    build->cell = cell;
    build->originX = originX;
    build->originZ = originZ;
    build->size = size;
    build->centreX = static_cast<double>(originX) + size * 0.5;
    build->centreZ = static_cast<double>(originZ) + size * 0.5;
    build->askedFrom = std::hypot(build->centreX - shared_->camX.load(), build->centreZ - shared_->camZ.load());
    build->priority = static_cast<float>(priority);
    const int side = kCells + 3;
    build->grid.side = side;
    build->grid.columns.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
    // The real chunks under this tile (none for anything but the finest cells: a coarse cell spans many chunks, and the
    // predicted surface is what it is for).
    build->hybrid = snapshotReal(key, build->real, build->baseChunkX, build->baseChunkZ, build->realSide, build->fullReal);
    build->realStamp = build->hybrid ? realStampFor(key) : 0;
    // How many jobs share the tile: one for every thread the pool is running, up to eight. A tile of the finest cells reads whole chunks, and two bands would read the
    // same ones again, so those are made by one job (they are also the cheap ones: about 16 microseconds a column against a hundred for a probed one).
    const int bands = mode == worldgen::LodMode::Chunk ? 1 : std::clamp(static_cast<int>(pool_.activeCount()), 1, 8);
    build->bandsLeft.store(bands);
    for (int b = 0; b < bands; ++b) {
        const int first = side * b / bands, last = side * (b + 1) / bands;
        pool_.submit(static_cast<float>(priority), [surface = surface_, shared = shared_, textures = textures_, build, mode, first, last] {
            const bool live = shared->epoch.load() == build->epoch;
            if (live) {
                const auto started = std::chrono::steady_clock::now();
                // A tile wholly covered by real chunks needs no predicted columns at all: the real surface fills every
                // column (and that skips the Direct/Residual probe work, which is the expensive part of a near tile).
                if (!build->fullReal) surface->gridRows(build->originX, build->originZ, build->cell, kCells, mode, build->grid, first, last - first);
                // A column whose chunk really exists is replaced by its real surface (height, block, water, tree,
                // light). A missing summary leaves the predicted column in place, so nothing is ever a hole.
                if (build->hybrid) {
                    const int gridSide = kCells + 3;
                    for (int gj = first; gj < last; ++gj) {
                        for (int gi = 0; gi < gridSide; ++gi) {
                            const int wx = build->originX + (gi - 1) * build->cell + build->cell / 2;
                            const int wz = build->originZ + (gj - 1) * build->cell + build->cell / 2;
                            const worldgen::LodChunkSummary* summary = snapshotAt(build->real.data(), build->realSide, build->baseChunkX, build->baseChunkZ, wx >> 4, wz >> 4);
                            if (summary == nullptr) continue;
                            worldgen::LodColumn real;
                            if (surface->realColumn(*summary, wx, wz, real))
                                build->grid.columns[static_cast<std::size_t>(gj) * static_cast<std::size_t>(gridSide) + static_cast<std::size_t>(gi)] = real;
                        }
                    }
                }
                shared->jobMs.fetch_add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                shared->jobCount.fetch_add(1);
            }
            if (build->bandsLeft.fetch_sub(1) != 1) return;  // (not the last band: the tile is meshed when they all are)
            if (build->hybrid && !build->fullReal) blendHybridGrid(build->grid);  // the last band has the whole grid; smooth the real/predicted edge
            Result r;
            r.key = TileKey{build->level, build->tx, build->tz};
            r.epoch = build->epoch;
            r.priority = build->priority;
            r.realStamp = build->realStamp;
            // The queue holds tiles that were wanted when the player was somewhere else (flying fast, or turning): one that is now a good way further off than it was is left out, so the tiles
            // that are wanted now do not wait behind it. It is asked for again if the player comes back.
            if (live && std::hypot(build->centreX - shared->camX.load(), build->centreZ - shared->camZ.load()) > build->askedFrom + 160.0 + build->size) {
                r.dropped = true;
            } else if (live) {
                // What the finished tile is made of, for the diagnostics (F3/--bench, FALCON_LOD_DEBUG_TILES).
                int realColumns = 0;
                for (const worldgen::LodColumn& column : build->grid.columns) {
                    if (column.real) ++realColumns;
                }
                build->realColumns = realColumns;
                build->totalColumns = static_cast<int>(build->grid.columns.size());
                r.hybrid = build->hybrid;
                r.fullReal = build->fullReal && realColumns == build->totalColumns;
                r.realColumns = build->realColumns;
                r.totalColumns = build->totalColumns;
                r.vertices = buildColumns(build->grid, build->cell, textures, r.minY, r.maxY);
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(std::move(r));
            shared->building.fetch_sub(1);
        });
    }
}

// ---- real chunk summaries -----------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::snapshotReal(const TileKey& key, std::vector<worldgen::LodSummaryPtr>& out, int& baseChunkX, int& baseChunkZ, int& side, bool& full) const {
    full = false;
    // Real columns are read by every tile whose cells are not wider than a chunk (a cell is sampled in its middle, so
    // one column of one chunk stands for it, exactly as the predicted path samples the same column): Medium and Full
    // detail, levels whose cell is at most kMaxRealCell blocks. The list of summaries the tile can touch is its own
    // chunk span plus a one-cell ring, so it is gathered here rather than kept at a fixed size.
    if (cellOf(0) != 1 || cellOf(key.level) > kMaxRealCell) return false;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    baseChunkX = (originX >> 4) - 1;
    baseChunkZ = (originZ >> 4) - 1;
    side = kCells * cell / 16 + 2;  // the chunks the cells are in, plus the ring
    if (side > kMaxRealSnapshotSide) return false;
    out.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), nullptr);
    std::lock_guard<std::mutex> lock(realMutex_);
    bool any = false;
    bool all = true;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            if (it == realChunks_.end()) {
                all = false;
                continue;
            }
            out[static_cast<std::size_t>(dx + side * dz)] = it->second;
            any = true;
        }
    }
    full = any && all;
    return any;
}

std::uint64_t LodRenderer::realStampFor(const TileKey& key) const {
    // Only the tiles whose summary list is small are stamped every frame (the check in update()); a tile with a wider
    // span is made again from LodRenderer::markTilesForChunk's hint instead, which costs nothing per frame.
    if (cellOf(0) != 1 || cellOf(key.level) > 2) return 0;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    const int baseChunkX = (originX >> 4) - 1, baseChunkZ = (originZ >> 4) - 1;
    const int side = kCells * cell / 16 + 2;
    std::lock_guard<std::mutex> lock(realMutex_);
    std::uint64_t hash = 0xcbf29ce484222325ull;
    bool any = false;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            any = any || it != realChunks_.end();
            const std::uint64_t version = it == realChunks_.end() ? 0 : it->second->version;
            hash = (hash ^ version) * 0x100000001b3ull;
        }
    }
    return any ? hash : 0;
}

void LodRenderer::markTilesForChunk(ChunkPos pos) {
    const int cx0 = pos.x * 16, cz0 = pos.z * 16;
    for (auto& [key, tile] : tiles_) {
        if (cellOf(key.level) > kMaxRealCell) continue;
        const int cell = cellOf(key.level);
        const int tileBlocks = kCells * cell;
        const int ox = key.tx * tileBlocks, oz = key.tz * tileBlocks;
        // The tile's columns and its one-cell ring can reach a chunk one chunk before and after its corner.
        if (cx0 + 16 <= ox - 16 || cx0 >= ox + tileBlocks + 16) continue;
        if (cz0 + 16 <= oz - 16 || cz0 >= oz + tileBlocks + 16) continue;
        tile.staleReal = true;
    }
}

void LodRenderer::trimRealChunks(double camX, double camZ) {
    std::lock_guard<std::mutex> lock(realMutex_);
    if (realChunks_.size() <= kKeepRealSummaries) return;
    std::vector<std::pair<double, ChunkPos>> byDistance;
    byDistance.reserve(realChunks_.size());
    for (const auto& [pos, summary] : realChunks_) {
        const double dx = static_cast<double>(pos.x) * 16.0 + 8.0 - camX;
        const double dz = static_cast<double>(pos.z) * 16.0 + 8.0 - camZ;
        byDistance.emplace_back(dx * dx + dz * dz, pos);
    }
    // The furthest first; the tiles being made hold their own copies of the summaries they gathered, so one let go here
    // only means the tile made next at that place falls back to the predicted surface.
    std::sort(byDistance.begin(), byDistance.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [distance, pos] : byDistance) {
        if (realChunks_.size() <= kKeepRealSummaries) break;
        realChunks_.erase(pos);
    }
}

void LodRenderer::submitRealChunk(ChunkPos pos, worldgen::LodSummaryPtr summary) {
    if (!summary) return;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        const auto it = realChunks_.find(pos);
        if (it != realChunks_.end() && it->second->version >= summary->version) return;  // an older job came back late
        realChunks_[pos] = std::move(summary);
    }
    markTilesForChunk(pos);
}

bool LodRenderer::hasRealChunk(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(realMutex_);
    return realChunks_.find(pos) != realChunks_.end();
}

void LodRenderer::removeRealChunk(ChunkPos pos) {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        if (realChunks_.erase(pos) == 0) return;
    }
    markTilesForChunk(pos);
}

void LodRenderer::clearRealChunks() {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        realChunks_.clear();
    }
    for (auto& [key, tile] : tiles_) {
        if (cellOf(key.level) <= kMaxRealCell) tile.staleReal = true;
    }
}

// ---- measuring ----------------------------------------------------------------------------------------------------------------------------------------------------

LodRenderer::Bench LodRenderer::bench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads) {
    LodSettings s;
    s.enabled = true;
    s.radiusChunks = std::clamp(radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(detail, kLodDetailLow, kLodDetailFull);
    settings_ = s;
    detail_ = detailOf(s.detail);
    const double far = static_cast<double>(s.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double zoneSpan = std::max(1.0, far - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    select(camX, camZ, nearBlocks, far);

    Bench out;
    out.tiles = static_cast<long>(wanted_.size());
    const int side = kCells + 3;
    std::vector<std::unique_ptr<TileBuild>> builds;
    builds.reserve(wanted_.size());
    for (const Wanted& w : wanted_) {
        auto build = std::make_unique<TileBuild>();
        build->level = w.key.level;
        build->tx = w.key.tx;
        build->tz = w.key.tz;
        build->cell = cellOf(w.key.level);
        const double size = tileSize(w.key.level);
        build->originX = static_cast<int>(std::llround(static_cast<double>(w.key.tx) * size));
        build->originZ = static_cast<int>(std::llround(static_cast<double>(w.key.tz) * size));
        build->grid.side = side;
        build->grid.columns.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), worldgen::LodColumn{});
        builds.push_back(std::move(build));
    }
    out.columns = static_cast<long>(builds.size()) * side * side;

    const int bands = std::clamp(threads, 1, 64);
    const auto started = std::chrono::steady_clock::now();
    // The rows of a tile as its bands: every thread takes the next band of the next tile, so all of them are busy to the end.
    std::atomic<std::size_t> nextBand{0};
    std::atomic<double> modeSeconds[3] = {};
    std::atomic<long> modeColumns[3] = {};
    const std::size_t bandsTotal = builds.size() * static_cast<std::size_t>(bands);
    const auto readRows = [&] {
        for (;;) {
            const std::size_t job = nextBand.fetch_add(1);
            if (job >= bandsTotal) return;
            const std::size_t t = job / static_cast<std::size_t>(bands);
            const int b = static_cast<int>(job % static_cast<std::size_t>(bands));
            TileBuild& build = *builds[t];  // (a band writes rows of its own: several jobs hold the same tile at once)
            const int first = side * b / bands, last = side * (b + 1) / bands;
            const worldgen::LodMode mode = modeFor(wanted_[t].distance, wanted_[t].key.level);
            const auto bandStarted = std::chrono::steady_clock::now();
            surface_->gridRows(build.originX, build.originZ, build.cell, kCells, mode, build.grid, first, last - first);
            const double bandSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - bandStarted).count();
            const int slot = mode == worldgen::LodMode::Direct ? 0 : (mode == worldgen::LodMode::Residual ? 1 : 2);
            modeSeconds[slot] = modeSeconds[slot].load() + bandSeconds;
            modeColumns[slot] = modeColumns[slot].load() + static_cast<long>(last - first) * side;
        }
    };
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(bands - 1));
    for (int i = 1; i < bands; ++i) workers.emplace_back(readRows);
    readRows();
    for (std::thread& w : workers) w.join();
    out.readSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    // Then the quads of every tile.
    std::atomic<std::size_t> nextTile{0};
    std::atomic<long> vertices{0};
    const auto makeQuads = [&] {
        for (;;) {
            const std::size_t t = nextTile.fetch_add(1);
            if (t >= builds.size()) return;
            float minY = 0.0f, maxY = 0.0f;
            const std::vector<Vertex> quads = buildColumns(builds[t]->grid, builds[t]->cell, textures_, minY, maxY);
            vertices.fetch_add(static_cast<long>(quads.size()));
        }
    };
    const auto meshStarted = std::chrono::steady_clock::now();
    workers.clear();
    for (int i = 1; i < bands; ++i) workers.emplace_back(makeQuads);
    makeQuads();
    for (std::thread& w : workers) w.join();
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    out.meshSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - meshStarted).count();
    out.vertices = vertices.load();
    for (int i = 0; i < 3; ++i) {
        out.byMode[i] = modeSeconds[i].load();
        out.columnsByMode[i] = modeColumns[i].load();
    }
    wanted_.clear();
    return out;
}

// ---- the GPU's side -----------------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::allocate(std::uint32_t count, int& buffer, std::uint32_t& first) {
    if (count == 0 || count > kVerticesPerBuffer) return false;
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        for (auto it = buffers_[i].free.begin(); it != buffers_[i].free.end(); ++it) {
            if (it->second < count) continue;
            buffer = static_cast<int>(i);
            first = it->first;
            const std::uint32_t left = it->second - count;
            const std::uint32_t at = it->first + count;
            buffers_[i].free.erase(it);
            if (left > 0) buffers_[i].free[at] = left;
            return true;
        }
    }
    Buffer b;
    gl::GenBuffers(1, &b.id);
    gl::BindBuffer(gl::ARRAY_BUFFER, b.id);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(static_cast<std::size_t>(kVerticesPerBuffer) * sizeof(Vertex)), nullptr, gl::DYNAMIC_DRAW);
    b.free[count] = kVerticesPerBuffer - count;
    if (kVerticesPerBuffer == count) b.free.clear();
    buffers_.push_back(std::move(b));
    buffer = static_cast<int>(buffers_.size()) - 1;
    first = 0;
    return true;
}

void LodRenderer::release(int buffer, std::uint32_t first, std::uint32_t count) {
    auto& free = buffers_[static_cast<std::size_t>(buffer)].free;
    auto it = free.emplace(first, count).first;
    const auto next = std::next(it);
    if (next != free.end() && it->first + it->second == next->first) {  // joins the range after it
        it->second += next->second;
        free.erase(next);
    }
    if (it != free.begin()) {
        const auto before = std::prev(it);
        if (before->first + before->second == it->first) {  // and the one before
            before->second += it->second;
            free.erase(it);
        }
    }
}

void LodRenderer::upload(Result&& result) {
    const auto it = tiles_.find(result.key);
    if (it == tiles_.end()) return;  // let go of while it was being made
    Tile& tile = it->second;
    // A real summary under this tile changed while it was made (or a first one arrived): this surface is older than
    // the data now on record, so drop it. The tile keeps its old vertices (if it had any) and is asked for again.
    if (result.realStamp != realStampFor(result.key)) {
        tile.building = false;
        if (tile.state != State::Uploaded) tiles_.erase(it);
        return;
    }
    if (result.dropped) {
        tile.building = false;
        if (tile.state != State::Uploaded) tiles_.erase(it);
        return;
    }
    const bool wasUploaded = tile.state == State::Uploaded;
    const std::uint32_t oldCount = wasUploaded ? tile.count : 0;
    const auto count = static_cast<std::uint32_t>(result.vertices.size());
    int buffer = -1;
    std::uint32_t first = 0;
    if (!allocate(count, buffer, first)) {
        tile.building = false;
        if (!wasUploaded) tiles_.erase(it);  // nothing to draw (or too big for a buffer, which a tile cannot be)
        return;
    }
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(buffer)].id);
    gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(static_cast<std::size_t>(first) * sizeof(Vertex)), static_cast<gl::GLsizeiptr>(count * sizeof(Vertex)),
                      result.vertices.data());
    // The new vertices are in the buffer: the old range can go now, and a rebuild replaces the tile in place without
    // ever leaving a gap in the terrain.
    if (wasUploaded && oldCount > 0) release(tile.buffer, tile.first, oldCount);
    tile.buffer = buffer;
    tile.first = first;
    tile.count = count;
    tile.minY = result.minY;
    tile.maxY = result.maxY;
    tile.state = State::Uploaded;
    tile.building = false;
    tile.realStamp = result.realStamp;
    tile.hybrid = result.hybrid;
    tile.fullReal = result.fullReal;
    tile.realColumns = result.realColumns;
    tile.totalColumns = result.totalColumns;
    if (std::getenv("FALCON_LOD_DEBUG_TILES") != nullptr) {
        falcon::log::line("lod tile level %d (%d,%d): %s, %d/%d real columns, stamp %llu\n", result.key.level, result.key.tx, result.key.tz,
                          result.hybrid ? (result.fullReal ? "full-real" : "partial") : "predicted", result.realColumns, result.totalColumns,
                          static_cast<unsigned long long>(result.realStamp));
    }
    uploadedVertices_ += count;
    if (wasUploaded) uploadedVertices_ -= oldCount;
    else ++uploadedTiles_;
}

void LodRenderer::evict() {
    // Tiles are kept while they may be wanted again, within a budget of vertices (and of tiles, for the book-keeping); the ones not wanted for the longest go first.
    constexpr std::size_t kKeepTiles = 6000;
    constexpr std::size_t kKeepVertices = 12u * 1000u * 1000u;  // 144 MB
    if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) return;
    std::vector<std::pair<std::uint64_t, TileKey>> old;
    for (const auto& [key, tile] : tiles_) {
        if (tile.state == State::Uploaded && tile.lastUsed + 120 < frame_) old.emplace_back(tile.lastUsed, key);
    }
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [used, key] : old) {
        if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) break;
        const Tile& tile = tiles_.at(key);
        release(tile.buffer, tile.first, tile.count);
        uploadedVertices_ -= tile.count;
        --uploadedTiles_;
        tiles_.erase(key);
    }
}

void LodRenderer::update(double camX, double camZ, int nearChunks, double uploadBudgetMs) {
    const auto updateStarted = std::chrono::steady_clock::now();
    ++frame_;
    stats_.tilesBuilding = shared_->building.load();
    stats_.detailCellMin = detail_.cellMin;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        stats_.realSummaries = static_cast<int>(realChunks_.size());
    }
    if (!settings_.enabled) {
        stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
        return;
    }
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Three circles: the exact near one (a little past the real chunks), the corrected middle one
    // (to 45% of the radius) and the rest, which is preliminary and therefore almost free.
    const double zoneSpan = std::max(1.0, maxBlocks - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    shared_->camX = camX;
    shared_->camZ = camZ;
    select(camX, camZ, nearBlocks, maxBlocks);
    // Nearest first. The tiles come out of the quadtree in the order of its rows, and with a limit on how many are being made (below) the ones that came last, which may be the nearest, were
    // asked for last: some tiles next to the player waited for hundreds of far ones in other directions.
    std::stable_sort(wanted_.begin(), wanted_.end(), [](const Wanted& a, const Wanted& b) { return a.distance < b.distance; });

    // Ask for what is missing: first a coarse stand-in a few levels up (cheap, and it fills the view quickly), then the tile itself.
    constexpr int kMaxBuilding = 1500;
    for (const Wanted& w : wanted_) {
        auto it = tiles_.find(w.key);
        if (it != tiles_.end()) {
            it->second.lastUsed = frame_;
            // A real chunk under this tile arrived, changed or went: make it again. The old vertices stay drawn until
            // the new ones are on the GPU (request() with replace), so this is a swap, not a hole.
            if (!it->second.building && it->second.state == State::Uploaded && cellOf(0) == 1 && cellOf(w.key.level) <= kMaxRealCell) {
                // `staleReal` is the hint, but compare the versions too: a rebuild that was dropped (the camera moved
                // on) cleared the hint without changing the vertices, and this tile must still catch up.
                const bool needed = it->second.staleReal || it->second.realStamp != realStampFor(w.key);
                if (needed) {
                    const int zone = zoneOf(w.distance);
                    const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
                    it->second.staleReal = false;
                    request(w.key, zoneBase + 2.0e6 + w.distance, modeFor(w.distance, w.key.level), true);
                }
            }
            continue;
        }
        if (shared_->building.load() >= kMaxBuilding) break;
        // The zones order the queue: near stand-in, near tile, middle stand-in, middle tile, far.
        const int zone = zoneOf(w.distance);
        const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
        const int standInLevel = std::min(w.key.level + 3, topLevel_);
        if (standInLevel > w.key.level) {
            const int shift = standInLevel - w.key.level;
            const TileKey standIn{standInLevel, w.key.tx >> shift, w.key.tz >> shift};
            auto s = tiles_.find(standIn);
            // A coarse stand-in is only there to fill the gap for a moment: the interpolated preliminary surface is the cheapest thing that looks like the place, and it is
            // ready at once. (It is only ever drawn when nothing of the leaf itself exists, see render().)
            if (s == tiles_.end()) request(standIn, zoneBase + w.distance * 0.001, worldgen::LodMode::Approximate);
            else s->second.lastUsed = frame_;
        }
        request(w.key, zoneBase + 2.0e6 + w.distance, modeFor(w.distance, w.key.level));
    }

    // Where the camera will be in two seconds (at most six chunks on): the tiles that place will want that are not there yet are asked for too, after everything the camera wants now.
    {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - lastCamTime_).count();
        if (haveLastCam_ && dt > 1.0e-3 && dt < 0.5) {
            const double blend = std::min(1.0, dt * 4.0);  // (about a quarter of a second to follow a change)
            velocityX_ += ((camX - lastCamX_) / dt - velocityX_) * blend;
            velocityZ_ += ((camZ - lastCamZ_) / dt - velocityZ_) * blend;
        } else if (!haveLastCam_ || dt >= 0.5) {
            velocityX_ = velocityZ_ = 0.0;
        }
        haveLastCam_ = true;
        lastCamX_ = camX;
        lastCamZ_ = camZ;
        lastCamTime_ = now;
        double aheadX = velocityX_ * 2.0, aheadZ = velocityZ_ * 2.0;
        const double length = std::hypot(aheadX, aheadZ);
        if (length > 96.0) aheadX *= 96.0 / length, aheadZ *= 96.0 / length;
        if (length > 6.0) {
            std::vector<Wanted> current = std::move(wanted_);
            select(camX + aheadX, camZ + aheadZ, nearBlocks, maxBlocks);
            std::vector<Wanted> ahead = std::move(wanted_);
            wanted_ = std::move(current);
            for (const Wanted& w : ahead) {
                if (shared_->building.load() >= kMaxBuilding) break;
                if (tiles_.count(w.key) == 0) request(w.key, 9.0e7 + w.distance, modeFor(w.distance, w.key.level));
            }
        }
    }

    // Finished tiles onto the GPU, for no longer than the budget.
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        Result r;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->done.empty()) break;
            // The nearest tile first, not whichever band happened to finish last: the budget is small
            // and the near circle is what must be on the GPU.
            std::size_t best = 0;
            for (std::size_t i = 1; i < shared_->done.size(); ++i) {
                if (shared_->done[i].priority < shared_->done[best].priority) best = i;
            }
            r = std::move(shared_->done[best]);
            if (best + 1 != shared_->done.size()) shared_->done[best] = std::move(shared_->done.back());
            shared_->done.pop_back();
        }
        if (r.epoch == shared_->epoch.load()) upload(std::move(r));
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() > uploadBudgetMs) break;
    }
    if ((frame_ & 31) == 0) {
        evict();
        trimRealChunks(camX, camZ);
    }
    stats_.tilesBuilding = shared_->building.load();
    stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
    stats_.jobCount = shared_->jobCount.load();
    stats_.jobMs = stats_.jobCount > 0 ? shared_->jobMs.load() / static_cast<double>(stats_.jobCount) : 0.0;
    stats_.workers = static_cast<int>(pool_.activeCount());
}

// ---- drawing ------------------------------------------------------------------------------------------------------------------------------------------------------

void LodRenderer::render(const Matrix4f& view, float fovDegrees, float aspect, double camX, double camY, double camZ, int nearChunks, const std::array<float, 3>& fogColor,
                         const std::array<float, 2>& envFog, gl::GLuint lightmapTexture, int fogNearChunks, int holeChunkX, int holeChunkZ, int holeRadius2) {
    const auto drawStarted = std::chrono::steady_clock::now();
    stats_.tilesDrawn = 0;
    stats_.trianglesDrawn = 0;
    stats_.levels = 0;
    stats_.realTilesDrawn = 0;
    stats_.fullRealTilesDrawn = 0;
    stats_.partialRealTilesDrawn = 0;
    stats_.predictedTilesDrawn = 0;
    stats_.realColumnsDrawn = 0;
    stats_.totalColumnsDrawn = 0;
    stats_.realVerticesDrawn = 0;
    stats_.predictedVerticesDrawn = 0;
    stats_.tilesLoaded = uploadedTiles_;
    stats_.megabytes = static_cast<double>(uploadedVertices_) * sizeof(Vertex) / 1048576.0;
    if (!settings_.enabled || wanted_.empty()) {
        stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
        return;
    }

    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Its own depth range: the nearest LOD is about where the chunks end, so the near plane can be far from the eyes, and the ratio stays small.
    const float nearPlane = std::max(2.0f, static_cast<float>(nearBlocks * 0.4));
    const float farPlane = static_cast<float>(maxBlocks * 1.5 + 4096.0);
    const Matrix4f viewProj = perspective(fovDegrees, aspect, nearPlane, farPlane) * view;
    const Frustum frustum = extractFrustum(viewProj);

    std::vector<Draw>& draws = draws_;  // (kept between frames: the draw list is filled without allocating)
    draws.clear();
    // The tiles under `key` that are on the GPU, down to `depth` levels finer (the nearest ones: a tile that is there is not looked under). True if there was any.
    const std::function<bool(const TileKey&, int)> addFinerTiles = [&](const TileKey& key, int depth) -> bool {
        if (key.level == 0 || depth == 0) return false;
        bool any = false;
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) {
                const TileKey child{key.level - 1, key.tx * 2 + a, key.tz * 2 + b};
                const auto it = tiles_.find(child);
                if (it != tiles_.end() && it->second.state == State::Uploaded) {
                    it->second.lastUsed = frame_;  // (kept: it is on the screen)
                    any = true;
                    if (it->second.drawnFrame != frame_) {  // (a stand-in may serve several leaves: each tile is drawn once)
                        it->second.drawnFrame = frame_;
                        draws.push_back({&it->second, child, 0.0f});
                    }
                } else if (addFinerTiles(child, depth - 1)) {
                    any = true;
                }
            }
        }
        return any;
    };
    for (const Wanted& w : wanted_) {
        TileKey key = w.key;
        float bias = 0.0f;
        Tile* tile = nullptr;
        for (;;) {
            const auto it = tiles_.find(key);
            if (it != tiles_.end() && it->second.state == State::Uploaded) {
                tile = &it->second;
                break;
            }
            // A stand-in is only drawn once nothing of this leaf is being made: a coarse tile at the same place, five centimetres off, is a coarser picture of the same ground
            // and the two would change places back and forth while the leaf is built. Until the leaf is there the finer tiles that are stay (addFinerTiles), which is the ground
            // as it was drawn a moment ago.
            if (key == w.key && it != tiles_.end()) break;
            if (key.level >= topLevel_) break;
            // A coarser tile stands in, slightly biased to avoid z-fighting while maintaining true world elevation:
            ++key.level;
            key.tx >>= 1;
            key.tz >>= 1;
            bias = 0.05f;
        }
        // Nothing of this size or coarser is there yet: the finer tiles that are (the leaf was one tile when the camera was somewhere else, and its four were drawn: until the one
        // that replaces them is made they stay, instead of a hole that shows the sky for the length of a build).
        if (tile == nullptr) {
            addFinerTiles(w.key, 3);
            continue;
        }
        if (tile->drawnFrame == frame_) continue;
        tile->drawnFrame = frame_;
        draws.push_back({tile, key, bias});
    }
    // A coarser tile that stands in for a leaf whose own tile is not there yet covers the leaf's brothers too, and they may have their tiles: both were drawn, nearly in the same plane (the
    // coarse one 0.05 lower), and the two fought over every pixel (flicker, and the coarse hills showing through the fine ground). A tile with a tile above it is not drawn: the area changes
    // from the coarse tile to the fine ones when all of them are there.
    {
        chosen_.clear();
        for (const Draw& d : draws) chosen_.insert(d.key);
        std::erase_if(draws, [&](const Draw& d) {
            TileKey up = d.key;
            while (up.level < topLevel_) {
                ++up.level;
                up.tx >>= 1;
                up.tz >>= 1;
                if (chosen_.count(up) != 0) return true;
            }
            return false;
        });
        chosen_.clear();
    }
    std::sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) { return a.tile->buffer < b.tile->buffer; });

    program_.use();
    models_.bindTextures(0);  // the block picture pages on units 0..7, the light map on unit 9 (as the chunks' shader has them)
    for (int i = 0; i < BlockModels::kMaxPages; ++i) gl::Uniform1i(uTex_[static_cast<std::size_t>(i)], i);
    gl::ActiveTexture(gl::TEXTURE0 + 9);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTexture);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::Uniform1i(uLightmap_, 9);
    gl::UniformMatrix4fv(uViewProj_, 1, 0, viewProj.m.data());
    const auto [fogStart, fogEnd] = fogRange(settings_.radiusChunks, fogNearChunks >= 0 ? fogNearChunks : nearChunks);  // (a zoom's chunks reach further: the haze starts where they end)
    gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    gl::Uniform2f(uFogRange_, fogStart, fogEnd);
    gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::Uniform2f(uHoleOrigin_, static_cast<float>(holeChunkX * 16 - camX), static_cast<float>(holeChunkZ * 16 - camZ));
    gl::Uniform1f(uHoleRadius2_, holeRadius2 >= 0 ? static_cast<float>(holeRadius2) : -1.0f);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(1);
    gl::Disable(gl::CULL_FACE);  // (the edge walls and the far sides of valleys are seen from either side)
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(vao_);
    int bound = -1;
    int levelsSeen = 0;
    for (const Draw& d : draws) {
        const float size = static_cast<float>(tileSize(d.key.level));
        const double ox = static_cast<double>(d.key.tx) * static_cast<double>(size), oz = static_cast<double>(d.key.tz) * static_cast<double>(size);
        const float rx = static_cast<float>(ox - camX), rz = static_cast<float>(oz - camZ);
        const float ry = static_cast<float>(-camY) - d.bias;
        if (!frustum.mayContain({rx, d.tile->minY + ry, rz}, {rx + size, d.tile->maxY + ry, rz + size})) continue;
        gl::BindVertexArray(vao_);
        if (d.tile->buffer != bound) {
            bound = d.tile->buffer;
            gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(bound)].id);
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
            gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(8));
        }
        gl::Uniform3f(uOffset_, rx, ry, rz);
        gl::Uniform1f(uCell_, static_cast<float>(cellOf(d.key.level)));
        const std::uint32_t quads = d.tile->count / 4;
        if (gl::drawElementsBaseVertexAvailable()) {
            gl::DrawElementsBaseVertex(gl::TRIANGLES, static_cast<gl::GLsizei>(quads * 6), gl::UNSIGNED_INT, nullptr, static_cast<gl::GLint>(d.tile->first));
        } else {
            // OpenGL 3.1 fallback: move the two attribute pointers to this tile's first vertex.
            const auto offset = static_cast<std::ptrdiff_t>(d.tile->first) * static_cast<std::ptrdiff_t>(sizeof(Vertex));
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), reinterpret_cast<const void*>(offset));
            gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(offset + 8));
            gl::DrawElements(gl::TRIANGLES, static_cast<gl::GLsizei>(quads * 6), gl::UNSIGNED_INT, nullptr);
        }
        ++stats_.tilesDrawn;
        stats_.trianglesDrawn += static_cast<long>(quads) * 2;
        if (d.tile->realColumns > 0) {
            ++stats_.realTilesDrawn;
            if (d.tile->fullReal) ++stats_.fullRealTilesDrawn;
            else ++stats_.partialRealTilesDrawn;
            stats_.realColumnsDrawn += d.tile->realColumns;
            stats_.totalColumnsDrawn += d.tile->totalColumns;
            stats_.realVerticesDrawn += d.tile->count;
        } else {
            ++stats_.predictedTilesDrawn;
            stats_.predictedVerticesDrawn += d.tile->count;
        }
        levelsSeen |= 1 << d.key.level;
    }
    for (int l = 0; l < 31; ++l) stats_.levels += (levelsSeen >> l) & 1;
    gl::BindVertexArray(0);
    stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
}

}  // namespace falcon
