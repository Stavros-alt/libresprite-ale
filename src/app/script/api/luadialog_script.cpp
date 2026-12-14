// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// modeless declarative dialog for Lua; the object stays anchored while
// visible, and the X button shares one close path with :close.

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "app/script/api/script_api_common.h"

#include "app/script/app_scripting.h"
#include "app/ui/color_button.h"
#include "app/ui/dialog.h"
#include "doc/pixel_format.h"
#include "gfx/rect.h"
#include "ui/button.h"
#include "ui/combobox.h"
#include "ui/int_entry.h"
#include "ui/separator.h"
#include "ui/slider.h"

#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

enum class LuaWidgetKind {
  Radio,
  ComboBox,
  Separator,
  Slider,
  Check,
  Number,
  Color,
  Button,
};

struct LuaWidget {
  LuaWidgetKind kind = LuaWidgetKind::Button;
  ui::Widget* widget = nullptr; // owned by the ui::Dialog grid
  // ComboBox option values aligned with item order (arrays: value == text).
  std::vector<std::string> comboValues;
  JSON::Value callback; // onclick / onchange (empty when none)
};

struct LuaDialog {
  std::shared_ptr<ui::Dialog> dialog;
  JSON::Value onclose; // empty when none
  std::map<std::string, LuaWidget> widgets; // by id
  std::weak_ptr<LuaDialog> self; // for chaining (methods return self)
  bool shown = false;

  explicit LuaDialog(std::shared_ptr<ui::Dialog> dlg) : dialog{std::move(dlg)} {}

  LuaWidget* find(const std::string& id) {
    auto it = widgets.find(id);
    return it != widgets.end() ? &it->second : nullptr;
  }
};

// quiet bounds keep stale pixels on the exposed strip
// moveWindow invalidates the freed region
void resizeDialog(ui::Dialog* dlg, const gfx::Rect& rc) {
  if (dlg->isVisible())
    dlg->moveWindow(rc);
  else
    dlg->setBoundsQuietly(rc);
}

bool optBool(JSON::Object& obj, const char* key, bool def) {
  auto it = obj.find(key);
  if (it != obj.end() && it->second.isBoolean())
    return it->second.boolean();
  return def;
}

double optNumber(JSON::Object& obj, const char* key, double def) {
  auto it = obj.find(key);
  if (it != obj.end() && it->second.isNumber())
    return it->second.number();
  return def;
}

std::string optString(JSON::Object& obj, const char* key, const std::string& def) {
  auto it = obj.find(key);
  if (it != obj.end() && it->second.isString())
    return it->second.string();
  return def;
}

JSON::Value optCallback(JSON::Object& obj, const char* key) {
  auto it = obj.find(key);
  if (it != obj.end() && it->second.isFunction())
    return it->second;
  return JSON::Value{JSON::Special::Undefined};
}

// radio group: selecting one deselects the rest; native and programmatic sets share this path.
void selectRadioOnly(LuaDialog& self, ui::RadioButton* selected) {
  for (auto& [id, w] : self.widgets) {
    if (w.kind == LuaWidgetKind::Radio && w.widget != selected)
      w.widget->setSelected(false);
  }
  if (selected)
    selected->setSelected(true);
}

void fireCallback(JSON::Value cb, const char* what) {
  if (!cb.isFunction())
    return;
  JSON::Array args;
  try {
    JSON::Value ret = cb(args);
    if (ret.isObject()) {
      auto& obj = ret.object();
      if (obj.contains("exception") && obj["exception"].isString())
        app::AppScripting::consolePrint(std::string(what) + ": " + obj["exception"].string());
    }
  } catch (const std::exception& e) {
    app::AppScripting::consolePrint(std::string(what) + ": " + e.what());
  }
}

} // namespace

class LuaDialogExtension : public Extension {
public:
  // dialogs with open (or shown once) windows; keeps the C++ objects
  // alive after Lua drops all references. released on close.
  std::vector<std::shared_ptr<LuaDialog>> openDialogs;

  void anchor(const std::shared_ptr<LuaDialog>& dlg) {
    for (auto& open : openDialogs)
      if (open == dlg)
        return;
    openDialogs.push_back(dlg);
  }

  void release(const std::shared_ptr<LuaDialog>& dlg) {
    openDialogs.erase(std::remove(openDialogs.begin(), openDialogs.end(), dlg),
                      openDialogs.end());
  }

