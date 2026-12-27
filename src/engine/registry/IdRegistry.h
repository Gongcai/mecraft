#pragma once

#include "NamespacedId.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

/// Compact dense integer identifier assigned at runtime.
using RuntimeId = uint32_t;
constexpr RuntimeId RUNTIME_ID_NULL = 0;

/// Bidirectional registry mapping NamespacedId values to dense RuntimeId indices.
class IdRegistry {
public:
    /// Constructs a registry.
    /// @param reserveNullId When true, slot 0 (RUNTIME_ID_NULL) is reserved as an empty sentinel so valid entries start
    /// at 1.
    explicit IdRegistry(bool reserveNullId = false);

    /// Registers a valid NamespacedId and returns its assigned RuntimeId (idempotent for existing entries).
    /// @param namespacedId Identifier to register; must satisfy namespacedId.isValid().
    /// @return Assigned RuntimeId, or std::nullopt when namespacedId is invalid.
    [[nodiscard]] std::optional<RuntimeId> tryRegisterId(const NamespacedId& namespacedId);

    /// Registers a NamespacedId and returns its assigned RuntimeId, or RUNTIME_ID_NULL when invalid.
    /// @param namespacedId Identifier to register.
    /// @return Existing or newly assigned RuntimeId.
    RuntimeId registerId(const NamespacedId& namespacedId);

    /// Looks up the RuntimeId assigned to a NamespacedId without ambiguity against RUNTIME_ID_NULL.
    /// @param namespacedId Identifier to query.
    /// @return Assigned RuntimeId, or std::nullopt when not registered.
    [[nodiscard]] std::optional<RuntimeId> tryGetRuntimeId(const NamespacedId& namespacedId) const;

    /// Looks up the NamespacedId stored at a RuntimeId slot.
    /// @param runtimeId Runtime index to resolve.
    /// @return Pointer to the stored NamespacedId, or nullptr when out of range or reserved empty.
    [[nodiscard]] const NamespacedId* tryGetNamespacedId(RuntimeId runtimeId) const;

    /// Reports whether the given NamespacedId is registered.
    [[nodiscard]] bool contains(const NamespacedId& namespacedId) const;

    /// Reports whether the given RuntimeId corresponds to a registered non-empty entry.
    [[nodiscard]] bool contains(RuntimeId runtimeId) const;

    /// Returns the total slot count (including a reserved null slot when configured).
    [[nodiscard]] size_t size() const;

    /// Reserves capacity for both lookup structures.
    /// @param capacity Expected entry count.
    void reserve(size_t capacity);

    /// Removes all entries while preserving the reserveNullId configuration.
    void clear();

private:
    bool m_reserveNullId = false;
    std::unordered_map<NamespacedId, RuntimeId> m_toRuntime;
    std::vector<NamespacedId> m_toNamespaced;
};
