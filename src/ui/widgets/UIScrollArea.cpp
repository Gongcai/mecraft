#include "UIScrollArea.h"

#include <algorithm>
#include <cmath>
#include "../../renderer/rhi/RhiCommandList.h"
#include "../core/UIPrimitives.h"

namespace {

RhiRect2D makeScaledScissorBox(float x, float y, float width, float height, const UIRenderContext& ctx) {
    return ctx.uiRectToFramebufferScissor(x, y, width, height);
}

float scrollbarThumbHeight(float trackHeight, float contentHeight) {
    if (trackHeight <= 0.0f || contentHeight <= 0.0f) {
        return 0.0f;
    }

    const float viewRatio = std::clamp(trackHeight / contentHeight, 0.0f, 1.0f);
    const float minThumbHeight = std::min(20.0f, trackHeight);
    return std::clamp(viewRatio * trackHeight, minThumbHeight, trackHeight);
}

float scrollbarThumbY(float trackY, float trackHeight, float thumbHeight, float scrollOffset, float scrollMax) {
    const float travel = std::max(0.0f, trackHeight - thumbHeight);
    if (scrollMax <= 0.0f || travel <= 0.0f) {
        return trackY + travel;
    }

    const float scrollRatio = std::clamp(scrollOffset / scrollMax, 0.0f, 1.0f);
    return trackY + (1.0f - scrollRatio) * travel;
}

} // namespace

UIScrollArea::UIScrollArea() {
    interactive = true;
    width = 300.0f;
    height = 400.0f;
}

UIScrollArea::~UIScrollArea() {
    shutdown();
}

void UIScrollArea::init(GameResources& resources, RhiDevice& rhiDevice) {
    UIWidget::init(resources, rhiDevice);
}

void UIScrollArea::shutdown() {
    UIWidget::shutdown();
}

void UIScrollArea::setContentHeight(float contentHeight) {
    m_contentHeight = contentHeight;
    m_scrollOffset = std::clamp(m_scrollOffset, 0.0f, maxScroll());
}

float UIScrollArea::getContentHeight() const {
    return m_contentHeight;
}

float UIScrollArea::getScrollOffset() const {
    return m_scrollOffset;
}

void UIScrollArea::setScrollOffset(float offset) {
    m_scrollOffset = std::clamp(offset, 0.0f, maxScroll());
}

void UIScrollArea::scrollToBottom() {
    m_scrollOffset = maxScroll();
}

void UIScrollArea::setScrollbarVisible(bool scrollbarVisible) {
    m_scrollbarVisible = scrollbarVisible;
}

void UIScrollArea::setStyle(const UIScrollAreaStyle& style) {
    m_localStyle = style;
    m_hasLocalStyle = true;
}

void UIScrollArea::clearLocalStyle() {
    m_hasLocalStyle = false;
}

void UIScrollArea::scrollRangeIntoView(const float minY, const float maxY) {
    const float lo = std::min(minY, maxY);
    const float hi = std::max(minY, maxY);
    const float viewHeight = height * scaleY;
    float targetOffset = m_scrollOffset;
    if (lo + targetOffset < 0.0f) {
        targetOffset = -lo;
    } else if (hi + targetOffset > viewHeight) {
        targetOffset = viewHeight - hi;
    }
    setScrollOffset(targetOffset);
}

void UIScrollArea::scrollWidgetIntoView(const UIWidget& target, const UIRenderContext& ctx) {
    bool isDescendant = false;
    for (const UIWidget* ancestor = target.getParent(); ancestor != nullptr; ancestor = ancestor->getParent()) {
        if (ancestor == this) {
            isDescendant = true;
            break;
        }
    }
    if (!isDescendant) {
        return;
    }

    // Compute the target's current on-screen bottom Y regardless of whether the temporary scroll offset
    // is already applied to children's anchorOffsetY during render or input dispatch.
    const float targetBottomY = m_offsettingChildren ? target.getAbsoluteY(ctx)
                                                     : target.getAbsoluteY(ctx) + m_scrollOffset;
    const float ay = getAbsoluteY(ctx);
    const float minY = targetBottomY - ay - m_scrollOffset;
    const float maxY = minY + target.height * target.scaleY;
    scrollRangeIntoView(minY, maxY);
}

void UIScrollArea::ensureDescendantVisible(const UIWidget& descendant, const UIRenderContext& ctx) {
    scrollWidgetIntoView(descendant, ctx);
}

float UIScrollArea::maxScroll() const {
    return std::max(0.0f, m_contentHeight - height * scaleY);
}

