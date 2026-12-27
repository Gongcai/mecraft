#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

struct InputSnapshot;

/// Controls deterministic input recording and playback backed by JSON replay files.
class InputReplayController {
public:
    enum class Mode { None, Recording, Playback };

    InputReplayController() = default;
    ~InputReplayController();

    InputReplayController(const InputReplayController&) = delete;
    InputReplayController& operator=(const InputReplayController&) = delete;
    InputReplayController(InputReplayController&&) = delete;
    InputReplayController& operator=(InputReplayController&&) = delete;

    /// Configures recording mode to buffer captured snapshots and flush them to path on stop/shutdown.
    /// @param path Destination JSON file path.
    /// @return True when recording mode is configured.
    [[nodiscard]] bool configureRecording(const std::filesystem::path& path);

    /// Loads recorded frames from path and enters inactive playback mode.
    /// @param path Source JSON replay file path.
    /// @return True when the replay file is parsed and validated successfully.
    [[nodiscard]] bool configurePlayback(const std::filesystem::path& path);

    /// Enables or disables recording/playback. Stopping an active recording flushes buffered frames to disk.
    /// @param active True to activate the configured mode; false to deactivate and flush if recording.
    /// @param currentTimeSeconds Monotonic timestamp in seconds used to track active replay duration.
    void setActive(bool active, double currentTimeSeconds);

    /// Flushes any dirty recorded frames and resets replay state to Mode::None.
    void shutdown();

    /// Appends one snapshot when recording is active.
    /// @param snapshot Captured per-frame input snapshot.
    void recordFrame(const InputSnapshot& snapshot);

    /// Advances playback by one frame when active playback is enabled.
    /// @return Next recorded snapshot, or std::nullopt when playback is inactive or exhausted.
    [[nodiscard]] std::optional<InputSnapshot> consumePlaybackFrame();

    /// Returns the current replay mode.
    [[nodiscard]] Mode mode() const { return m_mode; }

    /// Reports whether either recording or playback has been configured.
    [[nodiscard]] bool isConfigured() const { return m_mode != Mode::None; }

    /// Reports whether recording or playback is currently active.
    [[nodiscard]] bool isActive() const { return m_active; }

    /// Reports whether playback has consumed every recorded frame.
    [[nodiscard]] bool isPlaybackFinished() const { return m_playbackFinished; }

    /// Returns elapsed active replay duration in seconds relative to currentTimeSeconds.
    /// @param currentTimeSeconds Monotonic timestamp in seconds.
    [[nodiscard]] double activeSeconds(double currentTimeSeconds) const;

private:
    Mode m_mode = Mode::None;
    bool m_active = false;
    bool m_playbackFinished = false;
    bool m_recordingDirty = false;
    double m_activeStartTime = 0.0;
    std::filesystem::path m_path;
    std::vector<InputSnapshot> m_recordedFrames;
    std::vector<InputSnapshot> m_playbackFrames;
    size_t m_playbackFrameIndex = 0u;
};
