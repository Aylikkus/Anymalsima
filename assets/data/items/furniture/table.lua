local item = {
    api_version = 1,
    id = "core:table",
    name = "item.table.name",
    icon = "items.table",
    stack_size = 1,
    tags = { "furniture", "support" },
    model = { path = "models/items/table.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { -0.75, 0, -0.75 }, max = { 0.75, 0.9, 0.75 } },
        collision = {
            { name = "top", min = { -0.75, 0.7, -0.75 },
              max = { 0.75, 0.85, 0.75 } },
            { name = "leg", min = { -0.12, 0, -0.12 },
              max = { 0.12, 0.7, 0.12 } }
        },
        support = { "floor" },
        providers = {
            {
                kind = "table_top",
                surface = "table_top",
                area = { min = { -0.75, 0.85, -0.75 },
                         max = { 0.75, 0.9, 0.75 } }
            }
        },
        interaction_points = {
            { id = "use", position = { 0, 0.9, 0 }, radius = 1.2 }
        },
        unsupported = "break"
    }
}

return item
