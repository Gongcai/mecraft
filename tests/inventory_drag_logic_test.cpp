#include <cstdlib>
#include <iostream>

#include "../src/engine/input/InputManager.h"
#include "../src/player/Inventory.h"
#include "../src/game/inventory/InventoryDragController.h"

namespace {
int fail(const char* message) {
    std::cerr << "[inventory_drag_logic_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}
} // namespace

int main() {
    BlockRegistry::init(nullptr);
    ItemRegistry::init();

    Inventory inventory;

    if (Inventory::toInventoryIndexFromGridSlot(0) != 9) {
        return fail("grid slot 0 should map to inventory slot 9");
    }
    if (Inventory::toInventoryIndexFromGridSlot(27) != 0) {
        return fail("grid slot 27 should map to hotbar slot 0");
    }
    if (Inventory::toInventoryIndexFromGridSlot(35) != 8) {
        return fail("grid slot 35 should map to hotbar slot 8");
    }

    const ItemID sourceItem = ItemRegistry::requireIdByName("minecraft:stone");
    inventory.setSlotItem(0, sourceItem, 1);

    const ItemStack pickedStack = inventory.getSlotStack(0);
    const ItemID picked = pickedStack.itemId;
    if (picked != sourceItem) {
        return fail("getSlotStack should return the original item");
    }
    inventory.setSlotItem(0, RUNTIME_ID_NULL, 0);
    if (inventory.getSlotItem(0) != RUNTIME_ID_NULL) {
        return fail("clearing slot should result in AIR");
    }

    inventory.setSlotItem(10, picked, 1);
    if (inventory.getSlotItem(10) != picked) {
        return fail("setSlotItem should put item into destination slot");
    }

    inventory.swapSlots(10, 11);
    if (inventory.getSlotItem(11) != picked) {
        return fail("swapSlots should move placed item to other slot");
    }

    InputManager input;
    input.beginUIDragItem(static_cast<int>(picked), 1, 11);
    const auto& dragged = input.getUIDragItem();
    if (!dragged.active || dragged.itemId != static_cast<int>(picked) || dragged.count != 1 ||
        dragged.sourceSlot != 11) {
        return fail("beginUIDragItem should publish active drag payload");
    }

    input.clearUIDragItem();
    if (input.getUIDragItem().active) {
        return fail("clearUIDragItem should clear drag payload");
    }

    // Right-click split stack: odd count (5 -> 3 picked, 2 remaining).
    {
        ItemStack stack{};
        stack.itemId = picked;
        stack.count = 5;
        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(stack);
        if (!split.split || split.picked.itemId != picked || split.picked.count != 3 ||
            split.remaining.itemId != picked || split.remaining.count != 2) {
            return fail("splitSlotStack should split odd stack 5 into 3 picked and 2 remaining");
        }
    }

    // Right-click split stack: even count (6 -> 3 picked, 3 remaining).
    {
        ItemStack stack{};
        stack.itemId = picked;
        stack.count = 6;
        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(stack);
        if (!split.split || split.picked.itemId != picked || split.picked.count != 3 ||
            split.remaining.itemId != picked || split.remaining.count != 3) {
            return fail("splitSlotStack should split even stack 6 into 3 picked and 3 remaining");
        }
    }

    // Right-click split stack: single item (1 -> 1 picked, slot empty).
    {
        ItemStack stack{};
        stack.itemId = picked;
        stack.count = 1;
        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(stack);
        if (!split.split || split.picked.itemId != picked || split.picked.count != 1 ||
            !split.remaining.isEmpty()) {
            return fail("splitSlotStack should pick up a single item and leave the slot empty");
        }
    }

    // Empty stack cannot be split.
    {
        const inventory_ops::SplitResult split = inventory_ops::splitSlotStack(ItemStack{});
        if (split.split) {
            return fail("splitSlotStack should not split an empty stack");
        }
    }

    const uint16_t maxStack = ItemRegistry::get(picked).maxStack;

    // Quick transfer hotbar -> main inventory: merge partial stack first, then overflow into empty slot.
    {
        Inventory transferInventory;
        transferInventory.setSlotItem(0, picked, 10);
        transferInventory.setSlotItem(Inventory::HOTBAR_SIZE, picked, static_cast<uint16_t>(maxStack - 4));
        if (!inventory_ops::quickTransferInventorySlot(transferInventory, 0)) {
            return fail("hotbar quick transfer should move items into main inventory");
        }
        if (transferInventory.getSlotItem(0) != RUNTIME_ID_NULL) {
            return fail("hotbar quick transfer should clear the source slot");
        }
        if (transferInventory.getSlotStack(Inventory::HOTBAR_SIZE).count != maxStack) {
            return fail("hotbar quick transfer should merge into a matching partial main stack");
        }
        if (transferInventory.getSlotItem(Inventory::HOTBAR_SIZE + 1) != picked ||
            transferInventory.getSlotStack(Inventory::HOTBAR_SIZE + 1).count != 6) {
            return fail("hotbar quick transfer should overflow the remainder into the next empty main slot");
        }
    }

    // Quick transfer main inventory -> hotbar: merge partial stack first, then overflow into empty slot.
    {
        Inventory transferInventory;
        transferInventory.setSlotItem(Inventory::HOTBAR_SIZE, picked, 10);
        transferInventory.setSlotItem(0, picked, static_cast<uint16_t>(maxStack - 4));
        if (!inventory_ops::quickTransferInventorySlot(transferInventory, Inventory::HOTBAR_SIZE)) {
            return fail("main inventory quick transfer should move items into hotbar");
        }
        if (transferInventory.getSlotItem(Inventory::HOTBAR_SIZE) != RUNTIME_ID_NULL) {
            return fail("main inventory quick transfer should clear the source slot");
        }
        if (transferInventory.getSlotStack(0).count != maxStack) {
            return fail("main inventory quick transfer should merge into a matching partial hotbar stack");
        }
        if (transferInventory.getSlotItem(1) != picked || transferInventory.getSlotStack(1).count != 6) {
            return fail("main inventory quick transfer should overflow the remainder into the next empty hotbar slot");
        }
    }

    // Quick transfer hotbar -> main inventory: partial remainder stays when destination is full.
    {
        Inventory transferInventory;
        for (int slot = Inventory::HOTBAR_SIZE; slot < Inventory::INVENTORY_SIZE; ++slot) {
            transferInventory.setSlotItem(slot, picked, maxStack);
        }
        transferInventory.setSlotItem(Inventory::HOTBAR_SIZE, picked, static_cast<uint16_t>(maxStack - 4));
        transferInventory.setSlotItem(0, picked, 10);
        if (!inventory_ops::quickTransferInventorySlot(transferInventory, 0)) {
            return fail("hotbar quick transfer should partially fill the last partial main stack");
        }
        if (transferInventory.getSlotStack(Inventory::HOTBAR_SIZE).count != maxStack) {
            return fail("hotbar quick transfer should top up the partial main stack when the rest is full");
        }
        if (transferInventory.getSlotStack(0).count != 6) {
            return fail("hotbar quick transfer should keep the unmatched remainder in the source slot");
        }
    }

    // Quick transfer when destination is completely full leaves the source untouched.
    {
        Inventory transferInventory;
        for (int slot = 0; slot < Inventory::HOTBAR_SIZE; ++slot) {
            transferInventory.setSlotItem(slot, picked, maxStack);
        }
        transferInventory.setSlotItem(Inventory::HOTBAR_SIZE, picked, 5);
        if (inventory_ops::quickTransferInventorySlot(transferInventory, Inventory::HOTBAR_SIZE)) {
            return fail("main inventory quick transfer should fail when hotbar is full");
        }
        if (transferInventory.getSlotStack(Inventory::HOTBAR_SIZE).count != 5) {
            return fail("main inventory quick transfer should leave the source untouched when destination is full");
        }
    }

    std::cout << "[inventory_drag_logic_test] PASS\n";
    return EXIT_SUCCESS;
}
