#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>

#include <GLFW/glfw3.h>

#include "../src/Paths.h"
#include "../src/renderer/rhi/RhiDevice.h"
#include "../src/ui/widgets/UITextInput.h"
#include "../src/ui/widgets/UINumericSpinner.h"
#include "../src/ui/font/TextRenderer.h"

namespace {

int fail(const char* message) {
    std::cerr << "[ui_text_input_modifiers_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

class TestTextInput final : public UITextInput {
public:
    using UITextInput::insertText;
    using UITextInput::onInput;
};

class TestNumericSpinner final : public UINumericSpinner {
public:
    using UINumericSpinner::onInput;
};

UIInputEvent keyDownEvent(const int key, const int modifiers = 0) {
    UIInputEvent event;
    event.type = UIInputEventType::KeyDown;
    event.key = key;
    event.modifiers = modifiers;
    return event;
}

UIInputEvent keyUpEvent(const int key) {
    UIInputEvent event;
    event.type = UIInputEventType::KeyUp;
    event.key = key;
    return event;
}

UIInputEvent textCharEvent(const std::uint32_t codepoint) {
    UIInputEvent event;
    event.type = UIInputEventType::TextInput;
    event.codepoint = codepoint;
    return event;
}

bool isValidUtf8(const std::string& text) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto lead = static_cast<unsigned char>(text[pos]);
        if (lead < 0x80u) {
            ++pos;
            continue;
        }
        int extra = 0;
        if ((lead & 0xE0u) == 0xC0u) {
            extra = 1;
        } else if ((lead & 0xF0u) == 0xE0u) {
            extra = 2;
        } else if ((lead & 0xF8u) == 0xF0u) {
            extra = 3;
        } else {
            return false;
        }
        if (pos + static_cast<std::size_t>(extra) >= text.size()) {
            return false;
        }
        for (int i = 1; i <= extra; ++i) {
            if ((static_cast<unsigned char>(text[pos + static_cast<std::size_t>(i)]) & 0xC0u) != 0x80u) {
                return false;
            }
        }
        pos += static_cast<std::size_t>(extra + 1);
    }
    return true;
}

// Minimal headless RHI device so TextRenderer can measure text using FreeType CPU rasterization only.
class HeadlessRhiDevice final : public RhiDevice {
public:
    bool prepareWindowCreation() override { return true; }
    bool init(const RhiDeviceDesc&) override { return true; }
    void shutdown() override {}

    [[nodiscard]] RhiBackend backend() const override { return RhiBackend::OpenGL; }
    [[nodiscard]] const RhiCapabilities& capabilities() const override { return m_capabilities; }
    [[nodiscard]] RhiMemoryStats memoryStats() const override { return {}; }

    RhiBufferHandle createBuffer(const RhiBufferDesc&, const void*, size_t) override { return nextHandle<RhiBufferHandle>(); }
    RhiTextureHandle createTexture(const RhiTextureDesc&, const RhiTextureInitialData*) override {
        return nextHandle<RhiTextureHandle>();
    }
    [[nodiscard]] bool getBufferDesc(RhiBufferHandle, RhiBufferDesc&) const override { return true; }
    [[nodiscard]] bool getTextureDesc(RhiTextureHandle, RhiTextureDesc&) const override { return true; }
    [[nodiscard]] bool getTextureViewDesc(RhiTextureViewHandle, RhiTextureViewDesc&) const override { return true; }
    [[nodiscard]] bool getSamplerDesc(RhiSamplerHandle, RhiSamplerDesc&) const override { return true; }

    RhiTextureViewHandle createTextureView(const RhiTextureViewDesc&) override { return nextHandle<RhiTextureViewHandle>(); }
    RhiSamplerHandle createSampler(const RhiSamplerDesc&) override { return nextHandle<RhiSamplerHandle>(); }
    RhiShaderHandle createShader(const RhiShaderDesc&) override { return nextHandle<RhiShaderHandle>(); }
    RhiBindGroupLayoutHandle createBindGroupLayout(const RhiBindGroupLayoutDesc&) override {
        return nextHandle<RhiBindGroupLayoutHandle>();
    }
    RhiPipelineLayoutHandle createPipelineLayout(const RhiPipelineLayoutDesc&) override {
        return nextHandle<RhiPipelineLayoutHandle>();
    }
    RhiPipelineHandle createGraphicsPipeline(const RhiGraphicsPipelineDesc&) override {
        return nextHandle<RhiPipelineHandle>();
    }
    RhiPipelineHandle createComputePipeline(const RhiComputePipelineDesc&) override {
        return nextHandle<RhiPipelineHandle>();
    }
    RhiBindGroupHandle createBindGroup(const RhiBindGroupDesc&) override { return nextHandle<RhiBindGroupHandle>(); }

