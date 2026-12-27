#include "IdRegistry.h"

#include <limits>

IdRegistry::IdRegistry(const bool reserveNullId) : m_reserveNullId(reserveNullId) {
    if (m_reserveNullId) {
        m_toNamespaced.emplace_back();
    }
}

std::optional<RuntimeId> IdRegistry::tryRegisterId(const NamespacedId& namespacedId) {
    if (!namespacedId.isValid()) {
        return std::nullopt;
    }

    const auto it = m_toRuntime.find(namespacedId);
    if (it != m_toRuntime.end()) {
        return it->second;
    }

    if (m_toNamespaced.size() >= std::numeric_limits<RuntimeId>::max()) {
        return std::nullopt;
    }

    const RuntimeId id = static_cast<RuntimeId>(m_toNamespaced.size());
    m_toNamespaced.push_back(namespacedId);
    m_toRuntime.emplace(namespacedId, id);
    return id;
}

RuntimeId IdRegistry::registerId(const NamespacedId& namespacedId) {
    const std::optional<RuntimeId> registered = tryRegisterId(namespacedId);
    return registered.has_value() ? *registered : RUNTIME_ID_NULL;
}

std::optional<RuntimeId> IdRegistry::tryGetRuntimeId(const NamespacedId& namespacedId) const {
    const auto it = m_toRuntime.find(namespacedId);
    if (it != m_toRuntime.end()) {
        return it->second;
    }
    return std::nullopt;
}

const NamespacedId* IdRegistry::tryGetNamespacedId(const RuntimeId runtimeId) const {
    if (runtimeId >= m_toNamespaced.size()) {
        return nullptr;
    }
    const NamespacedId& entry = m_toNamespaced[runtimeId];
    if (entry.empty()) {
        return nullptr;
    }
    return &entry;
}

bool IdRegistry::contains(const NamespacedId& namespacedId) const {
    return m_toRuntime.find(namespacedId) != m_toRuntime.end();
}

bool IdRegistry::contains(const RuntimeId runtimeId) const {
    return tryGetNamespacedId(runtimeId) != nullptr;
}

size_t IdRegistry::size() const {
    return m_toNamespaced.size();
}

void IdRegistry::reserve(const size_t capacity) {
    m_toNamespaced.reserve(capacity);
    m_toRuntime.reserve(capacity);
}

void IdRegistry::clear() {
    m_toRuntime.clear();
    m_toNamespaced.clear();
    if (m_reserveNullId) {
        m_toNamespaced.emplace_back();
    }
}
