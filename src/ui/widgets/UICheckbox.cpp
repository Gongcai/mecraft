#include "UICheckbox.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <glm/vec4.hpp>

#include "../../resource/GameResources.h"
#include "../../renderer/rhi/RhiCommandList.h"
#include "../../renderer/rhi/RhiDevice.h"
#include "../core/UIPrimitives.h"

#include <cstdlib>

namespace {
void pushThickSegment(std::vector<float>& buf, float x0, float y0, float x1, float y1, float thickness) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0.001f)
        return;

    const float nx = -dy / len * thickness * 0.5f;
    const float ny = dx / len * thickness * 0.5f;
    buf.push_back(x0 + nx);
    buf.push_back(y0 + ny);
    buf.push_back(x1 + nx);
    buf.push_back(y1 + ny);
    buf.push_back(x1 - nx);
    buf.push_back(y1 - ny);
    buf.push_back(x0 + nx);
    buf.push_back(y0 + ny);
    buf.push_back(x1 - nx);
    buf.push_back(y1 - ny);
    buf.push_back(x0 - nx);
    buf.push_back(y0 - ny);
}
} // namespace

UICheckbox::UICheckbox() {
    interactive = true;
    focusable = true;
    width = 200.0f;
    height = 24.0f;
}

UICheckbox::~UICheckbox() {
    shutdown();
}

void UICheckbox::init(GameResources& resources, RhiDevice& rhiDevice) {
    m_rhiDevice = &rhiDevice;
    initMesh();
    if (!m_vertexBuffer.isValid())
        std::abort();
    m_label.init(resources, rhiDevice);
    m_label.anchor = Anchor::BottomLeft;
    m_checkScaleTween.setImmediate(m_checked ? 1.0f : 0.0f);
    UIWidget::init(resources, rhiDevice);
}

void UICheckbox::shutdown() {
    m_label.shutdown();
    cleanupMesh();
    m_rhiDevice = nullptr;
    UIWidget::shutdown();
}

void UICheckbox::setChecked(bool checked) {
    m_checked = checked;
}

bool UICheckbox::isChecked() const {
    return m_checked;
}

void UICheckbox::setLabel(const std::string& text) {
    m_label.setText(text);
}

void UICheckbox::setOnChanged(std::function<void(bool)> callback) {
    m_onChanged = std::move(callback);
}

void UICheckbox::setStyle(const UICheckboxStyle& style) {
    m_localStyle = style;
    m_hasLocalStyle = true;
}

void UICheckbox::clearLocalStyle() {
    m_hasLocalStyle = false;
}

void UICheckbox::updateAnimations(float dt) {
    m_checkScaleTween.tick(dt);
    UIWidget::updateAnimations(dt);
}

void UICheckbox::initMesh() {
    std::vector<float> vertices;
    pushThickSegment(vertices, 0.25f, 0.52f, 0.42f, 0.34f, 0.14f);
    pushThickSegment(vertices, 0.42f, 0.34f, 0.76f, 0.70f, 0.14f);
    RhiBufferDesc desc;
    desc.debugName = "UiCheckbox.VertexBuffer";
    desc.size = vertices.size() * sizeof(float);
    desc.usage = rhiFlag(RhiBufferUsage::Vertex) | rhiFlag(RhiBufferUsage::TransferDst);
    desc.memoryUsage = RhiMemoryUsage::GpuOnly;
    desc.initialState = RhiResourceState::VertexBuffer;
    desc.memoryCategory = RhiMemoryCategory::Geometry;
    m_vertexBuffer = m_rhiDevice->createBuffer(desc, vertices.data(), vertices.size() * sizeof(float));
}

void UICheckbox::cleanupMesh() {
    if (m_rhiDevice && m_vertexBuffer.isValid())
        m_rhiDevice->destroyBuffer(m_vertexBuffer);
    m_vertexBuffer = {};
}

