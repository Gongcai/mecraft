#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>

#include "../src/ui/widgets/UIScrollArea.h"

namespace {

class TestScrollArea final : public UIScrollArea {
public:
    using UIScrollArea::onInput;
    using UIScrollArea::onOverlayInput;
};

class OverlayHitWidget final : public UIWidget {
public:
    UIEventResult onOverlayInput(const UIInputEvent& event, const UIRenderContext& ctx) override {
        return hitTest(event.x, event.y, ctx) ? UIEventResult::Handled : UIEventResult::Ignored;
    }
};

class InputHitWidget final : public UIWidget {
public:
    UIEventResult onInput(const UIInputEvent& event, const UIRenderContext& ctx) override {
        if (hitTest(event.x, event.y, ctx)) {
            ++hitCount;
            return UIEventResult::Handled;
        }
        return UIEventResult::Ignored;
    }

    int hitCount = 0;
};

int fail(const char* message) {
    std::cerr << "[ui_scroll_area_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

bool nearEqual(float a, float b) {
    return std::fabs(a - b) <= 0.001f;
}

UIInputEvent pointerEvent(UIInputEventType type, float x, float y) {
    UIInputEvent event;
    event.type = type;
    event.x = x;
    event.y = y;
    event.button = type == UIInputEventType::PointerDown ? UIPointerButton::Primary : UIPointerButton::None;
    return event;
}

} // namespace

int main() {
    UIRenderContext ctx{};
    ctx.uiWidth = 200;
    ctx.uiHeight = 200;

    TestScrollArea area;
    area.anchor = Anchor::BottomLeft;
    area.width = 100.0f;
    area.height = 100.0f;
    area.setContentHeight(300.0f);

    UIInputEvent wheelDown;
    wheelDown.type = UIInputEventType::Scroll;
    wheelDown.x = 50.0f;
    wheelDown.y = 50.0f;
    wheelDown.scrollY = -1.0f;
    if (area.onInput(wheelDown, ctx) != UIEventResult::Handled) {
        return fail("wheel scroll inside area should be handled");
    }
    if (std::fabs(area.getScrollOffset() - 40.0f) > 0.001f) {
        return fail("wheel down should increase scroll offset");
    }

    area.setScrollOffset(0.0f);

    constexpr float kThumbCenterUiY = 100.0f - (100.0f / 300.0f * 100.0f) * 0.5f;
    constexpr float kThumbTravel = 100.0f - (100.0f / 300.0f * 100.0f);
    constexpr float kDragDistance = 30.0f;
    constexpr float kExpectedOffset = (kDragDistance / kThumbTravel) * 200.0f;

    if (area.onInput(pointerEvent(UIInputEventType::PointerDown, 96.0f, kThumbCenterUiY), ctx) !=
        UIEventResult::Consumed) {
        return fail("pointer down on top-positioned scrollbar thumb should start drag");
    }
    if (area.onInput(pointerEvent(UIInputEventType::PointerMove, 96.0f, kThumbCenterUiY - kDragDistance),
                     ctx) != UIEventResult::Consumed) {
        return fail("pointer move while dragging should be consumed");
    }
    if (std::fabs(area.getScrollOffset() - kExpectedOffset) > 0.001f) {
        return fail("dragging thumb downward should increase scroll offset proportionally");
    }

    if (area.onInput(pointerEvent(UIInputEventType::PointerUp, 96.0f, kThumbCenterUiY - kDragDistance), ctx) !=
        UIEventResult::Consumed) {
        return fail("pointer up should finish scrollbar drag");
    }

    TestScrollArea clippedArea;
    clippedArea.anchor = Anchor::BottomLeft;
    clippedArea.width = 100.0f;
    clippedArea.height = 100.0f;
    clippedArea.setContentHeight(300.0f);
    clippedArea.setScrollOffset(100.0f);

    auto inputChild = std::make_unique<InputHitWidget>();
    inputChild->anchor = Anchor::BottomLeft;
    inputChild->width = 20.0f;
    inputChild->height = 20.0f;
    InputHitWidget* inputChildPtr = inputChild.get();
    clippedArea.addChild(std::move(inputChild));

    if (clippedArea.onInput(pointerEvent(UIInputEventType::PointerDown, 10.0f, 110.0f), ctx) != UIEventResult::Ignored) {
        return fail("input outside scroll viewport should be ignored even when it hits scrolled child bounds");
    }
    if (inputChildPtr->hitCount != 0) {
        return fail("scrolled-out child should not receive clipped pointer input");
    }

    TestScrollArea overlayArea;
    overlayArea.anchor = Anchor::BottomLeft;
    overlayArea.width = 100.0f;
    overlayArea.height = 100.0f;
    overlayArea.setContentHeight(300.0f);
    overlayArea.setScrollOffset(40.0f);

    auto overlayChild = std::make_unique<OverlayHitWidget>();
    overlayChild->anchor = Anchor::BottomLeft;
    overlayChild->width = 20.0f;
    overlayChild->height = 20.0f;
    overlayArea.addChild(std::move(overlayChild));

    if (overlayArea.onOverlayInput(pointerEvent(UIInputEventType::PointerMove, 10.0f, 50.0f), ctx) !=
        UIEventResult::Handled) {
        return fail("overlay input should use scrolled child position");
    }
    if (overlayArea.onOverlayInput(pointerEvent(UIInputEventType::PointerMove, 10.0f, 10.0f), ctx) !=
        UIEventResult::Ignored) {
        return fail("overlay input should not use unscrolled child position");
    }

    // --- Scrollbar track click pages toward click position outside thumb ---
    TestScrollArea trackArea;
    trackArea.anchor = Anchor::BottomLeft;
    trackArea.width = 100.0f;
    trackArea.height = 100.0f;
    trackArea.setContentHeight(300.0f);

    // At offset 0, thumb occupies UI Y [66.67, 100]; clicking below thumb pages down by viewport height (100).
    if (trackArea.onInput(pointerEvent(UIInputEventType::PointerDown, 96.0f, 20.0f), ctx) !=
        UIEventResult::Consumed) {
        return fail("scrollbar track click outside thumb should be consumed");
    }
    if (!nearEqual(trackArea.getScrollOffset(), 100.0f)) {
        return fail("track click below thumb should page scroll offset up by one viewport");
    }

    // A track click must page once without entering thumb drag mode on subsequent pointer moves.
    if (trackArea.onInput(pointerEvent(UIInputEventType::PointerMove, 96.0f, 50.0f), ctx) ==
            UIEventResult::Consumed ||
        !nearEqual(trackArea.getScrollOffset(), 100.0f)) {
        return fail("scrollbar track click should not start thumb drag");
    }

    // At offset 100, thumb spans [33.33, 66.67]; another click at y=20 pages down and clamps to maxScroll (200).
    trackArea.onInput(pointerEvent(UIInputEventType::PointerDown, 96.0f, 20.0f), ctx);
    if (!nearEqual(trackArea.getScrollOffset(), 200.0f)) {
        return fail("track paging should clamp to maxScroll");
    }

    // At offset 200, thumb is at bottom ([0, 33.33]); clicking above thumb (y=90) pages back up by one page.
    if (trackArea.onInput(pointerEvent(UIInputEventType::PointerDown, 96.0f, 90.0f), ctx) !=
        UIEventResult::Consumed) {
        return fail("track click above thumb should be consumed");
    }
    if (!nearEqual(trackArea.getScrollOffset(), 100.0f)) {
        return fail("track click above thumb should page scroll offset down by one viewport");
    }

    // Hidden scrollbar ignores track clicks.
    trackArea.setScrollbarVisible(false);
    if (trackArea.onInput(pointerEvent(UIInputEventType::PointerDown, 96.0f, 20.0f), ctx) ==
            UIEventResult::Consumed ||
        !nearEqual(trackArea.getScrollOffset(), 100.0f)) {
        return fail("hidden scrollbar must not react to track clicks");
    }
    trackArea.setScrollbarVisible(true);

    // --- scrollRangeIntoView ---
    TestScrollArea rangeArea;
    rangeArea.anchor = Anchor::BottomLeft;
    rangeArea.width = 100.0f;
    rangeArea.height = 100.0f;
    rangeArea.setContentHeight(300.0f);

    // Range below currently visible local content range brings its bottom into view.
    rangeArea.scrollRangeIntoView(-180.0f, -160.0f);
    if (!nearEqual(rangeArea.getScrollOffset(), 180.0f)) {
        return fail("scrollRangeIntoView should scroll down to reveal range below viewport");
    }

    // Range above visible local content range brings its top into view.
    rangeArea.scrollRangeIntoView(60.0f, 80.0f);
    if (!nearEqual(rangeArea.getScrollOffset(), 20.0f)) {
        return fail("scrollRangeIntoView should scroll up to reveal range above viewport");
    }

    // Already visible range leaves scroll offset unchanged.
    rangeArea.setScrollOffset(50.0f);
    rangeArea.scrollRangeIntoView(10.0f, 30.0f);
    if (!nearEqual(rangeArea.getScrollOffset(), 50.0f)) {
        return fail("scrollRangeIntoView should not change offset when range is already visible");
    }

    // Far out-of-content range clamps to valid scroll limits, and reversed arguments are equivalent.
    rangeArea.setScrollOffset(0.0f);
    rangeArea.scrollRangeIntoView(-500.0f, -480.0f);
    if (!nearEqual(rangeArea.getScrollOffset(), 200.0f)) {
        return fail("scrollRangeIntoView should clamp target offset to maxScroll");
    }

    rangeArea.setScrollOffset(0.0f);
    rangeArea.scrollRangeIntoView(-160.0f, -180.0f);
    if (!nearEqual(rangeArea.getScrollOffset(), 180.0f)) {
        return fail("scrollRangeIntoView should accept minY/maxY in either order");
    }

    // --- scrollWidgetIntoView ---
    auto container = std::make_unique<UIWidget>();
    container->anchor = Anchor::BottomLeft;
    container->x = 0.0f;
    container->y = 100.0f - 300.0f; // Same top-aligned layout convention used by UIScrollArea content stacks.
    container->width = 100.0f;
    container->height = 300.0f;

    auto item = std::make_unique<UIWidget>();
    item->anchor = Anchor::BottomLeft;
    item->x = 0.0f;
    item->y = 10.0f;
    item->width = 80.0f;
    item->height = 20.0f;
    UIWidget* itemPtr = item.get();
    container->addChild(std::move(item));
    rangeArea.addChild(std::move(container));

    rangeArea.setScrollOffset(0.0f);
    rangeArea.scrollWidgetIntoView(*itemPtr, ctx);
    if (!nearEqual(rangeArea.getScrollOffset(), 190.0f)) {
        return fail("scrollWidgetIntoView should bring offscreen bottom item into viewport");
    }

    rangeArea.scrollWidgetIntoView(*itemPtr, ctx);
    if (!nearEqual(rangeArea.getScrollOffset(), 190.0f)) {
        return fail("scrollWidgetIntoView should be idempotent once target is visible");
    }

    return EXIT_SUCCESS;
}
