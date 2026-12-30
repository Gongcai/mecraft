#include "SaveListScreen.h"

#include "../widgets/UIButton.h"
#include "../widgets/UIPanel.h"
#include "../widgets/UIScrollArea.h"
#include "../widgets/UIText.h"
#include "../widgets/UIImage.h"
#include "../widgets/UIModal.h"
#include "../layout/UIStackLayout.h"
#include "../../resource/GameResources.h"
#include "../../locale/LocaleManager.h"
#include "../../save/SaveManager.h"

#include <algorithm>

// ---------------------------------------------------------------------------
// ClickablePanel – a UIPanel that fires a callback on click.
// Defined locally to avoid modifying the shared UIPanel widget.
// ---------------------------------------------------------------------------

namespace {

class ClickablePanel : public UIPanel {
public:
    ClickablePanel() {
        interactive = true;
        focusable = true;
    }

    void setOnClick(std::function<void()> cb) { m_onClick = std::move(cb); }
    bool isHovered() const { return m_hovered; }

    void syncVisualState() {
        const bool active = m_hovered || isFocused();
        if (m_pressed) {
            setBackgroundColor({0.050f, 0.076f, 0.050f, 0.78f});
            setBorderColor({0.640f, 0.760f, 0.540f, 0.82f});
            setBorderWidth(3.0f);
        } else if (active) {
            setBackgroundColor({0.070f, 0.108f, 0.066f, 0.74f});
            setBorderColor({0.660f, 0.800f, 0.560f, 0.88f});
            setBorderWidth(3.0f);
        } else {
            setBackgroundColor({0.078f, 0.094f, 0.086f, 0.58f});
            setBorderColor({0.590f, 0.660f, 0.530f, 0.54f});
            setBorderWidth(2.0f);
        }
    }

    void setFocused(bool focused) override {
        UIPanel::setFocused(focused);
        syncVisualState();
    }

    UIEventResult onInput(const UIInputEvent& event, const UIRenderContext& ctx) override {
        if (!visible || !interactive)
            return UIEventResult::Ignored;

        // Let children (such as per-entry action buttons) handle first
        UIEventResult childResult = UIPanel::onInput(event, ctx);
        if (childResult == UIEventResult::Consumed) {
            // A child consumed the event; cancel any panel press state so the
            // panel cannot emit a click on a later release.
            if (m_pressed) {
                m_pressed = false;
                syncVisualState();
            }
            return UIEventResult::Consumed;
        }
        if (event.type == UIInputEventType::PointerDown && childResult == UIEventResult::Handled) {
            // A child handled the press; do not start a panel click.
            if (m_pressed) {
                m_pressed = false;
                syncVisualState();
            }
            return UIEventResult::Handled;
        }

        bool inside = hitTest(event.x, event.y, ctx);

        switch (event.type) {
        case UIInputEventType::PointerMove:
            if (m_hovered != inside) {
                m_hovered = inside;
                syncVisualState();
            }
            return inside ? UIEventResult::Handled : UIEventResult::Ignored;

        case UIInputEventType::PointerDown:
            if (event.button == UIPointerButton::Primary && inside) {
                m_pressed = true;
                requestFocus();
                syncVisualState();
                return UIEventResult::Handled;
            }
            break;

        case UIInputEventType::PointerUp:
            if (event.button == UIPointerButton::Primary && m_pressed && inside) {
                m_pressed = false;
                syncVisualState();
                if (m_onClick)
                    m_onClick();
                return UIEventResult::Consumed;
            }
            if (m_pressed) {
                m_pressed = false;
                syncVisualState();
            }
            break;

        case UIInputEventType::Command:
            if (isFocused() && event.command == UICommand::Activate) {
                if (m_onClick)
                    m_onClick();
                return UIEventResult::Consumed;
            }
            break;

        default: break;
        }
        return UIEventResult::Ignored;
    }

private:
    std::function<void()> m_onClick;
    bool m_hovered = false;
    bool m_pressed = false;
};

} // anonymous namespace

// ===========================================================================
// SaveListScreen implementation
// ===========================================================================

