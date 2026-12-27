#include "InputReplay.h"

#include "Diagnostics.h"
#include "InputManager.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>

#include <nlohmann/json.hpp>

namespace {

using json = nlohmann::json;

/// Encodes a fixed-size boolean array as a sparse JSON array of active indices.
template <size_t Count> json boolArrayToIndices(const std::array<bool, Count>& values) {
    json indices = json::array();
    for (size_t index = 0; index < Count; ++index) {
        if (values[index]) {
            indices.push_back(index);
        }
    }
    return indices;
}

/// Decodes a sparse JSON array of integer indices into a fixed-size boolean array without exceptions.
template <size_t Count> bool indicesToBoolArray(const json& indices, std::array<bool, Count>& values) {
    values.fill(false);
    if (!indices.is_array()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Index list must be an array\n");
        return false;
    }
    for (const json& item : indices) {
        if (!item.is_number_integer()) {
            MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Index list contains a non-integer value\n");
            return false;
        }
        const auto index = item.get<int64_t>();
        if (index < 0 || index >= static_cast<int64_t>(Count)) {
            MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Index is out of range\n");
            return false;
        }
        values[static_cast<size_t>(index)] = true;
    }
    return true;
}

/// Serializes one InputSnapshot into its version-1 JSON frame object.
json snapshotToJson(const InputSnapshot& snapshot) {
    json frame;
    frame["keys"] = boolArrayToIndices(snapshot.keys);
    frame["keysJustPressed"] = boolArrayToIndices(snapshot.keysJustPressed);
    frame["keysJustReleased"] = boolArrayToIndices(snapshot.keysJustReleased);
    frame["keysDoubleTapped"] = boolArrayToIndices(snapshot.keysDoubleTapped);
    frame["mouseButtons"] = boolArrayToIndices(snapshot.mouseButtons);
    frame["mouseButtonsJustPressed"] = boolArrayToIndices(snapshot.mouseButtonsJustPressed);
    frame["mouseButtonsJustReleased"] = boolArrayToIndices(snapshot.mouseButtonsJustReleased);
    frame["mouseButtonsDoubleTapped"] = boolArrayToIndices(snapshot.mouseButtonsDoubleTapped);
    frame["mousePosition"] = {snapshot.mousePosition.x, snapshot.mousePosition.y};
    frame["mouseDelta"] = {snapshot.mouseDelta.x, snapshot.mouseDelta.y};
    frame["scrollDelta"] = snapshot.scrollDelta;

    json typedChars = json::array();
    for (size_t index = 0; index < snapshot.typedCharCount; ++index) {
        typedChars.push_back(snapshot.typedChars[index]);
    }
    frame["typedChars"] = std::move(typedChars);

    const auto& drag = snapshot.draggedItem;
    frame["draggedItem"] = {{"active", drag.active},
                            {"itemId", drag.itemId},
                            {"count", drag.count},
                            {"sourceSlot", drag.sourceSlot},
                            {"pointerPosition", {drag.pointerPosition.x, drag.pointerPosition.y}}};

    json gamepad;
    gamepad["connected"] = snapshot.gamepad.connected;
    gamepad["buttons"] = boolArrayToIndices(snapshot.gamepad.buttons);
    gamepad["buttonsJustPressed"] = boolArrayToIndices(snapshot.gamepad.buttonsJustPressed);
    gamepad["buttonsJustReleased"] = boolArrayToIndices(snapshot.gamepad.buttonsJustReleased);
    gamepad["buttonsDoubleTapped"] = boolArrayToIndices(snapshot.gamepad.buttonsDoubleTapped);
    json axes = json::array();
    for (const float axis : snapshot.gamepad.axes) {
        axes.push_back(axis);
    }
    gamepad["axes"] = std::move(axes);
    frame["gamepad"] = std::move(gamepad);
    return frame;
}

const json* findField(const json& object, const char* fieldName) {
    if (!object.is_object()) {
        return nullptr;
    }
    const auto it = object.find(fieldName);
    return it != object.end() ? &(*it) : nullptr;
}

bool readBoolField(const json& object, const char* fieldName, bool& out) {
    const json* value = findField(object, fieldName);
    if (value == nullptr || !value->is_boolean()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be a boolean: %s\n", fieldName);
        return false;
    }
    out = value->get<bool>();
    return true;
}

bool readIntField(const json& object, const char* fieldName, int& out) {
    const json* value = findField(object, fieldName);
    if (value == nullptr || !value->is_number_integer()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be an integer: %s\n", fieldName);
        return false;
    }
    const auto raw = value->get<int64_t>();
    if (raw < std::numeric_limits<int>::min() || raw > std::numeric_limits<int>::max()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Integer field is out of range: %s\n", fieldName);
        return false;
    }
    out = static_cast<int>(raw);
    return true;
}

bool readUint32Value(const json& value, const char* fieldName, uint32_t& out) {
    if (!value.is_number_integer()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be an unsigned integer: %s\n", fieldName);
        return false;
    }
    const auto raw = value.get<int64_t>();
    if (raw < 0 || raw > std::numeric_limits<uint32_t>::max()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Unsigned integer field is out of range: %s\n", fieldName);
        return false;
    }
    out = static_cast<uint32_t>(raw);
    return true;
}

bool readDoubleField(const json& object, const char* fieldName, double& out) {
    const json* value = findField(object, fieldName);
    if (value == nullptr || !value->is_number()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be numeric: %s\n", fieldName);
        return false;
    }
    out = value->get<double>();
    return true;
}

bool readFloatValue(const json& value, const char* fieldName, float& out) {
    if (!value.is_number()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be numeric: %s\n", fieldName);
        return false;
    }
    out = value.get<float>();
    return true;
}

bool readStringField(const json& object, const char* fieldName, std::string& out) {
    const json* value = findField(object, fieldName);
    if (value == nullptr || !value->is_string()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be a string: %s\n", fieldName);
        return false;
    }
    out = value->get<std::string>();
    return true;
}

bool readVec2(const json& value, const char* fieldName, glm::vec2& out) {
    if (!value.is_array() || value.size() != 2u) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Field must be a vec2: %s\n", fieldName);
        return false;
    }
    float x = 0.0f;
    float y = 0.0f;
    if (!readFloatValue(value[0], fieldName, x) || !readFloatValue(value[1], fieldName, y)) {
        return false;
    }
    out = {x, y};
    return true;
}

