#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

#include <glm/vec3.hpp>

#include "../states/GameStateMachine.h"
#include "../states/IGameState.h"
#include "player/InputContextManager.h"
#include "ContainerBehaviorRegistry.h"
#include "InventoryStateContext.h"
#include "InventoryDragController.h"
#include "MachineInventoryStore.h"
#include "SmeltingProcessorRuntime.h"
#include "../../crafting/SmeltingSystem.h"
#include "../../ecs/GameplayRegistry.h"
#include "../../ecs/util/PlayerQuery.h"
#include "../../item/Item.h"
#include "../../player/Inventory.h"
#include "../../ui/core/UIInputAdapter.h"
#include "../../ui/core/UIRenderer.h"
#include "../../ui/inventory/ContainerUiRegistry.h"
#include "../../world/DropSystem.h"

class SmeltingContainerState final : public IGameState {
public:
    SmeltingContainerState(InventoryStateContext deps, std::string containerUiId, std::string behaviorId,
                           const glm::ivec3 machinePosition)
        : m_deps(deps), m_containerUiId(std::move(containerUiId)), m_behaviorId(std::move(behaviorId)),
          m_machinePosition(machinePosition) {}

    void onEnter() override {
        const ui::ContainerUiDef& uiDef = ui::ContainerUiRegistry::require(m_containerUiId);
        const ContainerBehaviorDef& behavior = ContainerBehaviorRegistry::require(m_behaviorId);
        m_runtime = SmeltingProcessorRuntime::create(uiDef, behavior, behavior.storage.slots);

        MachineInventoryStore& store = ensureStore();
        m_machine = &store.getOrCreate(m_machinePosition, behavior.id, behavior.storage.slots);

        m_deps.context.pushContext(InputContextType::UI);
        m_deps.input.captureMouse(false);
        m_deps.uiRenderer.setMachinePanelDefinition(uiDef);
        m_deps.uiRenderer.setMachinePanelSource(m_machine);
        m_deps.uiRenderer.setMachinePanelVisible(true);
        m_deps.uiRenderer.clearMachinePanelActivations();
        m_lastSecondaryPlaceSlot = -1;
    }

    void onExit() override {
        returnDraggedItemToStorage();
        m_deps.uiRenderer.setMachinePanelVisible(false);
        m_deps.uiRenderer.setMachinePanelSource(nullptr);
        m_deps.context.popContext();
        if (m_deps.context.getCurrentContext() == InputContextType::Gameplay) {
            m_deps.input.captureMouse(true);
        }
        m_machine = nullptr;
    }

    void update(const float dt, const InputSnapshot& snapshot) override {
        if (m_machine == nullptr) {
            m_deps.fsm.popState();
            return;
        }

        SmeltingSystem& smelting = m_deps.ecsRegistry.ctxGet<SmeltingSystem>();
        m_machine->tick(dt, smelting, m_runtime.processor());
        m_deps.uiRenderer.setMachinePanelProgress(m_machine->burnFraction(), m_machine->cookFraction());

        const UIInputRouteResult uiRouteResult =
            UIInputAdapter::routeInput(m_deps.uiRenderer, snapshot, m_deps.context);

        if (m_deps.context.isActionTriggered(Action::Inventory) || m_deps.context.isActionTriggered(Action::Menu) ||
            (m_deps.context.isActionTriggered(Action::Cancel) && uiRouteResult.aggregate != UIEventResult::Consumed)) {
            m_deps.fsm.popState();
            return;
        }

        const bool secondaryHeld = m_deps.context.isActionHeld(Action::UISecondaryClick);
        if (!secondaryHeld) {
            m_lastSecondaryPlaceSlot = -1;
        }

        if (uiRouteResult.secondaryPressed || secondaryHeld) {
            const auto& dragged = m_deps.input.getUIDragItem();
            if (dragged.active && dragged.itemId > 0 && dragged.count > 0) {
                const SlotRef hovered = hoveredSlot();
                if (hovered.valid()) {
                    handleSecondaryPlace(hovered, smelting);
                } else if (uiRouteResult.secondaryPressed) {
                    returnDraggedItemToStorage();
                }
                m_deps.uiRenderer.clearMachinePanelActivations();
                return;
            }
            if (uiRouteResult.secondaryPressed) {
                const SlotRef hovered = hoveredSlot();
                if (hovered.valid()) {
                    handleSecondarySplit(hovered);
                }
                m_deps.uiRenderer.clearMachinePanelActivations();
                return;
            }
        }

        if (!uiRouteResult.primaryPressed || uiRouteResult.primaryDown != UIEventResult::Consumed) {
            return;
        }

        const SlotRef activated = activatedSlot();
        const bool shiftHeld =
            snapshot.isKeyHeld(GLFW_KEY_LEFT_SHIFT) || snapshot.isKeyHeld(GLFW_KEY_RIGHT_SHIFT);
        if (shiftHeld && !m_deps.input.getUIDragItem().active) {
            handleQuickTransfer(activated, smelting);
        } else {
            handlePrimaryClick(activated, smelting);
        }
        m_deps.uiRenderer.clearMachinePanelActivations();
    }

