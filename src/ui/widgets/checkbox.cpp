#include "checkbox.hpp"

#include <algorithm>

namespace {
Color dim(Color c) { return {c.r * 2 / 5, c.g * 2 / 5, c.b * 2 / 5, c.a / 2}; }
}  // namespace

Checkbox::Checkbox(const UIContext&, const std::string& clickSound)
    : clickSound(clickSound) {
    std::random_device rd;
    gen = std::mt19937(rd());
    pitchDis = std::uniform_real_distribution<float>(0.8f, 1.2f);
}

void Checkbox::setChecked(bool v) { checked = v; }

bool Checkbox::getChecked() const { return checked; }

void Checkbox::setText(const std::string& value) {
    if (label != value) label = value;
}

const std::string& Checkbox::getText() const { return label; }

void Checkbox::setFontSizeRole(FontSizeRole role) {
    if (sizeRole != role) sizeRole = role;
}

void Checkbox::setFontRole(FontRole role) {
    if (fontRole != role) fontRole = role;
}

void Checkbox::setTextColor(Color c) {
    if (textColor != c) textColor = c;
}

void Checkbox::setBoxColor(Color c) {
    if (boxColor != c) boxColor = c;
}

void Checkbox::setBorderColor(Color c) {
    if (borderColor != c) borderColor = c;
}

void Checkbox::setCheckColor(Color c) {
    if (checkColor != c) checkColor = c;
}

bool Checkbox::handleInput(const InputEvent& e, const UIContext& context) {
    if (!enabled || !visible) return false;

    if (e.type == InputEvent::MouseMove) {
        bool newHover = contains(e.x, e.y);
        if (newHover != hover) hover = newHover;
        return hover;
    }

    if (e.type == InputEvent::MouseClick && e.pressed) {
        if (contains(e.x, e.y)) {
            pressed = true;
            return true;
        }
    }

    if (e.type == InputEvent::MouseClick && !e.pressed) {
        if (pressed) {
            pressed = false;

            if (contains(e.x, e.y)) {
                if (context.audioSystem)
                    context.audioSystem->playSound(clickSound, pitchDis(gen));
                checked = !checked;
                onChanged.emit(checked);
            }

            return true;
        }
    }

    return false;
}

void Checkbox::draw(RenderTarget& target, const UIContext& context) {
    if (!visible) return;

    const Rect& r = computedRect;
    float scale = context.scale();

    Color text = textColor;
    Color box = boxColor;
    Color border = borderColor;
    Color check = checkColor;

    if (!enabled) {
        text = dim(text);
        box = dim(box);
        border = dim(border);
        check = dim(check);
    } else if (pressed) {
        border = {192, 192, 192, 255};
    } else if (hover) {
        border = {255, 255, 255, 255};
    }

    target.drawRect(r, background);

    float boxSize = std::clamp(r.height * 0.6f, 6.0f * scale, 28.0f * scale);
    float borderWidth = std::max(1.0f, 2.0f * scale);
    float pad = 2.0f * scale;

    Rect boxRect = Rect::makeRect(r.x + pad, r.y + (r.height - boxSize) * 0.5f,
                                  boxSize, boxSize);
    target.drawRect(boxRect, border);

    Rect inner =
        Rect::makeRect(boxRect.x + borderWidth, boxRect.y + borderWidth,
                       std::max(0.0f, boxRect.width - borderWidth * 2.0f),
                       std::max(0.0f, boxRect.height - borderWidth * 2.0f));
    target.drawRect(inner, box);

    if (checked && inner.width > 0.0f && inner.height > 0.0f) {
        float inset = std::min(inner.width, inner.height) * 0.25f;
        Rect mark = Rect::makeRect(inner.x + inset, inner.y + inset,
                                   std::max(0.0f, inner.width - inset * 2.0f),
                                   std::max(0.0f, inner.height - inset * 2.0f));
        target.drawRect(mark, check);
    }

    float labelX = boxRect.x + boxRect.width + pad * 2.0f;
    Rect labelRect = Rect::makeRect(
        labelX, r.y, std::max(0.0f, r.x + r.width - labelX), r.height);
    target.drawText(label, labelRect, fontRole,
                    context.resolveFontSize(sizeRole), TextAlign::Left,
                    VerticalAlign::Middle, text);

    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        (*it)->draw(target, context);
    }
}
