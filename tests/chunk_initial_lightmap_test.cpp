#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

#include "../src/renderer/mesh/ChunkMesher.h"
#include "../src/world/chunk/Chunk.h"
#include "../src/world/gen/TerrainGenerator.h"
#include "../src/world/light/LightCache.h"
#include "../src/world/light/LightSolver.h"

namespace {
[[noreturn]] void fail(const char* message) {
    std::cerr << "[chunk_initial_lightmap_test] FAIL: " << message << '\n';
    std::cerr.flush();
    std::_Exit(EXIT_FAILURE);
}

BlockStateId stateForBlockName(const char* name) {
    return BlockStateRegistry::getDefaultState(BlockRegistry::requireIdByName(name));
}

void testWaterColumnsArePreseeded() {
    Chunk chunk(0, 0);

    for (int y = 70; y <= 72; ++y) {
        chunk.setBlockFast(3, y, 3, stateForBlockName("minecraft:water"));
    }

    chunk.seedInitialLightMap();

    if (chunk.getSunlight(3, 72, 3) != 14) {
        fail("top water voxel should start with attenuated sunlight");
    }
    if (chunk.getSunlight(3, 71, 3) != 13) {
        fail("middle water voxel should keep vertical attenuation");
    }
    if (chunk.getSunlight(3, 70, 3) != 12) {
        fail("lower water voxel should keep vertical attenuation");
    }
}

void testLightSourcesSeedOwnVoxel() {
    Chunk chunk(0, 0);
    chunk.setBlockFast(4, 80, 4, stateForBlockName("minecraft:torch"));

    chunk.seedInitialLightMap();

    if (chunk.getBlockLight(4, 80, 4) == 0) {
        fail("light source voxel should seed block light immediately");
    }
}

void testGlowLichenSeedsPropagatedBlockLight() {
    Chunk chunk(0, 0);
    chunk.setBlockFast(4, 80, 4, stateForBlockName("minecraft:glow_lichen"));

    chunk.seedInitialLightMap();

    if (chunk.getBlockLight(4, 80, 4) != 7) {
        fail("glow lichen should seed its configured block-light level");
    }
}

std::vector<BlockID> snapshotBlocks(const Chunk& chunk) {
    std::vector<BlockID> blocks(Chunk::BLOCK_COUNT);
    chunk.copyBlockIdsTo(blocks.data());
    return blocks;
}

std::vector<uint8_t> snapshotPackedLight(const Chunk& chunk) {
    std::vector<uint8_t> packed(Chunk::BLOCK_COUNT);
    for (int y = 0; y < Chunk::SIZE_Y; ++y) {
        for (int z = 0; z < Chunk::SIZE_Z; ++z) {
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                packed[Chunk::toIndex(x, y, z)] = chunk.getPackedLight(x, y, z);
            }
        }
    }
    return packed;
}

