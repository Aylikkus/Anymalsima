local item = {
    api_version = 1,
    id = "core:iron_ingot",
    name = "item.iron_ingot.name",
    stack_size = 20,
    mass_kg = 4.0,
    carry_mode = "inventory",
    tags = { "metal", "material" },
    model = { path = "models/items/iron_ingot.glb" },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "floor" },
        unsupported = "drop"
    }
}

return item
