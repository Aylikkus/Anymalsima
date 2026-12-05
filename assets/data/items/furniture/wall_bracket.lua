local item = {
    api_version = 1,
    id = "core:wall_bracket",
    name = "item.wall_bracket.name",
    icon = "items.wall_bracket",
    stack_size = 4,
    tags = { "furniture", "mount" },
    model = { path = "models/items/wall_bracket.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { -0.12, 0, -0.2 }, max = { 0.12, 0.35, 0.2 } },
        collision = {
            { name = "arm", min = { -0.08, 0, -0.08 }, max = { 0.08, 0.35, 0.08 } }
        },
        support = { "wall_mount" },
        providers = {
            {
                kind = "bracket",
                surface = "wall_mount",
                area = { min = { -0.08, 0.1, 0.05 },
                         max = { 0.08, 0.3, 0.18 } }
            }
        },
        unsupported = "break"
    }
}

return item
