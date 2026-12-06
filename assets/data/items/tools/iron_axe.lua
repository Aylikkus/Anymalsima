local item = {
    api_version = 1,
    id = "core:iron_axe",
    name = "item.iron_axe.name",
    stack_size = 1,
    mass_kg = 1.4,
    carry_mode = "inventory",
    tags = { "tool", "metal", "axe" },
    model = { path = "models/items/iron_axe.glb" },
    hand_transform = {
        position = { 0, 0, 0 },
        rotation = { 0, 0, 0, 1 },
        scale = { 1, 1, 1 }
    },
    equipment = {
        slots = { "hand_left", "hand_right" },
        body_layouts = { "humanoid" }
    },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "floor" },
        unsupported = "drop"
    },
    -- The imported model is more than one tile long, so the initial instance
    -- must be assembled from a blueprint before it can be carried.
    construction = {
        footprint = { x = 0.25, z = 0.25 },
        materials = {
            { tags = { "metal" }, count = 1, role = "head" },
            { tags = { "wood" }, count = 1, role = "handle" }
        },
        stages = {
            { id = "assemble", work = 2.0, skill = "crafting",
              tools = { "hammer" } }
        },
        salvage = {
            { tags = { "metal" }, count = 1, role = "salvage" }
        }
    },
    capabilities = {
        {
            kind = "tool",
            action = "core:chop",
            target_tags = { "wood", "tree_wood" },
            tier = 2,
            work_rate = 1.0,
            stamina_cost = 0.2,
            skill = "woodcutting"
        }
    }
}

return item