    [[nodiscard]] GameStateKind kind() const override { return GameStateKind::SmeltingContainer; }

private:
    static constexpr int kMachineSlotBase = 30000;

    enum class SlotSpace {
        None,
        Machine,
        Player,
    };

    struct SlotRef {
        SlotSpace space = SlotSpace::None;
        int index = -1;

        [[nodiscard]] bool valid() const { return space != SlotSpace::None && index >= 0; }
    };

    MachineInventoryStore& ensureStore() {
        if (!m_deps.ecsRegistry.ctxHas<MachineInventoryStore>()) {
            m_deps.ecsRegistry.ctxSet<MachineInventoryStore>();
        }
        return m_deps.ecsRegistry.ctxGet<MachineInventoryStore>();
    }

    [[nodiscard]] SlotRef activatedSlot() const {
        const int machineSlot = m_deps.uiRenderer.getMachinePanelLastActivatedSlot();
        if (m_machine != nullptr && m_machine->isValidSlot(machineSlot)) {
            return {SlotSpace::Machine, machineSlot};
        }

        const int inventorySlot = m_deps.uiRenderer.getMachinePanelPlayerLastActivatedSlot();
        if (m_deps.inventory.isValidSlot(inventorySlot)) {
            return {SlotSpace::Player, inventorySlot};
        }

        return {};
    }

    [[nodiscard]] SlotRef hoveredSlot() const {
        const int machineSlot = m_deps.uiRenderer.getMachinePanelHoveredSlot();
        if (m_machine != nullptr && m_machine->isValidSlot(machineSlot)) {
            return {SlotSpace::Machine, machineSlot};
        }

        const int inventorySlot = m_deps.uiRenderer.getMachinePanelPlayerHoveredSlot();
        if (m_deps.inventory.isValidSlot(inventorySlot)) {
            return {SlotSpace::Player, inventorySlot};
        }

        return {};
    }

    [[nodiscard]] static int encodeSlot(const SlotRef slot) {
        switch (slot.space) {
        case SlotSpace::Machine: return kMachineSlotBase + slot.index;
        case SlotSpace::Player: return slot.index;
        case SlotSpace::None:
        default: return -1;
        }
    }

    [[nodiscard]] SlotRef decodeSlot(const int encodedSlot) const {
        if (m_machine != nullptr && encodedSlot >= kMachineSlotBase &&
            encodedSlot < kMachineSlotBase + m_machine->slotCount()) {
            return {SlotSpace::Machine, encodedSlot - kMachineSlotBase};
        }
        if (m_deps.inventory.isValidSlot(encodedSlot)) {
            return {SlotSpace::Player, encodedSlot};
        }
        return {};
    }

    [[nodiscard]] ItemStack getSlotStack(const SlotRef slot) const {
        if (!slot.valid()) {
            return {};
        }
        if (slot.space == SlotSpace::Machine) {
            return m_machine != nullptr ? m_machine->getSlotStack(slot.index) : ItemStack{};
        }
        return m_deps.inventory.getSlotStack(slot.index);
    }