    RhiAccelerationStructureHandle createAccelerationStructure(const RhiAccelerationStructureDesc&) override { return {}; }
    RhiMicromapHandle createMicromap(const RhiMicromapDesc&) override { return {}; }
    [[nodiscard]] bool getMicromapDesc(RhiMicromapHandle, RhiMicromapDesc&) const override { return false; }
    [[nodiscard]] bool queryMicromapBuildSizes(const RhiMicromapBuildInput&, RhiMicromapBuildSizes&) const override {
        return false;
    }
    [[nodiscard]] bool getAccelerationStructureDesc(RhiAccelerationStructureHandle,
                                                     RhiAccelerationStructureDesc&) const override {
        return false;
    }
    [[nodiscard]] bool queryAccelerationStructureBuildSizes(const RhiAccelerationStructureBuildInput&,
                                                             RhiAccelerationStructureBuildSizes&) const override {
        return false;
    }

    [[nodiscard]] uint64_t bufferDeviceAddress(RhiBufferHandle) const override { return 0u; }
    [[nodiscard]] uint64_t accelerationStructureDeviceAddress(RhiAccelerationStructureHandle) const override { return 0u; }
    bool updateBindGroups(const RhiBindGroupUpdate*, uint32_t) override { return true; }
    RhiQueryPoolHandle createQueryPool(const RhiQueryPoolDesc&) override { return nextHandle<RhiQueryPoolHandle>(); }
    bool resetQueryPool(RhiQueryPoolHandle, uint32_t, uint32_t) override { return true; }
    void* mapBuffer(RhiBufferHandle, uint64_t, uint64_t) override { return nullptr; }
    void unmapBuffer(RhiBufferHandle) override {}
    [[nodiscard]] bool areQueryResultsAvailable(RhiQueryPoolHandle, uint32_t, uint32_t) const override { return false; }
    bool getQueryResults(RhiQueryPoolHandle, uint32_t, uint32_t, uint64_t*) const override { return false; }

    [[nodiscard]] RhiTextureViewHandle currentSwapchainColorView() const override { return {}; }
    [[nodiscard]] RhiTextureViewHandle currentSwapchainDepthStencilView() const override { return {}; }
    [[nodiscard]] RhiTextureHandle currentSwapchainColorTexture() const override { return {}; }
    [[nodiscard]] RhiTextureFormat swapchainColorFormat() const override { return RhiTextureFormat::Rgba8Unorm; }
    [[nodiscard]] RhiTextureFormat swapchainDepthStencilFormat() const override { return RhiTextureFormat::Depth24; }
    [[nodiscard]] bool vsyncEnabled() const override { return false; }
    bool setVsyncEnabled(bool) override { return true; }
    bool resizeSwapchain(uint32_t, uint32_t) override { return true; }
    [[nodiscard]] RhiFrameAcquireResult acquireFrame() override {
        return {RhiFrameStatus::Success, 0u, 0u, 1u, 1u, {}, {}, {}};
    }
    RhiFrameStatus presentFrame(const RhiPresentInfo&) override { return RhiFrameStatus::Success; }
    bool cancelFrame(const RhiPresentInfo&) override { return true; }

