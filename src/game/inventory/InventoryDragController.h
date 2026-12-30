#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>
#include <cmath>
#include <glm/vec3.hpp>

#include "InventorySlotTypes.h"
#include "InventoryStateContext.h"
#include "../../player/Inventory.h"
#include "../../item/Item.h"
#include "../../ui/core/UIRenderer.h"
#include "../../ecs/util/PlayerQuery.h"
#include "../../world/DropSystem.h"

class CraftingGridControl;

// Pure slot helpers shared by drag controllers and unit tests.
namespace inventory_ops {

struct SplitResult {
    ItemStack picked;
    ItemStack remaining;
    bool split = false;
};

// Split a non-empty stack in half, assigning the ceiling count to the picked portion.
[[nodiscard]] inline SplitResult splitSlotStack(const ItemStack& stack) {
    SplitResult result;
    if (stack.isEmpty() || stack.itemId == 0 || stack.count == 0) {
        return result;
    }

    const uint16_t takeCount = static_cast<uint16_t>((static_cast<uint32_t>(stack.count) + 1u) / 2u);
    const uint16_t remainingCount = static_cast<uint16_t>(stack.count - takeCount);

    result.picked.itemId = stack.itemId;
    result.picked.count = takeCount;
    result.picked.durability = stack.durability;
    if (remainingCount > 0) {
        result.remaining.itemId = stack.itemId;
        result.remaining.count = remainingCount;
        result.remaining.durability = stack.durability;
    }
    result.split = true;
    return result;
}

// Insert items into the inventory slot range [rangeBegin, rangeEnd).
// Matching partial stacks are merged first, then empty slots are filled.
// Returns the count that could not be inserted.
[[nodiscard]] inline uint32_t transferIntoInventoryRange(Inventory& inventory, const int rangeBegin,
                                                         const int rangeEnd, const ItemID itemId, uint32_t count) {
    if (itemId == 0 || count == 0 || rangeBegin < 0 || rangeEnd > Inventory::INVENTORY_SIZE ||
        rangeBegin >= rangeEnd) {
        return count;
    }

    const ItemDef& def = ItemRegistry::get(itemId);
    if (def.maxStack == 0) {
        return count;
    }

    for (int slot = rangeBegin; slot < rangeEnd && count > 0; ++slot) {
        const ItemStack stack = inventory.getSlotStack(slot);
        if (stack.isEmpty() || stack.itemId != itemId || stack.count >= def.maxStack) {
            continue;
        }

        const uint16_t freeSpace = static_cast<uint16_t>(def.maxStack - stack.count);
        const uint16_t toAdd = static_cast<uint16_t>(std::min<uint32_t>(count, freeSpace));
        ItemStack updated = stack;
        updated.count = static_cast<uint16_t>(stack.count + toAdd);
        inventory.setSlotStack(slot, updated);
        count -= toAdd;
    }

    for (int slot = rangeBegin; slot < rangeEnd && count > 0; ++slot) {
        if (!inventory.getSlotStack(slot).isEmpty()) {
            continue;
        }

        const uint16_t toAdd = static_cast<uint16_t>(std::min<uint32_t>(count, def.maxStack));
        ItemStack created;
        created.itemId = itemId;
        created.count = toAdd;
        created.durability = def.isTool ? def.maxDurability : 0;
        inventory.setSlotStack(slot, created);
        count -= toAdd;
    }

    return count;
}

// Quick-transfer a full player inventory slot: hotbar -> main inventory or main inventory -> hotbar.
// Matching partial stacks are merged first, then empty destination slots are filled.
// Returns true when at least one item was moved.
[[nodiscard]] inline bool quickTransferInventorySlot(Inventory& inventory, const int sourceSlot) {
    if (!inventory.isValidSlot(sourceSlot)) {
        return false;
    }

    const ItemStack source = inventory.getSlotStack(sourceSlot);
    if (source.isEmpty()) {
        return false;
    }

    const bool fromHotbar = sourceSlot < Inventory::HOTBAR_SIZE;
    const int destinationBegin = fromHotbar ? Inventory::HOTBAR_SIZE : 0;
    const int destinationEnd = fromHotbar ? Inventory::INVENTORY_SIZE : Inventory::HOTBAR_SIZE;

    const uint32_t remaining =
        transferIntoInventoryRange(inventory, destinationBegin, destinationEnd, source.itemId, source.count);
    if (remaining == source.count) {
        return false;
    }

    if (remaining == 0) {
        inventory.setSlotStack(sourceSlot, {});
    } else {
        ItemStack leftover = source;
        leftover.count = static_cast<uint16_t>(remaining);
        inventory.setSlotStack(sourceSlot, leftover);
    }
    return true;
}

} // namespace inventory_ops