template <size_t Count>
bool readIndexArrayField(const json& object, const char* fieldName, std::array<bool, Count>& values) {
    const json* field = findField(object, fieldName);
    if (field == nullptr) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Missing index array field: %s\n", fieldName);
        return false;
    }
    return indicesToBoolArray(*field, values);
}

/// Deserializes and validates one JSON frame object into an InputSnapshot without throwing exceptions.
bool snapshotFromJson(const json& frame, InputSnapshot& snapshot) {
    if (!frame.is_object()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Frame must be an object\n");
        return false;
    }

    const json* mousePosition = findField(frame, "mousePosition");
    const json* mouseDelta = findField(frame, "mouseDelta");
    const json* typedChars = findField(frame, "typedChars");
    const json* drag = findField(frame, "draggedItem");
    const json* gamepad = findField(frame, "gamepad");

    if (mousePosition == nullptr || mouseDelta == nullptr || typedChars == nullptr || drag == nullptr ||
        gamepad == nullptr) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Frame is missing required fields\n");
        return false;
    }

    if (!readIndexArrayField(frame, "keys", snapshot.keys) ||
        !readIndexArrayField(frame, "keysJustPressed", snapshot.keysJustPressed) ||
        !readIndexArrayField(frame, "keysJustReleased", snapshot.keysJustReleased) ||
        !readIndexArrayField(frame, "keysDoubleTapped", snapshot.keysDoubleTapped) ||
        !readIndexArrayField(frame, "mouseButtons", snapshot.mouseButtons) ||
        !readIndexArrayField(frame, "mouseButtonsJustPressed", snapshot.mouseButtonsJustPressed) ||
        !readIndexArrayField(frame, "mouseButtonsJustReleased", snapshot.mouseButtonsJustReleased) ||
        !readIndexArrayField(frame, "mouseButtonsDoubleTapped", snapshot.mouseButtonsDoubleTapped) ||
        !readVec2(*mousePosition, "mousePosition", snapshot.mousePosition) ||
        !readVec2(*mouseDelta, "mouseDelta", snapshot.mouseDelta) ||
        !readDoubleField(frame, "scrollDelta", snapshot.scrollDelta)) {
        return false;
    }

    if (!typedChars->is_array() || typedChars->size() > InputSnapshot::kMaxTypedCharsPerFrame) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Typed character list is invalid\n");
        return false;
    }
    snapshot.typedCharCount = typedChars->size();
    for (size_t index = 0; index < snapshot.typedCharCount; ++index) {
        if (!readUint32Value((*typedChars)[index], "typedChars", snapshot.typedChars[index])) {
            return false;
        }
    }

    if (!drag->is_object()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Dragged item field must be an object\n");
        return false;
    }
    const json* pointerPosition = findField(*drag, "pointerPosition");
    if (pointerPosition == nullptr || !readBoolField(*drag, "active", snapshot.draggedItem.active) ||
        !readIntField(*drag, "itemId", snapshot.draggedItem.itemId) ||
        !readIntField(*drag, "count", snapshot.draggedItem.count) ||
        !readIntField(*drag, "sourceSlot", snapshot.draggedItem.sourceSlot) ||
        !readVec2(*pointerPosition, "draggedItem.pointerPosition", snapshot.draggedItem.pointerPosition)) {
        return false;
    }

    if (!gamepad->is_object()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Gamepad field must be an object\n");
        return false;
    }
    const json* axes = findField(*gamepad, "axes");
    if (axes == nullptr || !axes->is_array() || axes->size() != snapshot.gamepad.axes.size()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Gamepad axis list is invalid\n");
        return false;
    }
    if (!readBoolField(*gamepad, "connected", snapshot.gamepad.connected) ||
        !readIndexArrayField(*gamepad, "buttons", snapshot.gamepad.buttons) ||
        !readIndexArrayField(*gamepad, "buttonsJustPressed", snapshot.gamepad.buttonsJustPressed) ||
        !readIndexArrayField(*gamepad, "buttonsJustReleased", snapshot.gamepad.buttonsJustReleased) ||
        !readIndexArrayField(*gamepad, "buttonsDoubleTapped", snapshot.gamepad.buttonsDoubleTapped)) {
        return false;
    }

    for (size_t index = 0; index < snapshot.gamepad.axes.size(); ++index) {
        if (!readFloatValue((*axes)[index], "gamepad.axes", snapshot.gamepad.axes[index])) {
            return false;
        }
    }
    return true;
}

