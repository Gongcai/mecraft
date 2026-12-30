#include "UIProgressBar.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>

#include "../font/TextRenderer.h"
#include "../../resource/GameResources.h"
#include "../core/UIPrimitives.h"

#include <glm/vec4.hpp>

UIProgressBar::UIProgressBar() {
    interactive = false;
    focusable = false;
    width = 200.0f;
    height = 20.0f;
}

UIProgressBar::~UIProgressBar() {
    shutdown();
}

void UIProgressBar::init(GameResources& resources, RhiDevice& rhiDevice) {
    m_progressTween.start(0.0f, m_progress, 0.3f, EasingType::EaseOut);
    UIWidget::init(resources, rhiDevice);
}

void UIProgressBar::shutdown() {
    UIWidget::shutdown();
}

void UIProgressBar::setProgress(float progress) {
    m_progress = std::clamp(progress, 0.0f, 1.0f);
    m_progressTween.start(m_progressTween.value(), m_progress, 0.3f, EasingType::EaseOut);
}

void UIProgressBar::setLabel(const std::string& label) {
    m_label = label;
}

void UIProgressBar::setTone(UIProgressBarTone tone) {
    m_tone = tone;
    m_hasLocalColors = false;
    m_hasLocalStyle = false;
}

void UIProgressBar::setStyle(const UIProgressBarStyle& style) {
    m_localStyle = style;
    m_hasLocalStyle = true;
}

void UIProgressBar::clearLocalStyle() {
    m_hasLocalStyle = false;
}

void UIProgressBar::updateAnimations(float dt) {
    m_progressTween.tick(dt);
    UIWidget::updateAnimations(dt);
}

void UIProgressBar::renderSelf(const UIRenderContext& ctx) const {
    const bool record = ctx.phase == UIRenderPhase::Record;
    if (record &&
        (!ctx.commandList || !ctx.panelQuadVertexBuffer.isValid() || !ctx.panelCapsulePipeline.isValid()))
        return;

    const UIResolvedProgressBarStyle resolved = resolveStyle(ctx);
    const Color trackCol = resolved.track;
    const Color fillCol = resolved.fill;
    const Color textCol = resolved.text;

    const float ax = getAbsoluteX(ctx);
    const float ay = getAbsoluteY(ctx);
    const float aw = width * scaleX;
    const float ah = height * scaleY;

    const float progressVal = std::clamp(m_progressTween.value(), 0.0f, 1.0f);
    const float fillWidth = aw * progressVal;

    if (record) {
        auto drawShape = [&](const float x0, const float y0, const float x1, const float y1, Color shapeColor) {
            shapeColor[3] *= alpha;
            const float shapeW = x1 - x0;
            const float shapeH = y1 - y0;
            ui::drawRoundedRect(ctx, x0, y0, shapeW, shapeH, std::min(shapeW * 0.5f, shapeH * 0.5f), shapeColor);
        };
        drawShape(ax, ay, ax + aw, ay + ah, trackCol);

        if (fillWidth > 0.5f) {
            drawShape(ax, ay, ax + fillWidth, ay + ah, fillCol);
        }
    }

    // Render text overlay.
    if (ctx.textRenderer) {
        std::string overlayText;
        if (!m_label.empty()) {
            overlayText = m_label;
        } else if (m_showPercent) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%.0f%%", progressVal * 100.0f);
            overlayText = buf;
        }

        if (!overlayText.empty()) {
            if (resolved.fontPixelHeight <= 0.0f) {
                std::abort();
            }
            const float fontPixelHeight = resolved.fontPixelHeight;
            const float textScale = (ah * resolved.textHeightRatio) / fontPixelHeight;
            const auto metrics = ctx.textRenderer->measureText(overlayText, textScale);
            const float textX = ax + (aw - metrics.width) * 0.5f;
            const float textY = ay + (ah - metrics.height) * 0.5f;
            ctx.textRenderer->draw(ctx, overlayText, textX, textY, textScale,
                                   {textCol[0], textCol[1], textCol[2], textCol[3] * alpha});
        }
    }
}

UIProgressBarStyle UIProgressBar::resolveBaseStyle(const UIRenderContext& ctx) const {
    if (m_hasLocalStyle) {
        return m_localStyle;
    }

    UIProgressBarStyle style = UIStyleResolver::progressBarStyleFromTheme(ctx.theme, m_tone);
    if (m_hasLocalColors) {
        style.track = m_trackColor;
        style.fill = m_fillColor;
        style.text = m_textColor;
    }
    return style;
}

UIResolvedProgressBarStyle UIProgressBar::resolveStyle(const UIRenderContext& ctx) const {
    return UIStyleResolver::resolveProgressBar(resolveBaseStyle(ctx));
}