  // shared close path (X button and :close): hide, run onclose, release.
  void closeDialog(const std::shared_ptr<LuaDialog>& dlg) {
    if (!dlg || !dlg->dialog)
      return;
    bool anchored = false;
    for (auto& open : openDialogs)
      if (open == dlg)
        anchored = true;
    if (dlg->shown) {
      dlg->shown = false;
      // (false, true): hide without the legacy script event; onclose
      // fires exactly once below (the X button reaches here via Close).
      if (dlg->dialog->isVisible())
        dlg->dialog->closeWindow(false, true);
    }
    if (anchored) {
      fireCallback(dlg->onclose, "Dialog onclose");
      release(dlg);
    }
  }

  LuaDialogExtension() {
    LuaDialogExtension* ext = this;
    auto& clazz = addClass<void, LuaDialog>("LuaDialog");
    clazz.setConstructor() = [ext](JSON::Value& spec) -> std::shared_ptr<void> {
      auto dlg = std::make_shared<ui::Dialog>();
      dlg->setRaiseScriptEvents(false);
      auto luaDlg = std::make_shared<LuaDialog>(dlg);
      luaDlg->self = luaDlg;
      JSON::Value specCopy = spec; // mutable copy (accessors mutate)
      if (specCopy.isObject()) {
        auto& obj = specCopy.object();
        dlg->setText(optString(obj, "title", {}));
        luaDlg->onclose = optCallback(obj, "onclose");
      }
      // X button (and any manager close): shared close path.
      LuaDialog* raw = luaDlg.get();
      dlg->Close.connect([ext, raw](ui::CloseEvent&) {
        for (auto& open : ext->openDialogs) {
          if (open.get() == raw) {
            ext->closeDialog(open);
            return;
          }
        }
      });
      return luaDlg;
    };

    auto selfValue = [](LuaDialog& self) -> JSON::Value {
      return JSON::makeNative(self.self.lock());
    };

    clazz.addMethod("radio") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* radio = new ui::RadioButton(optString(o, "text", {}), 1);
      radio->setVisible(optBool(o, "visible", true));
      self.dialog->add(radio);
      if (optBool(o, "selected", false))
        selectRadioOnly(self, radio);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Radio;
        w.widget = radio;
        w.callback = optCallback(o, "onclick");
        if (w.callback.isFunction()) {
          JSON::Value cb = w.callback;
          radio->Click.connect([cb](ui::Event&) { fireCallback(cb, "radio onclick"); });
        }
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("combobox") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* combo = new ui::ComboBox();
      combo->setVisible(optBool(o, "visible", true));
      LuaWidget w;
      w.kind = LuaWidgetKind::ComboBox;
      w.widget = combo;
      JSON::Value opts;
      auto optsIt = o.find("options");
      if (optsIt != o.end())
        opts = optsIt->second;
      if (opts.isArray()) {
        for (auto& item : opts.array()) {
          JSON::Value v = item;
          std::string text = v.isString() ? v.string() : v.toString();
          combo->addItem(text);
          w.comboValues.push_back(text);
        }
      } else if (opts.isObject()) {
        for (auto& [k, v] : opts.object()) {
          JSON::Value vv = v;
          std::string value = vv.isString() ? vv.string() : vv.toString();
          combo->addItem(k);
          w.comboValues.push_back(value);
        }
      }
      std::string option = optString(o, "option", {});
      if (!option.empty()) {
        for (size_t i = 0; i < w.comboValues.size(); ++i) {
          if (w.comboValues[i] == option) {
            combo->setSelectedItemIndex((int)i);
            break;
          }
        }
        if (combo->getSelectedItemIndex() < 0) {
          int idx = combo->findItemIndex(option);
          if (idx >= 0)
            combo->setSelectedItemIndex(idx);
        }
      }
      w.callback = optCallback(o, "onchange");
      if (w.callback.isFunction()) {
        JSON::Value cb = w.callback;
        combo->Change.connect([cb]() { fireCallback(cb, "combobox onchange"); });
      }
      self.dialog->add(combo);
      if (!id.empty())
        self.widgets[id] = std::move(w);
      // widgets without ids are still owned and laid out by the dialog.
      return selfValue(self);
    };