class InventoryDragController {
public:
    explicit InventoryDragController(InventoryStateContext& deps) : m_deps(deps) {}

    void setCraftingGrid(CraftingGridControl* grid) { m_craftGrid = grid; }

    void reset() {
        m_lastSecondaryPlaceSlot = -1;
        m_primaryDragEmptySlots.clear();
        m_primaryDragging = false;
    }

    // Handle left-click on a regular inventory slot (slotIndex in inventory space).
    void handleSlotClick(int inventorySlot) {
        Inventory& inventory = m_deps.inventory;
        if (!inventory.isValidSlot(inventorySlot))
            return;

        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active) {
            const ItemStack pickedStack = inventory.getSlotStack(inventorySlot);
            if (pickedStack.itemId != 0) {
                inventory.setSlotItem(inventorySlot, 0, 0);
                m_deps.input.beginUIDragItem(static_cast<int>(pickedStack.itemId), static_cast<int>(pickedStack.count),
                                             inventorySlot);
            }
            return;
        }

        // Dragged item active — place or swap
        if (inventory.getSlotItem(inventorySlot) == 0) {
            beginPrimaryDragToSlot(inventorySlot);
            return;
        }

        const ItemStack targetStack = inventory.getSlotStack(inventorySlot);
        if (targetStack.itemId == static_cast<ItemID>(dragged.itemId)) {
            const ItemDef& def = ItemRegistry::get(targetStack.itemId);
            const uint16_t freeSpace =
                (def.maxStack > targetStack.count) ? static_cast<uint16_t>(def.maxStack - targetStack.count) : 0;
            const int toAdd = (dragged.count < freeSpace) ? dragged.count : static_cast<int>(freeSpace);
            if (toAdd > 0) {
                inventory.setSlotItem(inventorySlot, targetStack.itemId,
                                      static_cast<uint16_t>(targetStack.count + toAdd));
                const int remaining = dragged.count - toAdd;
                if (remaining <= 0) {
                    m_deps.input.clearUIDragItem();
                } else {
                    m_deps.input.beginUIDragItem(dragged.itemId, remaining, dragged.sourceSlot);
                }
            }
            return;
        }

