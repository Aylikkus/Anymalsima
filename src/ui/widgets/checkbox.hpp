#pragma once

#include <random>
#include <string>

#include "base_widget.hpp"

// A labeled on/off control drawn from plain rectangles so it needs no extra
// texture assets.
class Checkbox : public BaseWidget {
   public:
    Checkbox(const UIContext& context, const std::string& clickSound);

    Signal<bool> onChanged;

    void setChecked(bool v);
    bool getChecked() const;
    void setText(const std::string& value);
    const std::string& getText() const;
    void setFontSizeRole(FontSizeRole role);
    void setFontRole(FontRole role);
    void setTextColor(Color c);
    void setBoxColor(Color c);
    void setBorderColor(Color c);
    void setCheckColor(Color c);

    virtual void draw(RenderTarget& target, const UIContext& context) override;
    virtual bool handleInput(const InputEvent& e,
                             const UIContext& context) override;

   private:
    std::string label;
    bool checked = false;
    bool pressed = false;

    FontSizeRole sizeRole = FontSizeRole::Title;
    FontRole fontRole = FontRole::Bold;
    Color textColor{255, 255, 255, 255};
    Color boxColor{24, 24, 24, 255};
    Color borderColor{232, 232, 232, 255};
    Color checkColor{255, 255, 255, 255};

    std::string clickSound;
    std::mt19937 gen;
    std::uniform_real_distribution<float> pitchDis;
};