bool framesFromReplayFile(const std::filesystem::path& path, std::vector<InputSnapshot>& outFrames) {
    outFrames.clear();
    std::ifstream input(path);
    if (!input) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Failed to open input replay file: %s\n", path.string().c_str());
        return false;
    }

    const json root = json::parse(input, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Invalid input replay JSON: %s\n", path.string().c_str());
        return false;
    }

    std::string kind;
    int version = 0;
    if (!readStringField(root, "kind", kind) || !readIntField(root, "version", version) ||
        kind != "mecraft.input_replay" || version != 1) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Unsupported input replay file: %s\n", path.string().c_str());
        return false;
    }

    const json* framesJson = findField(root, "frames");
    if (framesJson == nullptr || !framesJson->is_array()) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Frames field must be an array\n");
        return false;
    }

    std::vector<InputSnapshot> frames;
    frames.reserve(framesJson->size());
    for (const json& frameJson : *framesJson) {
        InputSnapshot snapshot;
        if (!snapshotFromJson(frameJson, snapshot)) {
            return false;
        }
        frames.push_back(snapshot);
    }
    outFrames = std::move(frames);
    return true;
}

bool writeReplayFile(const std::filesystem::path& path, const std::vector<InputSnapshot>& frames) {
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code createError;
        std::filesystem::create_directories(parent, createError);
        if (createError) {
            MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Failed to create replay directory %s: %s\n",
                                parent.string().c_str(), createError.message().c_str());
            return false;
        }
    }

    std::ofstream output(path);
    if (!output) {
        MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Failed to write input replay file: %s\n", path.string().c_str());
        return false;
    }

    // Stream frame objects directly in compact JSON to avoid doubling peak memory for long recordings.
    output << "{\"version\":1,\"kind\":\"mecraft.input_replay\",\"frames\":[";
    for (size_t index = 0; index < frames.size(); ++index) {
        if (index > 0u) {
            output << ',';
        }
        output << snapshotToJson(frames[index]).dump();
    }
    output << "]}";
    return static_cast<bool>(output);
}

} // namespace