    clazz.addMethod("separator") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* sep = new ui::Separator(optString(o, "text", {}), ui::HORIZONTAL);
      sep->setVisible(optBool(o, "visible", true));
      // each separator gets empty rows before and after;
      // otherwise widgets crowd into shared narrow cells.
      self.dialog->addBreak();
      self.dialog->add(sep);
      self.dialog->addBreak();
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Separator;
        w.widget = sep;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("slider") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      int min = (int)optNumber(o, "min", 0);
      int max = (int)optNumber(o, "max", 100);
      int value = (int)optNumber(o, "value", min);
      auto* slider = new ui::Slider(min, max, value);
      slider->setVisible(optBool(o, "visible", true));
      self.dialog->add(slider);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Slider;
        w.widget = slider;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("check") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* check = new ui::CheckBox(optString(o, "text", {}));
      check->setSelected(optBool(o, "selected", false));
      check->setVisible(optBool(o, "visible", true));
      self.dialog->add(check);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Check;
        w.widget = check;
        w.callback = optCallback(o, "onclick");
        if (w.callback.isFunction()) {
          JSON::Value cb = w.callback;
          check->Click.connect([cb](ui::Event&) { fireCallback(cb, "check onclick"); });
        }
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("number") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      // decimals above 0 has no integer entry; only 0 is supported.
      auto* entry = new ui::IntEntry(-999999, 999999);
      try {
        entry->setValue(std::stoi(optString(o, "text", "0")));
      } catch (...) {
        entry->setValue(0);
      }
      entry->setVisible(optBool(o, "visible", true));
      self.dialog->add(entry);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Number;
        w.widget = entry;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("color") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      app::Color color = app::Color::fromMask();
      auto colorIt = o.find("color");
      if (colorIt != o.end()) {
        try {
          color = script_api::colorFromValue(colorIt->second).color;
        } catch (...) {
        }
      }
      auto* button = new app::ColorButton(color, doc::IMAGE_RGB);
      button->setVisible(optBool(o, "visible", true));
      self.dialog->add(button);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Color;
        w.widget = button;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("button") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      auto* button = new ui::Button(optString(o, "text", {}));
      button->setVisible(optBool(o, "visible", true));
      JSON::Value cb = optCallback(o, "onclick");
      if (cb.isFunction())
        button->Click.connect([cb](ui::Event&) { fireCallback(cb, "button onclick"); });
      self.dialog->add(button);
      return selfValue(self);
    };

    clazz.addMethod("newrow") = [selfValue](LuaDialog& self) -> JSON::Value {
      self.dialog->addBreak();
      return selfValue(self);
    };

    clazz.addGetter("data") = [](LuaDialog& self) -> JSON::Value {
      JSON::Value data;
      auto& o = data.object();
      for (auto& [id, w] : self.widgets) {
        if (id.empty())
          continue;
        switch (w.kind) {
        case LuaWidgetKind::Radio:
          o[id] = static_cast<ui::RadioButton*>(w.widget)->isSelected();
          break;
        case LuaWidgetKind::Check:
          o[id] = static_cast<ui::CheckBox*>(w.widget)->isSelected();
          break;
        case LuaWidgetKind::ComboBox: {
          auto* combo = static_cast<ui::ComboBox*>(w.widget);
          int idx = combo->getSelectedItemIndex();
          std::string value = (idx >= 0 && idx < (int)w.comboValues.size())
                                  ? w.comboValues[idx]
                                  : combo->getValue();
          o[id] = value;
          break;
        }
        case LuaWidgetKind::Slider:
          o[id] = (double)static_cast<ui::Slider*>(w.widget)->getValue();
          break;
        case LuaWidgetKind::Number:
          o[id] = (double)static_cast<ui::IntEntry*>(w.widget)->getValue();
          break;
        case LuaWidgetKind::Color:
          o[id] = JSON::makeNative(std::make_shared<script_api::CompatColor>(
              static_cast<app::ColorButton*>(w.widget)->getColor()));
          break;
        default:
          break;
        }
      }
      return data;
    };

    clazz.addGetter("bounds") = [](LuaDialog& self) -> JSON::Value {
      gfx::Rect rc = self.dialog ? self.dialog->bounds() : gfx::Rect();
      return JSON::makeNative(std::make_shared<gfx::Rect>(rc));
    };

    clazz.addMethod("modify") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      LuaWidget* w = self.find(optString(o, "id", {}));
      if (w && w->widget) {
        auto visIt = o.find("visible");
        if (visIt != o.end() && visIt->second.isBoolean()) {
          bool vis = visIt->second.boolean();
          if (w->widget->isVisible() != vis) {
            w->widget->setVisible(vis);
            if (self.dialog) {
              self.dialog->layout();
              // resize to the visible content in both directions:
              // growing alone leaves an empty frame after widgets hide.
              gfx::Size fit = self.dialog->sizeHint();
              gfx::Rect bounds = self.dialog->bounds();
              if (fit.w != bounds.w || fit.h != bounds.h) {
                bounds.w = fit.w;
                bounds.h = fit.h;
                resizeDialog(self.dialog.get(), bounds);
                self.dialog->layout();
              }
            }
          }
        }
        auto enIt = o.find("enabled");
        if (enIt != o.end() && enIt->second.isBoolean())
          w->widget->setEnabled(enIt->second.boolean());
        auto selIt = o.find("selected");
        if (selIt != o.end() && selIt->second.isBoolean() &&
            (w->kind == LuaWidgetKind::Radio || w->kind == LuaWidgetKind::Check)) {
          if (w->kind == LuaWidgetKind::Radio && selIt->second.boolean())
            selectRadioOnly(self, static_cast<ui::RadioButton*>(w->widget));
          else
            w->widget->setSelected(selIt->second.boolean());
        }
        auto textIt = o.find("text");
        if (textIt != o.end() && textIt->second.isString() &&
            (w->kind == LuaWidgetKind::Check || w->kind == LuaWidgetKind::Button))
          w->widget->setText(textIt->second.string());
        auto optIt = o.find("option");
        if (optIt != o.end() && optIt->second.isString() && w->kind == LuaWidgetKind::ComboBox) {
          auto* combo = static_cast<ui::ComboBox*>(w->widget);
          const std::string& option = optIt->second.string();
          for (size_t i = 0; i < w->comboValues.size(); ++i) {
            if (w->comboValues[i] == option) {
              combo->setSelectedItemIndex((int)i);
              break;
            }
          }
          if (combo->getSelectedItemIndex() < 0) {
            int idx = combo->findItemIndex(option);
            if (idx >= 0)
              combo->setSelectedItemIndex(idx);
          }
        }
      }
      return selfValue(self);
    };

    clazz.addMethod("show") = [ext, selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      // wait is accepted for API compatibility but showing is always
      // modeless (a blocking wait cannot yield to the script engine).
      if (self.dialog) {
        self.dialog->build();
        // lay out synchronously: show/close/show runs inside one eval with
        // no paint pass in between, or rows merge mid cycle.
        self.dialog->layout();
        self.shown = true;
        self.dialog->openWindow();
      }
      // apply explicit bounds after build/layout/open; build() centers first.
      JSON::Value c = spec;
      if (c.isObject()) {
        auto& o = c.object();
        auto bIt = o.find("bounds");
        if (bIt != o.end() && bIt->second.isNative()) {
          auto& [ptr, type] = bIt->second.native();
          if (type == typeid(gfx::Rect) && ptr && self.dialog) {
            // width comes from explicit bounds; height fits the visible content.
            // the passed height predates hiding, so fitting avoids an empty frame.
            gfx::Rect asked = *static_cast<gfx::Rect*>(ptr.get());
            resizeDialog(self.dialog.get(), asked);
            self.dialog->layout();
            gfx::Size fit = self.dialog->sizeHint();
            gfx::Rect have = self.dialog->bounds();
            if (fit.h != have.h) {
              have.h = fit.h;
              resizeDialog(self.dialog.get(), have);
              // reflow content into the new frame (children keep rects
              // laid out at the old size otherwise).
              self.dialog->layout();
            }
          }
        }
      }
      if (auto me = self.self.lock())
        ext->anchor(me);
      return selfValue(self);
    };

    clazz.addMethod("close") = [ext](LuaDialog& self) -> JSON::Value {
      if (auto me = self.self.lock())
        ext->closeDialog(me);
      return JSON::Value{JSON::Special::Undefined};
    };
  }

  void shutdown() override {
    // app exit: hide without running Lua (the env is going away).
    for (auto& dlg : openDialogs) {
      if (dlg->dialog && dlg->dialog->isVisible()) {
        try {
          dlg->dialog->closeWindow(false, true);
        } catch (...) {
        }
      }
    }
    openDialogs.clear();
  }
};

static di::provide<Extension, LuaDialogExtension> luaDialogExt{"luadialog"};
