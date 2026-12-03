#include "text_box.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "core/clipboard.hpp"

TextBox::TextBox(const UIContext &context, const std::string &texture) {
    this->texture = texture;
    this->texture_size = context.assets->getTextureSize(texture);
}

void TextBox::setText(const std::string &v) {
    text = v;
    if (text.size() > maxLength) text.resize(maxLength);
    caret = text.size();
    selectionAnchor = caret;
    scrollX = 0.0f;
}

const std::string &TextBox::getText() const { return text; }

void TextBox::setPlaceholder(const std::string &v) { placeholder = v; }

void TextBox::setMaxLength(size_t v) {
    maxLength = std::max<size_t>(1, v);
    if (text.size() > maxLength) {
        text.resize(maxLength);
        caret = std::min(caret, text.size());
        selectionAnchor = std::min(selectionAnchor, text.size());
    }
}

void TextBox::setBackgroundColor(Color c) { normalTint = c; }

void TextBox::setColor(Color c) { textColor = c; }

void TextBox::setPlaceholderColor(Color c) { placeholderColor = c; }

void TextBox::setFontSize(FontSizeRole size) { fontSize = size; }

void TextBox::setFontRole(FontRole role) { fontRole = role; }

void TextBox::setHorizontalAlign(TextAlign value) { alignH = value; }

void TextBox::setVerticalAlign(VerticalAlign value) { alignV = value; }

void TextBox::focus() {
    focused = true;
    caret = text.size();
    selectionAnchor = caret;
    scrollX = 0.0f;
}

void TextBox::blur() {
    focused = false;
    clearSelection();
}

bool TextBox::isFocused() const { return focused; }

Rect TextBox::innerRect(const UIContext &context) const {
    const float s = context.scale();
    return {computedRect.x + paddingLeft * s, computedRect.y + paddingTop * s,
            computedRect.width - (paddingLeft + paddingRight) * s,
            computedRect.height - (paddingTop + paddingBottom) * s};
}

float TextBox::measure(const std::string &value,
                       const UIContext &context) const {
    if (!context.renderer || value.empty()) return 0.0f;
    return context.renderer->measureText(value, fontRole,
                                         context.resolveFontSize(fontSize));
}

float TextBox::textStartX(const UIContext &context) const {
    const Rect inner = innerRect(context);
    const float width = measure(text.empty() ? placeholder : text, context);
    const float box = std::max(inner.width, width + 2.0f);
    if (alignH == TextAlign::Center)
        return inner.x + (inner.width - box) * 0.5f;
    if (alignH == TextAlign::Right) return inner.x + inner.width - box;
    return inner.x;
}

float TextBox::caretX(size_t index, const UIContext &context) const {
    index = std::min(index, text.size());
    return textStartX(context) + measure(text.substr(0, index), context) -
           scrollX;
}