    void destroyBuffer(RhiBufferHandle) override {}
    void destroyTexture(RhiTextureHandle) override {}
    void destroyTextureView(RhiTextureViewHandle) override {}
    void destroySampler(RhiSamplerHandle) override {}
    void destroyShader(RhiShaderHandle) override {}
    void destroyBindGroupLayout(RhiBindGroupLayoutHandle) override {}
    void destroyPipelineLayout(RhiPipelineLayoutHandle) override {}
    void destroyPipeline(RhiPipelineHandle) override {}
    void destroyBindGroup(RhiBindGroupHandle) override {}
    void destroyQueryPool(RhiQueryPoolHandle) override {}
    void destroyAccelerationStructure(RhiAccelerationStructureHandle) override {}
    void destroyMicromap(RhiMicromapHandle) override {}

    [[nodiscard]] std::unique_ptr<RhiCommandListPool> createCommandListPool(const RhiCommandListPoolDesc&) override {
        return nullptr;
    }
    bool submit(const RhiSubmitInfo&, RhiSubmissionToken*) override { return true; }
    [[nodiscard]] bool isSubmissionComplete(RhiSubmissionToken, bool& complete) override {
        complete = true;
        return true;
    }
    bool waitForSubmission(RhiSubmissionToken) override { return true; }
    void waitIdle() override {}

private:
    template <typename HandleT>
    HandleT nextHandle() {
        return {m_nextIndex++, 1u};
    }

    uint32_t m_nextIndex = 1u;
    RhiCapabilities m_capabilities{};
};

} // namespace