void UIScrollArea::render(const UIRenderContext& ctx) const {
    if (!visible)
        return;
    const bool record = ctx.phase == UIRenderPhase::Record;
    if (record && ctx.commandList == nullptr)
        return;

    float ax = getAbsoluteX(ctx);
    float ay = getAbsoluteY(ctx);
    float aw = width * scaleX;
    float ah = height * scaleY;

    UIRenderContext clippedContext = ctx;
    clippedContext.hasScissor = true;
    clippedContext.scissor = makeScaledScissorBox(ax, ay, aw, ah, ctx);
    if (record) {
        ctx.commandList->setScissor(clippedContext.scissor);
    }
    renderSelf(clippedContext);

    // Render children with Y offset applied. Content is laid out in bottom-left
    // widget coordinates; increasing the scroll offset moves content upward.
    m_offsettingChildren = true;
    for (const auto& child : getChildren()) {
        const_cast<UIWidget*>(child.get())->anchorOffsetY += m_scrollOffset;
        child->render(clippedContext);
        const_cast<UIWidget*>(child.get())->anchorOffsetY -= m_scrollOffset;
    }
    m_offsettingChildren = false;

    const RhiRect2D parentScissor = ctx.fullFramebufferScissor();
    if (record) {
        ctx.commandList->setScissor(parentScissor);
    }

    // Render scrollbar outside scissor (on top)
    if (record && m_scrollbarVisible && maxScroll() > 0.0f) {
        renderScrollbar(ctx);
    }
}

void UIScrollArea::renderOverlay(const UIRenderContext& ctx) const {
    if (!visible)
        return;

    m_offsettingChildren = true;
    for (const auto& child : getChildren()) {
        const_cast<UIWidget*>(child.get())->anchorOffsetY += m_scrollOffset;
        child->renderOverlay(ctx);
        const_cast<UIWidget*>(child.get())->anchorOffsetY -= m_scrollOffset;
    }
    m_offsettingChildren = false;
}

UIEventResult UIScrollArea::onOverlayInput(const UIInputEvent& event, const UIRenderContext& ctx) {
    if (!visible)
        return UIEventResult::Ignored;

    m_offsettingChildren = true;
    for (auto& child : const_cast<std::vector<std::unique_ptr<UIWidget>>&>(getChildren())) {
        child->anchorOffsetY += m_scrollOffset;
    }
    UIEventResult result = UIWidget::onOverlayInput(event, ctx);
    for (auto& child : const_cast<std::vector<std::unique_ptr<UIWidget>>&>(getChildren())) {
        child->anchorOffsetY -= m_scrollOffset;
    }
    m_offsettingChildren = false;
    return result;
}

void UIScrollArea::renderSelf(const UIRenderContext& ctx) const {
    // ScrollArea itself is transparent -- children render inside it
    (void)ctx;
}

bool UIScrollArea::clipsDescendantInput() const {
    return true;
}

bool UIScrollArea::hitTestDescendantInputClip(float px, float py, const UIRenderContext& ctx) const {
    return hitTestSelf(px, py, ctx);
}

void UIScrollArea::renderScrollbar(const UIRenderContext& ctx) const {
    if (ctx.commandList == nullptr || m_contentHeight <= 0.0f)
        return;

    const UIResolvedScrollAreaStyle resolved = resolveStyle(ctx, m_thumbHovered || m_draggingScrollbar);
    float sbWidth = resolved.scrollbarWidth;
    Color trackCol = resolved.track;
    Color thumbCol = resolved.thumb;
    trackCol[3] *= alpha;
    thumbCol[3] *= alpha;

    float ax = getAbsoluteX(ctx);
    float ay = getAbsoluteY(ctx);
    float aw = width * scaleX;
    float ah = height * scaleY;

    // Scrollbar track: right edge
    float trackX = ax + aw - sbWidth;
    float trackY = ay;
    float trackH = ah;
    const float visualTrackW = std::max(3.0f, sbWidth * 0.48f);
    const float visualThumbW = std::max(5.0f, sbWidth * 0.72f);
    const float visualTrackX = trackX + (sbWidth - visualTrackW) * 0.5f;
    const float visualThumbX = trackX + (sbWidth - visualThumbW) * 0.5f;

    const float scrollMax = maxScroll();
    const float thumbH = scrollbarThumbHeight(trackH, m_contentHeight);
    const float thumbY = scrollbarThumbY(trackY, trackH, thumbH, m_scrollOffset, scrollMax);

    ui::drawRoundedRect(ctx, visualTrackX, trackY, visualTrackW, trackH, visualTrackW * 0.5f, trackCol);
    ui::drawRoundedRect(ctx, visualThumbX, thumbY, visualThumbW, thumbH, visualThumbW * 0.5f, thumbCol);
}

bool UIScrollArea::hitTestScrollbarThumb(float px, float py, const UIRenderContext& ctx) const {
    if (!m_scrollbarVisible || m_contentHeight <= 0.0f || maxScroll() <= 0.0f) {
        return false;
    }

    const float sbWidth = resolveStyle(ctx, false).scrollbarWidth;

    float ax = getAbsoluteX(ctx);
    float ay = getAbsoluteY(ctx);
    float aw = width * scaleX;
    float ah = height * scaleY;

    float trackX = ax + aw - sbWidth;
    float trackY = ay;

    const float scrollMax = maxScroll();
    const float thumbH = scrollbarThumbHeight(ah, m_contentHeight);
    const float thumbY = scrollbarThumbY(trackY, ah, thumbH, m_scrollOffset, scrollMax);

    return px >= trackX && px <= trackX + sbWidth && py >= thumbY && py <= thumbY + thumbH;
}

