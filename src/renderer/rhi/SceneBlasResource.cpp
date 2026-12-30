#include "renderer/rhi/SceneBlasResource.h"

#include "renderer/rhi/RhiDevice.h"

#include <algorithm>
#include <utility>

namespace renderer::rt {

std::shared_ptr<SceneBlasResource> SceneBlasResource::create(RhiDevice& device,
                                                             const RhiAccelerationStructureHandle accelerationStructure,
                                                             const RhiBufferHandle storageBuffer,
                                                             const uint64_t deviceAddress, const uint64_t blasBytes,
                                                             std::vector<RhiBufferHandle> retainedBuffers,
                                                             std::vector<RhiMicromapHandle> retainedMicromaps) {
    if (!accelerationStructure.isValid() || !storageBuffer.isValid() || deviceAddress == 0u || blasBytes == 0u) {
        return nullptr;
    }

    std::array<RetainedBufferEntry, kInlineRetainedBufferCapacity> inlineRetainedBuffers{};
    uint32_t inlineRetainedBufferCount = 0u;
    std::vector<RetainedBufferEntry> sortedRetainedBuffers;
    const bool useInlineLookup = retainedBuffers.size() <= kInlineRetainedBufferCapacity;
    if (!useInlineLookup) {
        sortedRetainedBuffers.reserve(retainedBuffers.size());
    }

    for (const RhiBufferHandle buffer : retainedBuffers) {
        const uint64_t identity = packBufferHandle(buffer);
        const uint64_t retainedAddress = device.bufferDeviceAddress(buffer);
        if (!buffer.isValid() ||
            (buffer.index == storageBuffer.index && buffer.generation == storageBuffer.generation) ||
            retainedAddress == 0u) {
            return nullptr;
        }
        if (useInlineLookup) {
            for (uint32_t index = 0u; index < inlineRetainedBufferCount; ++index) {
                if (inlineRetainedBuffers[index].packedHandle == identity) {
                    return nullptr;
                }
            }
            inlineRetainedBuffers[inlineRetainedBufferCount++] = {identity, retainedAddress};
        } else {
            sortedRetainedBuffers.push_back({identity, retainedAddress});
        }
    }

    if (!useInlineLookup) {
        std::sort(sortedRetainedBuffers.begin(), sortedRetainedBuffers.end(),
                  [](const RetainedBufferEntry& left, const RetainedBufferEntry& right) {
                      return left.packedHandle < right.packedHandle;
                  });
        for (std::size_t index = 1u; index < sortedRetainedBuffers.size(); ++index) {
            if (sortedRetainedBuffers[index].packedHandle == sortedRetainedBuffers[index - 1u].packedHandle) {
                return nullptr;
            }
        }
    }

    const auto hasRetainedBuffer = [&](const uint64_t packedHandle) {
        if (useInlineLookup) {
            for (uint32_t index = 0u; index < inlineRetainedBufferCount; ++index) {
                if (inlineRetainedBuffers[index].packedHandle == packedHandle) {
                    return true;
                }
            }
            return false;
        }
        const auto it = std::lower_bound(
            sortedRetainedBuffers.begin(), sortedRetainedBuffers.end(), packedHandle,
            [](const RetainedBufferEntry& entry, const uint64_t target) { return entry.packedHandle < target; });
        return it != sortedRetainedBuffers.end() && it->packedHandle == packedHandle;
    };

    std::vector<uint64_t> seenMicromaps;
    seenMicromaps.reserve(retainedMicromaps.size());
    for (const RhiMicromapHandle micromap : retainedMicromaps) {
        const uint64_t identity = (static_cast<uint64_t>(micromap.generation) << 32u) | micromap.index;
        RhiMicromapDesc desc;
        if (!micromap.isValid() ||
            std::find(seenMicromaps.begin(), seenMicromaps.end(), identity) != seenMicromaps.end() ||
            !device.getMicromapDesc(micromap, desc)) {
            return nullptr;
        }
        seenMicromaps.push_back(identity);
        if (!hasRetainedBuffer(packBufferHandle(desc.buffer))) {
            return nullptr;
        }
    }

    return std::shared_ptr<SceneBlasResource>(new SceneBlasResource(
        device, accelerationStructure, storageBuffer, deviceAddress, blasBytes, std::move(retainedBuffers),
        inlineRetainedBuffers, inlineRetainedBufferCount, std::move(sortedRetainedBuffers),
        std::move(retainedMicromaps)));
}

SceneBlasResource::SceneBlasResource(
    RhiDevice& device, const RhiAccelerationStructureHandle accelerationStructure, const RhiBufferHandle storageBuffer,
    const uint64_t deviceAddress, const uint64_t blasBytes, std::vector<RhiBufferHandle> retainedBuffers,
    const std::array<RetainedBufferEntry, kInlineRetainedBufferCapacity> inlineRetainedBuffers,
    const uint32_t inlineRetainedBufferCount, std::vector<RetainedBufferEntry> sortedRetainedBuffers,
    std::vector<RhiMicromapHandle> retainedMicromaps)
    : m_device(&device), m_accelerationStructure(accelerationStructure), m_storageBuffer(storageBuffer),
      m_deviceAddress(deviceAddress), m_blasBytes(blasBytes), m_inlineRetainedBufferCount(inlineRetainedBufferCount),
      m_inlineRetainedBuffers(inlineRetainedBuffers), m_sortedRetainedBuffers(std::move(sortedRetainedBuffers)),
      m_retainedBuffers(std::move(retainedBuffers)), m_retainedMicromaps(std::move(retainedMicromaps)) {
}

std::optional<uint64_t> SceneBlasResource::findOverflowRetainedBufferAddress(const uint64_t packedHandle) const {
    const auto it = std::lower_bound(
        m_sortedRetainedBuffers.begin(), m_sortedRetainedBuffers.end(), packedHandle,
        [](const RetainedBufferEntry& entry, const uint64_t target) { return entry.packedHandle < target; });
    if (it != m_sortedRetainedBuffers.end() && it->packedHandle == packedHandle) {
        return it->deviceAddress;
    }
    return std::nullopt;
}

SceneBlasResource::~SceneBlasResource() {
    m_device->destroyAccelerationStructure(m_accelerationStructure);
    m_device->destroyBuffer(m_storageBuffer);
    for (const RhiMicromapHandle micromap : m_retainedMicromaps) {
        m_device->destroyMicromap(micromap);
    }
    for (const RhiBufferHandle buffer : m_retainedBuffers) {
        m_device->destroyBuffer(buffer);
    }
}

} // namespace renderer::rt
