#include "UITextInput.h"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include <glm/vec4.hpp>

#include "../core/UITheme.h"
#include "../font/TextRenderer.h"
#include "../../renderer/rhi/RhiCommandList.h"

namespace {

struct PanelSolidPushConstants {
    glm::vec4 screenRect;
    glm::vec4 rectRadius;
    glm::vec4 color;
};

static_assert(sizeof(PanelSolidPushConstants) == 48u);

constexpr float kTextPadX = 6.0f;
constexpr float kTextScale = 1.0f;
constexpr float kKeyRepeatInitialDelay = 0.45f;
constexpr float kKeyRepeatInterval = 0.045f;
constexpr float kKeyRepeatEpsilon = 1.0e-4f;

bool isUtf8Continuation(const char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0u) == 0x80u;
}

// Strictly decodes one UTF-8 codepoint at byte position pos, rejecting overlong forms, surrogates,
// out-of-range values, truncated sequences, and invalid continuation bytes.
bool decodeUtf8At(const std::string& s, const std::size_t pos, std::uint32_t& outCodepoint, std::size_t& outLength) {
    if (pos >= s.size()) {
        return false;
    }
    const auto first = static_cast<unsigned char>(s[pos]);
    if (first < 0x80u) {
        outCodepoint = first;
        outLength = 1;
        return true;
    }

    std::uint32_t value = 0u;
    std::uint32_t minimum = 0u;
    int continuationCount = 0;
    if ((first & 0xE0u) == 0xC0u) {
        value = first & 0x1Fu;
        minimum = 0x80u;
        continuationCount = 1;
    } else if ((first & 0xF0u) == 0xE0u) {
        value = first & 0x0Fu;
        minimum = 0x800u;
        continuationCount = 2;
    } else if ((first & 0xF8u) == 0xF0u) {
        value = first & 0x07u;
        minimum = 0x10000u;
        continuationCount = 3;
    } else {
        return false;
    }
    if (pos + static_cast<std::size_t>(continuationCount) >= s.size()) {
        return false;
    }
    for (int i = 1; i <= continuationCount; ++i) {
        const auto byte = static_cast<unsigned char>(s[pos + static_cast<std::size_t>(i)]);
        if ((byte & 0xC0u) != 0x80u) {
            return false;
        }
        value = (value << 6u) | (byte & 0x3Fu);
    }
    if (value < minimum || value > 0x10FFFFu || (value >= 0xD800u && value <= 0xDFFFu)) {
        return false;
    }
    outCodepoint = value;
    outLength = static_cast<std::size_t>(continuationCount + 1);
    return true;
}

// Truncates UTF-8 text to at most maxBytes bytes without splitting a multi-byte codepoint.
std::string truncateUtf8Bytes(const std::string& text, const std::size_t maxBytes) {
    std::size_t pos = 0;
    while (pos < text.size() && pos < maxBytes) {
        std::uint32_t codepoint = 0;
        std::size_t length = 1;
        if (!decodeUtf8At(text, pos, codepoint, length) || pos + length > maxBytes) {
            break;
        }
        pos += length;
    }
    return text.substr(0, pos);
}

// Produces valid single-line UTF-8 up to maxBytes bytes: converts line breaks to spaces, drops other
// control characters and malformed bytes, and only appends complete codepoints within the byte budget.
std::string sanitizeSingleLineUtf8(const std::string& input, const std::size_t maxBytes) {
    std::string result;
    result.reserve(std::min(input.size(), maxBytes));
    std::size_t pos = 0;
    while (pos < input.size()) {
        std::uint32_t codepoint = 0;
        std::size_t length = 1;
        if (!decodeUtf8At(input, pos, codepoint, length)) {
            ++pos;
            continue;
        }
        if (codepoint == '\n' || codepoint == '\r') {
            if (result.size() + 1u > maxBytes) {
                break;
            }
            result += ' ';
        } else if (codepoint < 32u || codepoint == 127u) {
            // Skip non-printable control characters.
        } else {
            if (result.size() + length > maxBytes) {
                break;
            }
            result.append(input, pos, length);
        }
        pos += length;
    }
    return result;
}

