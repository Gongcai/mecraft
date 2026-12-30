#include "UIText.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../font/TextRenderer.h"

namespace {

// Decodes one UTF-8 codepoint at byte offset pos, rejecting overlong encodings, surrogates, and out-of-range values.
// Returns true and writes the sequence byte length to outLength on success; returns false on malformed input.
bool decodeUtf8LengthAt(const std::string& text, const std::size_t pos, std::size_t& outLength) {
    if (pos >= text.size()) {
        return false;
    }
    const auto first = static_cast<unsigned char>(text[pos]);
    if (first < 0x80u) {
        outLength = 1u;
        return true;
    }

    std::uint32_t value = 0u;
    std::uint32_t minimum = 0u;
    std::size_t continuationCount = 0u;
    if ((first & 0xE0u) == 0xC0u) {
        value = first & 0x1Fu;
        minimum = 0x80u;
        continuationCount = 1u;
    } else if ((first & 0xF0u) == 0xE0u) {
        value = first & 0x0Fu;
        minimum = 0x800u;
        continuationCount = 2u;
    } else if ((first & 0xF8u) == 0xF0u) {
        value = first & 0x07u;
        minimum = 0x10000u;
        continuationCount = 3u;
    } else {
        return false;
    }
    if (pos + continuationCount >= text.size()) {
        return false;
    }
    for (std::size_t i = 1u; i <= continuationCount; ++i) {
        const auto byte = static_cast<unsigned char>(text[pos + i]);
        if ((byte & 0xC0u) != 0x80u) {
            return false;
        }
        value = (value << 6u) | (byte & 0x3Fu);
    }
    if (value < minimum || value > 0x10FFFFu || (value >= 0xD800u && value <= 0xDFFFu)) {
        return false;
    }
    outLength = continuationCount + 1u;
    return true;
}

// Truncates text on UTF-8 codepoint boundaries and appends "..." so the result fits within maxWidth pixels.
// Malformed bytes are skipped when building the prefix so measureText never receives invalid UTF-8.
std::string ellipsizeUtf8Text(const std::string& text, const TextRenderer& tr, const float scale,
                             const float maxWidth) {
    if (text.empty() || maxWidth <= 0.0f) {
        return "";
    }
    if (tr.measureText(text, scale).width <= maxWidth) {
        return text;
    }

    std::string validText;
    validText.reserve(text.size());
    std::vector<std::size_t> boundaries;
    boundaries.reserve(text.size());
    std::size_t pos = 0u;
    while (pos < text.size()) {
        std::size_t length = 0u;
        if (decodeUtf8LengthAt(text, pos, length)) {
            validText.append(text, pos, length);
            pos += length;
            boundaries.push_back(validText.size());
        } else {
            ++pos;
        }
    }

    constexpr const char* kEllipsis = "...";
    std::size_t lo = 0u;
    std::size_t hi = boundaries.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        const std::string candidate = validText.substr(0u, boundaries[mid]) + kEllipsis;
        if (tr.measureText(candidate, scale).width <= maxWidth) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }

    if (lo == 0u) {
        return kEllipsis;
    }
    return validText.substr(0u, boundaries[lo - 1u]) + kEllipsis;
}

} // namespace

float UIText::measureTextWidth(const TextRenderer& tr) const {
    if (m_text.empty())
        return 0.0f;
    return tr.measureText(m_text, m_textScale).width;
}

float UIText::measureTextHeight(const TextRenderer& tr) const {
    return tr.measureText(m_text, m_textScale).height;
}

void UIText::setTone(UITextTone tone) {
    m_tone = tone;
    m_hasLocalTextColor = false;
}

void UIText::renderSelf(const UIRenderContext& ctx) const {
    if (m_text.empty() || !ctx.textRenderer)
        return;

    const UIResolvedTextStyle resolved = resolveStyle(ctx);

    float ax = getAbsoluteX(ctx);
    float ay = getAbsoluteY(ctx);
    const float boundsWidth = width * scaleX;
    const float boundsHeight = height * scaleY;

    UIRenderContext textContext = ctx;
    if (m_clipToBounds && width > 0.0f && height > 0.0f) {
        textContext.hasScissor = true;
        textContext.scissor = ctx.uiRectToFramebufferScissor(ax, ay, boundsWidth, boundsHeight);
    }

    const std::string displayText =
        (m_ellipsis && boundsWidth > 0.0f)
            ? ellipsizeUtf8Text(m_text, *ctx.textRenderer, resolved.textScale, boundsWidth)
            : m_text;
    if (displayText.empty()) {
        return;
    }

    // Apply text alignment
    if (m_alignment != TextAlignment::Left) {
        const float tw = ctx.textRenderer->measureText(displayText, resolved.textScale).width;
        if (m_alignment == TextAlignment::Center) {
            ax += (boundsWidth - tw) * 0.5f;
        } else if (m_alignment == TextAlignment::Right) {
            ax += boundsWidth - tw;
        }
    }

    std::array<float, 4> col = resolved.text;
    col[3] *= alpha;

    if (m_shadowEnabled) {
        std::array<float, 4> shadow = resolved.shadow;
        shadow[3] *= alpha;
        ctx.textRenderer->draw(textContext, displayText, ax + resolved.shadowOffsetX, ay + resolved.shadowOffsetY,
                               resolved.textScale, shadow);
    }

    ctx.textRenderer->draw(textContext, displayText, ax, ay, resolved.textScale, col);
}

UITextStyle UIText::resolveBaseStyle(const UIRenderContext& ctx) const {
    UITextStyle style = UIStyleResolver::textStyleFromTheme(ctx.theme, m_tone);
    style.textScale = m_textScale;
    style.shadow = m_shadowColor;
    style.shadowOffsetX = m_shadowOffsetX;
    style.shadowOffsetY = m_shadowOffsetY;
    if (m_hasLocalTextColor) {
        style.text = m_textColor;
    }
    return style;
}

UIResolvedTextStyle UIText::resolveStyle(const UIRenderContext& ctx) const {
    return UIStyleResolver::resolveText(resolveBaseStyle(ctx));
}
