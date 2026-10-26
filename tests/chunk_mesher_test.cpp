#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

#include "../src/renderer/mesh/ChunkMesher.h"
#include "../src/renderer/mesh/MeshBuilderRegistry.h"
#include "../src/world/block/BlockStateRegistry.h"
#include "../src/world/fluid/FluidFlow.h"
#include "../src/world/fluid/FluidState.h"
#include "../src/world/block/PropIndices.h"
#include "../src/world/World.h"

namespace {
int fail(const char* message) {
    std::cerr << "[chunk_mesher_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

BlockStateId stateForBlockId(const BlockID blockId) {
    return blockId == RUNTIME_ID_NULL ? NULL_BLOCK_STATE : BlockStateRegistry::getDefaultState(blockId);
}

BlockStateId stateForBlockName(const char* name) {
    return stateForBlockId(BlockRegistry::requireIdByName(name));
}

/// Converts a halo coordinate in [-1, SIZE] to its packed array index.
/// @param x Halo-local X coordinate.
/// @param y Halo-local Y coordinate.
/// @param z Halo-local Z coordinate.
/// @return The linear index for the 18-cubed halo storage.
std::size_t haloIndex(const int x, const int y, const int z) {
    constexpr int haloSize = SubChunk::SIZE + 2;
    return static_cast<std::size_t>(x + 1) + static_cast<std::size_t>(z + 1) * haloSize +
           static_cast<std::size_t>(y + 1) * haloSize * haloSize;
}

void expandBounds(ChunkMeshData& merged, const glm::vec3& candidateMin, const glm::vec3& candidateMax) {
    if (!merged.hasBounds) {
        merged.hasBounds = true;
        merged.boundsMin = candidateMin;
        merged.boundsMax = candidateMax;
        return;
    }

    merged.boundsMin.x = std::min(merged.boundsMin.x, candidateMin.x);
    merged.boundsMin.y = std::min(merged.boundsMin.y, candidateMin.y);
    merged.boundsMin.z = std::min(merged.boundsMin.z, candidateMin.z);
    merged.boundsMax.x = std::max(merged.boundsMax.x, candidateMax.x);
    merged.boundsMax.y = std::max(merged.boundsMax.y, candidateMax.y);
    merged.boundsMax.z = std::max(merged.boundsMax.z, candidateMax.z);
}

ChunkMeshData buildMeshDataFor(const Chunk& chunk) {
    ChunkMeshData merged;
    for (int scy = 0; scy < Chunk::NUM_SUB_CHUNKS; ++scy) {
        if (ChunkMesher::shouldSkipSubChunk(chunk, scy)) {
            continue;
        }

        const SubChunkMeshingSnapshotPtr snapshot = ChunkMesher::captureSubChunkSnapshot(chunk, scy);
        if (!snapshot) {
            continue;
        }

        ChunkMeshData scMeshData = ChunkMesher::buildSubChunkMeshData(*snapshot);
        const float yOffset = static_cast<float>(scy * SubChunk::SIZE);
        for (auto& vertex : scMeshData.opaqueVertices) {
            vertex.y += yOffset;
        }
        for (auto& vertex : scMeshData.cutoutVertices) {
            vertex.y += yOffset;
        }
        for (auto& vertex : scMeshData.cutoutDistanceVertices) {
            vertex.y += yOffset;
        }
        for (auto& vertex : scMeshData.transparentVertices) {
            vertex.y += yOffset;
        }
        for (auto& vertex : scMeshData.waterVertices) {
            vertex.y += yOffset;
        }

        merged.opaqueVertices.insert(merged.opaqueVertices.end(), scMeshData.opaqueVertices.begin(),
                                     scMeshData.opaqueVertices.end());
        merged.cutoutVertices.insert(merged.cutoutVertices.end(), scMeshData.cutoutVertices.begin(),
                                     scMeshData.cutoutVertices.end());
        merged.cutoutDistanceVertices.insert(merged.cutoutDistanceVertices.end(),
                                             scMeshData.cutoutDistanceVertices.begin(),
                                             scMeshData.cutoutDistanceVertices.end());
        merged.transparentVertices.insert(merged.transparentVertices.end(), scMeshData.transparentVertices.begin(),
                                          scMeshData.transparentVertices.end());
        merged.waterVertices.insert(merged.waterVertices.end(), scMeshData.waterVertices.begin(),
                                    scMeshData.waterVertices.end());
        merged.opaqueFaceCountBeforeGreedy += scMeshData.opaqueFaceCountBeforeGreedy;
        merged.opaqueFaceCountAfterGreedy += scMeshData.opaqueFaceCountAfterGreedy;
        merged.transparentFaceCountBeforeGreedy += scMeshData.transparentFaceCountBeforeGreedy;
        merged.transparentFaceCountAfterGreedy += scMeshData.transparentFaceCountAfterGreedy;
        if (scMeshData.hasBounds) {
            expandBounds(merged, scMeshData.boundsMin + glm::vec3(0.0f, yOffset, 0.0f),
                         scMeshData.boundsMax + glm::vec3(0.0f, yOffset, 0.0f));
        }
    }

    merged.opaqueVertexCount = static_cast<uint32_t>(merged.opaqueVertices.size());
    return merged;
}

bool approxEqual(const float lhs, const float rhs, const float epsilon = 0.001f) {
    return std::fabs(lhs - rhs) <= epsilon;
}

std::size_t snapshotHaloIndex(const int x, const int y, const int z) {
    return static_cast<std::size_t>(x + 1) + static_cast<std::size_t>(z + 1) * SC_HALO_SIZE +
           static_cast<std::size_t>(y + 1) * SC_HALO_SIZE * SC_HALO_SIZE;
}

std::size_t snapshotBorderIndex(const int y, const int xz) {
    return static_cast<std::size_t>(y) + static_cast<std::size_t>(xz) * SubChunk::SIZE;
}

std::vector<const BlockVertex*> collectTopFaceVertices(const ChunkMeshData& meshData, const float minX,
                                                       const float maxX, const float y, const float minZ,
                                                       const float maxZ) {
    std::vector<const BlockVertex*> matches;
    for (const BlockVertex& vertex : meshData.opaqueVertices) {
        if (!approxEqual(vertex.normal, 0.0f) || !approxEqual(vertex.y, y) || vertex.x < minX - 0.001f ||
            vertex.x > maxX + 0.001f || vertex.z < minZ - 0.001f || vertex.z > maxZ + 0.001f) {
            continue;
        }
        matches.push_back(&vertex);
    }
    return matches;
}

std::vector<const BlockVertex*> collectFaceVertices(const std::vector<BlockVertex>& vertices, const float face,
                                                    const float minX, const float maxX, const float minY,
                                                    const float maxY, const float minZ, const float maxZ) {
    std::vector<const BlockVertex*> matches;
    for (const BlockVertex& vertex : vertices) {
        if (!approxEqual(vertex.normal, face) || vertex.x < minX - 0.001f || vertex.x > maxX + 0.001f ||
            vertex.y < minY - 0.001f || vertex.y > maxY + 0.001f || vertex.z < minZ - 0.001f ||
            vertex.z > maxZ + 0.001f) {
            continue;
        }
        matches.push_back(&vertex);
    }
    return matches;
}

void fillSubChunk(Chunk& chunk, const int scy, const BlockID blockId) {
    const int yBase = scy * SubChunk::SIZE;
    for (int y = 0; y < SubChunk::SIZE; ++y) {
        for (int z = 0; z < SubChunk::SIZE; ++z) {
            for (int x = 0; x < SubChunk::SIZE; ++x) {
                chunk.setBlockFast(x, yBase + y, z, stateForBlockId(blockId));
            }
        }
    }

    SubChunk* sc = chunk.getSubChunk(scy);
    if (sc) {
        sc->inferType();
    }
}
} // namespace

int main() {
    BlockRegistry::init(nullptr);

    {
        if (MeshBuilderRegistry::getShapeTag("cube") != MeshBuilderRegistry::CUBE_TAG) {
            return fail("cube shape should resolve to the builtin cube tag");
        }
        if (MeshBuilderRegistry::getShapeTag("cross") != MeshBuilderRegistry::CROSS_TAG) {
            return fail("cross shape should resolve to the builtin cross tag");
        }
        if (MeshBuilderRegistry::getShapeTag("torch") == MeshBuilderRegistry::INVALID_TAG) {
            return fail("torch shape alias should be registered");
        }
        if (MeshBuilderRegistry::getShapeTag("water") == MeshBuilderRegistry::INVALID_TAG) {
            return fail("water shape alias should be registered");
        }
        if (MeshBuilderRegistry::getShapeTag("block_entity") != MeshBuilderRegistry::BLOCK_ENTITY_TAG) {
            return fail("block_entity shape should resolve to the builtin block entity tag");
        }
        if (MeshBuilderRegistry::getShapeTag("face_plane") != MeshBuilderRegistry::FACE_PLANE_TAG) {
            return fail("face_plane shape should resolve to the builtin face plane tag");
        }
        if (MeshBuilderRegistry::getBuilder(MeshBuilderRegistry::CROSS_TAG) == nullptr) {
            return fail("cross shape should resolve to a mesh builder");
        }
        if (MeshBuilderRegistry::getBuilder(MeshBuilderRegistry::BLOCK_ENTITY_TAG) == nullptr) {
            return fail("block_entity shape should resolve to a mesh builder");
        }
        if (MeshBuilderRegistry::getBuilder(MeshBuilderRegistry::FACE_PLANE_TAG) == nullptr) {
            return fail("face_plane shape should resolve to a mesh builder");
        }
        if (MeshBuilderRegistry::getShapeTag("redstone_wire") != MeshBuilderRegistry::REDSTONE_WIRE_TAG ||
            MeshBuilderRegistry::getBuilder(MeshBuilderRegistry::REDSTONE_WIRE_TAG) == nullptr) {
            return fail("redstone_wire shape should resolve to the custom wire mesh builder");
        }
        const BlockDef& torchDef = BlockRegistry::get(BlockRegistry::requireIdByName("minecraft:torch"));
        if (torchDef.renderShapeTag != MeshBuilderRegistry::getShapeTag("torch")) {
            return fail("torch block should resolve renderShapeTag through the mesh builder registry");
        }
        const BlockDef& waterDef = BlockRegistry::get(BlockRegistry::requireIdByName("minecraft:water"));
        if (waterDef.renderShapeTag != MeshBuilderRegistry::getShapeTag("water")) {
            return fail("water block should resolve renderShapeTag through the mesh builder registry");
        }
        const BlockDef& chestDef = BlockRegistry::get(BlockRegistry::requireIdByName("minecraft:chest"));
        if (chestDef.renderShapeTag != MeshBuilderRegistry::getShapeTag("block_entity")) {
            return fail("chest block should resolve renderShapeTag through the mesh builder registry");
        }
        const BlockID vine = BlockRegistry::findByName("vine");
        if (vine == RUNTIME_ID_NULL) {
            return fail("vine block should be registered");
        }
        const BlockDef& vineDef = BlockRegistry::get(vine);
        if (vineDef.renderShapeTag != MeshBuilderRegistry::getShapeTag("face_plane")) {
            return fail("vine block should resolve renderShapeTag through the mesh builder registry");
        }
    }

    {
        World world;
        world.init(20260525);
        constexpr int sampleY = 1;
        const BlockStateId generatedNeighbor = world.sampleGeneratedBlock(Chunk::SIZE_X, sampleY, 0);
        const BlockStateId generatedDiagonal = world.sampleGeneratedBlock(Chunk::SIZE_X, sampleY, Chunk::SIZE_Z);
        if (generatedNeighbor == NULL_BLOCK_STATE || generatedDiagonal == NULL_BLOCK_STATE) {
            return fail("snapshot fallback test seed should generate solid missing neighbor samples");
        }

        Chunk center(0, 0);
        center.setBlock(0, sampleY, 0,
                        BlockStateRegistry::getDefaultState(BlockRegistry::requireIdByName("minecraft:stone")));
        const SubChunkMeshingSnapshotPtr snapshot =
            ChunkMesher::captureSubChunkSnapshot(center, 0, nullptr, nullptr, nullptr, nullptr, &world);
        if (!snapshot) {
            return fail("snapshot fallback test should capture a sub-chunk");
        }
        if (snapshot->posXBorder[snapshotBorderIndex(sampleY, 0)] != NULL_BLOCK_STATE) {
            return fail("missing +X neighbor border should be air instead of generated terrain");
        }
        if (snapshot->haloBlocks[snapshotHaloIndex(Chunk::SIZE_X, sampleY, 0)] != NULL_BLOCK_STATE) {
            return fail("missing +X neighbor halo should be air instead of generated terrain");
        }
        if (snapshot->haloBlocks[snapshotHaloIndex(Chunk::SIZE_X, sampleY, Chunk::SIZE_Z)] != NULL_BLOCK_STATE) {
            return fail("missing diagonal neighbor halo should be air instead of generated terrain");
        }

        Chunk posX(1, 0);
        posX.setBlock(0, sampleY, 0, stateForBlockName("minecraft:dirt"));
        const SubChunkMeshingSnapshotPtr snapshotWithNeighbor =
            ChunkMesher::captureSubChunkSnapshot(center, 0, &posX, nullptr, nullptr, nullptr, &world);
        if (!snapshotWithNeighbor) {
            return fail("snapshot fallback test should capture with a held neighbor");
        }
        if (snapshotWithNeighbor->posXBorder[snapshotBorderIndex(sampleY, 0)] != stateForBlockName("minecraft:dirt") ||
            snapshotWithNeighbor->haloBlocks[snapshotHaloIndex(Chunk::SIZE_X, sampleY, 0)] !=
                stateForBlockName("minecraft:dirt")) {
            return fail("held +X neighbor should still be sampled from the job snapshot");
        }
    }

    {
        Chunk chunk(0, 0);
        if (!ChunkMesher::shouldSkipSubChunk(chunk, 0)) {
            return fail("empty sub-chunks should be skipped");
        }

        chunk.setBlock(1, 1, 1, stateForBlockName("minecraft:stone"));
        SubChunk* sc = chunk.getSubChunk(0);
        if (!sc) {
            return fail("editing a block should create the owning sub-chunk");
        }
        if (sc->getType() != SubChunkType::Normal) {
            return fail("partially filled sub-chunks should remain Normal");
        }
        if (ChunkMesher::shouldSkipSubChunk(chunk, 0)) {
            return fail("partially filled sub-chunks should not be skipped");
        }

        chunk.setBlock(2, 1, 1, stateForBlockName("minecraft:dirt"));
        if (sc->getType() != SubChunkType::Normal) {
            return fail("mixed edited sub-chunks should remain Normal");
        }

        chunk.setBlock(1, 1, 1, NULL_BLOCK_STATE);
        chunk.setBlock(2, 1, 1, NULL_BLOCK_STATE);
        if (chunk.getSubChunk(0) != nullptr) {
            return fail("cleared sub-chunks should recycle back to implicit air storage");
        }
        if (!ChunkMesher::shouldSkipSubChunk(chunk, 0)) {
            return fail("air-only sub-chunks should be skipped after runtime edits");
        }
    }

    {
        Chunk center(0, 0);
        Chunk posX(1, 0);
        Chunk negX(-1, 0);
        Chunk posZ(0, 1);
        Chunk negZ(0, -1);
        center.neighbors[0] = &posX;
        center.neighbors[1] = &negX;
        center.neighbors[2] = &posZ;
        center.neighbors[3] = &negZ;
        posX.neighbors[1] = &center;
        negX.neighbors[0] = &center;
        posZ.neighbors[3] = &center;
        negZ.neighbors[2] = &center;

        if (center.getSubChunk(5) != nullptr) {
            return fail("fresh chunk should not eagerly allocate unrelated sub-chunks");
        }
        center.markSubChunkDirty(5);
        if (center.getSubChunk(5) != nullptr) {
            return fail("markSubChunkDirty should not instantiate missing air sub-chunks");
        }

        SubChunk* base = center.getOrCreateSubChunk(2);
        SubChunk* above = center.getOrCreateSubChunk(3);
        SubChunk* east = posX.getOrCreateSubChunk(2);
        SubChunk* south = negZ.getOrCreateSubChunk(2);

        if (base->neighbors[2] != above || above->neighbors[3] != base) {
            return fail("vertical sub-chunk neighbor pointers should be linked on creation");
        }
        if (base->neighbors[0] != east || east->neighbors[1] != base) {
            return fail("horizontal +X sub-chunk neighbor pointers should be linked on creation");
        }
        if (base->neighbors[5] != south || south->neighbors[4] != base) {
            return fail("horizontal -Z sub-chunk neighbor pointers should be linked on creation");
        }
    }

    {
        Chunk center(0, 0);
        Chunk posX(1, 0);
        Chunk negX(-1, 0);
        Chunk posZ(0, 1);
        Chunk negZ(0, -1);
        center.neighbors[0] = &posX;
        center.neighbors[1] = &negX;
        center.neighbors[2] = &posZ;
        center.neighbors[3] = &negZ;
        posX.neighbors[1] = &center;
        negX.neighbors[0] = &center;
        posZ.neighbors[3] = &center;
        negZ.neighbors[2] = &center;

        fillSubChunk(center, 0, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(center, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(center, 2, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(posX, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(negX, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(posZ, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(negZ, 1, BlockRegistry::requireIdByName("minecraft:stone"));

        const SubChunk* centerSolid = center.getSubChunk(1);
        if (!centerSolid || centerSolid->getType() != SubChunkType::Solid) {
            return fail("fully filled opaque cube sub-chunks should infer Solid");
        }
        if (!ChunkMesher::shouldSkipSubChunk(center, 1)) {
            return fail("fully occluded semantic-solid sub-chunks should be skipped");
        }

        posX.setBlock(0, 16, 0, NULL_BLOCK_STATE);
        if (ChunkMesher::shouldSkipSubChunk(center, 1)) {
            return fail("solid sub-chunks with any exposed border should not be skipped");
        }
    }

    {
        Chunk waterChunk(0, 0);
        fillSubChunk(waterChunk, 1, BlockRegistry::requireIdByName("minecraft:water"));
        const SubChunk* water = waterChunk.getSubChunk(1);
        if (!water || water->getType() != SubChunkType::Normal) {
            return fail("uniform transparent sub-chunks should remain Normal");
        }
        if (ChunkMesher::shouldSkipSubChunk(waterChunk, 1)) {
            return fail("uniform transparent sub-chunks should still mesh when exposed");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0,
                       BlockStateRegistry::getDefaultState(BlockRegistry::requireIdByName("minecraft:chest")));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (!meshData.opaqueVertices.empty() || !meshData.cutoutVertices.empty() ||
            !meshData.cutoutDistanceVertices.empty() || !meshData.transparentVertices.empty() ||
            !meshData.waterVertices.empty() || meshData.hasBounds) {
            return fail("chest block entities should not emit terrain mesh geometry");
        }
    }

    {
        Chunk center(0, 0);
        Chunk posX(1, 0);
        Chunk negX(-1, 0);
        Chunk posZ(0, 1);
        Chunk negZ(0, -1);
        Chunk above(0, 0);
        Chunk below(0, 0);

        center.neighbors[0] = &posX;
        center.neighbors[1] = &negX;
        center.neighbors[2] = &posZ;
        center.neighbors[3] = &negZ;
        posX.neighbors[1] = &center;
        negX.neighbors[0] = &center;
        posZ.neighbors[3] = &center;
        negZ.neighbors[2] = &center;

        fillSubChunk(center, 0, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(center, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(center, 2, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(posX, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(negX, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(posZ, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(negZ, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(above, 1, BlockRegistry::requireIdByName("minecraft:stone"));
        fillSubChunk(below, 1, BlockRegistry::requireIdByName("minecraft:stone"));

        SubChunk* centerSubChunk = center.getSubChunk(1);
        if (!centerSubChunk) {
            return fail("center solid sub-chunk should exist");
        }
        centerSubChunk->neighbors[2] = above.getSubChunk(1);
        centerSubChunk->neighbors[3] = below.getSubChunk(1);
        if (above.getSubChunk(1)) {
            above.getSubChunk(1)->neighbors[3] = centerSubChunk;
        }
        if (below.getSubChunk(1)) {
            below.getSubChunk(1)->neighbors[2] = centerSubChunk;
        }

        SubChunkMesh staleMesh;
        staleMesh.opaqueRange.vertexCount = 6;
        staleMesh.hasBounds = true;
        staleMesh.inGlobalPool = true;
        center.setSubChunkMesh(1, staleMesh);
        center.markSubChunkDirty(1);

        if (!ChunkMesher::shouldSkipSubChunk(center, 1)) {
            return fail("fully occluded dirty solid sub-chunk should become skippable");
        }

        center.setSubChunkMesh(1, SubChunkMesh{});
        const SubChunkMesh& clearedMesh = center.getSubChunkMesh(1);
        if (center.isSubChunkDirty(1) || clearedMesh.opaqueRange.vertexCount != 0 || clearedMesh.hasBounds) {
            return fail("skipped dirty sub-chunks should clear stale mesh ranges and bounds");
        }
    }

    {
        Chunk chunk(0, 0);
        const BlockStateId glowstone = stateForBlockName("minecraft:glowstone");
        const BlockStateId lampOff = stateForBlockName("minecraft:redstone_lamp");
        const BlockStateId lampOn =
            BlockStateRegistry::withProperty(lampOff, PropIndices::LIT, PropIndices::LIT_TRUE);
        const BlockStateId stone = stateForBlockName("minecraft:stone");
        chunk.setBlock(1, 32, 1, glowstone);
        chunk.setBlock(4, 32, 1, lampOn);
        chunk.setBlock(7, 32, 1, lampOff);
        chunk.setBlock(10, 32, 1, stone);

        const SubChunkMeshingSnapshotPtr snapshot = ChunkMesher::captureSubChunkSnapshot(chunk, 2);
        if (!snapshot) {
            return fail("analytic-light ownership meshing should capture the populated sub-chunk");
        }
        snapshot->buildRayTracingGeometry = true;
        const ChunkMeshData meshData = ChunkMesher::buildSubChunkMeshData(*snapshot);
        const auto blockHasOwnership = [&](const int blockX, const bool expected) {
            bool matched = false;
            for (const BlockVertex& vertex : meshData.rayTracingOpaqueVertices) {
                const bool insideBlock = vertex.x >= static_cast<float>(blockX) - 0.01f &&
                                         vertex.x <= static_cast<float>(blockX + 1) + 0.01f &&
                                         vertex.y >= -0.01f && vertex.y <= 1.01f && vertex.z >= 0.99f &&
                                         vertex.z <= 2.01f;
                if (!insideBlock) {
                    continue;
                }
                matched = true;
                if (blockVertexAnalyticLightOwnsEmission(vertex) != expected) {
                    return false;
                }
            }
            return matched;
        };
        if (!blockHasOwnership(1, true) || !blockHasOwnership(4, true) || !blockHasOwnership(7, false) ||
            !blockHasOwnership(10, false)) {
            return fail("ray-tracing vertices must encode analytic-light ownership from the concrete block state");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 15, 0, stateForBlockName("minecraft:stone"));
        chunk.recalcHeightMap(0, 0);

        if (chunk.getSubChunk(1) != nullptr) {
            return fail("top air sub-chunks should stay unallocated before any non-default light writes");
        }
        if (chunk.getSunlight(0, 16, 0) != 15) {
            return fail("missing sky-exposed sub-chunks should report implicit full sunlight");
        }
        if (chunk.getPackedLight(0, 16, 0) != 0xF0) {
            return fail("packed light reads should preserve implicit sunlight for missing sub-chunks");
        }

        chunk.setSunlight(0, 16, 0, 15);
        if (chunk.getSubChunk(1) != nullptr) {
            return fail("writing implicit sunlight should not instantiate a sky-only sub-chunk");
        }

        const SubChunkMeshingSnapshotPtr snapshot = ChunkMesher::captureSubChunkSnapshot(chunk, 0);
        if (!snapshot) {
            return fail("sub-chunk snapshot capture should succeed for populated sections");
        }
        if (snapshot->posYLightBorder[0] != 0xF0) {
            return fail("vertical border capture should preserve implicit sky light above missing air sections");
        }

        chunk.setSunlight(0, 16, 0, 14);
        SubChunk* lightOnly = chunk.getSubChunk(1);
        if (!lightOnly || chunk.getSunlight(0, 16, 0) != 14) {
            return fail("non-default sky light writes should materialize and store the affected sub-chunk");
        }
        if (lightOnly->getSunlight(1, 0, 0) != 15) {
            return fail("newly materialized light-only sub-chunks should seed implicit sunlight for untouched voxels");
        }

        chunk.setSunlight(0, 16, 0, 15);
        if (chunk.getSubChunk(1) != nullptr) {
            return fail("light-only sub-chunks should be recycled once sunlight returns to the implicit default");
        }

        chunk.setBlockLight(0, 16, 0, 7);
        lightOnly = chunk.getSubChunk(1);
        if (!lightOnly || lightOnly->getSunlight(1, 0, 0) != 15 || chunk.getBlockLight(0, 16, 0) != 7) {
            return fail("block-light-only sub-chunks should preserve implicit sunlight when materialized");
        }

        chunk.setBlockLight(0, 16, 0, 0);
        if (chunk.getSubChunk(1) != nullptr) {
            return fail("block-light-only sub-chunks should be recycled once lighting returns to implicit defaults");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 1, 0, stateForBlockName("minecraft:stone"));
        chunk.setBlock(0, 33, 0, stateForBlockName("minecraft:stone"));
        chunk.recalcHeightMap(0, 0);

        SubChunk* bottom = chunk.getSubChunk(0);
        SubChunk* top = chunk.getSubChunk(2);
        if (!bottom || !top || bottom->neighbors[2] != nullptr || top->neighbors[3] != nullptr) {
            return fail("non-adjacent solid sub-chunks should not be linked before a middle section exists");
        }

        chunk.setBlockLight(0, 16, 0, 5);
        SubChunk* middle = chunk.getSubChunk(1);
        if (!middle || bottom->neighbors[2] != middle || middle->neighbors[3] != bottom ||
            top->neighbors[3] != middle || middle->neighbors[2] != top) {
            return fail("materialized light-only sub-chunks should wire vertical neighbors while alive");
        }

        chunk.setBlockLight(0, 16, 0, 0);
        if (chunk.getSubChunk(1) != nullptr || bottom->neighbors[2] != nullptr || top->neighbors[3] != nullptr) {
            return fail("recycling a light-only sub-chunk should clear reciprocal vertical neighbor links");
        }
    }

    {
        Chunk left(0, 0);
        Chunk right(1, 0);
        left.neighbors[0] = &right;
        right.neighbors[1] = &left;

        left.setBlock(Chunk::SIZE_X - 1, 63, 8, stateForBlockName("minecraft:stone"));
        right.setBlock(0, 64, 8, stateForBlockName("minecraft:stone"));

        const ChunkMeshData meshData = buildMeshDataFor(left);
        const auto faceVertices = collectTopFaceVertices(meshData, 15.0f, 16.0f, 64.0f, 8.0f, 9.0f);
        if (faceVertices.size() != 6) {
            return fail("expected one top face worth of vertices for boundary AO regression case");
        }

        const bool hasOccludedCorner =
            std::any_of(faceVertices.begin(), faceVertices.end(),
                        [](const BlockVertex* vertex) { return vertex && vertex->ao < 3.0f - 0.001f; });
        if (!hasOccludedCorner) {
            return fail("top-face AO should account for neighbor blocks across chunk and sub-chunk edges");
        }
    }

    {
        Chunk left(0, 0);
        Chunk right(1, 0);
        left.neighbors[0] = &right;
        right.neighbors[1] = &left;

        left.setBlock(Chunk::SIZE_X - 1, 63, 8, stateForBlockName("minecraft:stone"));
        right.setBlockLight(0, 64, 8, 12);

        const ChunkMeshData meshData = buildMeshDataFor(left);
        const auto faceVertices = collectTopFaceVertices(meshData, 15.0f, 16.0f, 64.0f, 8.0f, 9.0f);
        if (faceVertices.size() != 6) {
            return fail("expected one top face worth of vertices for boundary block-light regression case");
        }

        const bool receivedNeighborLight =
            std::any_of(faceVertices.begin(), faceVertices.end(),
                        [](const BlockVertex* vertex) { return vertex && vertex->blockLight > 0.001f; });
        if (!receivedNeighborLight) {
            return fail("top-face block light should sample across chunk and sub-chunk halo positions");
        }
    }

    {
        Chunk chunk(0, 0);
        for (int x = 0; x < 4; ++x) {
            chunk.setBlock(x, 32, 0, stateForBlockName("minecraft:dirt"));
        }

        const ChunkMeshData meshData = buildMeshDataFor(chunk);

        if (meshData.opaqueFaceCountBeforeGreedy != 18) {
            return fail("unexpected raw opaque face count for 4-block strip");
        }
        if (meshData.opaqueFaceCountAfterGreedy >= meshData.opaqueFaceCountBeforeGreedy) {
            return fail("greedy meshing should reduce opaque face count for a flat strip");
        }
        if (meshData.opaqueVertices.size() != static_cast<size_t>(meshData.opaqueFaceCountAfterGreedy) * 6) {
            return fail("opaque vertex count should stay aligned to merged quad count");
        }
        if (meshData.transparentFaceCountBeforeGreedy != 0 || meshData.transparentFaceCountAfterGreedy != 0) {
            return fail("opaque strip should not contribute transparent greedy stats");
        }
        if (!meshData.transparentVertices.empty() || !meshData.cutoutVertices.empty() ||
            !meshData.cutoutDistanceVertices.empty()) {
            return fail("opaque strip should not emit transparent or cutout geometry");
        }
        if (meshData.rayTracingGeometryBuilt || !meshData.rayTracingOpaqueVertices.empty()) {
            return fail("ordinary raster meshing should not allocate ray-tracing geometry");
        }

        const SubChunkMeshingSnapshotPtr rayTracingSnapshot = ChunkMesher::captureSubChunkSnapshot(chunk, 2);
        if (!rayTracingSnapshot) {
            return fail("ray-tracing meshing should capture the populated sub-chunk");
        }
        rayTracingSnapshot->buildRayTracingGeometry = true;
        const ChunkMeshData rayTracingMeshData = ChunkMesher::buildSubChunkMeshData(*rayTracingSnapshot);
        if (!rayTracingMeshData.rayTracingGeometryBuilt ||
            rayTracingMeshData.rayTracingOpaqueVertices.size() !=
                static_cast<size_t>(rayTracingMeshData.opaqueFaceCountBeforeGreedy) * 6u) {
            return fail("ray-tracing opaque geometry should retain one quad per visible voxel face");
        }
        if (rayTracingMeshData.rayTracingOpaqueVertices.size() <= rayTracingMeshData.opaqueVertices.size()) {
            return fail("ray-tracing opaque geometry should remain independent from raster greedy merging");
        }
        constexpr float maxUnitFaceSpan = 1.0f + 2.0f / 1024.0f + 0.0001f;
        for (size_t firstVertex = 0; firstVertex < rayTracingMeshData.rayTracingOpaqueVertices.size();
             firstVertex += 6u) {
            glm::vec3 minimum(std::numeric_limits<float>::max());
            glm::vec3 maximum(std::numeric_limits<float>::lowest());
            const int face = rayTracingMeshData.rayTracingOpaqueVertices[firstVertex].normal;
            const uint8_t faceSunlight = rayTracingMeshData.rayTracingOpaqueVertices[firstVertex].sunlight;
            const uint8_t faceBlockLight = rayTracingMeshData.rayTracingOpaqueVertices[firstVertex].blockLight;
            for (size_t vertexOffset = 0; vertexOffset < 6u; ++vertexOffset) {
                const BlockVertex& vertex = rayTracingMeshData.rayTracingOpaqueVertices[firstVertex + vertexOffset];
                if (vertex.normal != face) {
                    return fail("one ray-tracing voxel quad should have one geometric face normal");
                }
                if (vertex.sunlight != faceSunlight || vertex.blockLight != faceBlockLight || vertex.ao != 3u) {
                    return fail("ray-tracing voxel faces should use constant face light and full geometric AO");
                }
                minimum = glm::min(minimum, glm::vec3(vertex.x, vertex.y, vertex.z));
                maximum = glm::max(maximum, glm::vec3(vertex.x, vertex.y, vertex.z));
            }
            const glm::vec3 span = maximum - minimum;
            if (span.x > maxUnitFaceSpan || span.y > maxUnitFaceSpan || span.z > maxUnitFaceSpan) {
                return fail("ray-tracing voxel quads should never contain a greedily merged edge");
            }
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 15, 0, stateForBlockName("minecraft:stone"));
        chunk.setBlock(0, 16, 0, stateForBlockName("minecraft:stone"));

        const SubChunkMeshingSnapshotPtr lowerSnapshot = ChunkMesher::captureSubChunkSnapshot(chunk, 0);
        const SubChunkMeshingSnapshotPtr upperSnapshot = ChunkMesher::captureSubChunkSnapshot(chunk, 1);
        if (!lowerSnapshot || !upperSnapshot) {
            return fail("cross-section ray-tracing meshing should capture both populated sub-chunks");
        }
        lowerSnapshot->buildRayTracingGeometry = true;
        upperSnapshot->buildRayTracingGeometry = true;
        const ChunkMeshData lowerMesh = ChunkMesher::buildSubChunkMeshData(*lowerSnapshot);
        const ChunkMeshData upperMesh = ChunkMesher::buildSubChunkMeshData(*upperSnapshot);
        if (lowerMesh.opaqueFaceCountBeforeGreedy != 5u || upperMesh.opaqueFaceCountBeforeGreedy != 5u ||
            lowerMesh.rayTracingOpaqueVertices.size() != 30u || upperMesh.rayTracingOpaqueVertices.size() != 30u) {
            return fail("ray-tracing geometry should cull the shared face across a sub-chunk boundary");
        }
    }

    {
        Chunk chunk(0, 0);
        for (int x = 0; x < 4; ++x) {
            chunk.setBlock(x, 32, 0, FluidState::makeWater(0, false));
        }

        const ChunkMeshData meshData = buildMeshDataFor(chunk);

        if (meshData.opaqueFaceCountBeforeGreedy != 0 || meshData.opaqueFaceCountAfterGreedy != 0) {
            return fail("transparent blocks should not enter the opaque greedy path");
        }
        if (meshData.transparentFaceCountBeforeGreedy != 18) {
            return fail("unexpected raw transparent face count for 4-block water strip");
        }
        if (meshData.transparentFaceCountAfterGreedy == 0 ||
            meshData.transparentFaceCountAfterGreedy > meshData.transparentFaceCountBeforeGreedy) {
            return fail("water meshing should report a sane emitted quad count");
        }
        if (meshData.waterVertices.size() != static_cast<size_t>(meshData.transparentFaceCountAfterGreedy) * 6) {
            return fail("water vertex count should stay aligned to merged quad count");
        }
        if (!meshData.transparentVertices.empty()) {
            return fail("water strip should not emit generic transparent geometry");
        }
        const bool hasAnimatedWaterVertex =
            std::any_of(meshData.waterVertices.begin(), meshData.waterVertices.end(), [](const BlockVertex& vertex) {
                return blockVertexAnimated(vertex) && vertex.animationFrameCount >= 32.0f &&
                       vertex.animationFps > 0.0f;
            });
        if (!hasAnimatedWaterVertex) {
            return fail("water vertices should carry animation sampling metadata");
        }
        if (!meshData.cutoutVertices.empty() || !meshData.cutoutDistanceVertices.empty()) {
            return fail("water strip should not emit cutout geometry");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, stateForBlockName("minecraft:glass"));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);

        if (!meshData.opaqueVertices.empty()) {
            return fail("glass must not emit opaque geometry");
        }
        if (meshData.transparentVertices.size() != 36) {
            return fail("isolated glass block should emit six transparent faces");
        }
        const bool allGlassMaterial = std::all_of(
            meshData.transparentVertices.begin(), meshData.transparentVertices.end(), [](const BlockVertex& vertex) {
                return ((vertex.tintPacked >> 8U) & 0x3FU) == DerivativeMaterialIds::STAINED_GLASS;
            });
        if (!allGlassMaterial) {
            return fail("glass transparent vertices should carry stained-glass material id");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, FluidState::makeWater(0, false));
        chunk.setBlock(1, 32, 0, stateForBlockName("minecraft:glass"));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);

        if (meshData.transparentFaceCountBeforeGreedy != 12) {
            return fail("different transparent cube materials should keep both interface faces");
        }
        if (meshData.transparentFaceCountAfterGreedy != meshData.transparentFaceCountBeforeGreedy) {
            return fail("different transparent cube materials must not merge together");
        }
    }

    {
        Chunk leftChunk(0, 0);
        Chunk rightChunk(1, 0);
        leftChunk.neighbors[0] = &rightChunk;
        rightChunk.neighbors[1] = &leftChunk;

        leftChunk.setBlock(Chunk::SIZE_X - 1, 32, 0, FluidState::makeWater(0, false));
        rightChunk.setBlock(0, 32, 0, FluidState::makeWater(0, false));

        const ChunkMeshData meshData = buildMeshDataFor(leftChunk);

        if (meshData.transparentFaceCountBeforeGreedy != 5 || meshData.transparentFaceCountAfterGreedy != 5) {
            return fail("same-water faces across chunk borders should be culled");
        }
        if (meshData.waterVertices.size() != 30) {
            return fail("cross-chunk water culling should leave exactly five faces for one boundary block");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(Chunk::SIZE_X - 1, 32, Chunk::SIZE_Z - 1, FluidState::makeWater(0, false));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        const auto topFaceVertices =
            collectFaceVertices(meshData.waterVertices, 0.0f, 15.0f, 16.0f, 32.0f, 33.0f, 15.0f, 16.0f);
        if (topFaceVertices.size() != 6) {
            return fail("expected one top face worth of vertices for water chunk-corner light regression case");
        }

        const bool hasDarkCorner =
            std::any_of(topFaceVertices.begin(), topFaceVertices.end(),
                        [](const BlockVertex* vertex) { return vertex != nullptr && vertex->sunlight < 250; });
        if (hasDarkCorner) {
            return fail("water top faces at chunk corners should not average missing halo light as darkness");
        }
    }

    {
        Chunk chunk(0, 0);
        Chunk diagonal(1, 1);
        diagonal.setSunlight(0, 33, 0, 6);

        const SubChunkMeshingSnapshotPtr snapshot = ChunkMesher::captureSubChunkSnapshot(
            chunk, 2, nullptr, nullptr, nullptr, nullptr, nullptr, &diagonal, nullptr, nullptr, nullptr);
        if (!snapshot) {
            return fail("corner-light snapshot should be captured");
        }

        if (snapshot->haloLightMap[haloIndex(16, 1, 16)] != 0x60) {
            return fail("diagonal halo light should come from the matching diagonal chunk voxel");
        }
    }

    {
        Chunk chunk(0, 0);
        Chunk east(1, 0);
        Chunk diagonal(1, 1);
        chunk.neighbors[0] = &east;
        east.neighbors[2] = &diagonal;
        if (diagonal.getOrCreateSubChunk(2) == nullptr) {
            return fail("diagonal sub-chunk should be created for dirty-state regression case");
        }
        diagonal.markMeshClean();

        chunk.setBlock(Chunk::SIZE_X - 1, 32, Chunk::SIZE_Z - 1, stateForBlockName("minecraft:stone"));
        if (!diagonal.isSubChunkDirty(2)) {
            return fail("corner block edits should invalidate the corresponding diagonal chunk mesh");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, FluidState::makeWater(0, false));
        chunk.setBlock(1, 32, 0, stateForBlockName("minecraft:tall_grass"));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);

        if (meshData.transparentFaceCountBeforeGreedy != 6 || meshData.transparentFaceCountAfterGreedy != 6) {
            return fail("isolated water block should still contribute six transparent faces");
        }
        if (meshData.waterVertices.empty()) {
            return fail("water should still emit transparent geometry when mixed with cutout blocks");
        }
        if (meshData.cutoutVertices.empty() && meshData.cutoutDistanceVertices.empty()) {
            return fail("tall grass should stay in the cutout pass");
        }
    }

    {
        const BlockID wheat = BlockRegistry::findByName("wheat");
        if (wheat == RUNTIME_ID_NULL) {
            return fail("wheat crop should be registered for meshing");
        }
        const uint16_t ageProperty = BlockStateRegistry::getPropertyNameIndex("age");
        const BlockStateId matureWheat = BlockStateRegistry::getState(
            wheat, std::vector<std::pair<uint16_t, uint16_t>>{
                       {ageProperty, BlockStateRegistry::getPropertyValueIndex(ageProperty, "7")}});

        Chunk chunk(0, 0);
        chunk.setBlock(1, 32, 1, matureWheat);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (!meshData.opaqueVertices.empty() || !meshData.transparentVertices.empty()) {
            return fail("wheat crop should not emit opaque or transparent cube geometry");
        }
        if (meshData.cutoutVertices.size() + meshData.cutoutDistanceVertices.size() != 12) {
            return fail("wheat crop should emit two crossed cutout quads");
        }
    }

    {
        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, FluidState::makeWater(3, false));
        chunk.setBlock(1, 32, 0, FluidState::makeWater(0, false));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        float topMinY = 9999.0f;
        float topMaxY = -9999.0f;
        for (const BlockVertex& vertex : meshData.waterVertices) {
            if (!approxEqual(vertex.normal, 0.0f)) {
                continue;
            }
            topMinY = std::min(topMinY, vertex.y);
            topMaxY = std::max(topMaxY, vertex.y);
        }

        if (topMinY < 32.0f || topMaxY >= 32.95f) {
            return fail("level-3 water should render below full block height");
        }
        if (!(topMinY + 0.01f < topMaxY)) {
            return fail("neighboring water heights should produce a sloped top surface");
        }
    }

    {
        Chunk eastFlowChunk(0, 0);
        eastFlowChunk.setBlock(0, 32, 0, FluidState::makeWater(0, false));
        eastFlowChunk.setBlock(1, 32, 0, FluidState::makeWater(3, false));
        const ChunkMeshData meshData = buildMeshDataFor(eastFlowChunk);
        const auto topFaceVertices =
            collectFaceVertices(meshData.waterVertices, 0.0f, 0.0f, 1.0f, 32.0f, 33.0f, 0.0f, 1.0f);
        if (topFaceVertices.size() < 6) {
            return fail("expected water top-face vertices for flow-direction UV test");
        }
        const bool hasFlowAnimatedTopVertex =
            std::any_of(topFaceVertices.begin(), topFaceVertices.end(), [](const BlockVertex* vertex) {
                return vertex != nullptr && blockVertexAnimated(*vertex) && vertex->animationFrameCount >= 32.0f &&
                       vertex->animationFps >= 8.0f;
            });
        if (!hasFlowAnimatedTopVertex) {
            return fail("flowing water top face should use flow animation metadata after meshing");
        }

        const bool hasEastFlowUv =
            std::any_of(topFaceVertices.begin(), topFaceVertices.end(), [](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->x, 1.0f) && approxEqual(vertex->z, 1.0f) &&
                       approxEqual(vertex->u, 0.0f) && approxEqual(vertex->v, 1.0f);
            });
        if (!hasEastFlowUv) {
            return fail("east-flowing water top face should rotate UVs along the flow direction");
        }
    }

    {
        Chunk fallingChunk(0, 0);
        fallingChunk.setBlock(0, 32, 0, FluidState::makeWater(0, true));
        const ChunkMeshData meshData = buildMeshDataFor(fallingChunk);
        const auto frontFaceVertices =
            collectFaceVertices(meshData.waterVertices, 2.0f, 0.0f, 1.0f, 32.0f, 33.0f, 1.0f, 1.0f);
        if (frontFaceVertices.size() < 6) {
            return fail("expected falling water front-face vertices for flow-direction UV test");
        }

        float minFallingY = frontFaceVertices[0]->y;
        float maxFallingY = frontFaceVertices[0]->y;
        for (const BlockVertex* vertex : frontFaceVertices) {
            if (vertex == nullptr) {
                continue;
            }
            minFallingY = std::min(minFallingY, vertex->y);
            maxFallingY = std::max(maxFallingY, vertex->y);
        }

        const bool hasBottomLowV =
            std::any_of(frontFaceVertices.begin(), frontFaceVertices.end(), [minFallingY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, minFallingY) && approxEqual(vertex->v, 0.0f);
            });
        const bool hasTopHighV =
            std::any_of(frontFaceVertices.begin(), frontFaceVertices.end(), [maxFallingY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, maxFallingY) && approxEqual(vertex->v, 1.0f);
            });
        if (!hasBottomLowV || !hasTopHighV) {
            return fail("falling water front face should keep its vertical UV direction");
        }

        const bool hasFlowAnimation =
            std::any_of(frontFaceVertices.begin(), frontFaceVertices.end(), [](const BlockVertex* vertex) {
                return vertex != nullptr && blockVertexAnimated(*vertex) && vertex->animationFps >= 8.0f;
            });
        if (!hasFlowAnimation) {
            return fail("falling water side face should use flow animation metadata");
        }

        const auto backFaceVertices =
            collectFaceVertices(meshData.waterVertices, 3.0f, 0.0f, 1.0f, 32.0f, 33.0f, 0.0f, 0.0f);
        if (backFaceVertices.size() < 6) {
            return fail("expected falling water back-face vertices for flow-direction UV test");
        }

        float minBackY = backFaceVertices[0]->y;
        float maxBackY = backFaceVertices[0]->y;
        for (const BlockVertex* vertex : backFaceVertices) {
            if (vertex == nullptr) {
                continue;
            }
            minBackY = std::min(minBackY, vertex->y);
            maxBackY = std::max(maxBackY, vertex->y);
        }

        const bool hasBackBottomHighV =
            std::any_of(backFaceVertices.begin(), backFaceVertices.end(), [minBackY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, minBackY) && approxEqual(vertex->v, 1.0f);
            });
        const bool hasBackTopLowV =
            std::any_of(backFaceVertices.begin(), backFaceVertices.end(), [maxBackY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, maxBackY) && approxEqual(vertex->v, 0.0f);
            });
        if (!hasBackBottomHighV || !hasBackTopLowV) {
            return fail("falling water back face should flip vertical UVs to match flow direction");
        }

        const auto rightFaceVertices =
            collectFaceVertices(meshData.waterVertices, 5.0f, 1.0f, 1.0f, 32.0f, 33.0f, 0.0f, 1.0f);
        if (rightFaceVertices.size() < 6) {
            return fail("expected falling water right-face vertices for flow-direction UV test");
        }

        float minRightY = rightFaceVertices[0]->y;
        float maxRightY = rightFaceVertices[0]->y;
        for (const BlockVertex* vertex : rightFaceVertices) {
            if (vertex == nullptr) {
                continue;
            }
            minRightY = std::min(minRightY, vertex->y);
            maxRightY = std::max(maxRightY, vertex->y);
        }

        const bool hasRightBottomHighV =
            std::any_of(rightFaceVertices.begin(), rightFaceVertices.end(), [minRightY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, minRightY) && approxEqual(vertex->v, 1.0f);
            });
        const bool hasRightTopLowV =
            std::any_of(rightFaceVertices.begin(), rightFaceVertices.end(), [maxRightY](const BlockVertex* vertex) {
                return vertex != nullptr && approxEqual(vertex->y, maxRightY) && approxEqual(vertex->v, 0.0f);
            });
        if (!hasRightBottomHighV || !hasRightTopLowV) {
            return fail("falling water side faces should flip vertical UVs to match flow direction");
        }
    }

    {
        Chunk chunk(0, 0);
        const BlockStateId birchLogX = BlockStateRegistry::getState(
            BlockRegistry::requireIdByName("minecraft:birch_log"),
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::AXIS, PropIndices::AXIS_X}});
        chunk.setBlock(0, 32, 0, birchLogX);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        const auto frontFaceVertices =
            collectFaceVertices(meshData.opaqueVertices, 2.0f, 0.0f, 1.0f, 32.0f, 32.0f, 1.0f, 1.0f);

        if (frontFaceVertices.size() != 3) {
            return fail("expected one front-face triangle worth of bottom-edge vertices for rotated log UV test");
        }

        const bool hasSharedU = approxEqual(frontFaceVertices[0]->u, frontFaceVertices[1]->u) ||
                                approxEqual(frontFaceVertices[1]->u, frontFaceVertices[2]->u) ||
                                approxEqual(frontFaceVertices[0]->u, frontFaceVertices[2]->u);
        const bool hasDifferentV = !approxEqual(frontFaceVertices[0]->v, frontFaceVertices[1]->v) ||
                                   !approxEqual(frontFaceVertices[1]->v, frontFaceVertices[2]->v) ||
                                   !approxEqual(frontFaceVertices[0]->v, frontFaceVertices[2]->v);
        if (!hasSharedU || !hasDifferentV) {
            return fail("x-axis log bark should rotate front-face UVs so texture direction follows the log axis");
        }
    }

    {
        constexpr float kTorchHeight = 10.0f / 16.0f;
        constexpr float kTorchHalfWidth = 1.0f / 16.0f;
        constexpr float kTorchTopU0 = 7.0f / 16.0f;
        constexpr float kTorchTopU1 = 9.0f / 16.0f;
        constexpr float kTorchTopV0 = 1.0f - 8.0f / 16.0f;
        constexpr float kTorchTopV1 = 1.0f - 6.0f / 16.0f;

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0,
                       BlockStateRegistry::getDefaultState(BlockRegistry::requireIdByName("minecraft:torch")));

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutVertices.size() != 36) {
            return fail("floor torch should emit the rebuilt torch template in the cutout pass");
        }

        float minY = meshData.cutoutVertices.front().y;
        float maxY = meshData.cutoutVertices.front().y;
        for (const BlockVertex& vertex : meshData.cutoutVertices) {
            if (vertex.normal < 0.0f || vertex.normal > 5.0f) {
                return fail("torch template should use regular face normals instead of cross markers");
            }
            minY = std::min(minY, vertex.y);
            maxY = std::max(maxY, vertex.y);
        }
        if (!approxEqual(minY, 32.0f) || !approxEqual(maxY, 33.0f)) {
            return fail("floor torch planes should span the full texture height after rebuild");
        }

        float minU = meshData.cutoutVertices.front().u;
        float maxU = meshData.cutoutVertices.front().u;
        float minV = meshData.cutoutVertices.front().v;
        float maxV = meshData.cutoutVertices.front().v;
        for (const BlockVertex& vertex : meshData.cutoutVertices) {
            minU = std::min(minU, vertex.u);
            maxU = std::max(maxU, vertex.u);
            minV = std::min(minV, vertex.v);
            maxV = std::max(maxV, vertex.v);
        }
        if (!approxEqual(minU, 0.0f) || !approxEqual(maxU, 1.0f) || !approxEqual(minV, 0.0f) ||
            !approxEqual(maxV, 1.0f)) {
            return fail("torch planes should sample the full torch texture after rebuild");
        }

        const auto topFaceVertices = collectFaceVertices(
            meshData.cutoutVertices, 0.0f, 0.5f - kTorchHalfWidth, 0.5f + kTorchHalfWidth, 32.0f + kTorchHeight,
            32.0f + kTorchHeight, 0.5f - kTorchHalfWidth, 0.5f + kTorchHalfWidth);
        if (topFaceVertices.size() != 6) {
            return fail("floor torch should keep a 2x2 core top face");
        }
        float topMinV = topFaceVertices.front()->v;
        float topMaxV = topFaceVertices.front()->v;
        float topMinU = topFaceVertices.front()->u;
        float topMaxU = topFaceVertices.front()->u;
        for (const BlockVertex* vertex : topFaceVertices) {
            topMinV = std::min(topMinV, vertex->v);
            topMaxV = std::max(topMaxV, vertex->v);
            topMinU = std::min(topMinU, vertex->u);
            topMaxU = std::max(topMaxU, vertex->u);
        }
        if (!approxEqual(topMinU, kTorchTopU0) || !approxEqual(topMaxU, kTorchTopU1) ||
            !approxEqual(topMinV, kTorchTopV0) || !approxEqual(topMaxV, kTorchTopV1)) {
            return fail("torch core top face should sample the flame cap source texels");
        }
    }

    {
        Chunk chunk(0, 0);
        const BlockStateId northTorch = BlockStateRegistry::getState(
            BlockRegistry::requireIdByName("minecraft:torch"),
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_NORTH}});
        chunk.setBlock(0, 32, 0, northTorch);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutVertices.size() != 36) {
            return fail("wall torch should emit the rebuilt torch template in the cutout pass");
        }

        float minZ = meshData.cutoutVertices.front().z;
        float maxZ = meshData.cutoutVertices.front().z;
        for (const BlockVertex& vertex : meshData.cutoutVertices) {
            minZ = std::min(minZ, vertex.z);
            maxZ = std::max(maxZ, vertex.z);
        }
        if (minZ > 0.2f || maxZ < 1.0f) {
            return fail("north wall torch should lean out from the attached wall boundary after rebuild");
        }
    }

    {
        const BlockID vine = BlockRegistry::findByName("vine");
        const BlockStateId northVine = BlockStateRegistry::getState(
            vine, std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_NORTH}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, northVine);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("north-facing face plane should emit one cutout quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            const uint8_t tintKind = static_cast<uint8_t>((vertex.tintPacked >> 14u) & 0x03u);
            if (!approxEqual(vertex.normal, 3.0f) || tintKind != BlockTintKinds::FOLIAGE || vertex.x < 0.0f ||
                vertex.x > 1.0f || vertex.y < 32.0f || vertex.y > 33.0f ||
                !approxEqual(vertex.z, 1.0f - 1.0f / 128.0f)) {
                return fail("north-facing face plane should hug the attached wall boundary with foliage tint");
            }
        }
    }

    {
        const BlockID pinkPetals = BlockRegistry::findByName("pink_petals");
        const BlockStateId floorPetals = BlockStateRegistry::getDefaultState(pinkPetals);

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, floorPetals);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("floor face plane should emit one cutout quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            if (!approxEqual(vertex.normal, 0.0f) || vertex.x < 0.0f || vertex.x > 1.0f ||
                !approxEqual(vertex.y, 32.0f + 1.0f / 128.0f) || vertex.z < 0.0f || vertex.z > 1.0f) {
                return fail("floor face plane should hug the ground boundary");
            }
        }
    }

    {
        const BlockStateId redstoneWire = BlockStateRegistry::withProperty(
            BlockStateRegistry::getDefaultState(BlockRegistry::requireIdByName("minecraft:redstone_wire")),
            PropIndices::POWER, PropIndices::POWER_15);

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, redstoneWire);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("isolated redstone wire should emit one tinted floor quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            const uint8_t tintKind = static_cast<uint8_t>((vertex.tintPacked >> 14u) & 0x03u);
            const uint8_t tintU = static_cast<uint8_t>((vertex.tintPacked >> 4u) & 0x0fu);
            if (tintKind != BlockTintKinds::REDSTONE || tintU != 15 || !approxEqual(vertex.normal, 0.0f) ||
                !approxEqual(vertex.y, 32.0f + 1.0f / 128.0f)) {
                return fail("redstone wire vertices should encode redstone tint and lie on the floor plane");
            }
        }
    }

    {
        const BlockID blueRedstoneWireBlock = BlockRegistry::requireIdByName("minecraft:blue_redstone_wire");
        const BlockStateId blueRedstoneWire = BlockStateRegistry::withProperty(
            BlockStateRegistry::getDefaultState(blueRedstoneWireBlock), PropIndices::POWER, PropIndices::POWER_15);

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, blueRedstoneWire);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("isolated blue redstone wire should emit one tinted floor quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            const uint8_t tintKind = static_cast<uint8_t>((vertex.tintPacked >> 14u) & 0x03u);
            const uint8_t tintU = static_cast<uint8_t>((vertex.tintPacked >> 4u) & 0x0fu);
            const uint8_t tintV = static_cast<uint8_t>(vertex.tintPacked & 0x0fu);
            if (tintKind != BlockTintKinds::REDSTONE || tintU != 15 || tintV != 1 ||
                !approxEqual(vertex.y, 32.0f + 1.0f / 128.0f)) {
                return fail("blue redstone wire vertices should encode redstone tint color slot");
            }
        }
    }

    {
        const BlockID redstoneWireBlock = BlockRegistry::requireIdByName("minecraft:redstone_wire");
        const BlockStateId ceilingWire = BlockStateRegistry::getState(
            redstoneWireBlock,
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_CEILING},
                                                       {PropIndices::POWER, PropIndices::POWER_15},
                                                       {PropIndices::NORTH, PropIndices::NORTH_NONE},
                                                       {PropIndices::SOUTH, PropIndices::SOUTH_NONE},
                                                       {PropIndices::EAST, PropIndices::EAST_NONE},
                                                       {PropIndices::WEST, PropIndices::WEST_NONE}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, ceilingWire);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("isolated ceiling redstone wire should emit one tinted ceiling quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            const uint8_t tintKind = static_cast<uint8_t>((vertex.tintPacked >> 14u) & 0x03u);
            const uint8_t tintU = static_cast<uint8_t>((vertex.tintPacked >> 4u) & 0x0fu);
            if (tintKind != BlockTintKinds::REDSTONE || tintU != 15 || !approxEqual(vertex.normal, 1.0f) ||
                !approxEqual(vertex.y, 33.0f - 1.0f / 128.0f)) {
                return fail("ceiling redstone wire vertices should encode tint and lie on the ceiling plane");
            }
        }
    }

    {
        const BlockID redstoneWireBlock = BlockRegistry::requireIdByName("minecraft:redstone_wire");
        const BlockStateId northWallWire = BlockStateRegistry::getState(
            redstoneWireBlock,
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_NORTH},
                                                       {PropIndices::POWER, PropIndices::POWER_0},
                                                       {PropIndices::NORTH, PropIndices::NORTH_NONE},
                                                       {PropIndices::SOUTH, PropIndices::SOUTH_NONE},
                                                       {PropIndices::EAST, PropIndices::EAST_NONE},
                                                       {PropIndices::WEST, PropIndices::WEST_NONE}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, northWallWire);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("isolated north-wall redstone wire should emit one tinted wall quad");
        }
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            if (!approxEqual(vertex.normal, 3.0f) || !approxEqual(vertex.z, 1.0f - 1.0f / 128.0f)) {
                return fail("north-wall redstone wire vertices should lie on the north wall plane");
            }
        }
    }

    {
        const BlockStateId northWallWireEast = BlockStateRegistry::getState(
            BlockRegistry::requireIdByName("minecraft:redstone_wire"),
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_NORTH},
                                                       {PropIndices::POWER, PropIndices::POWER_0},
                                                       {PropIndices::NORTH, PropIndices::NORTH_NONE},
                                                       {PropIndices::SOUTH, PropIndices::SOUTH_NONE},
                                                       {PropIndices::EAST, PropIndices::EAST_SIDE},
                                                       {PropIndices::WEST, PropIndices::WEST_NONE}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, northWallWireEast);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("one-sided north-wall redstone wire should emit one wall segment");
        }

        float minX = std::numeric_limits<float>::max();
        float minY = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float maxY = std::numeric_limits<float>::lowest();
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            minX = std::min(minX, vertex.x);
            minY = std::min(minY, vertex.y);
            maxX = std::max(maxX, vertex.x);
            maxY = std::max(maxY, vertex.y);
            if (!approxEqual(vertex.normal, 3.0f) || !approxEqual(vertex.z, 1.0f - 1.0f / 128.0f)) {
                return fail("east north-wall redstone segment should remain on the north wall plane");
            }
            if (approxEqual(vertex.x, 0.5f) && !approxEqual(vertex.v, 0.0f)) {
                return fail("east north-wall redstone segment should map texture length along wall X");
            }
            if (approxEqual(vertex.x, 1.0f) && !approxEqual(vertex.v, 0.5f)) {
                return fail("east north-wall redstone segment should map the texture edge along wall X");
            }
            if (approxEqual(vertex.y, 32.0f) && !approxEqual(vertex.u, 0.0f)) {
                return fail("east north-wall redstone segment should map texture width along wall Y");
            }
            if (approxEqual(vertex.y, 33.0f) && !approxEqual(vertex.u, 1.0f)) {
                return fail("east north-wall redstone segment should keep the texture upright on the wall");
            }
        }
        if (!approxEqual(minX, 0.5f) || !approxEqual(maxX, 1.0f) || !approxEqual(minY, 32.0f) ||
            !approxEqual(maxY, 33.0f)) {
            return fail("east north-wall redstone segment should occupy the horizontal half of the wall face");
        }
    }

    {
        const BlockStateId northWallWireUp = BlockStateRegistry::getState(
            BlockRegistry::requireIdByName("minecraft:redstone_wire"),
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_NORTH},
                                                       {PropIndices::POWER, PropIndices::POWER_0},
                                                       {PropIndices::NORTH, PropIndices::NORTH_SIDE},
                                                       {PropIndices::SOUTH, PropIndices::SOUTH_NONE},
                                                       {PropIndices::EAST, PropIndices::EAST_NONE},
                                                       {PropIndices::WEST, PropIndices::WEST_NONE}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, northWallWireUp);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("upward north-wall redstone wire should emit one wall segment");
        }

        float minX = std::numeric_limits<float>::max();
        float minY = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float maxY = std::numeric_limits<float>::lowest();
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            minX = std::min(minX, vertex.x);
            minY = std::min(minY, vertex.y);
            maxX = std::max(maxX, vertex.x);
            maxY = std::max(maxY, vertex.y);
        }
        if (!approxEqual(minX, 0.0f) || !approxEqual(maxX, 1.0f) || !approxEqual(minY, 32.5f) ||
            !approxEqual(maxY, 33.0f)) {
            return fail("upward north-wall redstone segment should occupy the upper half of the wall face");
        }
    }

    {
        const BlockStateId redstoneWireEast = BlockStateRegistry::getState(
            BlockRegistry::requireIdByName("minecraft:redstone_wire"),
            std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_FLOOR},
                                                       {PropIndices::POWER, PropIndices::POWER_0},
                                                       {PropIndices::NORTH, PropIndices::NORTH_NONE},
                                                       {PropIndices::SOUTH, PropIndices::SOUTH_NONE},
                                                       {PropIndices::EAST, PropIndices::EAST_SIDE},
                                                       {PropIndices::WEST, PropIndices::WEST_NONE}});

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, redstoneWireEast);

        const ChunkMeshData meshData = buildMeshDataFor(chunk);
        if (meshData.cutoutDistanceVertices.size() != 6) {
            return fail("one-sided redstone wire should emit one vanilla-style half segment");
        }

        float minX = std::numeric_limits<float>::max();
        float minZ = std::numeric_limits<float>::max();
        float minU = std::numeric_limits<float>::max();
        float minV = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float maxZ = std::numeric_limits<float>::lowest();
        float maxU = std::numeric_limits<float>::lowest();
        float maxV = std::numeric_limits<float>::lowest();
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            minX = std::min(minX, vertex.x);
            minZ = std::min(minZ, vertex.z);
            minU = std::min(minU, vertex.u);
            minV = std::min(minV, vertex.v);
            maxX = std::max(maxX, vertex.x);
            maxZ = std::max(maxZ, vertex.z);
            maxU = std::max(maxU, vertex.u);
            maxV = std::max(maxV, vertex.v);
        }
        if (!approxEqual(minX, 0.5f) || !approxEqual(maxX, 1.0f) || !approxEqual(minZ, 0.0f) ||
            !approxEqual(maxZ, 1.0f) || !approxEqual(minU, 0.0f) || !approxEqual(maxU, 1.0f) ||
            !approxEqual(minV, 0.0f) || !approxEqual(maxV, 0.5f)) {
            return fail("east redstone wire segment should rotate the half-tile line texture horizontally");
        }
    }

    {
        const BlockID wireContainerBlock = BlockRegistry::requireIdByName("minecraft:wire_container");
        const BlockID redstoneWireBlock = BlockRegistry::requireIdByName("minecraft:redstone_wire");
        const BlockID blueRedstoneWireBlock = BlockRegistry::requireIdByName("minecraft:blue_redstone_wire");
        const BlockDef& redstoneWireDef = BlockRegistry::getFast(redstoneWireBlock);
        const BlockDef& blueRedstoneWireDef = BlockRegistry::getFast(blueRedstoneWireBlock);
        if (redstoneWireDef.redstoneWireChannelId == 0 || blueRedstoneWireDef.redstoneWireChannelId == 0) {
            return fail("wire container meshing test requires registered wire channel ids");
        }

        Chunk chunk(0, 0);
        chunk.setBlock(0, 32, 0, BlockStateRegistry::getDefaultState(wireContainerBlock));

        World world;
        WireContainerParts& parts = world.wireContainerParts().getOrCreate(glm::ivec3(0, 32, 0));
        if (!parts.addPart(WirePart{redstoneWireDef.redstoneWireChannelId, PropIndices::FACING_FLOOR, 15,
                                    WireConnectionBits::AXIS1_POS})) {
            return fail("wire container test should add the red floor part");
        }
        if (!parts.addPart(WirePart{blueRedstoneWireDef.redstoneWireChannelId, PropIndices::FACING_NORTH, 7,
                                    WireConnectionBits::AXIS2_POS})) {
            return fail("wire container test should add the blue north-wall part");
        }

        const SubChunkMeshingSnapshotPtr snapshot =
            ChunkMesher::captureSubChunkSnapshot(chunk, 2, nullptr, nullptr, nullptr, nullptr, &world);
        if (!snapshot || snapshot->wireContainers.size() != 1) {
            return fail("wire container snapshot should capture parts from the world store");
        }

        const ChunkMeshData meshData = ChunkMesher::buildSubChunkMeshData(*snapshot);
        if (meshData.cutoutDistanceVertices.size() != 12) {
            return fail("wire container should render one quad for each stored wire part");
        }

        bool foundRedFloor = false;
        bool foundBlueNorthWall = false;
        for (const BlockVertex& vertex : meshData.cutoutDistanceVertices) {
            const uint8_t tintKind = static_cast<uint8_t>((vertex.tintPacked >> 14u) & 0x03u);
            const uint8_t tintU = static_cast<uint8_t>((vertex.tintPacked >> 4u) & 0x0fu);
            const uint8_t tintV = static_cast<uint8_t>(vertex.tintPacked & 0x0fu);
            if (tintKind != BlockTintKinds::REDSTONE) {
                return fail("wire container parts should render with redstone tint");
            }
            if (tintU == 15 && tintV == 0 && approxEqual(vertex.normal, 0.0f) && approxEqual(vertex.y, 1.0f / 128.0f)) {
                foundRedFloor = true;
            }
            if (tintU == 7 && tintV == 1 && approxEqual(vertex.normal, 3.0f) &&
                approxEqual(vertex.z, 1.0f - 1.0f / 128.0f)) {
                foundBlueNorthWall = true;
            }
        }
        if (!foundRedFloor || !foundBlueNorthWall) {
            return fail("wire container should preserve each part color, power, and face orientation");
        }
    }

    std::cout << "[chunk_mesher_test] PASS\n";
    return EXIT_SUCCESS;
}