bool UIScrollArea::hitTestScrollbarTrack(float px, float py, const UIRenderContext& ctx) const {
    if (!m_scrollbarVisible || maxScroll() <= 0.0f) {
        return false;
    }

    const float sbWidth = resolveStyle(ctx, false).scrollbarWidth;
    const float trackX = getAbsoluteX(ctx) + width * scaleX - sbWidth;
    const float trackY = getAbsoluteY(ctx);
    const float trackH = height * scaleY;
    return px >= trackX && px <= trackX + sbWidth && py >= trackY && py <= trackY + trackH;
}

UIEventResult UIScrollArea::onInput(const UIInputEvent& event, const UIRenderContext& ctx) {
    if (!visible || !interactive)
        return UIEventResult::Ignored;

    bool inside = hitTest(event.x, event.y, ctx);

    // Handle scrollbar dragging
    if (m_draggingScrollbar) {
        if (event.type == UIInputEventType::PointerMove) {
            const float delta = event.y - m_dragStartY;
            const float ah = height * scaleY;
            const float thumbH = scrollbarThumbHeight(ah, m_contentHeight);
            const float scrollRange = ah - thumbH;
            if (scrollRange > 0.0f) {
                const float scrollDelta = (-delta / scrollRange) * maxScroll();
                m_scrollOffset = std::clamp(m_dragStartOffset + scrollDelta, 0.0f, maxScroll());
            }
            return UIEventResult::Consumed;
        }
        if (event.type == UIInputEventType::PointerUp) {
            m_draggingScrollbar = false;
            return UIEventResult::Consumed;
        }
        return UIEventResult::Consumed;
    }

    // Scroll events
    if (event.type == UIInputEventType::Scroll && inside) {
        float scrollAmount = 40.0f;
        m_scrollOffset = std::clamp(m_scrollOffset - event.scrollY * scrollAmount, 0.0f, maxScroll());
        return UIEventResult::Handled;
    }

    // Scrollbar thumb click
    if (event.type == UIInputEventType::PointerDown && event.button == UIPointerButton::Primary) {
        if (hitTestScrollbarThumb(event.x, event.y, ctx)) {
            m_draggingScrollbar = true;
            m_dragStartY = event.y;
            m_dragStartOffset = m_scrollOffset;
            return UIEventResult::Consumed;
        }
        // Track click outside the thumb pages by one viewport toward the click position.
        if (hitTestScrollbarTrack(event.x, event.y, ctx)) {
            const float ah = height * scaleY;
            const float trackY = getAbsoluteY(ctx);
            const float thumbH = scrollbarThumbHeight(ah, m_contentHeight);
            const float thumbY = scrollbarThumbY(trackY, ah, thumbH, m_scrollOffset, maxScroll());
            if (event.y < thumbY) {
                setScrollOffset(m_scrollOffset + ah);
            } else if (event.y > thumbY + thumbH) {
                setScrollOffset(m_scrollOffset - ah);
            }
            return UIEventResult::Consumed;
        }
    }

    // Scrollbar hover
    if (event.type == UIInputEventType::PointerMove) {
        m_thumbHovered = hitTestScrollbarThumb(event.x, event.y, ctx);
    }

    // Forward input to children with the same visual offset used during render.
    m_offsettingChildren = true;
    for (auto& child : const_cast<std::vector<std::unique_ptr<UIWidget>>&>(getChildren())) {
        child->anchorOffsetY += m_scrollOffset;
    }
    UIEventResult result = UIWidget::onInput(event, ctx);
    for (auto& child : const_cast<std::vector<std::unique_ptr<UIWidget>>&>(getChildren())) {
        child->anchorOffsetY -= m_scrollOffset;
    }
    m_offsettingChildren = false;

    return result;
}

UIScrollAreaStyle UIScrollArea::resolveBaseStyle(const UIRenderContext& ctx) const {
    if (m_hasLocalStyle) {
        return m_localStyle;
    }

    UIScrollAreaStyle style = UIStyleResolver::scrollAreaStyleFromTheme(ctx.theme);
    if (!ctx.theme) {
        style.track = m_scrollbarTrackColor;
        style.thumbNormal = m_scrollbarThumbColor;
        style.thumbHover = m_scrollbarThumbHoverColor;
        style.thumbDisabled = m_scrollbarThumbColor;
        style.scrollbarWidth = m_scrollbarWidth;
    }
    return style;
}

UIResolvedScrollAreaStyle UIScrollArea::resolveStyle(const UIRenderContext& ctx, bool thumbHovered) const {
    int state = interactive ? static_cast<int>(UIStyleState_Normal) : static_cast<int>(UIStyleState_Disabled);
    if (thumbHovered) {
        state |= static_cast<int>(UIStyleState_Hovered);
    }
    return UIStyleResolver::resolveScrollArea(resolveBaseStyle(ctx), state);
}