// Encodes a validated Unicode scalar value to UTF-8.
std::string codepointToUtf8(const std::uint32_t cp) {
    std::string result;
    if (cp < 0x80u) {
        result += static_cast<char>(cp);
    } else if (cp < 0x800u) {
        result += static_cast<char>(0xC0u | (cp >> 6));
        result += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        result += static_cast<char>(0xE0u | (cp >> 12));
        result += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        result += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else {
        result += static_cast<char>(0xF0u | (cp >> 18));
        result += static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
        result += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        result += static_cast<char>(0x80u | (cp & 0x3Fu));
    }
    return result;
}

} // namespace

UITextInput::UITextInput() {
    interactive = true;
    focusable = true;
    width = 200.0f;
    height = 28.0f;
}

UITextInput::~UITextInput() = default;

void UITextInput::init(GameResources& resources, RhiDevice& rhiDevice) {
    m_scrollOffset = 0.0f;
    m_selecting = false;
    resetKeyRepeat();
    UIWidget::init(resources, rhiDevice);
}

void UITextInput::shutdown() {
    m_selecting = false;
    resetKeyRepeat();
    UIWidget::shutdown();
}

void UITextInput::setFocused(bool focused) {
    const bool wasFocused = isFocused();
    UIWidget::setFocused(focused);
    if (!focused) {
        m_selecting = false;
        resetKeyRepeat();
        m_cursorBlinkTimer = 0.0f;
        m_cursorVisible = false;
    } else if (!wasFocused) {
        m_cursorBlinkTimer = 0.0f;
        m_cursorVisible = true;
    }
}

void UITextInput::setText(const std::string& text) {
    m_text = truncateUtf8Bytes(text, m_maxLength);
    m_cursorPos = static_cast<int>(m_text.size());
    m_selStart = m_selEnd = m_cursorPos;
    m_scrollOffset = 0.0f;
    m_selecting = false;
    resetKeyRepeat();
}

void UITextInput::setMaxLength(std::size_t maxLength) {
    m_maxLength = maxLength;
    if (m_text.size() > m_maxLength) {
        m_text = truncateUtf8Bytes(m_text, m_maxLength);
    }
    clampCursorAndSelection();
    m_scrollOffset = std::max(0.0f, m_scrollOffset);
}

void UITextInput::selectAll() {
    m_selStart = 0;
    m_selEnd = static_cast<int>(m_text.size());
    m_cursorPos = m_selEnd;
}

void UITextInput::setStyle(const UITextInputStyle& style) {
    m_localStyle = style;
    m_hasLocalStyle = true;
}

void UITextInput::clearLocalStyle() {
    m_hasLocalStyle = false;
}

int UITextInput::previousCodepointOffset(const int byteOffset) const {
    const int size = static_cast<int>(m_text.size());
    int pos = std::clamp(byteOffset, 0, size);
    if (pos <= 0) {
        return 0;
    }
    --pos;
    while (pos > 0 && isUtf8Continuation(m_text[static_cast<std::size_t>(pos)])) {
        --pos;
    }
    return pos;
}

int UITextInput::nextCodepointOffset(const int byteOffset) const {
    const int size = static_cast<int>(m_text.size());
    int pos = std::clamp(byteOffset, 0, size);
    if (pos >= size) {
        return size;
    }
    ++pos;
    while (pos < size && isUtf8Continuation(m_text[static_cast<std::size_t>(pos)])) {
        ++pos;
    }
    return pos;
}

void UITextInput::clampCursorAndSelection() {
    const int size = static_cast<int>(m_text.size());
    auto snapBoundary = [&](int offset) {
        int snapped = std::clamp(offset, 0, size);
        while (snapped > 0 && snapped < size && isUtf8Continuation(m_text[static_cast<std::size_t>(snapped)])) {
            --snapped;
        }
        return snapped;
    };
    m_cursorPos = snapBoundary(m_cursorPos);
    m_selStart = snapBoundary(m_selStart);
    m_selEnd = snapBoundary(m_selEnd);
}

