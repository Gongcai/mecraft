#pragma once

#include <functional>
#include <cstdint>
#include <string>
#include <vector>
#include <filesystem>

#include "../core/UIScene.h"
#include "../core/Tween.h"

class UIPanel;
class UIText;
class UIButton;
class UIScrollArea;
class UIStackLayout;
class UIModal;

/// World-selection screen shown after clicking "Start Game".
/// Lists all saves in the saves/ directory with thumbnails and metadata.
/// The user can double-click a save to load it, or click "Create New World".
class SaveListScreen : public UIScene {
public:
    struct SaveEntry {
        std::string displayName;
        std::string folderName;
        std::string lastPlayedUtc;
        std::string createdUtc;
        std::string screenshotPath; // full filesystem path to thumb.png
        uint32_t seed = 0;
    };

    /// Fired when the user double-clicks a save entry (passes folder name).
    std::function<void(const std::string& worldFolder)> onSaveSelected;

    /// Fired when the user clicks "Create New World".
    std::function<void()> onCreateNewClicked;

    /// Fired when the user clicks "Back".
    std::function<void()> onBackClicked;

    void setSavesRoot(const std::filesystem::path& root) { m_savesRoot = root; }

    /// Re-scan the saves directory and rebuild the list.
    void refreshSaveList();

    /// Re-apply localized texts to all widgets after a language change.
    void refreshTexts();

    void updateAnimations(float dt) override;

protected:
    void buildUI(GameResources& resources, RhiDevice& rhiDevice) override;
    void onSceneEnter() override;

private:
    void rebuildList();
    void openDeleteConfirm(const std::string& folderName, const std::string& displayName);
    void confirmDelete();

    UIPanel* m_bgPanel = nullptr;
    UIText* m_title = nullptr;
    UIScrollArea* m_scrollArea = nullptr;
    UIStackLayout* m_saveListStack = nullptr;
    UIButton* m_createButton = nullptr;
    UIButton* m_backButton = nullptr;
    UIText* m_emptyText = nullptr;

    UIModal* m_deleteModal = nullptr;
    UIText* m_deleteMessage = nullptr;
    UIButton* m_modalCancelButton = nullptr;
    UIButton* m_modalDeleteButton = nullptr;

    Tween<float> m_titleSlideY;

    GameResources* m_resources = nullptr;
    RhiDevice* m_rhiDevice = nullptr;
    std::filesystem::path m_savesRoot;
    std::vector<SaveEntry> m_saves;
    std::vector<UIButton*> m_deleteButtons;
    std::string m_pendingFolderName;
    std::string m_pendingDisplayName;

    static constexpr float kEntryHeight = 80.0f;
    static constexpr float kThumbSize = 64.0f;
    static constexpr float kEntrySpacing = 6.0f;
    static constexpr float kTitleDropDuration = 0.5f;
    static constexpr float kDeleteButtonWidth = 96.0f;
    static constexpr float kDeleteButtonHeight = 34.0f;
    static constexpr float kEntryRightPadding = 12.0f;

    // Dimensions must match the default UIModal content panel layout.
    static constexpr float kModalPanelWidth = 360.0f;
    static constexpr float kModalPadding = 16.0f;
    static constexpr float kModalButtonWidth = 100.0f;
    static constexpr float kModalButtonHeight = 32.0f;
    static constexpr float kModalButtonSpacing = 10.0f;
    static constexpr float kModalMessageGap = 14.0f;
};
