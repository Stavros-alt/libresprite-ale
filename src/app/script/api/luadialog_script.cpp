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
#include "app/app.h"
#include "app/ui/color_button.h"
#include "app/ui/skin/skin_theme.h"
#include "app/ui/dialog.h"
#include "doc/image.h"
#include "doc/palette.h"
#include "doc/pixel_format.h"
#include "gfx/color.h"
#include "gfx/rect.h"
#include "ui/box.h"
#include "ui/button.h"
#include "ui/combobox.h"
#include "ui/entry.h"
#include "ui/graphics.h"
#include "ui/grid.h"
#include "ui/int_entry.h"
#include "ui/label.h"
#include "ui/message.h"
#include "ui/message_loop.h"
#include "ui/paint_event.h"
#include "ui/separator.h"
#include "ui/size_hint_event.h"
#include "ui/slider.h"

#include <algorithm>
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
  DecimalNumber,
  Color,
  Button,
  Entry,
  Canvas,
};

struct LuaWidget {
  LuaWidgetKind kind = LuaWidgetKind::Button;
  ui::Widget* widget = nullptr; // owned by the ui::Dialog grid
  // ComboBox option values aligned with item order (arrays: value == text).
  std::vector<std::string> comboValues;
  JSON::Value callback; // onclick / onchange (empty when none)
  bool clicked = false; // set when a button fires (data.ok / data.cancel)
  bool suppressChange = false; // programmatic color set must not fire onchange
  ui::Widget* label = nullptr; // caption shown beside the widget
  bool visibleState = true; // requested visibility from modify, applied on page show
  bool hasVisibleState = false;
};

// widgets wait in rows until endtabs builds the page grid. rows break
// on widget type change like ui::Dialog::add does.
struct LuaTabPage {
  std::string id;
  ui::Grid* grid = nullptr;
  ui::Button* stripButton = nullptr;
  std::vector<std::vector<ui::Widget*>> rows;
  std::vector<char> rowLabeled; // parallel to rows: 1 = label+field pair
  bool inlineRow = true;
  // a hidden page must hide all descendants too: paint checks only
  // the widget own flags, so descendants would paint through.
  std::vector<ui::Widget*> hiddenByTab;
};

