local item = {
    api_version = 1,
    id = "core:workbench",
    name = "item.workbench.name",
    stack_size = 1,
    mass_kg = 150.0,
    carry_mode = "two_handed",
    tags = { "furniture", "workstation", "heavy" },
    model = { path = "models/items/workbench.glb" },
    placeable = {
        placement = "snapped",
        collision = "model",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.95, 0 }, radius = 1.8 }
        },
        unsupported = "break"
    },
    -- Local bounds are 2.0 x 0.95 x 0.85 tiles, so the first instance must be
    -- built from a blueprint. Once complete it is ordinary two-handed cargo:
    -- a normal human cannot lift 150 kg, but a strength fixture can.
    construction = {
        footprint = { x = 2.0, z = 0.9 },
        materials = {
            { tags = { "wood" }, count = 10, role = "frame" },
            { tags = { "stone" }, count = 4, role = "ballast" },
            { tags = { "metal" }, count = 2, role = "fittings" }
        },
        stages = {
            { id = "frame", work = 12.0, skill = "carpentry",
              tools = { "hammer" } },
            { id = "fittings", work = 6.0, skill = "carpentry",
              tools = { "hammer" } }
        },
        salvage = {
            { tags = { "wood" }, count = 5, role = "salvage" },
            { tags = { "metal" }, count = 1, role = "salvage" }
        }
    }
}

return item
