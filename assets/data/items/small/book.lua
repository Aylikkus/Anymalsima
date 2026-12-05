local item = {
    api_version = 1,
    id = "core:book",
    name = "item.book.name",
    icon = "items.book",
    stack_size = 4,
    tags = { "book", "small" },
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { -0.15, 0, -0.1 }, max = { 0.15, 0.04, 0.1 } },
        collision = {
            { name = "cover", min = { -0.15, 0, -0.1 },
              max = { 0.15, 0.04, 0.1 } }
        },
        support = {
            { kind = "item_surface", surface = "table_top" }
        },
        interaction_points = {
            { id = "read", position = { 0, 0.04, 0 }, radius = 0.5 }
        },
        unsupported = "drop"
    }
}

return item
