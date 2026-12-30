#pragma once

#include <array>

#include <cstdint>

#include "../core/UIStyle.h"
#include "../core/UIWidget.h"

class UIScrollArea : public UIWidget {
public:
    UIScrollArea();
    ~UIScrollArea() override;

    void init(GameResources& resources, RhiDevice& rhiDevice) override;
    void shutdown() override;

    void setContentHeight(float contentHeight);
    [[nodiscard]] float getContentHeight() const;
    [[nodiscard]] float getScrollOffset() const;
    void setScrollOffset(float offset);
    void scrollToBottom();

    void setScrollbarVisible(bool scrollbarVisible);
    void setStyle(const UIScrollAreaStyle& style);
    void clearLocalStyle();

    // Brings a content-local Y range (measured from the scroll area bottom before scroll offset) into view.
    void scrollRangeIntoView(float minY, float maxY);
    // Brings a descendant widget's bounds into view without scrolling when already visible.
    void scrollWidgetIntoView(const UIWidget& target, const UIRenderContext& ctx);
    void ensureDescendantVisible(const UIWidget& descendant, const UIRenderContext& ctx) override;

    // Override render to apply scissor and child offset
    void render(const UIRenderContext& ctx) const override;
    void renderOverlay(const UIRenderContext& ctx) const override;
    UIEventResult onOverlayInput(const UIInputEvent& event, const UIRenderContext& ctx) override;

protected:
    void renderSelf(const UIRenderContext& ctx) const override;
    UIEventResult onInput(const UIInputEvent& event, const UIRenderContext& ctx) override;
    [[nodiscard]] bool clipsDescendantInput() const override;
    [[nodiscard]] bool hitTestDescendantInputClip(float px, float py, const UIRenderContext& ctx) const override;

private:
    void renderScrollbar(const UIRenderContext& ctx) const;
    [[nodiscard]] float maxScroll() const;
    [[nodiscard]] bool hitTestScrollbarThumb(float px, float py, const UIRenderContext& ctx) const;
    [[nodiscard]] bool hitTestScrollbarTrack(float px, float py, const UIRenderContext& ctx) const;
    [[nodiscard]] UIScrollAreaStyle resolveBaseStyle(const UIRenderContext& ctx) const;
    [[nodiscard]] UIResolvedScrollAreaStyle resolveStyle(const UIRenderContext& ctx, bool thumbHovered) const;

    float m_contentHeight = 0.0f;
    float m_scrollOffset = 0.0f;

    bool m_scrollbarVisible = true;
    bool m_draggingScrollbar = false;
    float m_dragStartY = 0.0f;
    float m_dragStartOffset = 0.0f;

    std::array<float, 4> m_scrollbarTrackColor{0.15f, 0.15f, 0.15f, 0.6f};
    std::array<float, 4> m_scrollbarThumbColor{0.45f, 0.45f, 0.45f, 0.8f};
    std::array<float, 4> m_scrollbarThumbHoverColor{0.60f, 0.60f, 0.60f, 0.9f};
    float m_scrollbarWidth = 8.0f;
    bool m_hasLocalStyle = false;
    UIScrollAreaStyle m_localStyle;

    bool m_thumbHovered = false;
    mutable bool m_offsettingChildren = false;
};
