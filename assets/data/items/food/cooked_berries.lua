local item = {
    api_version = 1,
    id = "core:cooked_berries",
    name = "item.cooked_berries.name",
    icon = "items.cooked_berries",
    stack_size = 64,
    tags = { "food", "cooked" },
    food = {
        tags = { "food", "cooked", "fruit" },
        nutrition = 6,
        hydration = 0.05
    }
}

return item