bool UITextInput::deleteSelection() {
    if (!hasSelection()) {
        return false;
    }
    const int size = static_cast<int>(m_text.size());
    int lo = std::clamp(std::min(m_selStart, m_selEnd), 0, size);
    int hi = std::clamp(std::max(m_selStart, m_selEnd), 0, size);
    while (lo > 0 && lo < size && isUtf8Continuation(m_text[static_cast<std::size_t>(lo)])) {
        --lo;
    }
    while (hi > lo && hi < size && isUtf8Continuation(m_text[static_cast<std::size_t>(hi)])) {
        --hi;
    }
    if (hi <= lo) {
        m_selStart = m_selEnd = m_cursorPos = lo;
        return false;
    }
    m_text.erase(static_cast<std::size_t>(lo), static_cast<std::size_t>(hi - lo));
    m_cursorPos = lo;
    m_selStart = m_selEnd = m_cursorPos;
    return true;
}

void UITextInput::insertText(const std::string& text) {
    clampCursorAndSelection();
    deleteSelection();
    const std::size_t currentSize = m_text.size();
    const std::size_t available = currentSize < m_maxLength ? (m_maxLength - currentSize) : 0u;
    const std::string toInsert = sanitizeSingleLineUtf8(text, available);
    if (toInsert.empty()) {
        return;
    }
    m_text.insert(static_cast<std::size_t>(m_cursorPos), toInsert);
    m_cursorPos += static_cast<int>(toInsert.size());
    m_selStart = m_selEnd = m_cursorPos;
}

bool UITextInput::backspace() {
    if (deleteSelection()) {
        return true;
    }
    if (m_cursorPos <= 0) {
        return false;
    }
    const int prev = previousCodepointOffset(m_cursorPos);
    m_text.erase(static_cast<std::size_t>(prev), static_cast<std::size_t>(m_cursorPos - prev));
    m_cursorPos = prev;
    m_selStart = m_selEnd = m_cursorPos;
    return true;
}

bool UITextInput::deleteForward() {
    if (deleteSelection()) {
        return true;
    }
    const int size = static_cast<int>(m_text.size());
    if (m_cursorPos >= size) {
        return false;
    }
    const int next = nextCodepointOffset(m_cursorPos);
    m_text.erase(static_cast<std::size_t>(m_cursorPos), static_cast<std::size_t>(next - m_cursorPos));
    m_selStart = m_selEnd = m_cursorPos;
    return true;
}

void UITextInput::moveHorizontal(const bool forward, const int modifiers) {
    const bool shift = hasInputModifier(modifiers, UIInputModifier::Shift);
    const bool ctrl = hasInputModifier(modifiers, UIInputModifier::Control);
    if (shift) {
        if (!hasSelection()) {
            m_selStart = m_cursorPos;
        } else if (m_cursorPos != m_selEnd) {
            m_cursorPos = m_selEnd;
        }
        m_cursorPos = forward ? nextCodepointOffset(m_cursorPos) : previousCodepointOffset(m_cursorPos);
        m_selEnd = m_cursorPos;
        return;
    }

    if (hasSelection() && !ctrl) {
        m_cursorPos = forward ? std::max(m_selStart, m_selEnd) : std::min(m_selStart, m_selEnd);
    } else {
        m_cursorPos = forward ? nextCodepointOffset(m_cursorPos) : previousCodepointOffset(m_cursorPos);
    }
    m_selStart = m_selEnd = m_cursorPos;
}

void UITextInput::moveHomeEnd(const bool end, const bool extendSelection) {
    if (extendSelection) {
        if (!hasSelection()) {
            m_selStart = m_cursorPos;
        } else if (m_cursorPos != m_selEnd) {
            m_cursorPos = m_selEnd;
        }
        m_cursorPos = end ? static_cast<int>(m_text.size()) : 0;
        m_selEnd = m_cursorPos;
    } else {
        m_cursorPos = end ? static_cast<int>(m_text.size()) : 0;
        m_selStart = m_selEnd = m_cursorPos;
    }
}

void UITextInput::resetKeyRepeat() {
    m_repeatKey = 0;
    m_repeatModifiers = 0;
    m_repeatHoldElapsed = 0.0f;
    m_repeatFiredCount = 0;
}

void UITextInput::applyRepeatableKey(const int key, const int modifiers) {
    bool textChanged = false;
    if (key == GLFW_KEY_BACKSPACE) {
        textChanged = backspace();
    } else if (key == GLFW_KEY_DELETE) {
        textChanged = deleteForward();
    } else if (key == GLFW_KEY_LEFT) {
        moveHorizontal(false, modifiers);
    } else if (key == GLFW_KEY_RIGHT) {
        moveHorizontal(true, modifiers);
    }

    m_cursorBlinkTimer = 0.0f;
    m_cursorVisible = true;
    if (textChanged && onTextChanged) {
        onTextChanged(m_text);
    }
}