void testGeneratedWaterColumnLight() {
    TerrainGenerator generator;
    constexpr int bedrockLayers = 1;
    constexpr int stoneLayers = 3;
    constexpr int waterLayers = 12;
    constexpr int waterBottomY = bedrockLayers + stoneLayers;
    constexpr int waterTopY = waterBottomY + waterLayers - 1;
    constexpr int sampleX = Chunk::SIZE_X / 2;
    constexpr int sampleZ = Chunk::SIZE_Z / 2;

    TerrainGenerationProfile profile;
    profile.mode = WorldGenerationMode::Superflat;
    profile.flatLayers = {{{bedrockLayers, BlockRegistry::requireIdByName("minecraft:bedrock")},
                           {stoneLayers, BlockRegistry::requireIdByName("minecraft:stone")},
                           {waterLayers, BlockRegistry::requireIdByName("minecraft:water")}}};
    profile.flatLayerCount = static_cast<uint8_t>(profile.flatLayers.size());
    generator.init(20260508U, profile);

    auto chunk = std::make_shared<Chunk>(0, 0);
    generator.generateChunk(*chunk);
    chunk->seedInitialLightMap();
    const BlockID waterId = BlockRegistry::requireIdByName("minecraft:water");
    if (BlockRegistry::getOpacityFast(waterId) != 1) {
        fail("water block definition should expose opacity one to the lighting system");
    }
    for (int y = waterBottomY; y <= waterTopY; ++y) {
        if (BlockStateRegistry::getBlockId(chunk->getBlock(sampleX, y, sampleZ)) != waterId) {
            fail("generated ocean column should contain continuous water down to terrain");
        }

        const uint8_t expectedLayerLight = static_cast<uint8_t>(15 - (waterTopY - y + 1));
        if (chunk->getSunlight(sampleX, y, sampleZ) != expectedLayerLight) {
            fail("every generated superflat water layer should attenuate skylight by one level");
        }
    }

    const int floorY = waterBottomY - 1;
    if (BlockStateRegistry::getBlockId(chunk->getBlock(sampleX, floorY, sampleZ)) !=
        BlockRegistry::requireIdByName("minecraft:stone")) {
        fail("superflat test profile should generate a stone floor below the water");
    }

    const uint8_t expectedBottomWaterLight = static_cast<uint8_t>(15 - waterLayers);
    const CachedBaseLight cachedBase = buildBaseLightFromChunk(*chunk);
    for (int y = waterBottomY; y <= waterTopY; ++y) {
        const uint8_t cachedLayerLight = static_cast<uint8_t>(
            (cachedBase.packed[Chunk::toIndex(sampleX, y, sampleZ)] >> 4) & 0x0F);
        const uint8_t expectedLayerLight = static_cast<uint8_t>(15 - (waterTopY - y + 1));
        if (cachedLayerLight != expectedLayerLight) {
            fail("base-light cache should preserve attenuation at every superflat water layer");
        }
    }

    LightJob job;
    job.chunk = chunk;
    job.blockSnapshot = snapshotBlocks(*chunk);
    job.packedLightSnapshot = snapshotPackedLight(*chunk);
    job.reason = LightDirtyReason::ChunkLoaded;
    const LightResult result = LightSolver::solve(job);
    for (int y = waterBottomY; y <= waterTopY; ++y) {
        const uint8_t solvedLayerLight = static_cast<uint8_t>(
            (result.selfDelta.packedLight[Chunk::toIndex(sampleX, y, sampleZ)] >> 4) & 0x0F);
        const uint8_t expectedLayerLight = static_cast<uint8_t>(15 - (waterTopY - y + 1));
        if (solvedLayerLight != expectedLayerLight) {
            fail("full light solve should preserve attenuation at every generated water layer");
        }
    }
    if (!chunk->replacePackedLight(result.selfDelta.packedLight.data(), result.selfDelta.packedLight.size())) {
        fail("test should apply the complete solved light field before meshing");
    }

    const int floorSection = Chunk::toSubChunkIndex(floorY);
    const SubChunkMeshingSnapshotPtr snapshot = ChunkMesher::captureSubChunkSnapshot(*chunk, floorSection);
    if (!snapshot) {
        fail("mesher should capture the generated submerged floor section");
    }
    const ChunkMeshData mesh = ChunkMesher::buildSubChunkMeshData(*snapshot);
    const float floorTop = static_cast<float>(Chunk::toSubChunkLocalY(floorY) + 1);
    uint8_t maxTopVertexSunlight = 0;
    bool foundTopFace = false;
    for (const BlockVertex& vertex : mesh.opaqueVertices) {
        if (vertex.normal == 0 && vertex.y == floorTop) {
            foundTopFace = true;
            maxTopVertexSunlight = std::max(maxTopVertexSunlight, vertex.sunlight);
        }
    }
    if (!foundTopFace) {
        fail("mesher should emit the exposed top face below generated water");
    }

    const uint8_t expectedVertexSunlight = static_cast<uint8_t>(
        std::lround(static_cast<double>(expectedBottomWaterLight) * (255.0 / 15.0)));
    if (maxTopVertexSunlight != expectedVertexSunlight) {
        fail("submerged floor vertices should carry the attenuated water-column skylight");
    }
}
} // namespace

int main() {
    BlockRegistry::init(nullptr);

    testWaterColumnsArePreseeded();
    testLightSourcesSeedOwnVoxel();
    testGlowLichenSeedsPropagatedBlockLight();
    testGeneratedWaterColumnLight();

    std::cout << "[chunk_initial_lightmap_test] PASS\n";
    return EXIT_SUCCESS;
}