int main() {
    UIRenderContext context;
    context.uiWidth = 400;
    context.uiHeight = 240;
    context.framebufferWidth = 400;
    context.framebufferHeight = 240;

    TestTextInput input;
    input.setText("abc");
    input.setFocused(true);

    UIInputEvent selectAll;
    selectAll.type = UIInputEventType::KeyDown;
    selectAll.key = GLFW_KEY_A;
    selectAll.modifiers = uiInputModifierMask(UIInputModifier::Control);
    if (input.onInput(selectAll, context) != UIEventResult::Consumed) {
        return fail("Ctrl+A should be consumed by focused text input");
    }

    UIInputEvent replacement;
    replacement.type = UIInputEventType::TextInput;
    replacement.codepoint = static_cast<std::uint32_t>('x');
    if (input.onInput(replacement, context) != UIEventResult::Consumed) {
        return fail("text input should be consumed by focused text input");
    }
    if (input.getText() != "x") {
        return fail("Ctrl+A should select all text so typed character replaces it");
    }

    input.setText("abc");
    UIInputEvent plainA;
    plainA.type = UIInputEventType::KeyDown;
    plainA.key = GLFW_KEY_A;
    if (input.onInput(plainA, context) == UIEventResult::Consumed) {
        return fail("plain A keydown should not trigger select-all");
    }

    TestNumericSpinner spinner;
    spinner.setRange(0.0f, 99999.0f);
    spinner.setValue(12345.0f);
    spinner.setFocused(true);
    spinner.x = 20.0f;
    spinner.y = 20.0f;
    spinner.width = 120.0f;
    spinner.height = 28.0f;

    UIInputEvent pointerDown;
    pointerDown.type = UIInputEventType::PointerDown;
    pointerDown.x = 80.0f;
    pointerDown.y = 236.0f;
    pointerDown.button = UIPointerButton::Primary;
    if (spinner.onInput(pointerDown, context) != UIEventResult::Consumed) {
        return fail("numeric spinner value area should enter editing mode");
    }

    UIInputEvent backspaceDown;
    backspaceDown.type = UIInputEventType::KeyDown;
    backspaceDown.key = GLFW_KEY_BACKSPACE;
    if (spinner.onInput(backspaceDown, context) != UIEventResult::Consumed) {
        return fail("numeric spinner should consume routed backspace press");
    }
    spinner.update(0.1f);
    spinner.update(0.1f);
    spinner.onInput(backspaceDown, context);
    spinner.update(0.1f);

    UIInputEvent backspaceUp;
    backspaceUp.type = UIInputEventType::KeyUp;
    backspaceUp.key = GLFW_KEY_BACKSPACE;
    spinner.onInput(backspaceUp, context);
    spinner.update(1.0f);

    UIInputEvent enter;
    enter.type = UIInputEventType::KeyDown;
    enter.key = GLFW_KEY_ENTER;
    spinner.onInput(enter, context);
    if (std::abs(spinner.getValue() - 12.0f) > 0.001f) {
        return fail("numeric spinner backspace repeat should stop after routed key release");
    }

    // --- UTF-8 safe setText / setMaxLength truncation ---
    input.setMaxLength(256);
    input.setText(u8"中文界面测试");
    input.setMaxLength(8);
    if (input.getText() != u8"中文" || !isValidUtf8(input.getText())) {
        return fail("setMaxLength must truncate Chinese text on a complete codepoint boundary");
    }

    input.setMaxLength(3);
    input.setText(u8"a中b");
    if (input.getText() != "a" || !isValidUtf8(input.getText())) {
        return fail("setText must not leave a partial UTF-8 sequence at maxLength boundary");
    }

    // --- UTF-8 safe insertion and control character filtering ---
    input.setMaxLength(10);
    input.setText("ab");
    input.insertText(u8"中文");
    if (input.getText() != u8"ab中文") {
        return fail("insertText should insert complete CJK codepoints within byte budget");
    }
    input.insertText(u8"界面");
    if (input.getText() != u8"ab中文" || !isValidUtf8(input.getText())) {
        return fail("insertText must not insert a partially fitting codepoint");
    }

    input.setMaxLength(64);
    input.setText("");
    input.insertText("x\ny\tz");
    if (input.getText() != "x yz") {
        return fail("insertText should convert newlines to space and strip other control characters");
    }

    input.setText("abcd");
    input.onInput(keyDownEvent(GLFW_KEY_HOME), context);
    input.onInput(keyDownEvent(GLFW_KEY_RIGHT), context);
    input.insertText("XY");
    if (input.getText() != "aXYbcd") {
        return fail("insertText should insert at cursor position");
    }

    // Multi-byte backspace deletes the whole codepoint, not a single byte.
    input.setText(u8"中文");
    input.onInput(keyDownEvent(GLFW_KEY_BACKSPACE), context);
    if (input.getText() != u8"中" || !isValidUtf8(input.getText())) {
        return fail("Backspace must delete an entire multi-byte UTF-8 codepoint");
    }

    // --- Shift + Left/Right/Home/End selection ---
    const int shiftMask = uiInputModifierMask(UIInputModifier::Shift);
    const int ctrlMask = uiInputModifierMask(UIInputModifier::Control);

    input.setMaxLength(256);
    input.setText("abcd");
    input.onInput(keyDownEvent(GLFW_KEY_LEFT, shiftMask), context);
    input.onInput(keyDownEvent(GLFW_KEY_LEFT, shiftMask), context);
    if (input.getCursorPosition() != 2) {
        return fail("Shift+Left twice should move cursor to byte offset 2");
    }
    input.onInput(textCharEvent('x'), context);
    if (input.getText() != "abx") {
        return fail("typing after Shift+Left selection should replace selected suffix");
    }

    input.setText("abc");
    input.onInput(keyDownEvent(GLFW_KEY_LEFT, shiftMask), context);
    input.onInput(keyDownEvent(GLFW_KEY_LEFT, shiftMask), context);
    input.onInput(keyDownEvent(GLFW_KEY_RIGHT, shiftMask), context);
    input.onInput(textCharEvent('z'), context);
    if (input.getText() != "abz") {
        return fail("Shift+Right should shrink a left-extended selection keeping anchor fixed");
    }

    input.setText("abcd");
    input.onInput(keyDownEvent(GLFW_KEY_HOME), context);
    input.onInput(keyDownEvent(GLFW_KEY_RIGHT, shiftMask), context);
    input.onInput(keyDownEvent(GLFW_KEY_RIGHT, shiftMask), context);
    input.onInput(textCharEvent('z'), context);
    if (input.getText() != "zcd") {
        return fail("Shift+Right from Home should select forward characters");
    }

    input.setText("hello");
    input.onInput(keyDownEvent(GLFW_KEY_HOME, shiftMask), context);
    input.onInput(textCharEvent('q'), context);
    if (input.getText() != "q") {
        return fail("Shift+Home should select from cursor to start of text");
    }

    input.setText("hello");
    input.onInput(keyDownEvent(GLFW_KEY_HOME), context);
    input.onInput(keyDownEvent(GLFW_KEY_END, shiftMask), context);
    input.onInput(textCharEvent('q'), context);
    if (input.getText() != "q") {
        return fail("Shift+End should select from cursor to end of text");
    }

    // --- Key hold repeat in onUpdate ---
    input.setText("abcdef");
    if (input.onInput(keyDownEvent(GLFW_KEY_BACKSPACE), context) != UIEventResult::Consumed) {
        return fail("Backspace KeyDown should be consumed");
    }
    if (input.getText() != "abcde") {
        return fail("initial Backspace should delete one character immediately");
    }
    input.update(0.2f);
    input.update(0.2f);
    if (input.getText() != "abcde") {
        return fail("Backspace repeat should not fire before initial delay elapses");
    }
    input.update(0.1f);
    if (input.getText() != "abc") {
        return fail("Backspace repeat should fire at interval cadence after initial delay");
    }
    if (input.onInput(keyUpEvent(GLFW_KEY_BACKSPACE), context) != UIEventResult::Consumed) {
        return fail("Backspace KeyUp for held repeat key should be consumed");
    }
    input.update(1.0f);
    if (input.getText() != "abc") {
        return fail("Backspace repeat should stop after KeyUp");
    }

    // Focus loss stops held key repeat even if KeyUp was never delivered.
    input.onInput(keyDownEvent(GLFW_KEY_BACKSPACE), context);
    if (input.getText() != "ab") {
        return fail("Backspace after prior release should delete again");
    }
    input.setFocused(false);
    input.setFocused(true);
    input.update(2.0f);
    if (input.getText() != "ab") {
        return fail("held key repeat must stop on focus loss");
    }

    // Delete and UTF-8 aware Left repeat.
    input.setText("abcd");
    input.onInput(keyDownEvent(GLFW_KEY_HOME), context);
    input.onInput(keyDownEvent(GLFW_KEY_DELETE), context);
    input.update(0.45f);
    if (input.getText() != "cd") {
        return fail("Delete repeat should fire once at the initial delay boundary");
    }
    input.onInput(keyUpEvent(GLFW_KEY_DELETE), context);
    input.update(1.0f);
    if (input.getText() != "cd") {
        return fail("Delete repeat should stop on KeyUp");
    }

    input.setText(u8"a中b文");
    input.onInput(keyDownEvent(GLFW_KEY_LEFT), context);
    if (input.getCursorPosition() != 5) {
        return fail("Left arrow should move cursor by a whole UTF-8 codepoint");
    }
    input.update(0.5f);
    if (input.getCursorPosition() != 1) {
        return fail("Left arrow hold repeat should move cursor across whole UTF-8 codepoints");
    }
    input.onInput(keyUpEvent(GLFW_KEY_LEFT), context);
    input.update(1.0f);
    if (input.getCursorPosition() != 1) {
        return fail("Left arrow repeat should stop on KeyUp");
    }

    // --- Clipboard shortcuts stay safe headless (no GLFW context) ---
    if (glfwGetCurrentContext() == nullptr) {
        input.setText("abc");
        input.onInput(keyDownEvent(GLFW_KEY_LEFT, shiftMask), context);
        int changeCount = 0;
        input.onTextChanged = [&](const std::string&) { ++changeCount; };
        if (input.onInput(keyDownEvent(GLFW_KEY_X, ctrlMask), context) != UIEventResult::Consumed) {
            return fail("Ctrl+X should be consumed when focused even without clipboard context");
        }
        if (input.getText() != "ab" || changeCount != 1) {
            return fail("Ctrl+X should delete selection and fire onTextChanged without clipboard context");
        }
        if (input.onInput(keyDownEvent(GLFW_KEY_C, ctrlMask), context) != UIEventResult::Consumed ||
            input.onInput(keyDownEvent(GLFW_KEY_V, ctrlMask), context) != UIEventResult::Consumed) {
            return fail("Ctrl+C / Ctrl+V should be consumed safely without clipboard context");
        }
        if (input.getText() != "ab") {
            return fail("Ctrl+V without clipboard context must not modify text");
        }
        input.onTextChanged = nullptr;
    }

    // --- Mouse drag selection and horizontal scroll with real glyph metrics ---
    HeadlessRhiDevice device;
    TextRenderer textRenderer;
    if (!textRenderer.init(device, DEFAULT_FONT_PATH)) {
        return fail("headless TextRenderer initialization failed");
    }
    UIRenderContext renderContext = context;
    renderContext.textRenderer = &textRenderer;
    renderContext.phase = UIRenderPhase::CollectText;

    TestTextInput dragInput;
    dragInput.anchor = Anchor::BottomLeft;
    dragInput.x = 0.0f;
    dragInput.y = 0.0f;
    dragInput.width = 200.0f;
    dragInput.height = 28.0f;
    dragInput.setText("abcdef");
    dragInput.setFocused(true);

    UIInputEvent dragDown;
    dragDown.type = UIInputEventType::PointerDown;
    dragDown.button = UIPointerButton::Primary;
    dragDown.x = 6.0f;
    dragDown.y = 10.0f;
    if (dragInput.onInput(dragDown, renderContext) != UIEventResult::Consumed || dragInput.getCursorPosition() != 0) {
        return fail("mouse click near left text start should place cursor at byte 0 and begin selection");
    }

    UIInputEvent dragMove;
    dragMove.type = UIInputEventType::PointerMove;
    dragMove.x = 500.0f;
    dragMove.y = 10.0f;
    if (dragInput.onInput(dragMove, renderContext) != UIEventResult::Consumed) {
        return fail("mouse drag move outside box should still be consumed while selecting");
    }
    dragInput.onInput(textCharEvent('z'), renderContext);
    if (dragInput.getText() != "z") {
        return fail("mouse drag selection should replace dragged range when typing");
    }

    dragInput.setText("abcdef");
    UIInputEvent rightClickDown = dragDown;
    rightClickDown.x = 190.0f;
    dragInput.onInput(rightClickDown, renderContext);
    UIInputEvent dragUp;
    dragUp.type = UIInputEventType::PointerUp;
    dragUp.x = 190.0f;
    dragUp.y = 10.0f;
    dragInput.onInput(dragUp, renderContext);
    UIInputEvent moveAfterUp = dragMove;
    moveAfterUp.x = 6.0f;
    dragInput.onInput(moveAfterUp, renderContext);
    if (dragInput.getCursorPosition() != static_cast<int>(dragInput.getText().size())) {
        return fail("PointerUp should end mouse drag selection");
    }

    TestTextInput scrollInput;
    scrollInput.anchor = Anchor::BottomLeft;
    scrollInput.width = 80.0f;
    scrollInput.height = 28.0f;
    scrollInput.setMaxLength(200);
    scrollInput.setText("");
    scrollInput.setFocused(true);
    for (int i = 0; i < 15; ++i) {
        scrollInput.onInput(textCharEvent(0x4E2Du), renderContext);
    }

    textRenderer.beginFrameCollection(400.0f, 240.0f);
    scrollInput.render(renderContext);
    if (scrollInput.getScrollOffset() <= 0.0f) {
        return fail("long CJK text should produce positive horizontal scroll offset to keep cursor visible");
    }
    const float totalTextWidth = textRenderer.measureText(scrollInput.getText(), 1.0f).width;
    const float visibleTextWidth = scrollInput.width * scrollInput.scaleX - 12.0f;
    const float cursorOffsetInView = totalTextWidth - scrollInput.getScrollOffset();
    if (cursorOffsetInView < -0.01f || cursorOffsetInView > visibleTextWidth + 0.01f) {
        return fail("cursor must stay within visible text box width");
    }

    scrollInput.onInput(keyDownEvent(GLFW_KEY_HOME), renderContext);
    if (std::fabs(scrollInput.getScrollOffset()) > 1.0e-4f) {
        return fail("moving cursor to Home should reset horizontal scroll offset to zero");
    }
    scrollInput.onInput(keyDownEvent(GLFW_KEY_END), renderContext);
    if (scrollInput.getScrollOffset() < 0.0f) {
        return fail("horizontal scroll offset must never become negative");
    }

    textRenderer.shutdown();
    std::cout << "[ui_text_input_modifiers_test] PASS\n";
    return EXIT_SUCCESS;
}
