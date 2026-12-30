#ifndef MECRAFT_SCENE_BLAS_RESOURCE_H
#define MECRAFT_SCENE_BLAS_RESOURCE_H

#include "renderer/rhi/RhiHandles.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class RhiDevice;

namespace renderer::rt {

/// Owns one compacted bottom-level acceleration structure and resources that must share its visible lifetime.
/// Scene TLAS generations retain this object so a replaced producer cannot invalidate referenced device addresses.
class SceneBlasResource final {
public:
    /// Creates one shared BLAS lifetime after validating every native-independent handle and byte count.
    /// @param device Device that owns the acceleration structure and buffers.
    /// @param accelerationStructure Compacted bottom-level acceleration structure.
    /// @param storageBuffer Buffer backing accelerationStructure.
    /// @param deviceAddress Non-zero traversal address published into TLAS instances.
    /// @param blasBytes Exact compacted storage byte count.
    /// @param retainedBuffers Geometry buffers that must remain addressable while the BLAS can be traversed.
    /// @return Shared lifetime object, or nullptr when the descriptor is invalid.
    [[nodiscard]] static std::shared_ptr<SceneBlasResource>
    create(RhiDevice& device, RhiAccelerationStructureHandle accelerationStructure, RhiBufferHandle storageBuffer,
           uint64_t deviceAddress, uint64_t blasBytes, std::vector<RhiBufferHandle> retainedBuffers = {},
           std::vector<RhiMicromapHandle> retainedMicromaps = {});

    ~SceneBlasResource();

    SceneBlasResource(const SceneBlasResource&) = delete;
    SceneBlasResource& operator=(const SceneBlasResource&) = delete;

    [[nodiscard]] RhiAccelerationStructureHandle accelerationStructure() const { return m_accelerationStructure; }
    [[nodiscard]] RhiBufferHandle storageBuffer() const { return m_storageBuffer; }
    [[nodiscard]] uint64_t deviceAddress() const { return m_deviceAddress; }
    [[nodiscard]] uint64_t blasBytes() const { return m_blasBytes; }
    [[nodiscard]] const std::vector<RhiBufferHandle>& retainedBuffers() const { return m_retainedBuffers; }
    [[nodiscard]] const std::vector<RhiMicromapHandle>& retainedMicromaps() const { return m_retainedMicromaps; }

    /// Resolves the immutable device address captured for one retained geometry buffer.
    /// Uses inline storage for small buffer sets (all terrain BLAS instances) and binary search for overflow sets.
    /// @param buffer Exact handle whose lifetime is owned by this shared BLAS resource.
    /// @return Non-zero creation-time address, or no value when the handle is not retained.
    [[nodiscard]] std::optional<uint64_t> retainedBufferDeviceAddress(const RhiBufferHandle buffer) const {
        if (!buffer.isValid()) {
            return std::nullopt;
        }
        const uint64_t packed = packBufferHandle(buffer);
        for (uint32_t index = 0u; index < m_inlineRetainedBufferCount; ++index) {
            if (m_inlineRetainedBuffers[index].packedHandle == packed) {
                return m_inlineRetainedBuffers[index].deviceAddress;
            }
        }
        if (!m_sortedRetainedBuffers.empty()) {
            return findOverflowRetainedBufferAddress(packed);
        }
        return std::nullopt;
    }

private:
    struct RetainedBufferEntry {
        uint64_t packedHandle = 0u;
        uint64_t deviceAddress = 0u;
    };

    static constexpr std::size_t kInlineRetainedBufferCapacity = 4u;

    [[nodiscard]] static constexpr uint64_t packBufferHandle(const RhiBufferHandle buffer) {
        return (static_cast<uint64_t>(buffer.generation) << 32u) | buffer.index;
    }

    SceneBlasResource(RhiDevice& device, RhiAccelerationStructureHandle accelerationStructure,
                      RhiBufferHandle storageBuffer, uint64_t deviceAddress, uint64_t blasBytes,
                      std::vector<RhiBufferHandle> retainedBuffers,
                      std::array<RetainedBufferEntry, kInlineRetainedBufferCapacity> inlineRetainedBuffers,
                      uint32_t inlineRetainedBufferCount, std::vector<RetainedBufferEntry> sortedRetainedBuffers,
                      std::vector<RhiMicromapHandle> retainedMicromaps);

    [[nodiscard]] std::optional<uint64_t> findOverflowRetainedBufferAddress(uint64_t packedHandle) const;

    RhiDevice* m_device = nullptr;
    RhiAccelerationStructureHandle m_accelerationStructure;
    RhiBufferHandle m_storageBuffer;
    uint64_t m_deviceAddress = 0u;
    uint64_t m_blasBytes = 0u;
    uint32_t m_inlineRetainedBufferCount = 0u;
    std::array<RetainedBufferEntry, kInlineRetainedBufferCapacity> m_inlineRetainedBuffers{};
    std::vector<RetainedBufferEntry> m_sortedRetainedBuffers;
    std::vector<RhiBufferHandle> m_retainedBuffers;
    std::vector<RhiMicromapHandle> m_retainedMicromaps;
};

using SceneBlasResourcePtr = std::shared_ptr<const SceneBlasResource>;

} // namespace renderer::rt

#endif // MECRAFT_SCENE_BLAS_RESOURCE_H
