#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

/// Immutable identifier composed of a namespace and path ("<namespace>:<path>") with a precomputed 64-bit hash.
class NamespacedId {
public:
    /// Default-constructs an empty, invalid identifier.
    NamespacedId() = default;

    /// Constructs an identifier from "namespace:path" or a bare path using the default namespace.
    /// An empty input produces an empty identifier.
    /// @param full Combined identifier text.
    explicit NamespacedId(std::string_view full);

    /// Constructs an identifier from separate namespace and path components.
    /// @param ns Namespace component (for example "minecraft").
    /// @param path Path component (for example "stone").
    NamespacedId(std::string_view ns, std::string_view path);

    /// Strictly parses an identifier string, rejecting empty components or multiple colons.
    /// @param full Input string in "<namespace>:<path>" or "<path>" form.
    /// @param defaultNamespace Fallback namespace applied when no colon is present; must be non-empty.
    /// @return Parsed NamespacedId when valid, or std::nullopt otherwise.
    [[nodiscard]] static std::optional<NamespacedId> tryParse(std::string_view full,
                                                              std::string_view defaultNamespace = "minecraft");

    /// Reports whether both namespace and path are empty.
    [[nodiscard]] bool empty() const { return m_ns.empty() && m_path.empty(); }

    /// Reports whether both namespace and path are non-empty and contain no embedded colons.
    [[nodiscard]] bool isValid() const;

    /// Returns the namespace component view.
    [[nodiscard]] std::string_view namespaceStr() const { return m_ns; }

    /// Returns the path component view.
    [[nodiscard]] std::string_view path() const { return m_path; }

    /// Formats the combined "<namespace>:<path>" representation, or an empty string when empty().
    [[nodiscard]] std::string full() const;

    /// Returns the precomputed 64-bit FNV-1a hash of the identifier.
    [[nodiscard]] uint64_t hash() const { return m_hash; }

    bool operator==(const NamespacedId& other) const;
    bool operator!=(const NamespacedId& other) const;
    bool operator<(const NamespacedId& other) const;

private:
    std::string m_ns;
    std::string m_path;
    uint64_t m_hash = 0u;

    /// Computes a 64-bit FNV-1a hash over "<ns>:<path>".
    static uint64_t computeHash(std::string_view ns, std::string_view path);
};

namespace std {
template <> struct hash<NamespacedId> {
    size_t operator()(const NamespacedId& id) const noexcept { return static_cast<size_t>(id.hash()); }
};
} // namespace std
