#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <thread>

#include <glm/vec3.hpp>

#include "../src/thread/ThreadPool.h"
#include "../src/world/World.h"

namespace {
[[noreturn]] void fail(const char* message) {
    std::cerr << "[light_sealed_room_border_test] FAIL: " << message << '\n';
    std::cerr.flush();
    std::_Exit(EXIT_FAILURE);
}

int floorDiv(const int value, const int divisor) {
    return (value >= 0) ? (value / divisor) : ((value - divisor + 1) / divisor);
}

int positiveMod(const int value, const int divisor) {
    const int remainder = value % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}

Chunk* chunkAtCoord(World& world, const int chunkX, const int chunkZ) {
    const auto it = world.getActiveChunks().find(World::chunkKey(chunkX, chunkZ));
    if (it == world.getActiveChunks().end() || !it->second) {
        return nullptr;
    }
    return it->second.get();
}

Chunk* chunkAt(World& world, const int wx, const int wz) {
    return chunkAtCoord(world, floorDiv(wx, Chunk::SIZE_X), floorDiv(wz, Chunk::SIZE_Z));
}

bool tickUntil(World& world, const glm::vec3& playerPos, const int maxFrames, const std::function<bool()>& predicate) {
    for (int frame = 0; frame < maxFrames; ++frame) {
        world.update(playerPos);
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

uint8_t sunlightAt(World& world, const int wx, const int wy, const int wz) {
    Chunk* chunk = chunkAt(world, wx, wz);
    if (!chunk) {
        return 200;
    }
    return chunk->getSunlight(positiveMod(wx, Chunk::SIZE_X), wy, positiveMod(wz, Chunk::SIZE_Z));
}

uint8_t blockLightAt(World& world, const int wx, const int wy, const int wz) {
    Chunk* chunk = chunkAt(world, wx, wz);
    if (!chunk) {
        return 200;
    }
    return chunk->getBlockLight(positiveMod(wx, Chunk::SIZE_X), wy, positiveMod(wz, Chunk::SIZE_Z));
}

/// Builds a sealed stone room whose interior straddles the chunk border at x=16.
/// Sky-light boundary batches are exchanged across that border, so any Y aliasing
/// in the border batch payload shows up as light inside the room.
void buildSealedRoomAcrossChunkBorder(World& world) {
    const BlockID stone = BlockRegistry::requireIdByName("minecraft:stone");
    constexpr int minX = 11;
    constexpr int maxX = 23;
    constexpr int minY = 47;
    constexpr int maxY = 52;
    constexpr int minZ = 3;
    constexpr int maxZ = 15;

    for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
            for (int x = minX; x <= maxX; ++x) {
                const bool shell = x == minX || x == maxX || z == minZ || z == maxZ || y == minY || y == maxY;
                world.setBlock(x, y, z, shell ? stone : RUNTIME_ID_NULL);
            }
        }
    }
}
} // namespace

int main() {
    BlockRegistry::init(nullptr);

    ThreadPool pool(2);
    pool.start();

    World world;
    world.init(20260417, WorldGenerationMode::Superflat);
    world.setRenderDistance(2);
    world.setThreadPool(&pool);

    const glm::vec3 playerPos(16.0f, 55.0f, 8.0f);
    for (int frame = 0; frame < 200; ++frame) {
        world.updateForInitialLoad(playerPos, 1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool chunksLoaded = tickUntil(world, playerPos, 300, [&]() {
        return chunkAtCoord(world, 0, 0) != nullptr && chunkAtCoord(world, 1, 0) != nullptr &&
               chunkAtCoord(world, 2, 0) != nullptr;
    });
    if (!chunksLoaded) {
        fail("required chunks did not load");
    }

    buildSealedRoomAcrossChunkBorder(world);
    world.flushInteractiveLighting(playerPos);

    auto roomIsDark = [&]() {
        for (int y = 48; y <= 51; ++y) {
            for (int z = 4; z <= 14; ++z) {
                for (int x = 12; x <= 22; ++x) {
                    if (sunlightAt(world, x, y, z) != 0) {
                        return false;
                    }
                }
            }
        }
        return true;
    };
    tickUntil(world, playerPos, 400, roomIsDark);

    for (int y = 48; y <= 51; ++y) {
        for (int z = 4; z <= 14; ++z) {
            for (int x = 12; x <= 22; ++x) {
                if (sunlightAt(world, x, y, z) != 0) {
                    std::cerr << "  sunlight leaked at (" << x << ',' << y << ',' << z
                              << ") level=" << static_cast<int>(sunlightAt(world, x, y, z)) << '\n';
                    fail("sealed room straddling a chunk border must not receive skylight");
                }
            }
        }
    }

    // Block-light edits above y=255 must not be aliased onto the y-256 row.
    // Placing a glowstone at y=300 exercises LocalLightChange::y as well.
    constexpr int lampX = 30;
    constexpr int lampY = 300;
    constexpr int lampZ = 8;
    const BlockID glowstone = BlockRegistry::requireIdByName("minecraft:glowstone");
    world.setBlock(lampX, lampY, lampZ, glowstone);
    world.flushInteractiveLighting(playerPos);
    if (BlockStateRegistry::getBlockId(world.getBlock(lampX, lampY, lampZ)) != glowstone) {
        fail("glowstone above y=255 should stay placed");
    }

    const bool lampLit = tickUntil(world, playerPos, 300, [&]() {
        return blockLightAt(world, lampX, lampY, lampZ) > 0;
    });
    if (!lampLit) {
        fail("block light edit above y=255 should light the glowstone voxel");
    }
    if (blockLightAt(world, lampX, lampY - 256, lampZ) != 0) {
        fail("block light edit above y=255 must not alias onto the y-256 row");
    }
    if (sunlightAt(world, 16, 49, 8) != 0 || sunlightAt(world, 15, 49, 8) != 0) {
        fail("chunk border cells of the sealed room must stay dark");
    }

    pool.shutdown();

    std::cout << "[light_sealed_room_border_test] PASS\n";
    return EXIT_SUCCESS;
}
