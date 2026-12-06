local item = {
    api_version = 1,
    id = "core:firewood_stack",
    name = "item.firewood_stack.name",
    stack_size = 4,
    mass_kg = 6.0,
    carry_mode = "inventory",
    tags = { "fuel", "firewood" },
    model = { path = "models/items/firewood_stack.glb" },
    placeable = {
        placement = "snapped",
        collision = "model",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.26, 0 }, radius = 0.8 }
        },
        unsupported = "drop"
    }
}

return item