void UITextInput::onUpdate(float dt) {
    if (!isFocused()) {
        m_cursorBlinkTimer = 0.0f;
        m_cursorVisible = false;
        m_selecting = false;
        resetKeyRepeat();
        return;
    }

    m_cursorBlinkTimer += dt;
    if (m_cursorBlinkTimer >= kCursorBlinkRate) {
        m_cursorBlinkTimer -= kCursorBlinkRate;
    }
    m_cursorVisible = m_cursorBlinkTimer < (kCursorBlinkRate * 0.5f);

    // Repeat held editing keys after the initial delay at fixed intervals. Computing the due count
    // from total elapsed hold time keeps timing exact even across irregular dt steps.
    if (m_repeatKey != 0) {
        m_repeatHoldElapsed += std::max(0.0f, dt);
        if (m_repeatHoldElapsed + kKeyRepeatEpsilon >= kKeyRepeatInitialDelay) {
            const float repeatSpan = std::max(0.0f, m_repeatHoldElapsed - kKeyRepeatInitialDelay + kKeyRepeatEpsilon);
            const int targetRepeats = 1 + static_cast<int>(std::floor(repeatSpan / kKeyRepeatInterval));
            while (m_repeatFiredCount < targetRepeats) {
                applyRepeatableKey(m_repeatKey, m_repeatModifiers);
                ++m_repeatFiredCount;
            }
        }
    }
}

void UITextInput::ensureCursorVisible(const UIRenderContext& ctx) const {
    const float visibleWidth = std::max(1.0f, width * scaleX - kTextPadX * 2.0f);
    int cursorByte = std::clamp(m_cursorPos, 0, static_cast<int>(m_text.size()));
    while (cursorByte > 0 && cursorByte < static_cast<int>(m_text.size()) &&
           isUtf8Continuation(m_text[static_cast<std::size_t>(cursorByte)])) {
        --cursorByte;
    }

    const float cursorTextX = measureTextUpToByteOffset(cursorByte, ctx);
    float scroll = std::max(0.0f, m_scrollOffset);
    if (cursorTextX - scroll < 0.0f) {
        scroll = cursorTextX;
    } else if (cursorTextX - scroll > visibleWidth) {
        scroll = cursorTextX - visibleWidth;
    }

    const float totalTextWidth = measureTextUpToByteOffset(static_cast<int>(m_text.size()), ctx);
    const float maxScroll = std::max(0.0f, totalTextWidth - visibleWidth);
    m_scrollOffset = std::clamp(scroll, 0.0f, maxScroll);
}

int UITextInput::byteOffsetFromX(const float localX, const UIRenderContext& ctx) const {
    if (!ctx.textRenderer) {
        return 0;
    }
    const float targetTextX = localX - kTextPadX + m_scrollOffset;
    float accumulatedWidth = 0.0f;
    std::size_t pos = 0;
    while (pos < m_text.size()) {
        std::uint32_t codepoint = 0;
        std::size_t length = 1;
        if (!decodeUtf8At(m_text, pos, codepoint, length)) {
            length = 1;
        }
        const float charWidth = ctx.textRenderer->measureText(m_text.substr(pos, length), kTextScale).width;
        if (targetTextX < accumulatedWidth + charWidth * 0.5f) {
            return static_cast<int>(pos);
        }
        accumulatedWidth += charWidth;
        pos += length;
    }
    return static_cast<int>(m_text.size());
}

float UITextInput::measureTextUpToByteOffset(const int byteOffset, const UIRenderContext& ctx) const {
    if (!ctx.textRenderer || byteOffset <= 0) {
        return 0.0f;
    }
    const int size = static_cast<int>(m_text.size());
    int offset = std::clamp(byteOffset, 0, size);
    while (offset > 0 && offset < size && isUtf8Continuation(m_text[static_cast<std::size_t>(offset)])) {
        --offset;
    }
    return ctx.textRenderer->measureText(m_text.substr(0, static_cast<std::size_t>(offset)), kTextScale).width;
}

