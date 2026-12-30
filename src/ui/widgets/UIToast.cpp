#include "UIToast.h"

#include <algorithm>

#include "../font/TextRenderer.h"
#include "../core/UIPrimitives.h"
#include "../../resource/GameResources.h"

#include <glm/vec4.hpp>

namespace {

UIToastTone toToastTone(UIToast::Type type) {
    switch (type) {
    case UIToast::Type::Info: return UIToastTone::Info;
    case UIToast::Type::Success: return UIToastTone::Success;
    case UIToast::Type::Warning: return UIToastTone::Warning;
    case UIToast::Type::Error: return UIToastTone::Error;
    }
    return UIToastTone::Info;
}

} // namespace

UIToast::UIToast() {
    interactive = false;
    focusable = false;
    visible = true;
}

UIToast::~UIToast() {
    shutdown();
}

void UIToast::init(GameResources& resources, RhiDevice& rhiDevice) {
    UIWidget::init(resources, rhiDevice);
}

void UIToast::shutdown() {
    m_toasts.clear();
    UIWidget::shutdown();
}

void UIToast::showToast(const std::string& text, Type type, float duration) {
    ToastEntry entry;
    entry.text = text;
    entry.type = type;
    entry.elapsed = 0.0f;
    entry.duration = duration;
    entry.alphaTween.start(0.0f, 1.0f, 0.2f, EasingType::EaseOut);
    m_toasts.insert(m_toasts.begin(), std::move(entry));

    // Remove excess toasts.
    while (static_cast<int>(m_toasts.size()) > m_maxVisible) {
        m_toasts.pop_back();
    }
}

void UIToast::setStyle(const UIToastStyle& style) {
    m_localStyle = style;
    m_hasLocalStyle = true;
}

void UIToast::clearLocalStyle() {
    m_hasLocalStyle = false;
}

void UIToast::onUpdate(float dt) {
    // Update toast timers and animations.
    for (auto it = m_toasts.begin(); it != m_toasts.end();) {
        it->elapsed += dt;
        it->alphaTween.tick(dt);

        // Start fade-out when nearing the end.
        const float fadeStart = it->duration - 0.3f;
        if (it->elapsed >= fadeStart && it->alphaTween.value() > 0.0f) {
            // Only start the fade-out tween once.
            if (it->alphaTween.value() > 0.9f) {
                it->alphaTween.start(1.0f, 0.0f, 0.3f, EasingType::EaseIn);
            }
        }

        if (it->elapsed >= it->duration) {
            it = m_toasts.erase(it);
        } else {
            ++it;
        }
    }
}

void UIToast::renderSelf(const UIRenderContext& ctx) const {
    if (m_toasts.empty())
        return;
    const bool record = ctx.phase == UIRenderPhase::Record;
    if (record &&
        (!ctx.commandList || !ctx.panelQuadVertexBuffer.isValid() || !ctx.panelCapsulePipeline.isValid()))
        return;
    const UIToastStyle baseStyle = resolveBaseStyle(ctx);

    const float screenW = static_cast<float>(ctx.uiWidth);
    const float centerX = screenW * 0.5f;
    float currentY = baseStyle.bottomMargin;

    for (const auto& toast : m_toasts) {
        const float toastAlpha = toast.alphaTween.value();
        if (toastAlpha < 0.01f)
            continue;

        const UIResolvedToastStyle resolved = UIStyleResolver::resolveToast(baseStyle, toToastTone(toast.type));
        const float x0 = centerX - resolved.width * 0.5f;
        const float y0 = currentY;
        const float x1 = x0 + resolved.width;
        const float y1 = y0 + resolved.height;

        if (record) {
            const float bw = resolved.borderWidth;
            auto drawRect = [&](float rx, float ry, float rw, float rh, Color color) {
                color[3] *= toastAlpha;
                ui::drawRoundedRect(ctx, rx, ry, rw, rh, 0.0f, color);
            };
            drawRect(x0, y0, resolved.width, resolved.height, resolved.background);
            drawRect(x0, y1 - bw, resolved.width, bw, resolved.border);
            drawRect(x0, y0, resolved.width, bw, resolved.border);
            drawRect(x0, y0, bw, resolved.height, resolved.border);
            drawRect(x1 - bw, y0, bw, resolved.height, resolved.border);
            drawRect(x0, y0, resolved.accentWidth, resolved.height, resolved.accent);
        }

        // Render text.
        if (ctx.textRenderer) {
            const float textScale = 1.0f;
            const auto metrics = ctx.textRenderer->measureText(toast.text, textScale);
            const float textX = x0 + resolved.textPadding;
            const float textY = y0 + (resolved.height - metrics.height) * 0.5f;
            ctx.textRenderer->draw(
                ctx, toast.text, textX, textY, textScale,
                {resolved.text[0], resolved.text[1], resolved.text[2], resolved.text[3] * toastAlpha});
        }

        currentY += resolved.height + resolved.spacing;
    }
}

UIToastStyle UIToast::resolveBaseStyle(const UIRenderContext& ctx) const {
    if (m_hasLocalStyle) {
        return m_localStyle;
    }
    return UIStyleResolver::toastStyleFromTheme(ctx.theme);
}

UIResolvedToastStyle UIToast::resolveStyle(const UIRenderContext& ctx, Type type) const {
    return UIStyleResolver::resolveToast(resolveBaseStyle(ctx), toToastTone(type));
}
