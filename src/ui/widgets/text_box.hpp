#pragma once

#include <string>
#include <string_view>

#include "base_widget.hpp"
#include "render/renderer_api.hpp"

// A bounded, single-line UTF-8 field for numbers and short text.
class TextBox : public BaseWidget {
   public:
    bool readonly = false;

    TextBox(const UIContext& context, const std::string& texture);
    ~TextBox() override;

    void setText(const std::string& v);
    const std::string& getText() const;

    void setPlaceholder(const std::string& v);
    void setMaxLength(size_t v);

    void setBackgroundColor(Color c);
    void setColor(Color c);
    void setPlaceholderColor(Color c);
    void setFontSize(FontSizeRole size);
    void setFontRole(FontRole role);

    void setHorizontalAlign(TextAlign value);
    void setVerticalAlign(VerticalAlign value);

    void focus();
    void blur();
    bool isFocused() const;

    bool handleInput(const InputEvent& e, const UIContext& context) override;
    void draw(RenderTarget& target, const UIContext& context) override;

    bool hasSelection() const;
    void clearSelection();
    void setSelection(size_t a, size_t b);
    void deleteSelection();

    virtual void updateLayout(const Rect& r, const UIContext& c) override;

    // Emitted after a user edit.
    Signal<std::string> onTextChanged;

   private:
    std::string text;
    std::string placeholder;

    bool focused = false;
    IPlatform* platform = nullptr;

    // Byte offsets into `text`. They always sit on UTF-8 boundaries.
    size_t caret = 0;
    size_t selectionAnchor = 0;
    bool selectingWithMouse = false;

    float scrollX = 0.0f;
    size_t maxLength = 64;

    float paddingLeft = 16, paddingRight = 16;
    float paddingTop = 16, paddingBottom = 16;

    std::string texture;
    Vec2u texture_size;
    float left = 16, right = 16, top = 16, bottom = 16;

    Color placeholderColor = {152, 152, 152, 255};
    Color textColor = {255, 255, 255, 255};
    Color normalTint = {232, 232, 232, 255};

    FontSizeRole fontSize = FontSizeRole::Medium;
    FontRole fontRole = FontRole::Regular;

    TextAlign alignH = TextAlign::Left;
    VerticalAlign alignV = VerticalAlign::Middle;

    float prevScale = 0.0f;

    Rect innerRect(const UIContext& context) const;
    float measure(const std::string& value, const UIContext& context) const;
    float textStartX(const UIContext& context) const;
    float caretX(size_t index, const UIContext& context) const;
    size_t caretAtX(float x, const UIContext& context) const;
    void clampScroll(const UIContext& context);
    void moveScrollToCaret(const UIContext& context);
    void notifyChanged();
    void setFocused(bool value);
    void insertText(std::string_view value, const UIContext& context);

    static size_t previousBoundary(const std::string& value, size_t index);
    static size_t nextBoundary(const std::string& value, size_t index);
    static size_t findWordLeft(const std::string& value, size_t pos);
    static size_t findWordRight(const std::string& value, size_t pos);
    void applyTextErase(size_t pos, size_t len);
};
