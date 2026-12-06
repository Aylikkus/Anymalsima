#pragma once

#include "items/item_store.hpp"

// Durable ownership reference. ECS entities may change; an OwnerId remains a
// stable identity in item saves and future colony/settlement records.
struct Ownership {
    anym::items::OwnerId owner = 0;
};
