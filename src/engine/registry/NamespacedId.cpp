#include "NamespacedId.h"

namespace {

/// Returns true when a namespace or path segment is non-empty and contains no colon separator.
bool isValidSegment(const std::string_view segment) {
    return !segment.empty() && segment.find(':') == std::string_view::npos;
}

} // namespace

NamespacedId::NamespacedId(const std::string_view full) {
    if (full.empty()) {
        return;
    }

    const size_t colonPos = full.find(':');
    if (colonPos != std::string_view::npos) {
        m_ns = full.substr(0, colonPos);
        m_path = full.substr(colonPos + 1);
    } else {
        m_ns = "minecraft";
        m_path = full;
    }
    m_hash = computeHash(m_ns, m_path);
}

NamespacedId::NamespacedId(const std::string_view ns, const std::string_view path) : m_ns(ns), m_path(path) {
    if (!m_ns.empty() || !m_path.empty()) {
        m_hash = computeHash(m_ns, m_path);
    }
}

std::optional<NamespacedId> NamespacedId::tryParse(const std::string_view full,
                                                   const std::string_view defaultNamespace) {
    if (full.empty()) {
        return std::nullopt;
    }

    const size_t colonPos = full.find(':');
    if (colonPos == std::string_view::npos) {
        if (!isValidSegment(defaultNamespace) || !isValidSegment(full)) {
            return std::nullopt;
        }
        return NamespacedId(defaultNamespace, full);
    }

    const std::string_view ns = full.substr(0, colonPos);
    const std::string_view path = full.substr(colonPos + 1);
    if (!isValidSegment(ns) || !isValidSegment(path)) {
        return std::nullopt;
    }
    return NamespacedId(ns, path);
}

bool NamespacedId::isValid() const {
    return isValidSegment(m_ns) && isValidSegment(m_path);
}

std::string NamespacedId::full() const {
    if (empty()) {
        return {};
    }
    std::string combined;
    combined.reserve(m_ns.size() + 1u + m_path.size());
    combined.append(m_ns);
    combined.push_back(':');
    combined.append(m_path);
    return combined;
}

bool NamespacedId::operator==(const NamespacedId& other) const {
    if (m_hash != other.m_hash) {
        return false;
    }
    return m_ns == other.m_ns && m_path == other.m_path;
}

bool NamespacedId::operator!=(const NamespacedId& other) const {
    return !(*this == other);
}

bool NamespacedId::operator<(const NamespacedId& other) const {
    if (m_ns != other.m_ns) {
        return m_ns < other.m_ns;
    }
    return m_path < other.m_path;
}

uint64_t NamespacedId::computeHash(const std::string_view ns, const std::string_view path) {
    // 64-bit FNV-1a combined hash across "<ns>:<path>".
    uint64_t h = 14695981039346656037ULL;
    for (const char c : ns) {
        h ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        h *= 1099511628211ULL;
    }
    h ^= static_cast<uint64_t>(':');
    h *= 1099511628211ULL;
    for (const char c : path) {
        h ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        h *= 1099511628211ULL;
    }
    return h;
}