void UITextInput::renderSelf(const UIRenderContext& ctx) const {
    ensureCursorVisible(ctx);

    const bool record = ctx.phase == UIRenderPhase::Record;
    if (record && (ctx.commandList == nullptr || !ctx.panelSolidPipeline.isValid() ||
                   !ctx.panelQuadVertexBuffer.isValid())) {
        return;
    }

    const UIResolvedTextInputStyle resolved =
        UIStyleResolver::resolveTextInput(resolveBaseStyle(ctx), currentStyleState());
    const Color bgCol = resolved.frame.background;
    const Color brdCol = resolved.frame.border;
    const Color txtCol = resolved.frame.text;
    const Color phCol = resolved.placeholder;
    const Color selCol = resolved.selection;
    const Color curCol = resolved.cursor;
    const float brdWidth = std::max(1.0f, resolved.frame.borderWidth);

    const float ax = getAbsoluteX(ctx);
    const float ay = getAbsoluteY(ctx);
    const float aw = width * scaleX;
    const float ah = height * scaleY;

    const RhiRect2D frameScissor = ctx.fullFramebufferScissor();
    const RhiRect2D contentScissor = ctx.uiRectToFramebufferScissor(
        ax + brdWidth, ay + brdWidth, std::max(1.0f, aw - brdWidth * 2.0f), std::max(1.0f, ah - brdWidth * 2.0f));

    if (record) {
        ctx.commandList->setGraphicsPipeline(ctx.panelSolidPipeline);
        ctx.commandList->setVertexBuffer(0u, ctx.panelQuadVertexBuffer, 0u);
        ctx.commandList->setScissor(frameScissor);

        auto drawRect = [&](float x, float y, float rectWidth, float rectHeight, Color color) {
            color[3] *= alpha;
            if (rectWidth <= 0.0f || rectHeight <= 0.0f || color[3] <= 0.0f) {
                return;
            }
            const PanelSolidPushConstants pushConstants{
                glm::vec4(static_cast<float>(ctx.uiWidth), static_cast<float>(ctx.uiHeight), x, y),
                glm::vec4(rectWidth, rectHeight, 0.0f, 0.0f), glm::vec4(color[0], color[1], color[2], color[3])};
            ctx.commandList->pushConstants(&pushConstants, sizeof(pushConstants),
                                           rhiFlag(RhiShaderStage::Vertex) | rhiFlag(RhiShaderStage::Fragment));
            ctx.commandList->draw(6u, 1u, 0u, 0u);
        };

        drawRect(ax, ay, aw, ah, bgCol);
        drawRect(ax, ay + ah - brdWidth, aw, brdWidth, brdCol);
        drawRect(ax, ay, aw, brdWidth, brdCol);
        drawRect(ax, ay, brdWidth, ah, brdCol);
        drawRect(ax + aw - brdWidth, ay, brdWidth, ah, brdCol);

        ctx.commandList->setScissor(contentScissor);

        if (hasSelection()) {
            const int selLo = std::min(m_selStart, m_selEnd);
            const int selHi = std::max(m_selStart, m_selEnd);
            const float selLeftPx = measureTextUpToByteOffset(selLo, ctx);
            const float selRightPx = measureTextUpToByteOffset(selHi, ctx);
            const float sx0 = ax + kTextPadX + selLeftPx - m_scrollOffset;
            const float sx1 = ax + kTextPadX + selRightPx - m_scrollOffset;
            drawRect(sx0, ay + brdWidth, sx1 - sx0, ah - brdWidth * 2.0f, selCol);
        }
        if (m_cursorVisible && isFocused()) {
            const float cursorX = ax + kTextPadX + measureTextUpToByteOffset(m_cursorPos, ctx) - m_scrollOffset;
            drawRect(cursorX, ay + brdWidth + 1.0f, 1.5f, std::max(1.0f, ah - brdWidth * 2.0f - 2.0f), curCol);
        }
    }

    if (ctx.textRenderer) {
        UIRenderContext textContext = ctx;
        textContext.hasScissor = true;
        textContext.scissor = contentScissor;
        if (m_text.empty() && !m_placeholder.empty()) {
            ctx.textRenderer->draw(textContext, m_placeholder, ax + kTextPadX,
                                   ay + (ah - ctx.textRenderer->measureText("A", kTextScale).height) * 0.5f,
                                   kTextScale, {phCol[0], phCol[1], phCol[2], phCol[3] * alpha});
        } else if (!m_text.empty()) {
            const auto metrics = ctx.textRenderer->measureText(m_text, kTextScale);
            ctx.textRenderer->draw(textContext, m_text, ax + kTextPadX - m_scrollOffset,
                                   ay + (ah - metrics.height) * 0.5f, kTextScale,
                                   {txtCol[0], txtCol[1], txtCol[2], txtCol[3] * alpha});
        }
    }

    if (record) {
        ctx.commandList->setScissor(ctx.fullFramebufferScissor());
    }
}