InputReplayController::~InputReplayController() {
    shutdown();
}

bool InputReplayController::configureRecording(const std::filesystem::path& path) {
    shutdown();
    m_path = path;
    m_recordedFrames.clear();
    m_playbackFrames.clear();
    m_playbackFrameIndex = 0u;
    m_playbackFinished = false;
    m_recordingDirty = false;
    m_active = false;
    m_mode = Mode::Recording;
    return true;
}

bool InputReplayController::configurePlayback(const std::filesystem::path& path) {
    shutdown();
    m_path = path;
    m_recordedFrames.clear();
    if (!framesFromReplayFile(path, m_playbackFrames)) {
        m_path.clear();
        m_playbackFrames.clear();
        m_mode = Mode::None;
        return false;
    }
    m_playbackFrameIndex = 0u;
    m_playbackFinished = m_playbackFrames.empty();
    m_recordingDirty = false;
    m_active = false;
    m_mode = Mode::Playback;
    return true;
}

void InputReplayController::setActive(const bool active, const double currentTimeSeconds) {
    if (m_mode == Mode::None || m_active == active) {
        return;
    }

    m_active = active;
    if (active) {
        m_activeStartTime = currentTimeSeconds;
        return;
    }

    if (m_mode == Mode::Recording && m_recordingDirty) {
        if (!writeReplayFile(m_path, m_recordedFrames)) {
            MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Failed to flush input recording\n");
        }
        m_recordingDirty = false;
    }
}

void InputReplayController::shutdown() {
    if (m_mode == Mode::Recording && m_recordingDirty) {
        if (!writeReplayFile(m_path, m_recordedFrames)) {
            MECRAFT_LOG_FPRINTF(stderr, "[InputReplay] Failed to flush input recording during shutdown\n");
        }
    }

    m_mode = Mode::None;
    m_active = false;
    m_playbackFinished = false;
    m_recordingDirty = false;
    m_activeStartTime = 0.0;
    m_path.clear();
    m_recordedFrames.clear();
    m_playbackFrames.clear();
    m_playbackFrameIndex = 0u;
}

void InputReplayController::recordFrame(const InputSnapshot& snapshot) {
    if (!m_active || m_mode != Mode::Recording) {
        return;
    }
    m_recordedFrames.push_back(snapshot);
    m_recordingDirty = true;
}

std::optional<InputSnapshot> InputReplayController::consumePlaybackFrame() {
    if (!m_active || m_mode != Mode::Playback) {
        return std::nullopt;
    }
    if (m_playbackFrameIndex < m_playbackFrames.size()) {
        const InputSnapshot frame = m_playbackFrames[m_playbackFrameIndex++];
        m_playbackFinished = m_playbackFrameIndex >= m_playbackFrames.size();
        return frame;
    }
    m_playbackFinished = true;
    return std::nullopt;
}

double InputReplayController::activeSeconds(const double currentTimeSeconds) const {
    if (!m_active) {
        return 0.0;
    }
    return std::max(0.0, currentTimeSeconds - m_activeStartTime);
}
