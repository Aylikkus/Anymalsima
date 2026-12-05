local item = {
    api_version = 1,
    id = "core:wall_lamp",
    name = "item.wall_lamp.name",
    icon = "items.wall_lamp",
    stack_size = 1,
    tags = { "furniture", "light" },
    model = { path = "models/items/wall_lamp.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { -0.15, -0.15, -0.15 }, max = { 0.15, 0.2, 0.15 } },
        collision = {
            { name = "shade", min = { -0.15, -0.15, -0.15 },
              max = { 0.15, 0.2, 0.15 } }
        },
        support = {
            { kind = "item_surface", surface = "wall_mount" }
        },
        interaction_points = {
            { id = "use", position = { 0, 0, 0 }, radius = 1.0 }
        },
        unsupported = "break",
        light = {
            radius = 10,
            falloff = 1.0,
            intensity = 0.9,
            color = { 1, 0.82, 0.55 }
        }
    }
}

return item