UIEventResult UITextInput::onInput(const UIInputEvent& event, const UIRenderContext& ctx) {
    if (!visible || !interactive) {
        return UIEventResult::Ignored;
    }

    const bool inside = hitTest(event.x, event.y, ctx);

    switch (event.type) {
    case UIInputEventType::PointerMove:
        m_hovered = inside;
        if (m_selecting) {
            m_cursorPos = byteOffsetFromX(event.x - getAbsoluteX(ctx), ctx);
            m_selEnd = m_cursorPos;
            m_cursorBlinkTimer = 0.0f;
            m_cursorVisible = true;
            ensureCursorVisible(ctx);
            return UIEventResult::Consumed;
        }
        return inside ? UIEventResult::Handled : UIEventResult::Ignored;

    case UIInputEventType::PointerDown:
        if (event.button == UIPointerButton::Primary) {
            if (inside) {
                requestFocus();
                setFocused(true);
                const int byteOff = byteOffsetFromX(event.x - getAbsoluteX(ctx), ctx);
                if (hasInputModifier(event.modifiers, UIInputModifier::Shift)) {
                    if (!hasSelection()) {
                        m_selStart = m_cursorPos;
                    }
                    m_cursorPos = byteOff;
                    m_selEnd = byteOff;
                } else {
                    m_cursorPos = byteOff;
                    m_selStart = m_selEnd = byteOff;
                }
                m_selecting = true;
                resetKeyRepeat();
                m_cursorBlinkTimer = 0.0f;
                m_cursorVisible = true;
                ensureCursorVisible(ctx);
                return UIEventResult::Consumed;
            }
            m_selecting = false;
        }
        break;

    case UIInputEventType::PointerUp:
        if (m_selecting) {
            m_selecting = false;
            return UIEventResult::Consumed;
        }
        break;

    case UIInputEventType::KeyDown: {
        if (!isFocused()) {
            break;
        }

        const int key = event.key;
        const bool ctrl = hasInputModifier(event.modifiers, UIInputModifier::Control);

        if (key == GLFW_KEY_LEFT || key == GLFW_KEY_RIGHT || key == GLFW_KEY_BACKSPACE || key == GLFW_KEY_DELETE) {
            // KeyDown events are emitted only for genuine key presses (GLFW_REPEAT is filtered by InputManager),
            // so each press applies once immediately and starts the hold-repeat timer.
            applyRepeatableKey(key, event.modifiers);
            ensureCursorVisible(ctx);
            m_repeatKey = key;
            m_repeatModifiers = event.modifiers;
            m_repeatHoldElapsed = 0.0f;
            m_repeatFiredCount = 0;
            return UIEventResult::Consumed;
        }

        if (key == GLFW_KEY_HOME || key == GLFW_KEY_END) {
            moveHomeEnd(key == GLFW_KEY_END, hasInputModifier(event.modifiers, UIInputModifier::Shift));
            m_cursorBlinkTimer = 0.0f;
            m_cursorVisible = true;
            ensureCursorVisible(ctx);
            return UIEventResult::Consumed;
        }

        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
            if (onSubmit) {
                onSubmit(m_text);
                return UIEventResult::Consumed;
            }
            break;
        }

        if (ctrl) {
            if (key == GLFW_KEY_A) {
                selectAll();
                m_cursorBlinkTimer = 0.0f;
                m_cursorVisible = true;
                ensureCursorVisible(ctx);
                return UIEventResult::Consumed;
            }
            if (key == GLFW_KEY_C || key == GLFW_KEY_X) {
                if (hasSelection() && glfwGetCurrentContext() != nullptr) {
                    const int lo = std::min(m_selStart, m_selEnd);
                    const int hi = std::max(m_selStart, m_selEnd);
                    const std::string selected = m_text.substr(static_cast<std::size_t>(lo),
                                                               static_cast<std::size_t>(hi - lo));
                    glfwSetClipboardString(nullptr, selected.c_str());
                }
                if (key == GLFW_KEY_X && deleteSelection()) {
                    m_cursorBlinkTimer = 0.0f;
                    m_cursorVisible = true;
                    ensureCursorVisible(ctx);
                    if (onTextChanged) {
                        onTextChanged(m_text);
                    }
                }
                return UIEventResult::Consumed;
            }
            if (key == GLFW_KEY_V) {
                if (glfwGetCurrentContext() != nullptr) {
                    const char* clipboard = glfwGetClipboardString(nullptr);
                    if (clipboard != nullptr) {
                        const std::string before = m_text;
                        insertText(clipboard);
                        if (m_text != before) {
                            m_cursorBlinkTimer = 0.0f;
                            m_cursorVisible = true;
                            ensureCursorVisible(ctx);
                            if (onTextChanged) {
                                onTextChanged(m_text);
                            }
                        }
                    }
                }
                return UIEventResult::Consumed;
            }
        }

        break;
    }

    case UIInputEventType::KeyUp:
        if (event.key == GLFW_KEY_LEFT_SHIFT || event.key == GLFW_KEY_RIGHT_SHIFT) {
            m_repeatModifiers &= ~uiInputModifierMask(UIInputModifier::Shift);
        }
        if (event.key == m_repeatKey) {
            resetKeyRepeat();
            return UIEventResult::Consumed;
        }
        break;

    case UIInputEventType::Command: {
        if (!isFocused()) {
            break;
        }
        if (event.command == UICommand::Activate) {
            if (onSubmit) {
                onSubmit(m_text);
            }
            return UIEventResult::Consumed;
        }
        break;
    }

    case UIInputEventType::TextInput: {
        if (!isFocused() || hasInputModifier(event.modifiers, UIInputModifier::Control) ||
            hasInputModifier(event.modifiers, UIInputModifier::Super)) {
            break;
        }
        const std::uint32_t cp = event.codepoint;
        if (cp < 32u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            break;
        }
        const std::string before = m_text;
        insertText(codepointToUtf8(cp));
        m_cursorBlinkTimer = 0.0f;
        m_cursorVisible = true;
        ensureCursorVisible(ctx);
        if (m_text != before && onTextChanged) {
            onTextChanged(m_text);
        }
        return UIEventResult::Consumed;
    }

    default: break;
    }

    return UIEventResult::Ignored;
}