void SaveListScreen::buildUI(GameResources& resources, RhiDevice& rhiDevice) {
    m_resources = &resources;
    m_rhiDevice = &rhiDevice;
    m_bgPanel = nullptr;
    m_title = nullptr;
    m_scrollArea = nullptr;
    m_saveListStack = nullptr;
    m_createButton = nullptr;
    m_backButton = nullptr;
    m_emptyText = nullptr;
    m_deleteModal = nullptr;
    m_deleteMessage = nullptr;
    m_modalCancelButton = nullptr;
    m_modalDeleteButton = nullptr;
    m_deleteButtons.clear();
    m_pendingFolderName.clear();
    m_pendingDisplayName.clear();

    const LocaleManager* locale = getLocaleManager();

    // -- Background overlay --
    auto bgPanel = std::make_unique<UIPanel>();
    bgPanel->setTone(UIPanelTone::Overlay);
    bgPanel->anchor = Anchor::BottomLeft;
    bgPanel->width = 9999.0f;
    bgPanel->height = 9999.0f;
    m_bgPanel = bgPanel.get();
    addRoot(std::move(bgPanel));

    // -- Title --
    auto title = std::make_unique<UIText>();
    title->setText(getLocaleManager() ? getLocaleManager()->tr("select_world") : "SELECT WORLD");
    title->setTextScale(3.0f);
    title->setTone(UITextTone::OnOverlay);
    title->setAlignment(TextAlignment::Center);
    title->anchor = Anchor::TopCenter;
    title->anchorOffsetY = -40.0f;
    title->width = 400.0f;
    title->height = 40.0f;
    m_title = title.get();
    addRoot(std::move(title));

    // -- Scroll area for save entries --
    auto scrollArea = std::make_unique<UIScrollArea>();
    scrollArea->width = 700.0f;
    scrollArea->height = 480.0f;
    scrollArea->anchor = Anchor::Center;
    scrollArea->anchorOffsetY = 20.0f;
    m_scrollArea = scrollArea.get();

    auto stack = std::make_unique<UIStackLayout>();
    stack->setDirection(StackDirection::Vertical);
    stack->setSpacing(kEntrySpacing);
    stack->anchor = Anchor::BottomLeft;
    stack->width = scrollArea->width - 20.0f;
    m_saveListStack = stack.get();

    scrollArea->addChild(std::move(stack));
    addRoot(std::move(scrollArea));

    // -- Empty placeholder --
    auto emptyText = std::make_unique<UIText>();
    emptyText->setText(getLocaleManager() ? getLocaleManager()->tr("no_saves") : "No saves found. Create a new world!");
    emptyText->setTextScale(1.5f);
    emptyText->setTone(UITextTone::OnOverlayMuted);
    emptyText->setAlignment(TextAlignment::Center);
    emptyText->anchor = Anchor::Center;
    emptyText->anchorOffsetY = 20.0f;
    emptyText->width = 500.0f;
    emptyText->height = 30.0f;
    emptyText->visible = false;
    m_emptyText = emptyText.get();
    addRoot(std::move(emptyText));

    // -- "Create New World" button --
    auto createBtn = std::make_unique<UIButton>();
    createBtn->setText(getLocaleManager() ? getLocaleManager()->tr("create_new_world") : "CREATE NEW WORLD");
    createBtn->setTextScale(1.8f);
    createBtn->width = 260.0f;
    createBtn->height = 44.0f;
    createBtn->anchor = Anchor::BottomCenter;
    createBtn->anchorOffsetX = 140.0f;
    createBtn->anchorOffsetY = 50.0f;
    createBtn->setTone(UIButtonTone::Success);
    createBtn->setOnClick([this]() {
        if (onCreateNewClicked)
            onCreateNewClicked();
    });
    m_createButton = createBtn.get();
    addRoot(std::move(createBtn));

    // -- "Back" button --
    auto backBtn = std::make_unique<UIButton>();
    backBtn->setText(getLocaleManager() ? getLocaleManager()->tr("back") : "BACK");
    backBtn->setTextScale(1.8f);
    backBtn->width = 180.0f;
    backBtn->height = 44.0f;
    backBtn->anchor = Anchor::BottomCenter;
    backBtn->anchorOffsetX = -140.0f;
    backBtn->anchorOffsetY = 50.0f;
    backBtn->setTone(UIButtonTone::Secondary);
    backBtn->setOnClick([this]() {
        if (onBackClicked)
            onBackClicked();
    });
    m_backButton = backBtn.get();
    addRoot(std::move(backBtn));

    // -- Delete confirmation modal (hidden until a delete button is clicked) --
    auto modal = std::make_unique<UIModal>();
    modal->setTitle(locale ? locale->tr("confirm_delete_world") : "Delete World");
    modal->setCloseOnOverlayClick(true);
    modal->onClose = [this]() {
        m_pendingFolderName.clear();
        m_pendingDisplayName.clear();
    };

    UIPanel& modalContent = modal->getContentPanel();

    auto messageText = std::make_unique<UIText>();
    messageText->setText(locale ? locale->tr("confirm_delete_world_msg")
                                : "Are you sure you want to delete this world? This cannot be undone.");
    messageText->setTextScale(1.2f);
    messageText->setTone(UITextTone::OnOverlay);
    messageText->setAlignment(TextAlignment::Center);
    messageText->anchor = Anchor::BottomLeft;
    messageText->x = kModalPadding;
    messageText->y = kModalPadding + kModalButtonHeight + kModalMessageGap;
    messageText->width = kModalPanelWidth - 2.0f * kModalPadding;
    messageText->height = 60.0f;
    m_deleteMessage = messageText.get();
    modalContent.addChild(std::move(messageText));

    const float modalButtonsWidth = 2.0f * kModalButtonWidth + kModalButtonSpacing;
    const float modalButtonsStartX = (kModalPanelWidth - modalButtonsWidth) * 0.5f;

    auto cancelBtn = std::make_unique<UIButton>();
    cancelBtn->setText(locale ? locale->tr("cancel") : "Cancel");
    cancelBtn->setTextScale(1.2f);
    cancelBtn->width = kModalButtonWidth;
    cancelBtn->height = kModalButtonHeight;
    cancelBtn->anchor = Anchor::BottomLeft;
    cancelBtn->x = modalButtonsStartX;
    cancelBtn->y = kModalPadding;
    cancelBtn->setTone(UIButtonTone::Secondary);
    cancelBtn->setOnClick([this]() {
        if (m_deleteModal)
            m_deleteModal->close();
    });
    m_modalCancelButton = cancelBtn.get();
    modalContent.addChild(std::move(cancelBtn));

    auto confirmBtn = std::make_unique<UIButton>();
    confirmBtn->setText(locale ? locale->tr("delete") : "Delete");
    confirmBtn->setTextScale(1.2f);
    confirmBtn->width = kModalButtonWidth;
    confirmBtn->height = kModalButtonHeight;
    confirmBtn->anchor = Anchor::BottomLeft;
    confirmBtn->x = modalButtonsStartX + kModalButtonWidth + kModalButtonSpacing;
    confirmBtn->y = kModalPadding;
    confirmBtn->setTone(UIButtonTone::Danger);
    confirmBtn->setOnClick([this]() {
        confirmDelete();
    });
    m_modalDeleteButton = confirmBtn.get();
    modalContent.addChild(std::move(confirmBtn));

    m_deleteModal = modal.get();
    addRoot(std::move(modal));

    registerFloatTween(m_titleSlideY);
}

