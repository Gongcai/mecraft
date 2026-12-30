#include "ConsoleOverlay.h"

#include <algorithm>
#include <cmath>

#include <glm/vec4.hpp>

#include "../font/TextRenderer.h"
#include "../core/UIStyle.h"
#include "../../renderer/rhi/RhiCommandList.h"
#include "../../resource/GameResources.h"

void ConsoleOverlay::init(GameResources& resources, RhiDevice& rhiDevice) {
    UIWidget::init(resources, rhiDevice);
}

void ConsoleOverlay::shutdown() {
    m_display.clear();
    UIWidget::shutdown();
}

void ConsoleOverlay::appendLine(const std::string& message, double createdAtSec, ConsoleDisplayBox::MessageType type) {
    if (message.empty()) {
        return;
    }

    m_display.setMaxLines(m_maxLines);
    m_display.appendLine(message, createdAtSec, type);
}

void ConsoleOverlay::clear() {
    m_display.clear();
}

bool ConsoleOverlay::empty() const {
    return m_display.empty();
}

void ConsoleOverlay::setMaxLines(std::size_t maxLines) {
    m_maxLines = maxLines;
    m_display.setMaxLines(maxLines);
}

void ConsoleOverlay::setTextRenderer(const TextRenderer* textRenderer) {
    m_textRenderer = textRenderer;
}

void ConsoleOverlay::renderSelf(const UIRenderContext& context) const {
    const TextRenderer* textRenderer = context.textRenderer ? context.textRenderer : m_textRenderer;
    if (!textRenderer) {
        return;
    }

    renderMessages(static_cast<double>(context.timeSeconds), *textRenderer, context);
}

void ConsoleOverlay::drawOverlayRect(const UIRenderContext& context, int rectX, int rectY, int rectW, int rectH,
                                     const std::array<float, 4>& rectColor) const {
    if (context.phase != UIRenderPhase::Record || context.commandList == nullptr ||
        !context.panelQuadVertexBuffer.isValid() || !context.panelCapsulePipeline.isValid() || rectW <= 0 ||
        rectH <= 0 || rectColor[3] <= 0.0f) {
        return;
    }
    struct PushConstants {
        glm::vec4 screenRect;
        glm::vec4 rectRadius;
        glm::vec4 color;
    };
    const PushConstants push{glm::vec4(context.uiWidth, context.uiHeight, rectX, rectY),
                             glm::vec4(rectW, rectH, 0.0f, 0.0f),
                             glm::vec4(rectColor[0], rectColor[1], rectColor[2], rectColor[3])};
    RhiCommandList& commandList = *context.commandList;
    commandList.setGraphicsPipeline(context.panelCapsulePipeline);
    commandList.setVertexBuffer(0u, context.panelQuadVertexBuffer, 0u);
    commandList.pushConstants(&push, sizeof(push),
                              rhiFlag(RhiShaderStage::Vertex) | rhiFlag(RhiShaderStage::Fragment));
    commandList.draw(6u, 1u, 0u, 0u);
}

void ConsoleOverlay::renderMessages(double nowSec, const TextRenderer& textRenderer,
                                    const UIRenderContext& context) const {
    if (m_display.empty()) {
        return;
    }
    const bool record = context.phase == UIRenderPhase::Record;
    if (record && context.commandList == nullptr) {
        return;
    }

    const int uiW = context.uiWidth;
    const int uiH = context.uiHeight;
    if (uiW <= 0 || uiH <= 0) {
        return;
    }

    ConsoleDisplayBox::RenderParams params;
    params.uiW = uiW;
    params.uiH = uiH;
    params.visibleBoxes = m_visibleBoxes;
    params.holdSeconds = m_holdSeconds;
    params.fadeEndSeconds = m_fadeEndSeconds;
    const UIResolvedConsoleStyle style =
        UIStyleResolver::resolveConsole(UIStyleResolver::consoleStyleFromTheme(context.theme));
    params.x = style.x;
    params.inputY = style.inputY;
    params.inputBoxH = style.inputBoxHeight;
    params.inputToFirstBoxGap = style.inputToFirstBoxGap;
    params.boxH = style.boxHeight;
    params.boxGap = style.boxGap;
    params.horizontalMargin = style.horizontalMargin;
    params.minBoxW = style.minBoxWidth;
    params.boxWidthRatio = style.boxWidthRatio;
    params.textPadX = style.textPaddingX;
    params.textPadY = style.textPaddingY;
    params.textScale = style.textScale;
    params.boxColor = style.box;
    params.normalTextColor = style.textNormal;
    params.warningTextColor = style.textWarning;
    params.successTextColor = style.textSuccess;

    m_display.setMaxLines(m_maxLines);
    RhiRect2D textScissor = context.fullFramebufferScissor();
    m_display.render(
        nowSec, params,
        [this, &context](int rectX, int rectY, int rectW, int rectH, const std::array<float, 4>& rectColor) {
            drawOverlayRect(context, rectX, rectY, rectW, rectH, rectColor);
        },
        [&context, record, &textScissor](int clipX, int clipY, int clipW, int clipH) {
            RhiRect2D clip = context.uiRectToFramebufferScissor(static_cast<float>(clipX), static_cast<float>(clipY),
                                                               static_cast<float>(clipW), static_cast<float>(clipH));
            textScissor = clip;
            if (record) {
                context.commandList->setScissor(clip);
            }
        },
        [&textRenderer, &context, &textScissor](const std::string& line, float textX, float textY, float scale,
                                                const std::array<float, 4>& textColor, float, float) {
            UIRenderContext textContext = context;
            textContext.hasScissor = true;
            textContext.scissor = textScissor;
            textRenderer.draw(textContext, line, textX, textY, scale, textColor);
        },
        [&textRenderer](const std::string& text, float scale) -> ConsoleDisplayBox::TextMetricsResult {
            auto m = textRenderer.measureText(text, scale);
            return {m.width, m.height};
        });

    if (record) {
        context.commandList->setScissor(context.fullFramebufferScissor());
    }
}
