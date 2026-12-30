#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "../src/Paths.h"
#include "../src/renderer/rhi/RhiDevice.h"
#include "../src/ui/core/UIWidget.h"

// Expose CommandInputOverlay private static helpers to this unit test without modifying the widget header.
// All dependency headers are already included above, so this macro only affects CommandInputOverlay.
#define private public
#include "../src/ui/hud/CommandInputOverlay.h"
#undef private

#include "../src/ui/font/TextRenderer.h"

namespace {

int fail(const char* message) {
    std::cerr << "[command_input_overlay_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

// Minimal headless RHI device so TextRenderer can initialize its FreeType atlas and measure UTF-8 glyphs
// without any GPU, swapchain, or window context.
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

bool isSuffixOf(const std::string& suffix, const std::string& full) {
    return suffix.size() <= full.size() &&
           full.compare(full.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::size_t utf8CodepointCount(const std::string& text) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

} // namespace

int main() {
    CommandInputOverlay overlay;
    UIRenderContext ctx{};
    ctx.textRenderer = nullptr;

    overlay.setText("/help");
    if (overlay.getText() != "/help") {
        return fail("command input text setter/getter mismatch");
    }
    if (overlay.onInput({UIInputEventType::PointerMove, 0.0f, 0.0f, UIPointerButton::None}, ctx) !=
        UIEventResult::Ignored) {
        return fail("command input overlay should ignore pointer input");
    }

    overlay.setCaretBlinkPeriodMs(1.0f);
    if (overlay.getCaretBlinkPeriodMs() != 120.0f) {
        return fail("caret period should clamp to minimum");
    }

    overlay.setCaretBlinkPeriodMs(9999.0f);
    if (overlay.getCaretBlinkPeriodMs() != 2500.0f) {
        return fail("caret period should clamp to maximum");
    }

    // Smoke: should be safe without init.
    const std::string commandText = "/gamemode creative";
    ctx.commandInputText = &commandText;
    ctx.commandInputVisible = true;
    overlay.visible = true;
    overlay.render(ctx);
    overlay.shutdown();

    // Headless UTF-8 clipping checks using real FreeType glyph metrics from the project CJK font.
    HeadlessRhiDevice device;
    TextRenderer textRenderer;
    if (!textRenderer.init(device, DEFAULT_FONT_PATH)) {
        return fail("headless TextRenderer initialization with project font failed");
    }

    // Pure Chinese string: every codepoint is 3 bytes; narrow width must clip on codepoint boundaries.
    const std::string chineseText = u8"中文界面测试一二三中文界面测试一二三";
    const auto narrowClip = CommandInputOverlay::computeClipInfo(chineseText, 0, 0, 90, 30, 2.0f, 8, 4, textRenderer);
    if (narrowClip.visibleText.empty() || !isValidUtf8(narrowClip.visibleText) ||
        !isSuffixOf(narrowClip.visibleText, chineseText)) {
        return fail("narrow clip on Chinese text must produce a valid UTF-8 suffix");
    }
    if (utf8CodepointCount(narrowClip.visibleText) >= utf8CodepointCount(chineseText)) {
        return fail("narrow box should clip Chinese text to trailing codepoints");
    }

    // Wide box: full Chinese text fits untouched.
    const auto wideClip = CommandInputOverlay::computeClipInfo(chineseText, 0, 0, 1200, 40, 2.0f, 8, 4, textRenderer);
    if (wideClip.visibleText != chineseText) {
        return fail("wide box should keep full Chinese command text");
    }

    // Mixed ASCII, 2-byte Latin, and 3-byte CJK text across several box widths: never split a codepoint.
    const std::string mixedText = u8"/gamemode 创造é中文模式测试";
    for (int boxW = 20; boxW <= 320; boxW += 3) {
        const auto clip = CommandInputOverlay::computeClipInfo(mixedText, 4, 6, boxW, 32, 2.0f, 8, 4, textRenderer);
        if (!isValidUtf8(clip.visibleText) || !isSuffixOf(clip.visibleText, mixedText) || clip.visibleText.empty()) {
            return fail("mixed UTF-8 clipping produced invalid boundary or empty suffix");
        }
        const auto caret = CommandInputOverlay::computeCaretRect(clip, textRenderer, 2.0f);
        if (caret.h <= 0 || caret.x < clip.clipX) {
            return fail("caret rect should remain valid for clipped UTF-8 text");
        }
    }

    // Four-byte UTF-8 codepoints (emoji) must also never be split mid-sequence.
    const std::string emojiText = u8"/say 😀😀😀😀😀 end";
    for (int boxW = 24; boxW <= 200; boxW += 5) {
        const auto clip = CommandInputOverlay::computeClipInfo(emojiText, 0, 0, boxW, 30, 2.0f, 8, 4, textRenderer);
        if (!isValidUtf8(clip.visibleText) || !isSuffixOf(clip.visibleText, emojiText)) {
            return fail("4-byte UTF-8 clipping produced invalid UTF-8 sequence");
        }
    }

    // Empty text and tiny boxes remain safe.
    const auto emptyClip = CommandInputOverlay::computeClipInfo("", 0, 0, 40, 20, 2.0f, 8, 4, textRenderer);
    if (!emptyClip.visibleText.empty()) {
        return fail("empty input should yield empty visibleText");
    }

    textRenderer.shutdown();
    std::cout << "[command_input_overlay_test] PASS\n";
    return EXIT_SUCCESS;
}