// ---------------------------------------------------------------------------
// Scene lifecycle
// ---------------------------------------------------------------------------

void SaveListScreen::onSceneEnter() {
    refreshSaveList();
    m_titleSlideY.start(-60.0f, -40.0f, kTitleDropDuration, EasingType::BackOut);
}

void SaveListScreen::updateAnimations(float dt) {
    UIScene::updateAnimations(dt);
    if (m_title) {
        m_title->anchorOffsetY = m_titleSlideY.value();
    }
}

void SaveListScreen::refreshTexts() {
    const LocaleManager* locale = getLocaleManager();
    const auto localize = [locale](const char* key, const char* fallback) {
        return locale ? locale->tr(key) : std::string(fallback);
    };

    if (m_title)
        m_title->setText(localize("select_world", "SELECT WORLD"));
    if (m_emptyText)
        m_emptyText->setText(localize("no_saves", "No saves found. Create a new world!"));
    if (m_createButton)
        m_createButton->setText(localize("create_new_world", "CREATE NEW WORLD"));
    if (m_backButton)
        m_backButton->setText(localize("back", "BACK"));

    const std::string deleteText = localize("delete", "DELETE");
    for (UIButton* deleteButton : m_deleteButtons) {
        if (deleteButton)
            deleteButton->setText(deleteText);
    }

    if (m_deleteModal)
        m_deleteModal->setTitle(localize("confirm_delete_world", "Delete World"));
    if (m_deleteMessage) {
        std::string message = localize("confirm_delete_world_msg",
                                       "Are you sure you want to delete this world? This cannot be undone.");
        if (!m_pendingDisplayName.empty()) {
            message += "\n" + m_pendingDisplayName;
        }
        m_deleteMessage->setText(message);
    }
    if (m_modalCancelButton)
        m_modalCancelButton->setText(localize("cancel", "Cancel"));
    if (m_modalDeleteButton)
        m_modalDeleteButton->setText(localize("delete", "Delete"));
}

