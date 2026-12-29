#pragma once

#include "../renderer/core/RenderSettings.h"
#include "../renderer/rhi/RhiTypes.h"

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string>

namespace app {

struct RhiBackendSettingResult {
    bool isValid = true;
    std::optional<RhiBackend> backend;
};

struct VsyncSettingResult {
    bool isValid = true;
    std::optional<bool> enabled;
};

struct FullscreenSettingResult {
    bool isValid = true;
    std::optional<bool> enabled;
};

struct ControlSettings {
    float mouseSensitivity = 0.1f; // Degrees per mouse pixel delta, clamped to [0.02f, 0.50f].
    float fov = 75.0f;             // Base vertical field of view in degrees, clamped to [50.0f, 110.0f].
    bool invertY = false;          // Invert vertical look input.
    bool viewBobbing = true;       // Enable camera view bobbing while walking.
    bool toggleSprint = false;     // Toggle sprint on press instead of holding.
    bool toggleCrouch = false;     // Toggle crouch on press instead of holding.
};

struct AppSettingsData {
    int renderDistance = 16;
    RenderSettings renderSettings;
    ControlSettings controlSettings;
};

/// Clamps control settings numeric fields to their supported ranges and replaces non-finite values with defaults.
/// @param settings Raw control settings values to sanitize.
/// @return Sanitized control settings safe for gameplay and persistence.
[[nodiscard]] ControlSettings clampControlSettings(const ControlSettings& settings);

[[nodiscard]] AppSettingsData loadSettings();
[[nodiscard]] int loadRenderDistance();
[[nodiscard]] ControlSettings loadControlSettings();
[[nodiscard]] RenderSettings loadRenderSettings(const RenderSettings& fallback = RenderSettings{});
[[nodiscard]] nlohmann::json serializeRenderSettings(const RenderSettings& settings);
[[nodiscard]] bool deserializeRenderSettings(const nlohmann::json& value, RenderSettings& settings, std::string& error);
[[nodiscard]] RhiBackendSettingResult loadRhiBackend();
[[nodiscard]] VsyncSettingResult loadVsyncEnabled();
[[nodiscard]] FullscreenSettingResult loadFullscreenEnabled();

bool saveSettings(const AppSettingsData& settings);
bool saveRenderDistance(int renderDistance);
bool saveControlSettings(const ControlSettings& settings);
bool saveRenderSettings(const RenderSettings& settings);
bool saveRhiBackend(RhiBackend backend);
bool saveVsyncEnabled(bool enabled);
bool saveFullscreenEnabled(bool enabled);

} // namespace app
