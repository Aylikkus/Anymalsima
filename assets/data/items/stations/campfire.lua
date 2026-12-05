local item = {
    api_version = 1,
    id = "core:campfire",
    name = "item.campfire.name",
    icon = "items.campfire",
    stack_size = 1,
    tags = { "station", "cooking", "fire" },
    model = { path = "models/items/campfire.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { -0.5, 0, -0.5 }, max = { 0.5, 0.8, 0.5 } },
        collision = {
            { name = "base", min = { -0.4, 0, -0.4 }, max = { 0.4, 0.4, 0.4 } }
        },
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.4, 0 }, radius = 1.5 }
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
