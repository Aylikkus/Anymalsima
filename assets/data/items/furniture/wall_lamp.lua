local item = {
    api_version = 1,
    id = "core:wall_lamp",
    name = "item.wall_lamp.name",
    stack_size = 1,
    mass_kg = 1.5,
    carry_mode = "inventory",
    tags = { "furniture", "light" },
    model = { path = "models/items/wall_lamp.glb" },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "wall" },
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
