local item = {
    api_version = 1,
    id = "core:cooked_berries",
    name = "item.cooked_berries.name",
    icon = "textures/items/cooked_berries.png",
    stack_size = 64,
    mass_kg = 0.01,
    carry_mode = "inventory",
    tags = { "food", "cooked" },
    model = { path = "models/items/cooked_berries.glb" },
    placeable = {
        placement = "free",
        collision = {
            { name = "berries", min = { -0.08, 0, -0.08 },
              max = { 0.08, 0.1, 0.08 } }
        },
        support = { "floor" },
        unsupported = "drop"
    },
    food = {
        tags = { "food", "cooked", "fruit" },
        nutrition = 6,
        hydration = 0.05
    }
}

return item