void UICheckbox::renderSelf(const UIRenderContext& ctx) const {
    const bool record = ctx.phase == UIRenderPhase::Record;
    if (record &&
        (!ctx.commandList || !ctx.panelQuadVertexBuffer.isValid() || !ctx.panelCapsulePipeline.isValid() ||
         !ctx.panelSolidPipeline.isValid()))
        return;

    const UIResolvedCheckboxStyle resolved =
        UIStyleResolver::resolveCheckbox(resolveBaseStyle(ctx), currentStyleState());
    float boxSize = resolved.boxSize;
    const auto& boxCol = resolved.box;
    const auto& borderCol = resolved.border;
    const auto& checkCol = resolved.check;
    const auto& textCol = resolved.text;

    float ax = getAbsoluteX(ctx);
    float ay = getAbsoluteY(ctx);
    float ah = height * scaleY;
    float cy = ay + ah * 0.5f;

    float bx0 = ax;
    float by0 = cy - boxSize * 0.5f;
    float bx1 = ax + boxSize;
    float bw = resolved.borderWidth;

    if (record) {
        auto withAlpha = [&](Color shapeColor) {
            shapeColor[3] *= alpha;
            return shapeColor;
        };
        ui::drawRoundedRect(ctx, bx0, by0, boxSize, boxSize, 0.0f, withAlpha(borderCol));
        ui::drawRoundedRect(ctx, bx0 + bw, by0 + bw, boxSize - 2 * bw, boxSize - 2 * bw, 0.0f, withAlpha(boxCol));

        // Check mark, scaled from the center.
        if (m_checked) {
            const float scale = m_checkScaleTween.value();
            if (scale > 0.01f && m_vertexBuffer.isValid()) {
                const Color c = withAlpha(checkCol);
                const float scaledSize = boxSize * scale;
                const float offset = boxSize * (1.0f - scale) * 0.5f;
                struct Push {
                    glm::vec4 screenRect;
                    glm::vec4 rectRadius;
                    glm::vec4 color;
                };
                const Push push{glm::vec4(ctx.uiWidth, ctx.uiHeight, bx0 + offset, by0 + offset),
                                glm::vec4(scaledSize, scaledSize, 0, 0), glm::vec4(c[0], c[1], c[2], c[3])};
                ctx.commandList->setGraphicsPipeline(ctx.panelSolidPipeline);
                ctx.commandList->setVertexBuffer(0u, m_vertexBuffer, 0u);
                ctx.commandList->setScissor(ctx.fullFramebufferScissor());
                ctx.commandList->pushConstants(&push, sizeof(push),
                                               rhiFlag(RhiShaderStage::Vertex) | rhiFlag(RhiShaderStage::Fragment));
                ctx.commandList->draw(12u, 1u, 0u, 0u);
            }
        }
    }

    // Render label text to the right of the box
    float labelX = bx1 + 8.0f;
    float th = ctx.textRenderer ? m_label.measureTextHeight(*ctx.textRenderer) : 0.0f;
    const_cast<UIText&>(m_label).anchorOffsetX = labelX;
    const_cast<UIText&>(m_label).anchorOffsetY = cy - th * 0.5f;
    const_cast<UIText&>(m_label).setTextColor(textCol);
    const_cast<UIText&>(m_label).alpha = alpha;
    m_label.render(ctx);
}

UIEventResult UICheckbox::onInput(const UIInputEvent& event, const UIRenderContext& ctx) {
    if (!visible || !interactive)
        return UIEventResult::Ignored;

    UIEventResult childResult = UIWidget::onInput(event, ctx);
    if (childResult == UIEventResult::Consumed)
        return UIEventResult::Consumed;

    bool inside = hitTest(event.x, event.y, ctx);

    switch (event.type) {
    case UIInputEventType::PointerMove: {
        if (inside != m_hovered) {
            m_hovered = inside;
        }
        return inside ? UIEventResult::Handled : UIEventResult::Ignored;
    }
    case UIInputEventType::PointerDown: {
        if (event.button == UIPointerButton::Primary && inside) {
            return UIEventResult::Handled;
        }
        break;
    }
    case UIInputEventType::PointerUp: {
        if (event.button == UIPointerButton::Primary && inside) {
            m_checked = !m_checked;
            m_checkScaleTween.start(m_checked ? 0.0f : 1.0f, m_checked ? 1.0f : 0.0f, 0.15f, EasingType::EaseOut);
            if (m_onChanged)
                m_onChanged(m_checked);
            return UIEventResult::Consumed;
        }
        break;
    }
    case UIInputEventType::Command: {
        if (isFocused() && event.command == UICommand::Activate) {
            m_checked = !m_checked;
            m_checkScaleTween.start(m_checked ? 0.0f : 1.0f, m_checked ? 1.0f : 0.0f, 0.15f, EasingType::EaseOut);
            if (m_onChanged)
                m_onChanged(m_checked);
            return UIEventResult::Consumed;
        }
        break;
    }
    default: break;
    }

    return UIEventResult::Ignored;
}

UICheckboxStyle UICheckbox::resolveBaseStyle(const UIRenderContext& ctx) const {
    if (m_hasLocalStyle) {
        return m_localStyle;
    }

    UICheckboxStyle style = UIStyleResolver::checkboxStyleFromTheme(ctx.theme);
    if (!ctx.theme) {
        style.boxNormal = m_boxColor;
        style.boxHover = m_boxHoverColor;
        style.boxDisabled = m_boxColor;
        style.borderNormal = m_boxBorderColor;
        style.borderDisabled = m_boxBorderColor;
        style.check = m_checkColor;
    }
    return style;
}

int UICheckbox::currentStyleState() const {
    if (!interactive) {
        return static_cast<int>(UIStyleState_Disabled);
    }

    int state = static_cast<int>(UIStyleState_Normal);
    if (m_hovered || isFocused()) {
        state |= static_cast<int>(UIStyleState_Hovered);
    }
    return state;
}
