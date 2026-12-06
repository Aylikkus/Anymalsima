local item = {
    api_version = 1,
    id = "core:wood_log",
    name = "item.wood_log.name",
    stack_size = 20,
    mass_kg = 6.0,
    carry_mode = "inventory",
    tags = { "wood", "material", "fuel" },
    model = { path = "models/items/wood_log.glb" },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "floor" },
        unsupported = "drop"
    }
}

return item