struct LuaDialog {
  std::shared_ptr<ui::Dialog> dialog;
  JSON::Value onclose; // empty when none
  std::map<std::string, LuaWidget> widgets; // by id
  std::weak_ptr<LuaDialog> self; // for chaining (methods return self)
  bool shown = false;
  std::vector<LuaTabPage> tabs;
  int currentTab = -1; // page collecting widgets, -1 = main dialog
  int tabsInGroup = 0; // pages not yet handed to the dialog grid
  ui::Widget* tabStrip = nullptr;
  std::string focusWidgetId;
  ui::Widget* pendingLabel = nullptr; // label= caption awaiting its field
  gfx::Size maxFit; // largest fit seen; bounds never shrink below the largest fit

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

// refit the window to visible content after a visibility flip.
void relayoutDialog(LuaDialog& self) {
  if (!self.dialog)
    return;
  self.dialog->layout();
  gfx::Size fit = self.dialog->sizeHint();
  self.maxFit.w = std::max(self.maxFit.w, fit.w);
  self.maxFit.h = std::max(self.maxFit.h, fit.h);
  gfx::Rect bounds = self.dialog->bounds();
  if (self.maxFit.w != bounds.w || self.maxFit.h != bounds.h) {
    bounds.w = self.maxFit.w;
    bounds.h = self.maxFit.h;
    resizeDialog(self.dialog.get(), bounds);
    self.dialog->layout();
  }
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

void fireCallbackArgs(JSON::Value cb, JSON::Array& args, const char* what) {
  if (!cb.isFunction())
    return;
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

void fireCallback(JSON::Value cb, const char* what) {
  JSON::Array args;
  fireCallbackArgs(cb, args, what);
}

void flushPendingLabel(LuaDialog& self);

void addToCurrent(LuaDialog& self, ui::Widget* w) {
  if (!w)
    return;
  // a label= caption pairs with the next field on the same row.
  if (self.pendingLabel && w != self.pendingLabel) {
    auto* lab = self.pendingLabel;
    self.pendingLabel = nullptr;
    if (self.currentTab < 0 || self.currentTab >= (int)self.tabs.size()) {
      self.dialog->add(lab);
      self.dialog->addToCurrentRow(w);
      return;
    }
    auto& page = self.tabs[self.currentTab];
    page.rows.push_back({lab, w});
    page.rowLabeled.push_back(1);
    // an unlabeled field after a labeled row packs beside the row.
    page.inlineRow = true;
    return;
  }
  if (self.currentTab < 0 || self.currentTab >= (int)self.tabs.size()) {
    self.dialog->add(w);
    return;
  }
  auto& page = self.tabs[self.currentTab];
  bool brk = page.rows.empty() || !page.inlineRow;
  if (!brk && !page.rows.back().empty()) {
    auto lt = page.rows.back().back()->type();
    auto nt = w->type();
    if (lt != nt || nt == ui::kSeparatorWidget)
      brk = true;
  }
  if (brk) {
    page.rows.push_back({w});
    page.rowLabeled.push_back(0);
  }
  else
    page.rows.back().push_back(w);
  page.inlineRow = true;
}

void flushPendingLabel(LuaDialog& self) {
  auto* lab = self.pendingLabel;
  if (!lab)
    return;
  self.pendingLabel = nullptr;
  addToCurrent(self, lab);
}

ui::Widget* addLabelFromSpec(LuaDialog& self, JSON::Object& o) {
  std::string label = optString(o, "label", {});
  if (label.empty())
    return nullptr;
  flushPendingLabel(self);
  auto* w = new ui::Label(label);
  self.pendingLabel = w;
  return w;
}

void collectVisibleDescendants(ui::Widget* w, std::vector<ui::Widget*>& out) {
  for (auto* child : w->children()) {
    if (!child->hasFlags(ui::HIDDEN))
      out.push_back(child);
    collectVisibleDescendants(child, out);
  }
}

bool widgetInPage(ui::Widget* root, ui::Widget* target) {
  if (!root)
    return false;
  for (auto* child : root->children()) {
    if (child == target || widgetInPage(child, target))
      return true;
  }
  return false;
}

int pageOfWidget(LuaDialog& self, ui::Widget* w) {
  if (!w)
    return -1;
  for (size_t i = 0; i < self.tabs.size(); ++i)
    if (self.tabs[i].grid && widgetInPage(self.tabs[i].grid, w))
      return (int)i;
  return -1;
}

void setPageVisible(LuaDialog& self, size_t idx, bool show) {
  auto& page = self.tabs[idx];
  if (!page.grid)
    return;
  if (show) {
    page.grid->setVisible(true);
    for (auto* w : page.hiddenByTab)
      w->setVisible(true);
    page.hiddenByTab.clear();
    for (auto& [id, lw] : self.widgets) {
      if (lw.hasVisibleState && lw.widget && pageOfWidget(self, lw.widget) == (int)idx) {
        lw.widget->setVisible(lw.visibleState);
        if (lw.label)
          lw.label->setVisible(lw.visibleState);
      }
    }
  }
  else {
    // already hidden: keep the snapshot from the first hide intact.
    if (page.grid->hasFlags(ui::HIDDEN))
      return;
    page.hiddenByTab.clear();
    collectVisibleDescendants(page.grid, page.hiddenByTab);
    for (auto* w : page.hiddenByTab)
      w->setVisible(false);
    page.grid->setVisible(false);
  }
}

void switchTab(LuaDialog& self, size_t idx) {
  for (size_t i = 0; i < self.tabs.size(); ++i) {
    if (self.tabs[i].grid)
      setPageVisible(self, i, i == idx);
    if (self.tabs[i].stripButton)
      self.tabs[i].stripButton->setEnabled(i != idx);
  }
  relayoutDialog(self);
}

class LuaPageGrid : public ui::Grid {
public:
  explicit LuaPageGrid(int cols) : ui::Grid(cols, false) {
    setChildSpacing(6 * ui::guiscale());
  }
  // hidden pages stop receiving paints, so empty cells keep stale pixels
  // from the page shown before unless bounds are filled first.

protected:
  void onPaint(ui::PaintEvent& ev) override {
    if (auto* sk = dynamic_cast<app::skin::SkinTheme*>(theme())) {
      gfx::Color bg = sk->colors.windowFace();
      if (gfx::geta(bg) > 0)
        ev.graphics()->fillRect(bg, ev.graphics()->getClipBounds());
    }
    ui::Grid::onPaint(ev);
  }
};

void finalizeTabs(LuaDialog& self, const std::string& selectedId) {
  flushPendingLabel(self);
  if (self.tabsInGroup <= 0)
    return;
  size_t begin = self.tabs.size() - (size_t)self.tabsInGroup;
  size_t sel = begin;
  for (size_t i = begin; i < self.tabs.size(); ++i) {
    if (self.tabs[i].id == selectedId)
      sel = i;
    auto& page = self.tabs[i];
    bool hasLabeled = false;
    for (char c : page.rowLabeled)
      hasLabeled = hasLabeled || c;
    // unlabeled rows (except separators) start at the field column,
    // leaving the label column empty like aseprite page grids.
    auto rowOffset = [&](size_t r) -> bool {
      bool labeled = r < page.rowLabeled.size() && page.rowLabeled[r];
      auto& row = page.rows[r];
      return hasLabeled && !labeled && !row.empty() &&
             row[0]->type() != ui::kSeparatorWidget;
    };
    int maxCols = 1;
    for (size_t r = 0; r < page.rows.size(); ++r)
      maxCols = std::max(maxCols, (int)page.rows[r].size() + (rowOffset(r) ? 1 : 0));
    auto* grid = new LuaPageGrid(maxCols);
    for (size_t r = 0; r < page.rows.size(); ++r) {
      auto& row = page.rows[r];
      bool labeled = r < page.rowLabeled.size() && page.rowLabeled[r];
      std::vector<ui::Widget*> cells;
      if (rowOffset(r))
        cells.push_back(new ui::Label(""));
      cells.insert(cells.end(), row.begin(), row.end());
      int span = 1 + (maxCols - (int)cells.size());
      for (size_t c = 0; c < cells.size(); ++c) {
        int cellSpan = span;
        // offset rows: the empty label cell stays one column wide and
        // the first real widget absorbs the remainder span.
        if (rowOffset(r) && c == 0)
          cellSpan = 1;
        else if (rowOffset(r) && c == 1)
          cellSpan = std::max(1, maxCols - (int)cells.size() + 1);
        if (labeled && c == cells.size() - 1 && cells.size() > 1)
          cellSpan = std::max(1, maxCols - (int)cells.size() + 1);
        else if (labeled)
          cellSpan = 1;
        // natural height at the top, or surplus height from a taller tab
        // page balloons the shorter pages.
        int align;
        if (dynamic_cast<ui::Slider*>(cells[c]))
          align = ui::HORIZONTAL | ui::EXPANSIVE;
        else if (cells[c]->isExpansive())
          align = ui::HORIZONTAL | ui::VERTICAL;
        else
          align = ui::HORIZONTAL | ui::TOP;
        grid->addChildInCell(cells[c], cellSpan, 1, align);
        span = 1;
      }
    }
    page.grid = grid;
  }
  for (size_t i = begin; i < self.tabs.size(); ++i) {
    self.tabs[i].grid->setVisible(i == sel);
    if (self.tabs[i].stripButton)
      self.tabs[i].stripButton->setEnabled(i != sel);
    self.dialog->add(self.tabs[i].grid);
    self.dialog->addBreak();
  }
  self.tabsInGroup = 0;
  self.currentTab = -1;
  self.tabStrip = nullptr;
}

bool rectFromValue(JSON::Value& v, gfx::Rect& out) {
  if (v.isNative()) {
    auto& [ptr, type] = v.native();
    if (type == typeid(gfx::Rect) && ptr) {
      out = *static_cast<gfx::Rect*>(ptr.get());
      return true;
    }
  }
  if (v.isObject()) {
    auto& o = v.object();
    auto num = [&o](const char* k) {
      auto it = o.find(k);
      return (it != o.end() && it->second.isNumber()) ? it->second.number() : 0.0;
    };
    out = gfx::Rect((int)num("x"), (int)num("y"), (int)num("width"), (int)num("height"));
    return true;
  }
  return false;
}

bool pointFromValue(JSON::Value& v, gfx::Point& out) {
  if (v.isNative()) {
    auto& [ptr, type] = v.native();
    if (type == typeid(gfx::Point) && ptr) {
      out = *static_cast<gfx::Point*>(ptr.get());
      return true;
    }
  }
  if (v.isObject()) {
    auto& o = v.object();
    auto num = [&o](const char* k) {
      auto it = o.find(k);
      return (it != o.end() && it->second.isNumber()) ? it->second.number() : 0.0;
    };
    out = gfx::Point((int)num("x"), (int)num("y"));
    return true;
  }
  return false;
}

struct GraphicsContextSite {
  ui::Graphics* gc = nullptr; // valid only during the paint callback
  gfx::Color color = gfx::rgba(0, 0, 0, 255);
  std::vector<gfx::Point> path;
  // logical-to-widget transform: lua draws in the canvas logical size,
  // scaled uniformly and centered over the widget bounds (aseprite canvas).
  double scale = 1.0;
  int originX = 0, originY = 0;
};

gfx::Rect scaledRect(const GraphicsContextSite& self, const gfx::Rect& rc) {
  return gfx::Rect(self.originX + (int)(rc.x * self.scale),
                   self.originY + (int)(rc.y * self.scale),
                   rc.w > 0 ? std::max(1, (int)(rc.w * self.scale)) : 0,
                   rc.h > 0 ? std::max(1, (int)(rc.h * self.scale)) : 0);
}

gfx::Point scaledPoint(const GraphicsContextSite& self, double x, double y) {
  return gfx::Point(self.originX + (int)(x * self.scale),
                    self.originY + (int)(y * self.scale));
}

// mouse events forward in widget local coordinates.
class LuaCanvasWidget : public ui::Widget {
public:
  LuaCanvasWidget(int w, int h) : ui::Widget(), m_w(w), m_h(h) {
    // the hint carries double size: aseprite expands the canvas into
    // leftover space, ale fits the hint exactly.
    setMinSize(gfx::Size(2 * w, 2 * h));
  }
  JSON::Value onpaint, onmousedown, onmousemove, onmouseup;

protected:
  void onSizeHint(ui::SizeHintEvent& ev) override {
    ev.setSizeHint(gfx::Size(2 * m_w, 2 * m_h));
  }
  void onPaint(ui::PaintEvent& ev) override {
    // editor face background, like aseprite canvas widgets.
    gfx::Color marginBg;
    bool haveMarginBg = false;
    if (auto* sk = dynamic_cast<app::skin::SkinTheme*>(theme())) {
      gfx::Color bg = sk->colors.editorFace();
      if (gfx::geta(bg) > 0) {
        ev.graphics()->fillRect(bg, ev.graphics()->getClipBounds());
        marginBg = bg;
        haveMarginBg = true;
      }
    }
    if (!onpaint.isFunction())
      return;
    auto site = std::make_shared<GraphicsContextSite>();
    site->gc = ev.graphics();
    if (m_w > 0 && m_h > 0) {
      site->scale = std::min((double)bounds().w / m_w, (double)bounds().h / m_h);
      site->originX = (bounds().w - (int)(m_w * site->scale)) / 2;
      site->originY = (bounds().h - (int)(m_h * site->scale)) / 2;
    }
    JSON::Value arg;
    auto& o = arg.object();
    o["context"] = JSON::makeNative(site);
    o["width"] = (double)m_w;
    o["height"] = (double)m_h;
    o["x"] = 0.0;
    o["y"] = 0.0;
    o["button"] = 0.0;
    JSON::Array args;
    args.push_back(arg);
    fireCallbackArgs(onpaint, args, "canvas onpaint");
    // margins take the canvas background so the widget reads as one
    // framed surface.
    if ((site->originX > 0 || site->originY > 0) && m_w > 0 && m_h > 0) {
      gfx::Color corner = haveMarginBg ? marginBg
                                       : ev.graphics()->getPixel(site->originX, site->originY);
      int bw = bounds().w, bh = bounds().h;
      int cw = (int)(m_w * site->scale), ch = (int)(m_h * site->scale);
      ev.graphics()->fillRect(corner, gfx::Rect(0, 0, bw, site->originY));
      ev.graphics()->fillRect(corner,
                              gfx::Rect(0, site->originY + ch, bw, bh - site->originY - ch));
      ev.graphics()->fillRect(corner, gfx::Rect(0, site->originY, site->originX, ch));
      ev.graphics()->fillRect(corner,
                              gfx::Rect(site->originX + cw, site->originY, bw - site->originX - cw,
                                        ch));
    }
  }
  bool onProcessMessage(ui::Message* msg) override {
    switch (msg->type()) {
    case ui::kMouseDownMessage:
      captureMouse();
      fireMouse(onmousedown, msg);
      return true;
    case ui::kMouseMoveMessage:
      fireMouse(onmousemove, msg);
      break;
    case ui::kMouseUpMessage:
      fireMouse(onmouseup, msg);
      if (hasCapture())
        releaseMouse();
      return true;
    default:
      break;
    }
    return Widget::onProcessMessage(msg);
  }

private:
  int m_w = 0, m_h = 0;
  void fireMouse(JSON::Value& cb, ui::Message* msg) {
    if (!cb.isFunction())
      return;
    auto* mm = static_cast<ui::MouseMessage*>(msg);
    gfx::Point p = mm->position() - bounds().origin();
    double s = 1.0;
    int ox = 0, oy = 0;
    if (m_w > 0 && m_h > 0) {
      s = std::min((double)bounds().w / m_w, (double)bounds().h / m_h);
      ox = (bounds().w - (int)(m_w * s)) / 2;
      oy = (bounds().h - (int)(m_h * s)) / 2;
    }
    int button = mm->left() ? 1 : mm->middle() ? 2 : mm->right() ? 3 : 0;
    JSON::Value arg;
    auto& o = arg.object();
    o["width"] = (double)m_w;
    o["height"] = (double)m_h;
    o["x"] = s > 0 ? (double)(p.x - ox) / s : (double)p.x;
    o["y"] = s > 0 ? (double)(p.y - oy) / s : (double)p.y;
    o["button"] = (double)button;
    JSON::Array args;
    args.push_back(arg);
    fireCallbackArgs(cb, args, "canvas mouse");
  }
};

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
      else if (specCopy.isString()) {
        dlg->setText(specCopy.string());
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

    // paint surface for canvas onpaint callbacks (aseprite GraphicsContext).
    {
      auto& gcClass = addClass<void, GraphicsContextSite>("GraphicsContext");
      gcClass.setConstructor() = [](JSON::Value&) -> std::shared_ptr<void> {
        return std::make_shared<GraphicsContextSite>();
      };
      gcClass.addGetter("color") = [](GraphicsContextSite& self) -> JSON::Value {
        auto c = app::Color::fromRgb(gfx::getr(self.color), gfx::getg(self.color),
                                     gfx::getb(self.color), gfx::geta(self.color));
        return JSON::makeNative(std::make_shared<script_api::CompatColor>(c));
      };
      gcClass.addSetter("color") = [](GraphicsContextSite& self, JSON::Value& v) {
        JSON::Value copy = v;
        app::Color c;
        try {
          c = script_api::colorFromValue(copy).color;
        } catch (...) {
          return;
        }
        auto chan = [](int x) { return (gfx::ColorComponent)std::clamp(x, 0, 255); };
        self.color = gfx::rgba(chan(c.getRed()), chan(c.getGreen()), chan(c.getBlue()),
                               chan(c.getAlpha()));
      };
      auto rectOf = [](JSON::Value& a, JSON::Value& b, JSON::Value& c,
                       JSON::Value& d) -> gfx::Rect {
        gfx::Rect rc;
        if (rectFromValue(a, rc))
          return rc;
        auto num = [](JSON::Value& v) { return v.isNumber() ? (int)v.number() : 0; };
        return gfx::Rect(num(a), num(b), num(c), num(d));
      };
      gcClass.addMethod("fillRect") = [rectOf](GraphicsContextSite& self, JSON::Value& a,
                                                JSON::Value& b, JSON::Value& c,
                                                JSON::Value& d) -> JSON::Value {
        if (self.gc)
          self.gc->fillRect(self.color, scaledRect(self, rectOf(a, b, c, d)));
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("strokeRect") = [rectOf](GraphicsContextSite& self, JSON::Value& a,
                                                  JSON::Value& b, JSON::Value& c,
                                                  JSON::Value& d) -> JSON::Value {
        if (self.gc)
          self.gc->drawRect(self.color, scaledRect(self, rectOf(a, b, c, d)));
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("drawImage") = [](GraphicsContextSite& self, JSON::Value& imgVal,
                                           JSON::Value& aVal, JSON::Value& bVal) -> JSON::Value {
        if (!self.gc || !imgVal.isNative())
          return JSON::Value{JSON::Special::Undefined};
        auto& [ptr, type] = imgVal.native();
        if (type != typeid(script_api::ImageSite) || !ptr)
          return JSON::Value{JSON::Special::Undefined};
        auto* site = static_cast<script_api::ImageSite*>(ptr.get());
        doc::Image* src = site->image();
        if (!src)
          return JSON::Value{JSON::Special::Undefined};
        gfx::Rect srcRect = src->bounds();
        gfx::Rect dstRect;
        gfx::Point pt;
        if (pointFromValue(aVal, pt) && bVal.isUndefined()) {
          dstRect = gfx::Rect(pt.x, pt.y, srcRect.w, srcRect.h);
        }
        else if (rectFromValue(aVal, srcRect) && rectFromValue(bVal, dstRect)) {
        }
        else {
          return JSON::Value{JSON::Special::Undefined};
        }
        if (dstRect.w <= 0 || dstRect.h <= 0 || srcRect.w <= 0 || srcRect.h <= 0)
          return JSON::Value{JSON::Special::Undefined};
        dstRect = scaledRect(self, dstRect);
        gfx::Rect clip = dstRect.createIntersection(self.gc->getClipBounds());
        doc::Palette* pal = nullptr;
        if (src->pixelFormat() == doc::IMAGE_INDEXED) {
          if (auto cel = site->cel())
            pal = cel->sprite()->palette(cel->frame());
        }
        auto srcRgba = [src, pal](int x, int y) -> gfx::Color {
          doc::color_t p = src->getPixel(x, y);
          switch (src->pixelFormat()) {
          case doc::IMAGE_GRAYSCALE: {
            int v = doc::graya_getv(p);
            return gfx::rgba((gfx::ColorComponent)v, (gfx::ColorComponent)v,
                             (gfx::ColorComponent)v,
                             (gfx::ColorComponent)doc::graya_geta(p));
          }
          case doc::IMAGE_INDEXED: {
            doc::color_t e = pal ? pal->entry((int)p) : doc::rgba(0, 0, 0, 0);
            return gfx::rgba((gfx::ColorComponent)doc::rgba_getr(e),
                             (gfx::ColorComponent)doc::rgba_getg(e),
                             (gfx::ColorComponent)doc::rgba_getb(e),
                             (gfx::ColorComponent)doc::rgba_geta(e));
          }
          case doc::IMAGE_BITMAP:
            return p ? gfx::rgba(255, 255, 255, 255) : gfx::rgba(0, 0, 0, 0);
          default:
            return gfx::rgba((gfx::ColorComponent)doc::rgba_getr(p),
                             (gfx::ColorComponent)doc::rgba_getg(p),
                             (gfx::ColorComponent)doc::rgba_getb(p),
                             (gfx::ColorComponent)doc::rgba_geta(p));
          }
        };
        for (int y = clip.y; y < clip.y + clip.h; ++y) {
          for (int x = clip.x; x < clip.x + clip.w; ++x) {
            int sx = srcRect.x + (x - dstRect.x) * srcRect.w / dstRect.w;
            int sy = srcRect.y + (y - dstRect.y) * srcRect.h / dstRect.h;
            if ((unsigned)sx >= (unsigned)src->width() || (unsigned)sy >= (unsigned)src->height())
              continue;
            gfx::Color spx = srcRgba(sx, sy);
            int sa = gfx::geta(spx);
            if (sa <= 0)
              continue;
            if (sa >= 255) {
              self.gc->putPixel(spx, x, y);
              continue;
            }
            gfx::Color dpx = self.gc->getPixel(x, y);
            int da = gfx::geta(dpx);
            int outA = sa + da * (255 - sa) / 255;
            if (outA <= 0)
              continue;
            auto blend = [sa, da, outA](int s, int d) {
              return (gfx::ColorComponent)((s * sa + d * da * (255 - sa) / 255) / outA);
            };
            self.gc->putPixel(gfx::rgba(blend(gfx::getr(spx), gfx::getr(dpx)),
                                        blend(gfx::getg(spx), gfx::getg(dpx)),
                                        blend(gfx::getb(spx), gfx::getb(dpx)),
                                        (gfx::ColorComponent)outA),
                              x, y);
          }
        }
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("beginPath") = [](GraphicsContextSite& self) -> JSON::Value {
        self.path.clear();
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("moveTo") = [](GraphicsContextSite& self, double x, double y) -> JSON::Value {
        self.path.push_back(scaledPoint(self, x, y));
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("lineTo") = [](GraphicsContextSite& self, double x, double y) -> JSON::Value {
        self.path.push_back(scaledPoint(self, x, y));
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("stroke") = [](GraphicsContextSite& self) -> JSON::Value {
        if (self.gc) {
          for (size_t i = 1; i < self.path.size(); ++i)
            self.gc->drawLine(self.color, self.path[i - 1], self.path[i]);
        }
        self.path.clear();
        return JSON::Value{JSON::Special::Undefined};
      };
      gcClass.addMethod("fillText") = [](GraphicsContextSite& self, const std::string& text,
                                          double x, double y) -> JSON::Value {
        if (self.gc)
          self.gc->drawString(text, self.color, gfx::rgba(0, 0, 0, 0),
                              scaledPoint(self, x, y));
        return JSON::Value{JSON::Special::Undefined};
      };
    }

    auto selfValue = [](LuaDialog& self) -> JSON::Value {
      return JSON::makeNative(self.self.lock());
    };

    clazz.addMethod("radio") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* radio = new ui::RadioButton(optString(o, "text", {}), 1);
      radio->setVisible(optBool(o, "visible", true));
      addToCurrent(self, radio);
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
      auto* labelW = addLabelFromSpec(self, o);
      w.label = labelW;
      addToCurrent(self, combo);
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
      if (self.currentTab >= 0) {
        addToCurrent(self, sep);
      }
      else {
        // each separator gets empty rows before and after;
        // otherwise widgets crowd into shared narrow cells.
        self.dialog->addBreak();
        self.dialog->add(sep);
        self.dialog->addBreak();
      }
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
      auto* labelW = addLabelFromSpec(self, o);
      addToCurrent(self, slider);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Slider;
        w.widget = slider;
        w.label = labelW;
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
      auto* labelW = addLabelFromSpec(self, o);
      addToCurrent(self, check);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Check;
        w.widget = check;
        w.label = labelW;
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
      int decimals = (int)optNumber(o, "decimals", 0);
      std::string text = optString(o, "text", "0");
      JSON::Value cb = optCallback(o, "onchange");
      auto* labelW = addLabelFromSpec(self, o);
      if (decimals > 0) {
        // fractional values need a text entry, data parses the text back.
        auto* entry = new ui::Entry(64, "%s", text.c_str());
        entry->setVisible(optBool(o, "visible", true));
        if (cb.isFunction()) {
          JSON::Value f = cb;
          entry->Change.connect([f]() { fireCallback(f, "number onchange"); });
        }
        addToCurrent(self, entry);
        if (!id.empty()) {
          LuaWidget w;
          w.kind = LuaWidgetKind::DecimalNumber;
          w.widget = entry;
          w.label = labelW;
          w.callback = cb;
          self.widgets[id] = std::move(w);
        }
      }
      else {
        auto* entry = new ui::IntEntry(-999999, 999999);
        try {
          entry->setValue((int)std::stod(text));
        } catch (...) {
          entry->setValue(0);
        }
        entry->setVisible(optBool(o, "visible", true));
        if (cb.isFunction()) {
          JSON::Value f = cb;
          entry->Change.connect([f]() { fireCallback(f, "number onchange"); });
        }
        addToCurrent(self, entry);
        if (!id.empty()) {
          LuaWidget w;
          w.kind = LuaWidgetKind::Number;
          w.widget = entry;
          w.label = labelW;
          w.callback = cb;
          self.widgets[id] = std::move(w);
        }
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
      JSON::Value cb = optCallback(o, "onchange");
      if (cb.isFunction()) {
        auto weakSelf = self.self;
        button->Change.connect([weakSelf, id, cb](const app::Color&) {
          if (auto dlg = weakSelf.lock()) {
            if (auto* w = dlg->find(id))
              if (w->suppressChange)
                return;
          }
          fireCallback(cb, "color onchange");
        });
      }
      auto* labelW = addLabelFromSpec(self, o);
      addToCurrent(self, button);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Color;
        w.label = labelW;
        w.widget = button;
        w.callback = cb;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("button") = [ext, selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* button = new ui::Button(optString(o, "text", {}));
      button->setVisible(optBool(o, "visible", true));
      JSON::Value cb = optCallback(o, "onclick");
      auto weakSelf = self.self;
      // the ok and cancel ids record the outcome and close the dialog.
      button->Click.connect([ext, weakSelf, id, cb](ui::Event&) {
        fireCallback(cb, "button onclick");
        if (auto dlg = weakSelf.lock()) {
          if (!id.empty())
            if (auto* w = dlg->find(id))
              w->clicked = true;
          if (id == "ok" || id == "cancel")
            ext->closeDialog(dlg);
        }
      });
      if (optBool(o, "focus", false) && !id.empty())
        self.focusWidgetId = id;
      addToCurrent(self, button);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Button;
        w.widget = button;
        w.callback = cb;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    // the file widget reuses the text entry: a typed path, no picker.
    auto addEntryWidget = [](LuaDialog& self, JSON::Value& spec, bool fileMode) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      std::string text = optString(o, fileMode ? "filename" : "text", {});
      JSON::Value cb = optCallback(o, "onchange");
      auto* labelW = addLabelFromSpec(self, o);
      auto* entry = new ui::Entry(1024, "%s", text.c_str());
      entry->setVisible(optBool(o, "visible", true));
      if (cb.isFunction()) {
        JSON::Value f = cb;
        entry->Change.connect([f]() { fireCallback(f, "entry onchange"); });
      }
      addToCurrent(self, entry);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Entry;
        w.widget = entry;
        w.label = labelW;
        w.callback = cb;
        self.widgets[id] = std::move(w);
      }
      return JSON::Value{JSON::Special::Undefined};
    };
    clazz.addMethod("entry") = [addEntryWidget, selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      addEntryWidget(self, spec, false);
      return selfValue(self);
    };
    clazz.addMethod("file") = [addEntryWidget, selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      addEntryWidget(self, spec, true);
      return selfValue(self);
    };

    clazz.addMethod("canvas") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      auto* labelW = addLabelFromSpec(self, o);
      int w = (int)optNumber(o, "width", 64);
      int h = (int)optNumber(o, "height", 64);
      auto* canvas = new LuaCanvasWidget(w, h);
      canvas->setExpansive(true);
      canvas->onpaint = optCallback(o, "onpaint");
      canvas->onmousedown = optCallback(o, "onmousedown");
      canvas->onmousemove = optCallback(o, "onmousemove");
      canvas->onmouseup = optCallback(o, "onmouseup");
      canvas->setVisible(optBool(o, "visible", true));
      addToCurrent(self, canvas);
      if (!id.empty()) {
        LuaWidget w;
        w.kind = LuaWidgetKind::Canvas;
        w.widget = canvas;
        w.label = labelW;
        self.widgets[id] = std::move(w);
      }
      return selfValue(self);
    };

    clazz.addMethod("tab") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      std::string id = optString(o, "id", {});
      std::string text = optString(o, "text", id);
      if (!self.tabStrip) {
        auto* strip = new ui::HBox();
        self.tabStrip = strip;
        self.dialog->add(strip);
        self.dialog->addBreak();
      }
      auto* btn = new ui::Button(text);
      size_t idx = self.tabs.size();
      auto weakSelf = self.self;
      btn->Click.connect([weakSelf, idx](ui::Event&) {
        if (auto dlg = weakSelf.lock())
          switchTab(*dlg, idx);
      });
      self.tabStrip->addChild(btn);
      LuaTabPage page;
      page.id = id;
      page.stripButton = btn;
      self.tabs.push_back(std::move(page));
      self.currentTab = (int)idx;
      self.tabsInGroup++;
      return selfValue(self);
    };

    clazz.addMethod("endtabs") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      std::string selected;
      if (spec.isObject())
        selected = optString(spec.object(), "selected", {});
      finalizeTabs(self, selected);
      return selfValue(self);
    };

    clazz.addMethod("newrow") = [selfValue](LuaDialog& self) -> JSON::Value {
      if (self.currentTab >= 0 && self.currentTab < (int)self.tabs.size())
        self.tabs[self.currentTab].inlineRow = false;
      else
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
        case LuaWidgetKind::DecimalNumber: {
          std::string text = static_cast<ui::Entry*>(w.widget)->text();
          try {
            size_t pos = 0;
            double v = std::stod(text, &pos);
            o[id] = (pos == text.size()) ? JSON::Value{v}
                                         : JSON::Value{JSON::Special::Undefined};
          } catch (...) {
            o[id] = JSON::Value{JSON::Special::Undefined};
          }
          break;
        }
        case LuaWidgetKind::Entry:
          o[id] = static_cast<ui::Entry*>(w.widget)->text();
          break;
        case LuaWidgetKind::Button:
          o[id] = w.clicked;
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
    clazz.addSetter("bounds") = [](LuaDialog& self, JSON::Value& v) {
      gfx::Rect rc;
      if (self.dialog && rectFromValue(v, rc)) {
        resizeDialog(self.dialog.get(), rc);
        self.dialog->layout();
      }
    };

    clazz.addMethod("repaint") = [selfValue](LuaDialog& self) -> JSON::Value {
      if (self.dialog)
        self.dialog->invalidate();
      return selfValue(self);
    };

    clazz.addMethod("modify") = [selfValue](LuaDialog& self, JSON::Value& spec) -> JSON::Value {
      JSON::Value c = spec;
      auto& o = c.object();
      LuaWidget* w = self.find(optString(o, "id", {}));
      if (w && w->widget) {
        auto visIt = o.find("visible");
        if (visIt != o.end() && visIt->second.isBoolean()) {
          bool vis = visIt->second.boolean();
          w->visibleState = vis;
          w->hasVisibleState = true;
          // widget own flag, since isVisible() walks parents and the
          // window is hidden before the first show.
          int page = pageOfWidget(self, w->widget);
          bool pageShown = page < 0 || !self.tabs[page].grid ||
                           !self.tabs[page].grid->hasFlags(ui::HIDDEN);
          if (pageShown && w->widget->hasFlags(ui::HIDDEN) == vis) {
            w->widget->setVisible(vis);
            if (w->label)
              w->label->setVisible(vis);
            if (self.shown)
              relayoutDialog(self);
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
        if (textIt != o.end() && textIt->second.isString()) {
          const std::string& text = textIt->second.string();
          switch (w->kind) {
          case LuaWidgetKind::Check:
          case LuaWidgetKind::Button:
          case LuaWidgetKind::Entry:
          case LuaWidgetKind::DecimalNumber:
            w->widget->setText(text);
            break;
          case LuaWidgetKind::Number: {
            auto* entry = static_cast<ui::IntEntry*>(w->widget);
            try {
              entry->setValue((int)std::stod(text));
            } catch (...) {
              entry->setValue(0);
            }
            break;
          }
          case LuaWidgetKind::ComboBox:
            static_cast<ui::ComboBox*>(w->widget)->setValue(text);
            break;
          default:
            break;
          }
        }
        auto colorIt = o.find("color");
        if (colorIt != o.end() && w->kind == LuaWidgetKind::Color) {
          JSON::Value copy = colorIt->second;
          try {
            w->suppressChange = true;
            static_cast<app::ColorButton*>(w->widget)->setColor(
                script_api::colorFromValue(copy).color);
            w->suppressChange = false;
          } catch (...) {
            w->suppressChange = false;
          }
        }
        auto optsIt = o.find("options");
        if (optsIt != o.end() && w->kind == LuaWidgetKind::ComboBox) {
          auto* combo = static_cast<ui::ComboBox*>(w->widget);
          std::string keep;
          int cur = combo->getSelectedItemIndex();
          if (cur >= 0 && cur < (int)w->comboValues.size())
            keep = w->comboValues[cur];
          combo->removeAllItems();
          w->comboValues.clear();
          if (optsIt->second.isArray()) {
            for (auto& item : optsIt->second.array()) {
              std::string text = item.isString() ? item.string() : item.toString();
              combo->addItem(text);
              w->comboValues.push_back(text);
            }
          }
          else if (optsIt->second.isObject()) {
            for (auto& [k, v] : optsIt->second.object()) {
              combo->addItem(k);
              w->comboValues.push_back(v.isString() ? v.string() : v.toString());
            }
          }
          if (o.find("option") == o.end() && !keep.empty()) {
            for (size_t i = 0; i < w->comboValues.size(); ++i) {
              if (w->comboValues[i] == keep) {
                combo->setSelectedItemIndex((int)i);
                break;
              }
            }
          }
        }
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
      if (self.tabsInGroup > 0)
        finalizeTabs(self, {});
      if (self.dialog) {
        self.dialog->build();
        // lay out synchronously: show/close/show runs inside one eval with
        // no paint pass in between, or rows merge mid cycle.
        self.dialog->layout();
        // measure every tab page so switching tabs never resizes the window.
        if (self.tabs.size() > 1) {
          int sel = 0;
          for (size_t i = 0; i < self.tabs.size(); ++i)
            if (self.tabs[i].grid && !self.tabs[i].grid->hasFlags(ui::HIDDEN))
              sel = (int)i;
          for (size_t i = 0; i < self.tabs.size(); ++i)
            switchTab(self, i);
          switchTab(self, (size_t)sel);
        }
        self.shown = true;
        self.dialog->openWindow();
        if (!self.focusWidgetId.empty()) {
          if (auto* w = self.find(self.focusWidgetId))
            if (w->widget)
              w->widget->requestFocus();
        }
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
      // aseprite show() blocks by default, wait=false stays modeless.
      bool wait = true;
      if (spec.isObject()) {
        auto& o = spec.object();
        auto it = o.find("wait");
        if (it != o.end() && it->second.isBoolean())
          wait = it->second.boolean();
      }
      if (wait && self.dialog && self.dialog->isVisible() &&
          !app::App::instance()->isHeadless()) {
        ui::MessageLoop loop(self.dialog->manager());
        while (self.dialog->isVisible())
          loop.pumpMessages();
      }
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