    void setSlotStack(const SlotRef slot, const ItemStack& stack) {
        if (!slot.valid()) {
            return;
        }
        if (slot.space == SlotSpace::Machine) {
            if (m_machine != nullptr) {
                m_machine->setSlotStack(slot.index, stack);
            }
            return;
        }
        m_deps.inventory.setSlotStack(slot.index, stack);
    }

    [[nodiscard]] bool acceptsItem(const SlotRef slot, const ItemID itemId, const SmeltingSystem& smelting) const {
        if (!slot.valid() || itemId == 0) {
            return false;
        }
        if (slot.space == SlotSpace::Player) {
            return true;
        }
        return m_runtime.acceptsItem(slot.index, itemId, smelting);
    }

    [[nodiscard]] uint32_t addToSlot(const SlotRef slot, const ItemID itemId, const uint32_t count,
                                     const SmeltingSystem& smelting) {
        if (!slot.valid() || itemId == 0 || count == 0 || !acceptsItem(slot, itemId, smelting)) {
            return count;
        }

        const ItemDef& def = ItemRegistry::get(itemId);
        if (def.maxStack == 0) {
            return count;
        }

        ItemStack target = getSlotStack(slot);
        if (target.isEmpty()) {
            const uint16_t toAdd = static_cast<uint16_t>(std::min<uint32_t>(count, def.maxStack));
            ItemStack newStack;
            newStack.itemId = itemId;
            newStack.count = toAdd;
            newStack.durability = def.isTool ? def.maxDurability : 0;
            setSlotStack(slot, newStack);
            return count - toAdd;
        }

        if (target.itemId != itemId || target.count >= def.maxStack) {
            return count;
        }

        const uint16_t freeSpace = static_cast<uint16_t>(def.maxStack - target.count);
        const uint16_t toAdd = static_cast<uint16_t>(std::min<uint32_t>(count, freeSpace));
        target.count = static_cast<uint16_t>(target.count + toAdd);
        setSlotStack(slot, target);
        return count - toAdd;
    }

    void handlePrimaryClick(const SlotRef slot, const SmeltingSystem& smelting) {
        if (!slot.valid()) {
            return;
        }

        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active) {
            const ItemStack picked = getSlotStack(slot);
            if (!picked.isEmpty()) {
                setSlotStack(slot, {});
                m_deps.input.beginUIDragItem(static_cast<int>(picked.itemId), static_cast<int>(picked.count),
                                             encodeSlot(slot));
            }
            return;
        }

        const ItemID draggedItemId = static_cast<ItemID>(dragged.itemId);
        const uint32_t remaining = addToSlot(slot, draggedItemId, static_cast<uint32_t>(dragged.count), smelting);
        if (remaining == 0) {
            m_deps.input.clearUIDragItem();
            return;
        }