size_t TextBox::caretAtX(float x, const UIContext &context) const {
    const float local = x - textStartX(context) + scrollX;
    size_t best = 0;
    float bestDistance = std::abs(local);
    for (size_t i = 0; i < text.size();) {
        i = nextBoundary(text, i);
        const float distance =
            std::abs(measure(text.substr(0, i), context) - local);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

void TextBox::clampScroll(const UIContext &context) {
    if (alignH != TextAlign::Left) {
        scrollX = 0.0f;
        return;
    }
    const float innerWidth = innerRect(context).width;
    const float maxScroll =
        std::max(0.0f, measure(text, context) - innerWidth + 2.0f);
    scrollX = std::clamp(scrollX, 0.0f, maxScroll);
}

void TextBox::moveScrollToCaret(const UIContext &context) {
    if (alignH != TextAlign::Left) {
        scrollX = 0.0f;
        return;
    }
    const Rect inner = innerRect(context);
    const float caretLocal =
        textStartX(context) + measure(text.substr(0, caret), context) - inner.x;
    if (caretLocal - scrollX < 0.0f)
        scrollX = caretLocal;
    else if (caretLocal - scrollX > inner.width - 1.0f)
        scrollX = caretLocal - inner.width + 1.0f;
    clampScroll(context);
}

void TextBox::notifyChanged() { onTextChanged.emit(text); }

void TextBox::draw(RenderTarget &target, const UIContext &context) {
    if (!enabled || !visible) return;

    const float s = context.scale();
    const Rect &r = computedRect;

    float x = r.x;
    float y = r.y;
    float w = r.width;
    float h = r.height;

    float l = left;
    float rgt = right;
    float t = top;
    float b = bottom;

    float centerW = w - l - rgt;
    float centerH = h - t - b;

    const Vec2u &texSize = texture_size;

    float u0 = 0;
    float u1 = l;
    float u2 = texSize.x - rgt;

    float v0 = 0;
    float v1 = t;
    float v2 = texSize.y - b;

    const Color tint = focused ? Color{255, 255, 255, 255} : normalTint;

    target.drawSprite(Rect::makeRect(x, y, l, t), Rect::makeRect(u0, v0, l, t),
                      &texture, tint);
    target.drawSprite(Rect::makeRect(x + l, y, centerW, t),
                      Rect::makeRect(u1, v0, u2 - u1, t), &texture, tint);
    target.drawSprite(Rect::makeRect(x + l + centerW, y, rgt, t),
                      Rect::makeRect(u2, v0, rgt, t), &texture, tint);

    target.drawSprite(Rect::makeRect(x, y + t, l, centerH),
                      Rect::makeRect(u0, v1, l, v2 - v1), &texture, tint);
    target.drawSprite(Rect::makeRect(x + l, y + t, centerW, centerH),
                      Rect::makeRect(u1, v1, u2 - u1, v2 - v1), &texture, tint);
    target.drawSprite(Rect::makeRect(x + l + centerW, y + t, rgt, centerH),
                      Rect::makeRect(u2, v1, rgt, v2 - v1), &texture, tint);

    target.drawSprite(Rect::makeRect(x, y + t + centerH, l, b),
                      Rect::makeRect(u0, v2, l, b), &texture, tint);
    target.drawSprite(Rect::makeRect(x + l, y + t + centerH, centerW, b),
                      Rect::makeRect(u1, v2, u2 - u1, b), &texture, tint);
    target.drawSprite(Rect::makeRect(x + l + centerW, y + t + centerH, rgt, b),
                      Rect::makeRect(u2, v2, rgt, b), &texture, tint);

    const Rect inner = innerRect(context);
    target.pushClip(inner);

    if (hasSelection()) {
        const size_t a = std::min(caret, selectionAnchor);
        const size_t b = std::max(caret, selectionAnchor);
        const float x0 = caretX(a, context);
        const float x1 = caretX(b, context);
        target.drawRect({x0, inner.y, std::max(1.0f, x1 - x0), inner.height},
                        {173, 216, 230, 96});
    }

    const std::string &shown = text.empty() ? placeholder : text;
    const Color color = text.empty() ? placeholderColor : textColor;
    const float startX = textStartX(context) - scrollX;
    const float textWidth =
        std::max(inner.width, measure(shown, context) + 2.0f);
    target.drawText(shown, {startX, inner.y, textWidth, inner.height}, fontRole,
                    context.resolveFontSize(fontSize), TextAlign::Left, alignV,
                    color);

    if (focused) {
        const float cx = std::clamp(caretX(caret, context), inner.x,
                                    inner.x + inner.width - 1.0f);
        const float caretHeight = std::max(1.0f, inner.height - 4.0f * s);
        target.drawRect({cx, inner.y + (inner.height - caretHeight) * 0.5f,
                         1.0f * s, caretHeight},
                        {255, 255, 255, 255});
    }

    clampScroll(context);
    target.popClip();
}

bool TextBox::handleInput(const InputEvent &e, const UIContext &context) {
    if (!enabled || !visible) return false;

    const float s = context.scale();
    Rect inner = innerRect(context);
    const Vec2 mousePos{static_cast<float>(e.x), static_cast<float>(e.y)};
    const bool inside = inner.contains(mousePos.x, mousePos.y);

    if (e.type == InputEvent::MouseClick && e.pressed) {
        if (inside) {
            focused = true;
            caret = caretAtX(mousePos.x, context);
            selectionAnchor = caret;
            selectingWithMouse = true;
            moveScrollToCaret(context);
            return true;
        }
        if (focused) {
            focused = false;
            clearSelection();
        }
    }

    if (e.type == InputEvent::MouseMove && selectingWithMouse && focused) {
        caret = caretAtX(mousePos.x, context);
        moveScrollToCaret(context);
        return true;
    }

    if (e.type == InputEvent::MouseClick && !e.pressed) {
        selectingWithMouse = false;
        if (inside) focused = true;
        return inside;
    }

    if (e.type == InputEvent::MouseWheel) {
        if (!inside) return false;
        scrollX -= e.delta * 20.0f * s;
        clampScroll(context);
        return true;
    }

    if (!focused) return false;

    if (e.type == InputEvent::TextInput) {
        if (readonly || e.codepoint == 0) return true;
        // The platform currently forwards the first byte of SDL's UTF-8
        // string. Keep the short field to printable ASCII, which covers seeds
        // and labels; full Unicode input depends on the platform fix.
        if (e.codepoint < 32 || e.codepoint > 126) return true;
        if (hasSelection()) deleteSelection();
        if (text.size() >= maxLength) return true;
        text.insert(text.begin() + caret, static_cast<char>(e.codepoint));
        ++caret;
        selectionAnchor = caret;
        moveScrollToCaret(context);
        notifyChanged();
        return true;
    }

    if (e.type == InputEvent::KeyPress && e.pressed) {
        switch (e.key) {
            case Key::SDL_SCANCODE_LEFT:
                caret = e.ctrl ? findWordLeft(text, caret)
                               : previousBoundary(text, caret);
                if (!e.shift) selectionAnchor = caret;
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_RIGHT:
                caret = e.ctrl ? findWordRight(text, caret)
                               : nextBoundary(text, caret);
                if (!e.shift) selectionAnchor = caret;
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_HOME:
                caret = 0;
                if (!e.shift) selectionAnchor = caret;
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_END:
                caret = text.size();
                if (!e.shift) selectionAnchor = caret;
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_BACKSPACE:
                if (!readonly) {
                    if (hasSelection()) {
                        deleteSelection();
                    } else if (caret > 0) {
                        const size_t prev = previousBoundary(text, caret);
                        applyTextErase(prev, caret - prev);
                        caret = prev;
                        selectionAnchor = caret;
                    }
                }
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_DELETE:
                if (!readonly) {
                    if (hasSelection()) {
                        deleteSelection();
                    } else if (caret < text.size()) {
                        applyTextErase(caret,
                                       nextBoundary(text, caret) - caret);
                    }
                }
                moveScrollToCaret(context);
                return true;
            case Key::SDL_SCANCODE_RETURN:
            case Key::SDL_SCANCODE_KP_ENTER:
                blur();
                return true;
            default:
                break;
        }

        if (e.ctrl) {
            if (e.key == Key::SDL_SCANCODE_A) {
                selectionAnchor = 0;
                caret = text.size();
                moveScrollToCaret(context);
                return true;
            }
            if (e.key == Key::SDL_SCANCODE_C) {
                if (hasSelection()) {
                    const size_t a = std::min(caret, selectionAnchor);
                    const size_t b = std::max(caret, selectionAnchor);
                    Clipboard::setString(text.substr(a, b - a));
                }
                return true;
            }
            if (e.key == Key::SDL_SCANCODE_X) {
                if (hasSelection() && !readonly) {
                    const size_t a = std::min(caret, selectionAnchor);
                    const size_t b = std::max(caret, selectionAnchor);
                    Clipboard::setString(text.substr(a, b - a));
                    deleteSelection();
                }
                return true;
            }
            if (e.key == Key::SDL_SCANCODE_V && !readonly) {
                if (hasSelection()) deleteSelection();
                std::string clip = Clipboard::getString();
                const size_t room =
                    maxLength > text.size() ? maxLength - text.size() : 0;
                if (room == 0) return true;
                if (clip.size() > room) clip.resize(room);
                text.insert(caret, clip);
                caret += clip.size();
                selectionAnchor = caret;
                moveScrollToCaret(context);
                notifyChanged();
                return true;
            }
        }
    }

    return false;
}

bool TextBox::hasSelection() const { return selectionAnchor != caret; }

void TextBox::clearSelection() { selectionAnchor = caret; }

void TextBox::setSelection(size_t a, size_t b) {
    selectionAnchor = std::min(a, text.size());
    caret = std::min(b, text.size());
}

void TextBox::deleteSelection() {
    if (!hasSelection()) return;
    const size_t a = std::min(caret, selectionAnchor);
    const size_t b = std::max(caret, selectionAnchor);
    text.erase(a, b - a);
    caret = a;
    selectionAnchor = a;
    notifyChanged();
}

void TextBox::updateLayout(const Rect &r, const UIContext &c) {
    BaseWidget::updateLayout(r, c);
    if (c.scale() != prevScale) {
        scrollX = 0.0f;
        prevScale = c.scale();
    }
    clampScroll(c);
}

void TextBox::applyTextErase(size_t pos, size_t len) {
    if (pos > text.size()) return;
    len = std::min(len, text.size() - pos);
    text.erase(pos, len);
    caret = std::min(caret, text.size());
    selectionAnchor = caret;
    notifyChanged();
}

size_t TextBox::previousBoundary(const std::string &value, size_t index) {
    if (index == 0) return 0;
    --index;
    while (index > 0 &&
           (static_cast<unsigned char>(value[index]) & 0xC0) == 0x80)
        --index;
    return index;
}

size_t TextBox::nextBoundary(const std::string &value, size_t index) {
    if (index >= value.size()) return value.size();
    ++index;
    while (index < value.size() &&
           (static_cast<unsigned char>(value[index]) & 0xC0) == 0x80)
        ++index;
    return index;
}

size_t TextBox::findWordLeft(const std::string &value, size_t pos) {
    pos = std::min(pos, value.size());
    while (pos > 0 && std::isspace(static_cast<unsigned char>(value[pos - 1])))
        --pos;
    while (pos > 0 && !std::isspace(static_cast<unsigned char>(value[pos - 1])))
        --pos;
    return pos;
}

size_t TextBox::findWordRight(const std::string &value, size_t pos) {
    pos = std::min(pos, value.size());
    while (pos < value.size() &&
           !std::isspace(static_cast<unsigned char>(value[pos])))
        ++pos;
    while (pos < value.size() &&
           std::isspace(static_cast<unsigned char>(value[pos])))
        ++pos;
    return pos;
}
