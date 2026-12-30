#pragma once

#include <vector>
#include <cstdint>
#include <cstddef>

class BitPackedArray {
public:
    BitPackedArray() = default;
    BitPackedArray(size_t count, uint8_t bitsPerEntry);

    // Read the entry at the given index
    [[nodiscard]] uint32_t get(size_t index) const;
    // Read an entry when the caller has already validated the index.
    [[nodiscard]] uint32_t getUnchecked(size_t index) const {
        const size_t bitIndex = index * m_bitsPerEntry;
        const size_t wordIndex = bitIndex / BITS_PER_WORD;
        const size_t bitOffset = bitIndex % BITS_PER_WORD;
        const uint64_t mask = valueMask(m_bitsPerEntry);
        const uint64_t word = m_data[wordIndex];

        if (bitOffset + m_bitsPerEntry > BITS_PER_WORD) {
            const uint64_t nextWord = m_data[wordIndex + 1];
            const uint64_t lowBits = word >> bitOffset;
            const uint64_t highBits = nextWord << (BITS_PER_WORD - bitOffset);
            return static_cast<uint32_t>((lowBits | highBits) & mask);
        }

        return static_cast<uint32_t>((word >> bitOffset) & mask);
    }

    // Write the entry at the given index
    void set(size_t index, uint32_t value);

    // Resize to a new bit width (re-encodes all existing entries)
    void resize(uint8_t newBitsPerEntry);

    // Fill all entries with a value
    void fill(uint32_t value);

    [[nodiscard]] size_t size() const { return m_count; }
    [[nodiscard]] uint8_t bitsPerEntry() const { return m_bitsPerEntry; }
    [[nodiscard]] size_t dataByteSize() const { return m_data.size() * sizeof(uint64_t); }
    [[nodiscard]] size_t allocatedByteSize() const { return m_data.capacity() * sizeof(uint64_t); }

    // Direct access to raw 64-bit words for serialization.
    [[nodiscard]] const uint64_t* rawData() const { return m_data.data(); }
    [[nodiscard]] size_t rawDataWords() const { return m_data.size(); }

    /// Bulk-unpacks all entries sequentially through a mapping callable without per-element
    /// division or bounds checks.
    /// @param out Destination array with capacity for at least size() elements.
    /// @param mapFn Callable mapping each unpacked uint32_t entry value to OutT.
    template <typename OutT, typename MapFn>
    void unpackTo(OutT* out, MapFn&& mapFn) const {
        if (m_count == 0 || m_bitsPerEntry == 0) {
            return;
        }

        const uint64_t* const words = m_data.data();
        const size_t wordCount = m_data.size();

        auto unpackPowerOfTwo = [&](const uint32_t bits, const uint32_t entriesPerWord, const uint64_t mask) {
            const size_t fullWords = m_count / entriesPerWord;
            size_t outIndex = 0;
            for (size_t w = 0; w < fullWords; ++w) {
                uint64_t word = words[w];
                for (uint32_t k = 0; k < entriesPerWord; ++k) {
                    out[outIndex++] = mapFn(static_cast<uint32_t>(word & mask));
                    word >>= bits;
                }
            }
            if (outIndex < m_count) {
                uint64_t word = words[fullWords];
                while (outIndex < m_count) {
                    out[outIndex++] = mapFn(static_cast<uint32_t>(word & mask));
                    word >>= bits;
                }
            }
        };

        switch (m_bitsPerEntry) {
        case 1:
            unpackPowerOfTwo(1u, 64u, 0x1ULL);
            return;
        case 2:
            unpackPowerOfTwo(2u, 32u, 0x3ULL);
            return;
        case 4:
            unpackPowerOfTwo(4u, 16u, 0xFULL);
            return;
        case 8:
            unpackPowerOfTwo(8u, 8u, 0xFFULL);
            return;
        default: break;
        }

        const uint64_t mask = valueMask(m_bitsPerEntry);
        size_t wordIndex = 0;
        uint32_t bitOffset = 0;
        for (size_t i = 0; i < m_count; ++i) {
            uint64_t value = words[wordIndex] >> bitOffset;
            const uint32_t nextBitOffset = bitOffset + m_bitsPerEntry;
            if (nextBitOffset > BITS_PER_WORD) {
                if (wordIndex + 1 < wordCount) {
                    value |= words[wordIndex + 1] << (BITS_PER_WORD - bitOffset);
                }
                ++wordIndex;
                bitOffset = nextBitOffset - BITS_PER_WORD;
            } else if (nextBitOffset == BITS_PER_WORD) {
                ++wordIndex;
                bitOffset = 0;
            } else {
                bitOffset = nextBitOffset;
            }
            out[i] = mapFn(static_cast<uint32_t>(value & mask));
        }
    }

private:
    size_t m_count = 0;
    uint8_t m_bitsPerEntry = 0;
    std::vector<uint64_t> m_data; // 64-bit words for storage

    static constexpr int BITS_PER_WORD = 64;
    [[nodiscard]] static uint8_t normalizeBitsPerEntry(uint8_t bitsPerEntry);
    [[nodiscard]] static size_t wordCountFor(size_t count, uint8_t bitsPerEntry);
    [[nodiscard]] static uint64_t valueMask(uint8_t bitsPerEntry) {
        return bitsPerEntry == 32 ? 0xFFFFFFFFULL : ((1ULL << bitsPerEntry) - 1ULL);
    }
};
