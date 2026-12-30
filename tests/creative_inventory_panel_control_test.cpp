#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <GLFW/glfw3.h>

#include "../src/item/Item.h"
#include "../src/locale/LocaleManager.h"
#include "../src/ui/inventory/CreativeInventoryPanelControl.h"

namespace {
int fail(const char* message) {
    std::cerr << "[creative_inventory_panel_control_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

[[nodiscard]] UIInputEvent makeTextInputEvent(const std::uint32_t codepoint) {
    UIInputEvent event{};
    event.type = UIInputEventType::TextInput;
    event.codepoint = codepoint;
    return event;
}

[[nodiscard]] UIInputEvent makeKeyDownEvent(const int key) {
    UIInputEvent event{};
    event.type = UIInputEventType::KeyDown;
    event.key = key;
    return event;
}

[[nodiscard]] std::string toLowerAsciiCopy(std::string_view text) {
    std::string result(text);
    for (char& ch : result) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return result;
}

[[nodiscard]] std::vector<ItemID> filterSourceByPath(const std::vector<ItemID>& source, const std::string& query) {
    const std::string lowerQuery = toLowerAsciiCopy(query);
    std::vector<ItemID> matches;
    for (const ItemID itemId : source) {
        const std::string lowerPath = toLowerAsciiCopy(ItemRegistry::get(itemId).namespacedId.path());
        if (lowerPath.find(lowerQuery) != std::string::npos) {
            matches.push_back(itemId);
        }
    }
    return matches;
}
} // namespace

int main() {
    CreativeInventoryPanelControl panel;
    UIRenderContext ctx{};
    ctx.uiWidth = 400;
    ctx.uiHeight = 300;

    if (panel.visible) {
        return fail("panel should default to hidden");
    }
    if (panel.getTab() != CreativeInventoryTab::PlayerInventory) {
        return fail("default tab should be player inventory");
    }
    if (panel.onInput({UIInputEventType::PointerMove, 10.0f, 10.0f, UIPointerButton::None}, ctx) !=
        UIEventResult::Ignored) {
        return fail("hidden panel should ignore input");
    }

    CreativeInventoryLayout layout;
    layout.panelScale = 1.0f;
    panel.setLayout(layout);
    panel.setVisible(true);

    // Pointer coordinates use the same bottom-left origin as the panel layout.
    const UIInputEvent clickAllItemsTab{UIInputEventType::PointerDown, 110.0f, 223.0f, UIPointerButton::Primary};
    if (panel.onInput(clickAllItemsTab, ctx) != UIEventResult::Consumed) {
        return fail("clicking all items tab should be consumed");
    }
    if (panel.getTab() != CreativeInventoryTab::AllItems) {
        return fail("all items tab should be selected");
    }

    ItemID manyItems[64]{};
    for (int i = 0; i < 64; ++i) {
        manyItems[i] = static_cast<ItemID>(i + 1);
    }
    panel.setCreativeItemsForTest(manyItems, 64);
    if (!panel.isScrollerEnabledForTest()) {
        return fail("scroller should be enabled when creative items exceed one page");
    }

    UIInputEvent scrollDown{};
    scrollDown.type = UIInputEventType::Scroll;
    scrollDown.x = 180.0f;
    scrollDown.y = 180.0f;
    scrollDown.scrollY = -1.0f;
    if (panel.onInput(scrollDown, ctx) != UIEventResult::Consumed) {
        return fail("scrolling enabled creative list should be consumed");
    }
    if (panel.getScrollRowForTest() != 1) {
        return fail("scroll down should increment scroll row");
    }
    for (int i = 0; i < 20; ++i) {
        panel.onInput(scrollDown, ctx);
    }
    if (panel.getScrollRowForTest() != 4) {
        return fail("scroll row should clamp to max row");
    }

    ItemID fewItems[4] = {1, 2, 3, 4};
    panel.setCreativeItemsForTest(fewItems, 4);
    if (panel.isScrollerEnabledForTest()) {
        return fail("scroller should be disabled for less than one page");
    }
    if (panel.getScrollRowForTest() != 0) {
        return fail("scroll row should clamp back to zero");
    }
    if (panel.onInput(scrollDown, ctx) != UIEventResult::Handled) {
        return fail("disabled scroller should handle but not consume scroll");
    }
    if (panel.getScrollRowForTest() != 0) {
        return fail("disabled scroller should not change scroll row");
    }

    ItemID clickItems[46]{};
    for (int i = 0; i < 46; ++i) {
        clickItems[i] = static_cast<ItemID>(100 + i);
    }
    panel.setCreativeItemsForTest(clickItems, 46);
    const UIInputEvent clickFirstCreativeSlot{UIInputEventType::PointerDown, 113.0f, 185.0f, UIPointerButton::Primary};
    if (panel.onInput(clickFirstCreativeSlot, ctx) != UIEventResult::Consumed) {
        return fail("clicking creative item slot should be consumed");
    }
    if (panel.getLastActivatedCreativeItem() != 100) {
        return fail("activated creative item should match first visible item");
    }

    const UIInputEvent clickPlayerInventoryTab{UIInputEventType::PointerDown, 270.0f, 223.0f, UIPointerButton::Primary};
    if (panel.onInput(clickPlayerInventoryTab, ctx) != UIEventResult::Consumed) {
        return fail("clicking player inventory tab should be consumed");
    }
    if (panel.getTab() != CreativeInventoryTab::PlayerInventory) {
        return fail("player inventory tab should be selected");
    }

    // Both tabs must remain reachable after a smaller viewport forces panel scaling.
    ctx.uiWidth = 220;
    ctx.uiHeight = 180;
    panel.setTab(CreativeInventoryTab::PlayerInventory);
    if (panel.onInput({UIInputEventType::PointerDown, 35.0f, 159.0f, UIPointerButton::Primary}, ctx) !=
            UIEventResult::Consumed ||
        panel.getTab() != CreativeInventoryTab::AllItems) {
        return fail("all items tab should remain clickable after a viewport resize");
    }
    if (panel.onInput({UIInputEventType::PointerDown, 165.0f, 159.0f, UIPointerButton::Primary}, ctx) !=
            UIEventResult::Consumed ||
        panel.getTab() != CreativeInventoryTab::PlayerInventory) {
        return fail("inventory tab should remain clickable after a viewport resize");
    }

    // Restore the reference viewport and AllItems tab for scrollbar and search tests.
    ctx.uiWidth = 400;
    ctx.uiHeight = 300;
    panel.setLayout(layout);
    panel.setTab(CreativeInventoryTab::AllItems);
    panel.setCreativeItemsForTest(manyItems, 64);

    // Track geometry at 400x300 with scale 1: x in [277.5, 289.5), y in [98, 188), thumb travel height = 75.
    UIInputEvent trackClick{};
    trackClick.type = UIInputEventType::PointerDown;
    trackClick.button = UIPointerButton::Primary;
    trackClick.x = 283.5f;
    trackClick.y = 99.0f;
    if (panel.onInput(trackClick, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() != 4) {
        return fail("clicking bottom of scrollbar track should jump to max scroll row");
    }

    UIInputEvent pointerUp{};
    pointerUp.type = UIInputEventType::PointerUp;
    pointerUp.button = UIPointerButton::Primary;
    pointerUp.x = 283.5f;
    pointerUp.y = 99.0f;
    if (panel.onInput(pointerUp, ctx) != UIEventResult::Consumed) {
        return fail("pointer up after track click should be consumed to end drag");
    }

    trackClick.y = 187.0f;
    if (panel.onInput(trackClick, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() != 0) {
        return fail("clicking top of scrollbar track should jump to scroll row zero");
    }
    pointerUp.y = 187.0f;
    if (panel.onInput(pointerUp, ctx) != UIEventResult::Consumed) {
        return fail("pointer up after top track click should be consumed");
    }

    // At row zero the thumb occupies y in [173, 188] with center at 180.5.
    UIInputEvent thumbDown{};
    thumbDown.type = UIInputEventType::PointerDown;
    thumbDown.button = UIPointerButton::Primary;
    thumbDown.x = 283.5f;
    thumbDown.y = 180.5f;
    if (panel.onInput(thumbDown, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() != 0) {
        return fail("grabbing thumb center at row zero should start drag without jumping");
    }

    UIInputEvent dragMove{};
    dragMove.type = UIInputEventType::PointerMove;
    dragMove.button = UIPointerButton::None;
    dragMove.x = 283.5f;
    dragMove.y = 143.0f;
    if (panel.onInput(dragMove, ctx) != UIEventResult::Consumed) {
        return fail("pointer move during scrollbar drag should be consumed");
    }
    const int midDragRow = panel.getScrollRowForTest();
    if (midDragRow <= 0 || midDragRow >= 4) {
        return fail("dragging thumb halfway should move scroll row smoothly to an intermediate row");
    }

    dragMove.y = 105.5f;
    if (panel.onInput(dragMove, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() != 4) {
        return fail("dragging thumb to bottom of track should reach max scroll row");
    }

    pointerUp.y = 105.5f;
    if (panel.onInput(pointerUp, ctx) != UIEventResult::Consumed) {
        return fail("pointer up after thumb drag should be consumed");
    }

    dragMove.y = 180.5f;
    panel.onInput(dragMove, ctx);
    if (panel.getScrollRowForTest() != 4) {
        return fail("pointer move after pointer up should not change scroll row");
    }

    thumbDown.y = 105.5f;
    if (panel.onInput(thumbDown, ctx) != UIEventResult::Consumed) {
        return fail("grabbing bottom thumb should be consumed");
    }
    panel.setVisible(false);
    panel.setVisible(true);
    panel.onInput(dragMove, ctx);
    if (panel.getScrollRowForTest() != 4) {
        return fail("setVisible(false) should cancel active scrollbar drag");
    }

    // Search filtering uses real registry item IDs so namespaced paths are meaningful.
    (void)ItemRegistry::get(0);
    const size_t registryCount = ItemRegistry::getItemCount();
    std::vector<ItemID> sourceItems;
    for (size_t id = 1; id < registryCount && sourceItems.size() < 54; ++id) {
        const ItemID itemId = static_cast<ItemID>(id);
        if (ItemRegistry::get(itemId).maxStack != 0) {
            sourceItems.push_back(itemId);
        }
    }
    if (sourceItems.size() < 40) {
        return fail("item registry should provide enough creative items for search tests");
    }

    std::string chosenQuery;
    for (const ItemID candidateId : sourceItems) {
        const std::string path(ItemRegistry::get(candidateId).namespacedId.path());
        for (std::size_t len = 3; len <= std::min<std::size_t>(path.size(), 6) && chosenQuery.empty(); ++len) {
            const std::string candidate = path.substr(0, len);
            const auto matches = filterSourceByPath(sourceItems, candidate);
            if (!matches.empty() && matches.size() < sourceItems.size()) {
                chosenQuery = candidate;
            }
        }
        if (!chosenQuery.empty()) {
            break;
        }
    }
    if (chosenQuery.empty()) {
        return fail("could not derive a selective path query from registry items");
    }
    const std::vector<ItemID> expectedMatches = filterSourceByPath(sourceItems, chosenQuery);

    panel.setCreativeItemsForTest(sourceItems.data(), static_cast<int>(sourceItems.size()));
    if (!panel.isScrollerEnabledForTest()) {
        return fail("54 source items should enable the creative scroller before filtering");
    }
    if (panel.onInput(scrollDown, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() == 0) {
        return fail("creative list should scroll before applying search query");
    }

    std::string upperQuery = chosenQuery;
    for (char& ch : upperQuery) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    panel.setSearchQuery(upperQuery);
    if (panel.getSearchQuery() != upperQuery ||
        panel.getFilteredCreativeItemCountForTest() != static_cast<int>(expectedMatches.size())) {
        return fail("setSearchQuery should case-insensitively filter creative items by registry path");
    }
    if (panel.getScrollRowForTest() != 0) {
        return fail("setSearchQuery should reset scroll row to zero");
    }

    const UIInputEvent clickFilteredFirstSlot{UIInputEventType::PointerDown, 120.0f, 179.0f, UIPointerButton::Primary};
    if (panel.onInput(clickFilteredFirstSlot, ctx) != UIEventResult::Consumed ||
        panel.getLastActivatedCreativeItem() != expectedMatches.front()) {
        return fail("clicking first filtered slot should activate the first matching item");
    }

    panel.clearSearchQuery();
    if (!panel.getSearchQuery().empty() ||
        panel.getFilteredCreativeItemCountForTest() != static_cast<int>(sourceItems.size()) ||
        !panel.isScrollerEnabledForTest()) {
        return fail("clearSearchQuery should restore full creative item list and scroller range");
    }

    // Interactive typing filters incrementally, resets scroll, and ignores control codepoints.
    if (panel.onInput(scrollDown, ctx) != UIEventResult::Consumed || panel.getScrollRowForTest() == 0) {
        return fail("creative list should scroll before interactive typing");
    }
    std::string typedQuery;
    for (char ch : chosenQuery) {
        const auto cp = static_cast<std::uint32_t>(static_cast<unsigned char>(ch));
        if (panel.onInput(makeTextInputEvent(cp), ctx) != UIEventResult::Consumed) {
            return fail("printable TextInput on AllItems tab should be consumed by search");
        }
        typedQuery += ch;
        const auto prefixMatches = filterSourceByPath(sourceItems, typedQuery);
        if (panel.getSearchQuery() != typedQuery ||
            panel.getFilteredCreativeItemCountForTest() != static_cast<int>(prefixMatches.size())) {
            return fail("typed query prefix should match expected filtered item count");
        }
        if (panel.getScrollRowForTest() != 0) {
            return fail("typing into search should keep scroll row at zero");
        }
    }

    if (panel.onInput(makeTextInputEvent(10u), ctx) == UIEventResult::Consumed ||
        panel.getSearchQuery() != chosenQuery) {
        return fail("non-printable TextInput codepoint should not modify search query");
    }

    // Backspace removes one character at a time and restores the full list once empty.
    std::string expectedBackspaceQuery = chosenQuery;
    expectedBackspaceQuery.pop_back();
    if (panel.onInput(makeKeyDownEvent(GLFW_KEY_BACKSPACE), ctx) != UIEventResult::Consumed ||
        panel.getSearchQuery() != expectedBackspaceQuery) {
        return fail("Backspace should remove the last query character and be consumed");
    }
    while (!expectedBackspaceQuery.empty()) {
        expectedBackspaceQuery.pop_back();
        if (panel.onInput(makeKeyDownEvent(GLFW_KEY_BACKSPACE), ctx) != UIEventResult::Consumed ||
            panel.getSearchQuery() != expectedBackspaceQuery) {
            return fail("repeated Backspace should progressively clear search query");
        }
    }
    if (panel.getFilteredCreativeItemCountForTest() != static_cast<int>(sourceItems.size())) {
        return fail("emptying query via Backspace should restore the full creative item list");
    }
    if (panel.onInput(makeKeyDownEvent(GLFW_KEY_BACKSPACE), ctx) == UIEventResult::Consumed) {
        return fail("Backspace with empty query should not be consumed by search");
    }

    // Multi-byte UTF-8 characters are appended as complete sequences and erased on codepoint boundaries.
    if (panel.onInput(makeTextInputEvent(0x77F3u), ctx) != UIEventResult::Consumed ||
        panel.getSearchQuery() != "\xE7\x9F\xB3" ||
        panel.onInput(makeKeyDownEvent(GLFW_KEY_BACKSPACE), ctx) != UIEventResult::Consumed ||
        !panel.getSearchQuery().empty()) {
        return fail("UTF-8 text input and Backspace should preserve codepoint boundaries");
    }

    // Cancel command and Escape clear a non-empty query without closing the inventory, then pass through when empty.
    UIInputEvent cancelCommand{};
    cancelCommand.type = UIInputEventType::Command;
    cancelCommand.command = UICommand::Cancel;

    panel.setSearchQuery(chosenQuery);
    if (panel.onInput(cancelCommand, ctx) != UIEventResult::Consumed || !panel.getSearchQuery().empty() ||
        panel.getFilteredCreativeItemCountForTest() != static_cast<int>(sourceItems.size())) {
        return fail("Cancel command with non-empty query should clear query, restore items, and consume event");
    }
    if (panel.onInput(cancelCommand, ctx) == UIEventResult::Consumed) {
        return fail("Cancel command with empty query should pass through to close inventory");
    }

    panel.setSearchQuery(chosenQuery);
    if (panel.onInput(makeKeyDownEvent(GLFW_KEY_ESCAPE), ctx) != UIEventResult::Consumed ||
        !panel.getSearchQuery().empty() ||
        panel.getFilteredCreativeItemCountForTest() != static_cast<int>(sourceItems.size())) {
        return fail("Escape with non-empty query should clear query, restore items, and consume event");
    }
    if (panel.onInput(makeKeyDownEvent(GLFW_KEY_ESCAPE), ctx) == UIEventResult::Consumed) {
        return fail("Escape with empty query should not be consumed by search");
    }

    // Out-of-range test item IDs are guarded safely during filtering.
    const ItemID mixedIds[3] = {static_cast<ItemID>(registryCount + 5000u), expectedMatches[0], sourceItems.back()};
    panel.setCreativeItemsForTest(mixedIds, 3);
    panel.setSearchQuery(chosenQuery);
    const int expectedMixedMatches =
        static_cast<int>(filterSourceByPath(std::vector<ItemID>{expectedMatches[0], sourceItems.back()}, chosenQuery).size());
    if (panel.getFilteredCreativeItemCountForTest() != expectedMixedMatches) {
        return fail("out-of-range test item IDs should be safely skipped during search filtering");
    }

    // Localized item names participate in matching when a LocaleManager is supplied.
    LocaleManager localeManager;
    if (localeManager.loadLanguage("en_us")) {
        const std::string sampleName = localeManager.getItemName(ItemRegistry::get(sourceItems[0]).namespacedId.path());
        if (!sampleName.empty()) {
            const std::string lowerName = toLowerAsciiCopy(sampleName);
            int expectedLocalCount = 0;
            for (const ItemID itemId : sourceItems) {
                const std::string lowerPath = toLowerAsciiCopy(ItemRegistry::get(itemId).namespacedId.path());
                const std::string lowerLocal = toLowerAsciiCopy(localeManager.getItemName(ItemRegistry::get(itemId).namespacedId.path()));
                if (lowerPath.find(lowerName) != std::string::npos || lowerLocal.find(lowerName) != std::string::npos) {
                    ++expectedLocalCount;
                }
            }
            panel.setCreativeItemsForTest(sourceItems.data(), static_cast<int>(sourceItems.size()));
            panel.setSearchQuery(sampleName, &localeManager);
            if (expectedLocalCount <= 0 ||
                panel.getFilteredCreativeItemCountForTest() != expectedLocalCount) {
                return fail("setSearchQuery with LocaleManager should match localized item names case-insensitively");
            }
        }
    }

    panel.clearSearchQuery();
    panel.shutdown();
    std::cout << "[creative_inventory_panel_control_test] PASS\n";
    return EXIT_SUCCESS;
}
