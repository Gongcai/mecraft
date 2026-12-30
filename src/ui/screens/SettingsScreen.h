#pragma once

#include <functional>
#include <utility>
#include <vector>

#include "../core/UIScene.h"
#include "../core/UIScaleConfig.h"
#include "../core/Tween.h"
#include "../../app/AppSettings.h"

class UIPanel;
class UIText;
class UIButton;
class UITabControl;
class UIScrollArea;
class UIStackLayout;
struct RenderSettings;
class RenderScene;
class World;
class Window;
class PresentationController;

/// In-game settings screen accessible from the pause menu.
/// Provides sliders, toggles, and dropdowns for render settings.
class SettingsScreen : public UIScene {
public:
    std::function<void()> onBack;

    void setRenderScene(RenderScene* rs) { m_renderScene = rs; }
    void setWorld(World* world) { m_world = world; }
    void setWindow(Window* window) { m_window = window; }
    void setPresentationController(PresentationController* controller) { m_presentationController = controller; }
    void setRenderDistanceSetter(std::function<void(int)> setter) { m_renderDistanceSetter = std::move(setter); }
    void setControlSettingsSetter(std::function<void(const app::ControlSettings&)> setter) {
        m_controlSettingsSetter = std::move(setter);
    }
    /// Sets callbacks used to read and apply GUI scale changes at runtime.
    /// @param getter Returns the active GUI scale; when empty, the persisted value is used for initial selection.
    /// @param setter Applies a newly selected GUI scale to the live UI renderer.
    void setGuiScaleAccessor(std::function<GUIScale()> getter, std::function<void(GUIScale)> setter) {
        m_guiScaleGetter = std::move(getter);
        m_guiScaleSetter = std::move(setter);
    }
    /// Sets callbacks used to read and apply UI theme changes at runtime.
    /// @param getter Returns the active theme name ("dark" or "light"); when empty, the persisted value is used.
    /// @param setter Applies a newly selected theme name to the live UI renderer.
    void setUiThemeAccessor(std::function<std::string()> getter, std::function<void(const std::string&)> setter) {
        m_uiThemeGetter = std::move(getter);
        m_uiThemeSetter = std::move(setter);
    }

    void layout(const UIRenderContext& ctx) override;
    void updateAnimations(float dt) override;

protected:
    void buildUI(GameResources& resources, RhiDevice& rhiDevice) override;
    void onSceneEnter() override;
    void onSceneExit() override;

private:
    struct SettingsTabLayout {
        UIScrollArea* scroll = nullptr;
        UIStackLayout* stack = nullptr;
    };

    // Tab builders
    void buildGeneralTab(UIWidget* contentPanel, GameResources& resources);
    void buildShadowsTab(UIWidget* contentPanel, GameResources& resources);
    void buildLightingTab(UIWidget* contentPanel, GameResources& resources);
    void buildPostProcessTab(UIWidget* contentPanel, GameResources& resources);
    void buildVolumetricTab(UIWidget* contentPanel, GameResources& resources);
    void buildUpscaleTab(UIWidget* contentPanel, GameResources& resources);
    SettingsTabLayout setupScrollableTab(UIWidget* contentPanel, GameResources& resources, float tabWidth,
                                         float tabHeight);

    // Helper to create a labeled slider row
    void addSliderRow(UIWidget* parent, GameResources& resources, const std::string& label, float minVal, float maxVal,
                      float currentVal, float step, std::function<void(float)> onValueChanged, bool interactive = true);

    // Helper to create a labeled dropdown row
    void addDropdownRow(UIWidget* parent, GameResources& resources, const std::string& label,
                        const std::vector<std::string>& options, int currentIndex,
                        std::function<void(int, const std::string&)> onSelectionChanged, bool interactive = true);

    // Helper to create a toggle
    void addToggle(UIWidget* parent, GameResources& resources, const std::string& label, bool checked,
                   std::function<void(bool)> onChanged, bool interactive = true);

    // Helper to create a section header
    void addSectionHeader(UIWidget* parent, GameResources& resources, const std::string& text);

    // Persist current control settings and push them to the live gameplay session.
    void applyControlSettingsAndSave();

    /// Mutates the current render settings, applies them to the render scene, and persists them to settings.json.
    /// @tparam Fn Callable invocable with (RenderSettings&) that modifies the desired fields in place.
    /// @param mutator Mutation applied to a fresh copy of the current render settings.
    template <typename Fn>
    void updateRenderSettings(Fn&& mutator);

    RenderScene* m_renderScene = nullptr;
    World* m_world = nullptr;
    Window* m_window = nullptr;
    PresentationController* m_presentationController = nullptr;
    RhiDevice* m_rhiDevice = nullptr;
    std::function<void(int)> m_renderDistanceSetter;
    std::function<void(const app::ControlSettings&)> m_controlSettingsSetter;
    std::function<GUIScale()> m_guiScaleGetter;
    std::function<void(GUIScale)> m_guiScaleSetter;
    std::function<std::string()> m_uiThemeGetter;
    std::function<void(const std::string&)> m_uiThemeSetter;
    app::ControlSettings m_controlSettings;

    UIPanel* m_overlay = nullptr;
    UIText* m_title = nullptr;
    UIButton* m_backButton = nullptr;
    UITabControl* m_tabControl = nullptr;
    std::vector<SettingsTabLayout> m_tabLayouts;
    std::vector<UIStackLayout*> m_settingRows;

    // Overlay fade-in
    Tween<float> m_overlayAlpha;

    // Content slide-in
    Tween<float> m_contentSlideX;

    static constexpr float kOverlayFadeDuration = 0.3f;
    static constexpr float kContentSlideDuration = 0.4f;
};