void SaveListScreen::openDeleteConfirm(const std::string& folderName, const std::string& displayName) {
    if (!m_deleteModal)
        return;
    m_pendingFolderName = folderName;
    m_pendingDisplayName = displayName;
    refreshTexts();
    m_deleteModal->show();
}

void SaveListScreen::confirmDelete() {
    if (!m_pendingFolderName.empty() && !m_savesRoot.empty()) {
        const std::filesystem::path target = m_savesRoot / m_pendingFolderName;
        std::error_code ec;
        std::filesystem::remove_all(target, ec);
    }
    if (m_deleteModal)
        m_deleteModal->close();
    refreshSaveList();
}

// ---------------------------------------------------------------------------
// Scan saves directory
// ---------------------------------------------------------------------------

void SaveListScreen::refreshSaveList() {
    m_saves.clear();

    if (!m_savesRoot.empty()) {
        std::error_code ec;
        bool exists = std::filesystem::exists(m_savesRoot, ec);
        bool isDir = exists && std::filesystem::is_directory(m_savesRoot, ec);

        if (exists && isDir) {
            for (auto& entry : std::filesystem::directory_iterator(m_savesRoot, ec)) {
                if (!entry.is_directory(ec))
                    continue;

                const auto levelPath = entry.path() / "level.json";
                if (!std::filesystem::exists(levelPath, ec))
                    continue;

                SaveEntry save;
                save.folderName = entry.path().filename().string();
                // Read metadata via temporary SaveManager (read-only)
                save::SaveManager sm(entry.path());
                save::LevelMeta meta;
                if (sm.loadLevelMeta(meta)) {
                    save.displayName = meta.displayName.empty() ? save.folderName : meta.displayName;
                    save.lastPlayedUtc = meta.lastSavedUtc;
                    save.createdUtc = meta.createdUtc;
                    save.seed = meta.seed;
                    if (!meta.screenshotPath.empty()) {
                        save.screenshotPath = (entry.path() / meta.screenshotPath).string();
                    }
                } else {
                    save.displayName = save.folderName;
                }
                if (save.screenshotPath.empty()) {
                    save.screenshotPath = (entry.path() / "thumb.png").string();
                }

                m_saves.push_back(std::move(save));
            }
        }
    }

    // Newest-first sort (ISO 8601 strings sort lexicographically)
    std::sort(m_saves.begin(), m_saves.end(),
              [](const SaveEntry& a, const SaveEntry& b) { return a.lastPlayedUtc > b.lastPlayedUtc; });

    rebuildList();
}

// ---------------------------------------------------------------------------
// Populate the (initially empty) stack with save entry widgets.
// Called once per scene lifetime from onSceneEnter → refreshSaveList.
// ---------------------------------------------------------------------------

