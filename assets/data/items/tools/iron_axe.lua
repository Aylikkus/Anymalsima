local item = {
    api_version = 1,
    id = "core:iron_axe",
    name = "item.iron_axe.name",
    icon = "items.iron_axe",
    stack_size = 1,
    tags = { "tool", "metal", "axe" },
    model = { path = "models/items/iron_axe.glb" },
    hand_transform = {
        position = { 0, 0, 0 },
        rotation = { 0, 0, 0, 1 },
        scale = { 1, 1, 1 }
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
