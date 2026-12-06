#pragma once

#include "items/item_store.hpp"

// Reference from an ECS actor to its durable inventory. The transient EnTT
// entity is never saved; `items.dat` stores the InventoryId and its contents.
struct Inventory {
    anym::items::InventoryId id = 0;
};
