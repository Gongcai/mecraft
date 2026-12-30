#ifndef MECRAFT_INVENTORYSTATE_H
#define MECRAFT_INVENTORYSTATE_H

#include "../states/IGameState.h"
#include "../states/GameStateMachine.h"
#include "player/InputContextManager.h"
#include "../modes/GameplayModeRules.h"
#include "InventoryStateContext.h"
#include "InventoryDragController.h"
#include "CraftingGridController.h"
#include "../../player/Inventory.h"
#include "../../ui/core/UIInputAdapter.h"
#include "../../ui/core/UIRenderer.h"
#include "engine/platform/Time.h"
#include "../../world/DropSystem.h"

class InventoryState final : public IGameState {
public:
    InventoryState(InventoryStateContext deps, GameplayMode /*gameplayMode*/)
        : m_deps(deps), m_dragCtrl(m_deps), m_craftCtrl(m_deps, m_dragCtrl) {
        m_dragCtrl.setCraftingGrid(&deps.uiRenderer.getCraftingGrid());
    }

    void onEnter() override {
        m_deps.context.pushContext(InputContextType::UI);
        m_deps.input.captureMouse(false);
        m_deps.uiRenderer.setInventoryPanelVisible(true);
        m_dragCtrl.reset();
    }

    void onExit() override {
        m_dragCtrl.returnDraggedItemToInventory();
        m_craftCtrl.returnGridToInventory();
        m_deps.uiRenderer.setInventoryPanelVisible(false);
        m_deps.context.popContext();
        if (m_deps.context.getCurrentContext() == InputContextType::Gameplay) {
            m_deps.input.captureMouse(true);
        }
    }

    void update(float /*dt*/, const InputSnapshot& snapshot) override {
        const UIInputRouteResult uiRouteResult =
            UIInputAdapter::routeInput(m_deps.uiRenderer, snapshot, m_deps.context);
        const UIEventResult primaryDownResult = uiRouteResult.primaryDown;
        const bool primaryPressed = uiRouteResult.primaryPressed;
        const bool secondaryPressed = uiRouteResult.secondaryPressed;
        const bool primaryReleased = uiRouteResult.primaryReleased;
        const bool shiftHeld =
            snapshot.isKeyHeld(GLFW_KEY_LEFT_SHIFT) || snapshot.isKeyHeld(GLFW_KEY_RIGHT_SHIFT);

        // Close inventory
        if (m_deps.context.isActionTriggered(Action::Inventory) || m_deps.context.isActionTriggered(Action::Menu) ||
            (m_deps.context.isActionTriggered(Action::Cancel) && uiRouteResult.aggregate != UIEventResult::Consumed)) {
            m_deps.fsm.popState();
            return;
        }

        // Hotbar number key swap
        for (int i = 0; i < Inventory::HOTBAR_SIZE; ++i) {
            const auto hotbarAction = static_cast<Action>(static_cast<int>(Action::Hotbar1) + i);
            if (m_deps.context.isActionTriggered(hotbarAction)) {
                m_dragCtrl.handleHotbarSwap(i);
                return;
            }
        }

        // Right-click: secondary place, split stack, or cancel drag
        if (secondaryPressed) {
            const auto& dragged = m_deps.input.getUIDragItem();
            if (dragged.active && dragged.itemId > 0) {
                m_dragCtrl.handleSecondaryPlace();
                return;
            }
            if (m_dragCtrl.handleSecondarySplitCrafting(m_deps.uiRenderer.getCraftingGridHoveredSlot())) {
                return;
            }
            const int hoveredGridIndex = m_deps.uiRenderer.getInventoryPanelHoveredSlot();
            const int hoveredSlot = Inventory::toInventoryIndexFromGridSlot(hoveredGridIndex);
            if (m_dragCtrl.handleSecondarySplit(hoveredSlot)) {
                return;
            }
            m_dragCtrl.cancelDraggedItemToSource();
            return;
        }

        // Right-click held: continue secondary place
        const bool secondaryHeld = m_deps.context.isActionHeld(Action::UISecondaryClick);
        if (secondaryHeld) {
            const auto& dragged = m_deps.input.getUIDragItem();
            if (dragged.active && dragged.itemId > 0) {
                m_dragCtrl.handleSecondaryPlace();
                return;
            }
        }

        const bool primaryHeld = snapshot.mouseButtons[0];

        // Double-click: collect stack
        if (!shiftHeld && snapshot.mouseButtonsDoubleTapped[0] && primaryPressed) {
            const auto& dragged = m_deps.input.getUIDragItem();
            if (!dragged.active) {
                const int dblCraftingSlot = m_deps.uiRenderer.getCraftingGridLastActivatedSlot();
                const int dblGridIndex = m_deps.uiRenderer.getInventoryPanelLastActivatedSlot();
                if (dblCraftingSlot < 0 && dblGridIndex >= 0) {
                    const int dblSlot = Inventory::toInventoryIndexFromGridSlot(dblGridIndex);
                    Inventory& dblInv = m_deps.inventory;
                    if (dblInv.isValidSlot(dblSlot) && dblInv.getSlotItem(dblSlot) != 0) {
                        m_dragCtrl.handleDoubleClickStack(dblSlot);
                        return;
                    }
                }
            }
        }

        // Primary drag release
        if (primaryReleased && m_dragCtrl.isPrimaryDragging()) {
            m_dragCtrl.handlePrimaryDragRelease();
            return;
        }

        // Primary drag held: track slots
        if (primaryHeld && m_dragCtrl.isPrimaryDragging()) {
            const auto& dragged = m_deps.input.getUIDragItem();
            if (dragged.active && dragged.itemId > 0 && dragged.count > 0) {
                m_dragCtrl.trackPrimaryDragSlot();
            }
            return;
        }

        if (!primaryPressed)
            return;
        if (primaryDownResult != UIEventResult::Consumed)
            return;

        // Crafting grid click
        const int craftingSlot = m_deps.uiRenderer.getCraftingGridLastActivatedSlot();
        if (craftingSlot >= 0) {
            m_craftCtrl.handleClick(craftingSlot);
            return;
        }

        // Inventory grid click
        const int activatedGridIndex = m_deps.uiRenderer.getInventoryPanelLastActivatedSlot();
        const int inventorySlot = Inventory::toInventoryIndexFromGridSlot(activatedGridIndex);
        if (shiftHeld && !m_deps.input.getUIDragItem().active) {
            m_dragCtrl.handleQuickTransfer(inventorySlot);
            return;
        }
        m_dragCtrl.handleSlotClick(inventorySlot);
    }

private:
    InventoryStateContext m_deps;
    InventoryDragController m_dragCtrl;
    CraftingGridController m_craftCtrl;
};

#endif //MECRAFT_INVENTORYSTATE_H