void SaveListScreen::rebuildList() {
    if (!m_saveListStack || !m_scrollArea || !m_resources) {
        return;
    }

    m_saveListStack->clearChildren();
    m_deleteButtons.clear();

    if (m_saves.empty()) {
        if (m_emptyText)
            m_emptyText->visible = true;
        m_scrollArea->setContentHeight(0.0f);
        m_scrollArea->setScrollOffset(0.0f);
        return;
    }

    if (m_emptyText)
        m_emptyText->visible = false;

    const float entryWidth = m_saveListStack->width;
    const float textWidth =
        entryWidth - (kThumbSize + 24.0f) - (kDeleteButtonWidth + 2.0f * kEntryRightPadding);
    const float contentHeight =
        static_cast<float>(m_saves.size()) * kEntryHeight + static_cast<float>(m_saves.size() - 1) * kEntrySpacing;

    m_saveListStack->width = entryWidth;
    m_saveListStack->height = contentHeight;
    m_saveListStack->x = 0.0f;
    m_saveListStack->y = m_scrollArea->height - contentHeight;

    for (std::size_t i = 0; i < m_saves.size(); ++i) {
        const auto& save = m_saves[i];

        // -- Entry panel (clickable) --
        auto panel = std::make_unique<ClickablePanel>();
        panel->width = entryWidth;
        panel->height = kEntryHeight;
        panel->anchor = Anchor::BottomLeft;
        panel->x = 0.0f;
        panel->y = contentHeight - kEntryHeight - static_cast<float>(i) * (kEntryHeight + kEntrySpacing);
        panel->setTone(UIPanelTone::OverlaySurface);
        panel->syncVisualState();

        // -- Thumbnail --
        // Constrain the image to a kThumbSize x kThumbSize square.
        // After loadTexture, width/height hold the real image dimensions;
        // we override them to the target slot size so the quad is always
        // correctly sized, then apply a uniform scale to fit.
        auto thumb = std::make_unique<UIImage>();
        {
            std::error_code ec;
            bool thumbLoaded = !save.screenshotPath.empty() && std::filesystem::exists(save.screenshotPath, ec);
            if (thumbLoaded) {
                thumb->loadTexture(*m_resources, "thumb_" + save.folderName, save.screenshotPath);
                const float tw = thumb->width > 0.0f ? thumb->width : kThumbSize;
                const float th = thumb->height > 0.0f ? thumb->height : kThumbSize;
                const float s = kThumbSize / std::max(tw, th);
                thumb->scaleX = s;
                thumb->scaleY = s;
                thumb->x = 8.0f + (kThumbSize - tw * s) * 0.5f;
                thumb->y = (kEntryHeight - th * s) * 0.5f;
            } else {
                thumb->width = kThumbSize;
                thumb->height = kThumbSize;
                thumb->setSolidColor({0.35f, 0.55f, 0.35f, 1.0f});
                thumb->x = 8.0f;
                thumb->y = (kEntryHeight - kThumbSize) * 0.5f;
            }
        }
        thumb->anchor = Anchor::BottomLeft;
        panel->addChild(std::move(thumb));

        // -- Display name (Y = bottom of text in OpenGL coords) --
        auto nameText = std::make_unique<UIText>();
        nameText->setText(save.displayName);
        nameText->setTextScale(1.6f);
        nameText->setTone(UITextTone::OnOverlay);
        nameText->anchor = Anchor::BottomLeft;
        nameText->x = kThumbSize + 24.0f;
        nameText->y = 46.0f;
        nameText->width = textWidth;
        nameText->height = 24.0f;
        nameText->setClipToBounds(true);
        nameText->setEllipsis(true);
        panel->addChild(std::move(nameText));

        // -- Info line (seed + last played) --
        auto infoText = std::make_unique<UIText>();
        {
            std::string info = "Seed: " + std::to_string(save.seed);
            if (!save.lastPlayedUtc.empty()) {
                info += "  |  " + save.lastPlayedUtc;
            }
            infoText->setText(info);
        }
        infoText->setTextScale(1.1f);
        infoText->setTone(UITextTone::OnOverlayMuted);
        infoText->anchor = Anchor::BottomLeft;
        infoText->x = kThumbSize + 24.0f;
        infoText->y = 22.0f;
        infoText->width = textWidth;
        infoText->height = 18.0f;
        panel->addChild(std::move(infoText));

        // -- Delete button --
        auto deleteBtn = std::make_unique<UIButton>();
        deleteBtn->setText(getLocaleManager() ? getLocaleManager()->tr("delete") : "DELETE");
        deleteBtn->setTextScale(1.2f);
        deleteBtn->width = kDeleteButtonWidth;
        deleteBtn->height = kDeleteButtonHeight;
        deleteBtn->anchor = Anchor::BottomRight;
        deleteBtn->anchorOffsetX = -kEntryRightPadding;
        deleteBtn->anchorOffsetY = (kEntryHeight - kDeleteButtonHeight) * 0.5f;
        deleteBtn->setTone(UIButtonTone::Danger);
        const std::string deleteFolder = save.folderName;
        const std::string deleteDisplayName = save.displayName;
        deleteBtn->setOnClick([this, deleteFolder, deleteDisplayName]() {
            openDeleteConfirm(deleteFolder, deleteDisplayName);
        });
        m_deleteButtons.push_back(deleteBtn.get());
        panel->addChild(std::move(deleteBtn));

        // -- Click handler --
        const std::string folder = save.folderName;
        panel->setOnClick([this, folder]() {
            if (onSaveSelected)
                onSaveSelected(folder);
        });

        // Init the panel and all its children.
        // UIPanel::init() creates GPU resources for the panel itself,
        // then recurses into children (UIImage gets VAO + shaders, etc.).
        panel->init(*m_resources, *m_rhiDevice);

        m_saveListStack->addChild(std::move(panel));
    }

    m_scrollArea->setContentHeight(contentHeight);
    m_scrollArea->setScrollOffset(0.0f);
}