UITextInputStyle UITextInput::resolveBaseStyle(const UIRenderContext& ctx) const {
    if (m_hasLocalStyle) {
        return m_localStyle;
    }

    UITextInputStyle style = UIStyleResolver::textInputStyleFromTheme(ctx.theme);
    if (m_hasLocalColors) {
        style.frame.backgroundNormal = m_bgColor;
        style.frame.backgroundHover = m_bgColor;
        style.frame.backgroundPressed = m_bgColor;
        style.frame.backgroundDisabled = m_bgColor;
        style.frame.borderNormal = m_borderColor;
        style.frame.borderHover = m_borderColor;
        style.frame.borderFocused = m_borderFocusedColor;
        style.frame.borderPressed = m_borderFocusedColor;
        style.frame.borderDisabled = m_borderColor;
        style.frame.textNormal = m_textColor;
        style.frame.textDisabled = m_textColor;
        style.placeholder = m_placeholderColor;
        style.selection = m_selectionColor;
        style.cursor = m_cursorColor;
    }
    return style;
}

int UITextInput::currentStyleState() const {
    if (!interactive) {
        return static_cast<int>(UIStyleState_Disabled);
    }

    int state = static_cast<int>(UIStyleState_Normal);
    if (m_hovered) {
        state |= static_cast<int>(UIStyleState_Hovered);
    }
    if (isFocused()) {
        state |= static_cast<int>(UIStyleState_Focused);
    }
    return state;
}
