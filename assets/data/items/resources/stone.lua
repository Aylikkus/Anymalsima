local item = {
    api_version = 1,
    id = "core:stone",
    name = "item.stone.name",
    stack_size = 20,
    mass_kg = 10.0,
    carry_mode = "inventory",
    tags = { "stone", "material" },
    model = { path = "models/items/stone.glb" },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "floor" },
        unsupported = "drop"
    }
}

return item
