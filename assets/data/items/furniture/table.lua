local item = {
    api_version = 1,
    id = "core:table",
    name = "item.table.name",
    stack_size = 1,
    tags = { "furniture", "support" },
    model = { path = "models/items/table.glb" },
    placeable = {
        placement = "snapped",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.9, 0 }, radius = 1.2 }
        },
        unsupported = "break"
    }
}

return item
