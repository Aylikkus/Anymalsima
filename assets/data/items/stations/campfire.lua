local item = {
    api_version = 1,
    id = "core:campfire",
    name = "item.campfire.name",
    stack_size = 1,
    mass_kg = 12.0,
    carry_mode = "two_handed",
    tags = { "station", "cooking", "fire" },
    model = { path = "models/items/campfire.glb" },
    placeable = {
        placement = "snapped",
        collision = "model",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.138, 0 }, radius = 1.5 }
        },
        unsupported = "break",
        light = {
            radius = 8,
            falloff = 1.2,
            intensity = 0.8,
            color = { 1, 0.55, 0.2 }
        },
        thermal = {
            delta_c = 25,
            radius = 4,
            falloff = 1.5
        }
    },
    construction = {
        footprint = { x = 1.2, z = 1.2 },
        materials = {
            { tags = { "stone" }, count = 8, role = "material" },
            { tags = { "wood" }, count = 2, role = "kindling" }
        },
        stages = {
            { id = "ring", work = 3.0, skill = "survival" },
            { id = "light", work = 1.0, skill = "survival" }
        },
        salvage = {
            { tags = { "stone" }, count = 4, role = "salvage" }
        }
    },
    capabilities = {
        {
            kind = "station",
            action = "core:cook",
            recipes = { "core:campfire.cooked_berries" },
            use_point = "use"
        }
    },
    recipes = {
        {
            id = "core:campfire.cooked_berries",
            action = "core:cook",
            inputs = {
                { item = "core:raw_berries", count = 3, role = "input" }
            },
            outputs = {
                {
                    item = "core:cooked_berries",
                    count = 1,
                    tags = { "food", "cooked" }
                }
            },
            work = 4.0,
            skill = "cooking"
        }
    }
}

return item
