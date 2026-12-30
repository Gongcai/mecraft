#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include "../core/UIStyle.h"
#include "../core/UIWidget.h"

class RhiDevice;

// General-purpose text input widget with cursor, selection, and keyboard navigation.
// Supports: typing, backspace, delete, left/right arrows, home/end, shift+arrow selection,
// mouse drag selection, clipboard shortcuts, key hold repeat, and horizontal scrolling.
class UITextInput : public UIWidget {
public:
    UITextInput();
    ~UITextInput() override;

    void init(GameResources& resources, RhiDevice& rhiDevice) override;
    void shutdown() override;
    void setFocused(bool focused) override;

    void setText(const std::string& text);
    [[nodiscard]] const std::string& getText() const { return m_text; }

    void setPlaceholder(const std::string& placeholder) { m_placeholder = placeholder; }
    [[nodiscard]] const std::string& getPlaceholder() const { return m_placeholder; }

    void setMaxLength(std::size_t maxLength);
    [[nodiscard]] std::size_t getMaxLength() const { return m_maxLength; }

    [[nodiscard]] float getScrollOffset() const { return m_scrollOffset; }
    [[nodiscard]] int getCursorPosition() const { return m_cursorPos; }

    // Select all text.
    void selectAll();

    // Local color overrides.
    void setBackgroundColor(const Color& c) {
        m_bgColor = c;
        m_hasLocalColors = true;
    }
    void setBorderColor(const Color& c) {
        m_borderColor = c;
        m_hasLocalColors = true;
    }
    void setBorderFocusedColor(const Color& c) {
        m_borderFocusedColor = c;
        m_hasLocalColors = true;
    }
    void setTextColor(const Color& c) {
        m_textColor = c;
        m_hasLocalColors = true;
    }
    void setPlaceholderColor(const Color& c) {
        m_placeholderColor = c;
        m_hasLocalColors = true;
    }
    void setSelectionColor(const Color& c) {
        m_selectionColor = c;
        m_hasLocalColors = true;
    }
    void setCursorColor(const Color& c) {
        m_cursorColor = c;
        m_hasLocalColors = true;
    }
    void setStyle(const UITextInputStyle& style);
    void clearLocalStyle();

    // Callbacks.
    std::function<void(const std::string&)> onTextChanged;
    std::function<void(const std::string&)> onSubmit;

protected:
    void renderSelf(const UIRenderContext& ctx) const override;
    UIEventResult onInput(const UIInputEvent& event, const UIRenderContext& ctx) override;
    void onUpdate(float dt) override;

    // Insert a UTF-8 string at the cursor position without exceeding m_maxLength or splitting codepoints.
    void insertText(const std::string& text);

private:
    // Cursor and selection helpers. All positions are byte offsets into m_text on UTF-8 codepoint boundaries.
    [[nodiscard]] int byteOffsetFromX(float localX, const UIRenderContext& ctx) const;
    [[nodiscard]] float measureTextUpToByteOffset(int byteOffset, const UIRenderContext& ctx) const;
    void ensureCursorVisible(const UIRenderContext& ctx) const;
    [[nodiscard]] int previousCodepointOffset(int byteOffset) const;
    [[nodiscard]] int nextCodepointOffset(int byteOffset) const;
    bool deleteSelection();
    bool backspace();
    bool deleteForward();
    void moveHorizontal(bool forward, int modifiers);
    void moveHomeEnd(bool end, bool extendSelection);
    void clampCursorAndSelection();
    [[nodiscard]] bool hasSelection() const { return m_selStart != m_selEnd; }

    void resetKeyRepeat();
    void applyRepeatableKey(int key, int modifiers);
    [[nodiscard]] UITextInputStyle resolveBaseStyle(const UIRenderContext& ctx) const;
    [[nodiscard]] int currentStyleState() const;

    std::string m_text;
    std::string m_placeholder;
    std::size_t m_maxLength = 256;

    int m_cursorPos = 0; // Byte offset into m_text.
    int m_selStart = 0; // Byte offset of the selection anchor.
    int m_selEnd = 0; // Byte offset of the selection moving end.

    mutable float m_scrollOffset = 0.0f; // Horizontal scroll offset in UI pixels (>= 0).
    float m_cursorBlinkTimer = 0.0f;
    bool m_cursorVisible = true;
    bool m_hovered = false;
    bool m_selecting = false;
    static constexpr float kCursorBlinkRate = 1.0f; // Full cycle in seconds.

    int m_repeatKey = 0; // Currently held repeatable GLFW key, or 0 when none.
    int m_repeatModifiers = 0;
    float m_repeatHoldElapsed = 0.0f;
    int m_repeatFiredCount = 0;

    bool m_hasLocalColors = false;
    Color m_bgColor{0.15f, 0.15f, 0.15f, 0.9f};
    Color m_borderColor{0.40f, 0.40f, 0.40f, 0.7f};
    Color m_borderFocusedColor{0.2f, 0.8f, 1.0f, 1.0f};
    Color m_textColor{1.0f, 1.0f, 1.0f, 1.0f};
    Color m_placeholderColor{0.5f, 0.5f, 0.5f, 0.8f};
    Color m_selectionColor{0.2f, 0.5f, 0.9f, 0.4f};
    Color m_cursorColor{1.0f, 1.0f, 1.0f, 0.9f};
    bool m_hasLocalStyle = false;
    UITextInputStyle m_localStyle;
};
