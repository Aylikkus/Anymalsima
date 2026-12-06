local item = {
    api_version = 1,
    id = "core:table",
    name = "item.table.name",
    stack_size = 1,
    mass_kg = 18.0,
    carry_mode = "two_handed",
    tags = { "furniture", "support" },
    model = { path = "models/items/table.glb" },
    placeable = {
        placement = "snapped",
        collision = "model",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.6407, 0 }, radius = 1.2 }
        },
        unsupported = "break"
    },
    construction = {
        footprint = { x = 1.6, z = 1.6 },
        materials = {
            { tags = { "wood" }, count = 6, role = "material" }
        },
        stages = {
            { id = "frame", work = 6.0, skill = "carpentry",
              tools = { "hammer" } },
            { id = "finish", work = 2.0, skill = "carpentry",
              tools = { "hammer" } }
        },
        salvage = {
            { tags = { "wood" }, count = 3, role = "salvage" }
        }
    }
}

return item