        // Swap items
        inventory.setSlotItem(inventorySlot, static_cast<ItemID>(dragged.itemId), static_cast<uint16_t>(dragged.count));
        m_deps.input.beginUIDragItem(static_cast<int>(targetStack.itemId), static_cast<int>(targetStack.count),
                                     inventorySlot);
    }

    // Right-click split on an inventory slot: move the upper half into the UI drag payload.
    bool handleSecondarySplit(int inventorySlot) {
        Inventory& inventory = m_deps.inventory;
        if (!inventory.isValidSlot(inventorySlot) || m_deps.input.getUIDragItem().active) {
            return false;
        }

        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(inventory.getSlotStack(inventorySlot));
        if (!split.split) {
            return false;
        }

        inventory.setSlotStack(inventorySlot, split.remaining);
        m_deps.input.beginUIDragItem(static_cast<int>(split.picked.itemId), static_cast<int>(split.picked.count),
                                     inventorySlot);
        return true;
    }

    // Right-click split on a crafting grid input cell: move the upper half into the UI drag payload.
    bool handleSecondarySplitCrafting(int craftingCellIndex) {
        if (m_craftGrid == nullptr || m_deps.input.getUIDragItem().active) {
            return false;
        }
        if (craftingCellIndex < 0 || craftingCellIndex >= m_craftGrid->getCraftingCellCount()) {
            return false;
        }

        ItemStack stack;
        stack.itemId = m_craftGrid->getCraftingSlot(craftingCellIndex);
        stack.count = m_craftGrid->getCraftingSlotCount(craftingCellIndex);
        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(stack);
        if (!split.split) {
            return false;
        }

        if (split.remaining.isEmpty()) {
            m_craftGrid->setCraftingSlot(craftingCellIndex, RUNTIME_ID_NULL, 0);
        } else {
            m_craftGrid->setCraftingSlot(craftingCellIndex, split.remaining.itemId, split.remaining.count);
        }
        m_deps.input.beginUIDragItem(static_cast<int>(split.picked.itemId), static_cast<int>(split.picked.count),
                                     kCraftingSlotBase + craftingCellIndex);
        return true;
    }

    // Shift-click quick transfer for a player inventory slot (hotbar <-> main inventory).
    bool handleQuickTransfer(int inventorySlot) {
        if (m_deps.input.getUIDragItem().active) {
            return false;
        }
        return inventory_ops::quickTransferInventorySlot(m_deps.inventory, inventorySlot);
    }

    // Swap hovered inventory slot with hotbar slot.
    void handleHotbarSwap(int hotbarIndex) {
        const int hoveredGridIndex = m_deps.uiRenderer.getInventoryPanelHoveredSlot();
        if (hoveredGridIndex < 0)
            return;

        const int hoveredSlot = Inventory::toInventoryIndexFromGridSlot(hoveredGridIndex);
        Inventory& inventory = m_deps.inventory;
        if (!inventory.isValidSlot(hoveredSlot))
            return;

        cancelDraggedItemToSource();
        inventory.swapSlots(hoveredSlot, hotbarIndex);
    }

    // Place one item from drag stack into the hovered empty slot (right-click).
    void handleSecondaryPlace() {
        int unifiedSlot = findUnifiedHoveredEmptySlot();
        if (unifiedSlot < 0)
            return;

        if (unifiedSlot == m_lastSecondaryPlaceSlot)
            return;
        m_lastSecondaryPlaceSlot = unifiedSlot;

        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0 || dragged.count <= 0)
            return;

        const ItemID itemId = static_cast<ItemID>(dragged.itemId);
        if (unifiedSlot >= kCraftingSlotBase) {
            m_craftGrid->setCraftingSlot(unifiedSlot - kCraftingSlotBase, itemId, 1);
        } else {
            m_deps.inventory.setSlotItem(unifiedSlot, itemId, 1);
        }

        const int remaining = dragged.count - 1;
        if (remaining <= 0) {
            m_deps.input.clearUIDragItem();
        } else {
            m_deps.input.beginUIDragItem(dragged.itemId, remaining, dragged.sourceSlot);
        }
    }

    // Return dragged item to its source slot (right-click with no target).
    void cancelDraggedItemToSource() {
        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0)
            return;

        if (dragged.sourceSlot >= kCraftingSlotBase && m_craftGrid != nullptr) {
            const int craftIdx = dragged.sourceSlot - kCraftingSlotBase;
            if (craftIdx < m_craftGrid->getCraftingCellCount()) {
                m_craftGrid->setCraftingSlot(craftIdx, static_cast<ItemID>(dragged.itemId),
                                             static_cast<uint16_t>(dragged.count));
            } else if (craftIdx == m_craftGrid->getResultSlotIndex()) {
                m_craftGrid->setResultSlot(static_cast<ItemID>(dragged.itemId), static_cast<uint16_t>(dragged.count));
            }
        } else {
            Inventory& inventory = m_deps.inventory;
            if (inventory.isValidSlot(dragged.sourceSlot)) {
                inventory.setSlotItem(dragged.sourceSlot, static_cast<ItemID>(dragged.itemId),
                                      static_cast<uint16_t>(dragged.count));
            }
        }
        m_deps.input.clearUIDragItem();
    }

    // Return dragged item to inventory or drop at player's feet.
    void returnDraggedItemToInventory() {
        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0)
            return;

        Inventory& inventory = m_deps.inventory;
        const ItemID itemId = static_cast<ItemID>(dragged.itemId);
        const uint16_t count = static_cast<uint16_t>(dragged.count);

        if (dragged.sourceSlot >= 0 && dragged.sourceSlot < kCraftingSlotBase) {
            if (inventory.isValidSlot(dragged.sourceSlot) && inventory.getSlotItem(dragged.sourceSlot) == 0) {
                inventory.setSlotItem(dragged.sourceSlot, itemId, count);
                m_deps.input.clearUIDragItem();
                return;
            }
        }

        for (int slot = 0; slot < Inventory::INVENTORY_SIZE; ++slot) {
            if (inventory.getSlotItem(slot) == 0) {
                inventory.setSlotItem(slot, itemId, count);
                m_deps.input.clearUIDragItem();
                return;
            }
        }

        spawnItemDropAtPlayer(itemId, count);
        m_deps.input.clearUIDragItem();
    }

    // Collect all same-type items into target slot (double-click).
    void handleDoubleClickStack(int targetSlot) {
        Inventory& inventory = m_deps.inventory;
        const ItemID targetItemId = inventory.getSlotItem(targetSlot);
        if (targetItemId == 0)
            return;

        const ItemDef& def = ItemRegistry::get(targetItemId);
        if (def.maxStack == 0)
            return;

        uint16_t totalCount = inventory.getSlotStack(targetSlot).count;

        for (int i = 0; i < Inventory::INVENTORY_SIZE; ++i) {
            if (i == targetSlot)
                continue;
            if (inventory.getSlotItem(i) != targetItemId)
                continue;
            if (totalCount >= def.maxStack)
                break;

            const uint16_t sourceCount = inventory.getSlotStack(i).count;
            const uint16_t freeSpace = def.maxStack - totalCount;
            const uint16_t toMove = (sourceCount <= freeSpace) ? sourceCount : freeSpace;

            totalCount = static_cast<uint16_t>(totalCount + toMove);
            inventory.setSlotItem(targetSlot, targetItemId, totalCount);

            const uint16_t sourceRemaining = static_cast<uint16_t>(sourceCount - toMove);
            if (sourceRemaining == 0) {
                inventory.setSlotItem(i, 0, 0);
            } else {
                inventory.setSlotItem(i, targetItemId, sourceRemaining);
            }
        }
    }

    // Track which empty slots the primary drag has visited.
    void trackPrimaryDragSlot() {
        int unifiedSlot = findUnifiedHoveredEmptySlot();
        if (unifiedSlot < 0)
            return;

        for (int slot : m_primaryDragEmptySlots) {
            if (slot == unifiedSlot)
                return;
        }
        m_primaryDragEmptySlots.push_back(unifiedSlot);
        redistributePrimaryDrag();
    }

    // Finalize primary drag on mouse release.
    void handlePrimaryDragRelease() {
        m_primaryDragging = false;
        if (!m_primaryDragEmptySlots.empty()) {
            m_deps.input.clearUIDragItem();
        }
        m_primaryDragEmptySlots.clear();
    }

    [[nodiscard]] bool isPrimaryDragging() const { return m_primaryDragging; }

    // Start primary drag redistribution into a single slot (used by CraftingGridController).
    void beginPrimaryDragToSlot(int unifiedSlot) {
        m_primaryDragging = true;
        m_primaryDragEmptySlots.clear();
        m_primaryDragEmptySlots.push_back(unifiedSlot);
        redistributePrimaryDrag();
    }

