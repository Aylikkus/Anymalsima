local item = {
    api_version = 1,
    id = "core:campfire_kit",
    name = "item.campfire_kit.name",
    stack_size = 1,
    mass_kg = 12.0,
    carry_mode = "two_handed",
    tags = { "station", "cooking", "fire", "composite" },
    model = { path = "models/items/campfire_kit.glb" },
    placeable = {
        placement = "snapped",
        collision = "model",
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0, 0.15, 0 }, radius = 1.5 }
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
    -- A small two-part assembly: the fire pit plus a separate firewood stack.
    -- Each part is placed, saved and removed on its own. The cooking capability
    -- is active only while the firewood part is present.
    composite = {
        group = "core:campfire_kit_group",
        parts = {
            { id = "fire", item = "core:campfire_kit", anchor = true },
            { id = "fuel", item = "core:firewood_stack",
              offset = { 1, 0, 0 } }
        },
        capabilities = {
            {
                kind = "station",
                action = "core:cook",
                recipes = { "core:campfire.cooked_berries" },
                requires = { "fuel" },
                use_point = "use"
            }
        }
    }
}

return item
