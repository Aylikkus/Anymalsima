local item = {
    api_version = 1,
    id = "core:raw_berries",
    name = "item.raw_berries.name",
    icon = "items.raw_berries",
    stack_size = 64,
    mass_kg = 0.01,
    carry_mode = "inventory",
    tags = { "food", "ingredient" },
    model = { path = "models/items/raw_berries.glb" },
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
        tags = { "food", "raw", "fruit" },
        nutrition = 2,
        hydration = 0.1
    }
}

return item
