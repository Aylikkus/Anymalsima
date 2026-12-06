return {
    api_version = 1,
    on_interact = function(context)
        return {
            title = "item.book.name",
            buttons = {
                { id = "read", label = "ui.read" }
            }
        }
    end
}