        const ItemStack target = getSlotStack(slot);
        if (target.itemId == draggedItemId) {
            m_deps.input.beginUIDragItem(dragged.itemId, static_cast<int>(remaining), dragged.sourceSlot);
            return;
        }
        if (!target.isEmpty() && acceptsItem(slot, draggedItemId, smelting)) {
            ItemStack incoming;
            incoming.itemId = draggedItemId;
            incoming.count = static_cast<uint16_t>(std::min<uint32_t>(dragged.count, 65535u));
            setSlotStack(slot, incoming);
            m_deps.input.beginUIDragItem(static_cast<int>(target.itemId), static_cast<int>(target.count),
                                         encodeSlot(slot));
        }
    }

    void handleSecondarySplit(const SlotRef slot) {
        if (!slot.valid() || m_deps.input.getUIDragItem().active) {
            return;
        }

        const ItemStack stack = getSlotStack(slot);
        if (stack.isEmpty()) {
            return;
        }

        const MachineSmeltingProcessor& processor = m_runtime.processor();
        if (slot.space == SlotSpace::Machine && slot.index == processor.outputSlot) {
            setSlotStack(slot, {});
            m_deps.input.beginUIDragItem(static_cast<int>(stack.itemId), static_cast<int>(stack.count),
                                         encodeSlot(slot));
            return;
        }

        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(stack);
        if (!split.split) {
            return;
        }

        setSlotStack(slot, split.remaining);
        m_deps.input.beginUIDragItem(static_cast<int>(split.picked.itemId), static_cast<int>(split.picked.count),
                                     encodeSlot(slot));
    }

    void handleQuickTransfer(const SlotRef slot, const SmeltingSystem& smelting) {
        if (!slot.valid() || m_deps.input.getUIDragItem().active) {
            return;
        }

        const ItemStack source = getSlotStack(slot);
        if (source.isEmpty()) {
            return;
        }

        const MachineSmeltingProcessor& processor = m_runtime.processor();
        if (slot.space == SlotSpace::Machine) {
            const uint32_t remaining = m_deps.inventory.addItem(source.itemId, source.count);
            if (remaining == source.count) {
                return;
            }
            if (remaining == 0) {
                setSlotStack(slot, {});
            } else {
                ItemStack leftover = source;
                leftover.count = static_cast<uint16_t>(remaining);
                setSlotStack(slot, leftover);
            }
            return;
        }

        const bool fuel = smelting.isFuel(source.itemId);
        const bool smeltable = smelting.findRecipe(source.itemId) != nullptr;
        if (!fuel && !smeltable) {
            (void)inventory_ops::quickTransferInventorySlot(m_deps.inventory, slot.index);
            return;
        }

        uint32_t remaining = source.count;
        if (fuel) {
            remaining = addToSlot({SlotSpace::Machine, processor.fuelSlot}, source.itemId, remaining, smelting);
        }
        if (remaining > 0 && smeltable) {
            remaining = addToSlot({SlotSpace::Machine, processor.inputSlot}, source.itemId, remaining, smelting);
        }
        if (remaining == source.count) {
            return;
        }

        if (remaining == 0) {
            setSlotStack(slot, {});
        } else {
            ItemStack leftover = source;
            leftover.count = static_cast<uint16_t>(remaining);
            setSlotStack(slot, leftover);
        }
    }

    void handleSecondaryPlace(const SlotRef slot, const SmeltingSystem& smelting) {
        const int encoded = encodeSlot(slot);
        if (encoded == m_lastSecondaryPlaceSlot) {
            return;
        }
        m_lastSecondaryPlaceSlot = encoded;

        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0 || dragged.count <= 0) {
            return;
        }

        const ItemID draggedItemId = static_cast<ItemID>(dragged.itemId);
        const uint32_t remaining = addToSlot(slot, draggedItemId, 1, smelting);
        if (remaining != 0) {
            return;
        }

        const int newCount = dragged.count - 1;
        if (newCount <= 0) {
            m_deps.input.clearUIDragItem();
        } else {
            m_deps.input.beginUIDragItem(dragged.itemId, newCount, dragged.sourceSlot);
        }
    }

    void returnDraggedItemToStorage() {
        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0 || dragged.count <= 0) {
            return;
        }

        const ItemID itemId = static_cast<ItemID>(dragged.itemId);
        uint32_t remaining = static_cast<uint32_t>(dragged.count);

        SmeltingSystem& smelting = m_deps.ecsRegistry.ctxGet<SmeltingSystem>();
        remaining = addToSlot(decodeSlot(dragged.sourceSlot), itemId, remaining, smelting);
        if (remaining > 0) {
            remaining = m_deps.inventory.addItem(itemId, remaining);
        }
        if (remaining > 0) {
            spawnItemDropAtPlayer(itemId, remaining);
        }

        m_deps.input.clearUIDragItem();
    }

    void spawnItemDropAtPlayer(const ItemID itemId, const uint32_t count) {
        ecs::PlayerQuery query(m_deps.ecsRegistry);
        const glm::vec3 playerPos = query.getPosition();
        const glm::ivec3 blockPos(static_cast<int>(std::floor(playerPos.x)), static_cast<int>(std::floor(playerPos.y)),
                                  static_cast<int>(std::floor(playerPos.z)));
        m_deps.dropSystem.spawnItemDrop(itemId, blockPos, count);
    }

    InventoryStateContext m_deps;
    std::string m_containerUiId;
    std::string m_behaviorId;
    glm::ivec3 m_machinePosition{};
    SmeltingProcessorRuntime m_runtime;
    MachineInventory* m_machine = nullptr;
    int m_lastSecondaryPlaceSlot = -1;
};