private:
    // Find hovered empty slot in unified space (inventory or crafting grid).
    int findUnifiedHoveredEmptySlot() {
        const int hoveredCraftingSlot = m_deps.uiRenderer.getCraftingGridHoveredSlot();
        if (m_craftGrid != nullptr && hoveredCraftingSlot >= 0 &&
            hoveredCraftingSlot < m_craftGrid->getCraftingCellCount()) {
            if (m_craftGrid->getCraftingSlot(hoveredCraftingSlot) == 0) {
                return kCraftingSlotBase + hoveredCraftingSlot;
            }
        }

        const int hoveredGridIndex = m_deps.uiRenderer.getInventoryPanelHoveredSlot();
        if (hoveredGridIndex < 0)
            return -1;

        const int inventorySlot = Inventory::toInventoryIndexFromGridSlot(hoveredGridIndex);
        Inventory& inventory = m_deps.inventory;
        if (!inventory.isValidSlot(inventorySlot))
            return -1;
        if (inventory.getSlotItem(inventorySlot) != 0)
            return -1;

        return inventorySlot;
    }

    // Redistribute dragged items evenly across tracked empty slots.
    void redistributePrimaryDrag() {
        const auto& dragged = m_deps.input.getUIDragItem();
        if (!dragged.active || dragged.itemId <= 0 || dragged.count <= 0 || m_primaryDragEmptySlots.empty())
            return;

        const ItemID itemId = static_cast<ItemID>(dragged.itemId);
        const int total = dragged.count;
        const int n = static_cast<int>(m_primaryDragEmptySlots.size());
        const int base = total / n;
        const int remainder = total % n;

        for (int i = 0; i < n; ++i) {
            const int count = base + (i >= n - remainder ? 1 : 0);
            const int slot = m_primaryDragEmptySlots[i];
            if (slot >= kCraftingSlotBase && m_craftGrid != nullptr) {
                m_craftGrid->setCraftingSlot(slot - kCraftingSlotBase, itemId, static_cast<uint16_t>(count));
            } else {
                m_deps.inventory.setSlotItem(slot, itemId, static_cast<uint16_t>(count));
            }
        }
    }

    void spawnItemDropAtPlayer(ItemID itemId, uint32_t count) {
        ecs::PlayerQuery query(m_deps.ecsRegistry);
        const glm::vec3 playerPos = query.getPosition();
        const glm::ivec3 blockPos(static_cast<int>(std::floor(playerPos.x)), static_cast<int>(std::floor(playerPos.y)),
                                  static_cast<int>(std::floor(playerPos.z)));
        m_deps.dropSystem.spawnItemDrop(itemId, blockPos, count);
    }

    InventoryStateContext& m_deps;
    CraftingGridControl* m_craftGrid = nullptr;
    int m_lastSecondaryPlaceSlot = -1;
    bool m_primaryDragging = false;
    std::vector<int> m_primaryDragEmptySlots;
};
