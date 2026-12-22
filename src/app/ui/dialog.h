// LibreSprite
// Copyright (C) 2023-2026 LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include <memory>
#include <list>
#include <vector>

#include "app/script/app_scripting.h"
#include "app/task_manager.h"
#include "script/value.h"
#include "ui/base.h"
#include "ui/grid.h"
#include "ui/slider.h"
#include "ui/ui.h"
#include "ui/widget.h"
#include "ui/window.h"

namespace ui {
class Dialog : public ui::Window {
public:
  Dialog() : ui::Window(ui::Window::WithTitleBar, "Script") {}

  // the legacy script event bus belongs to imperative js dialogs. lua dialogs
  // drive own callbacks; emitting here can tear down a live env.
  void setRaiseScriptEvents(bool raise) { m_raiseScriptEvents = raise; }

  ~Dialog() {
    if (m_grid) {
      // Detach the grid from the dialog so ~Widget (below) doesn't also try
      // to delete it (it's owned by the m_grid shared_ptr). Do NOT call
      // removeAllChildren() here: the grid still owns its child widgets (the
      // script's Entry/IntEntry, etc.) and ~Widget will delete them. Calling
      // removeAllChildren() detaches them (removeChild only unparents + frees
      // from the manager, it does not delete), and nothing else owns those
      // widgets (the WidgetObject wrappers hold non-owning pointers), so they
      // leaked — their ui::Timer members stayed registered and tripped
      // ui::Timer::checkNoTimers() on shutdown.
      if (m_grid->parent())
        removeChild(m_grid.get());
    }
  }

  void add(Widget* ui) {
    if (!ui)
        return;

    // row breaks mirror Aseprite dialogs: an explicit newrow(), a widget
    // type change, or a separator starts a new row (else crowded rows squeeze sliders).
    bool brk = !m_isInline || m_children.empty();
    if (!brk && !m_children.back().empty()) {
      ui::Widget* last = m_children.back().back();
      auto lt = last->type();
      auto nt = ui->type();
      if (lt != nt || nt == ui::kSeparatorWidget)
        brk = true;
    }
    if (brk) m_children.push_back({ui});
    else m_children.back().push_back(ui);

    m_isInline = true;
  }

  void addBreak() {
      m_isInline = false;
  }

  // forces the widget onto the previous row (label plus field pairs).
  void addToCurrentRow(Widget* ui) {
    if (!ui)
      return;
    if (m_children.empty() || m_children.back().empty())
      m_children.push_back({ui});
    else
      m_children.back().push_back(ui);
    m_isInline = true;
  }

  void build(){
    if (m_grid)
      return;

    // LibreSprite has closed the window, remove corresponding ScriptObject (this)
    Close.connect([this](ui::CloseEvent&){closeWindow(true, false);});

    if (m_grid) {
      m_grid->removeAllChildren();
      removeChild(m_grid.get());
      m_grid.reset();
    }

    std::size_t maxColumns = 1;
    for (auto& row : m_children)
      maxColumns = std::max(row.size(), maxColumns);

    m_grid = std::make_shared<ui::Grid>(maxColumns, false);
    addChild(m_grid.get());

    for (auto& row : m_children) {
      auto size = row.size();
      // button clusters get a homogeneous spanning box: equal widths
      // from the box, immune to column hints shifting with tab content.
      bool buttonCluster = size >= 2;
      if (buttonCluster) {
        for (auto* w : row) {
          if (!dynamic_cast<ui::Button*>(w)) {
            buttonCluster = false;
            break;
          }
        }
      }
      if (buttonCluster) {
        auto* box = new ui::Box(ui::HORIZONTAL | ui::HOMOGENEOUS);
        box->setChildSpacing(8 * ui::guiscale());
        for (auto* w : row)
          box->addChild(w);
        m_grid->addChildInCell(box, (int)maxColumns, 1, ui::HORIZONTAL | ui::TOP);
        continue;
      }
      auto span = 1 + (maxColumns - row.size());
      for (size_t i = 0; i < size; ++i) {
        int cellSpan = span;
        // sliders keep natural height: a tall track with a tiny thumb is
        // hard to drag. buttons stretch wide and keep natural height.
        int align;
        if (dynamic_cast<ui::Slider*>(row[i]))
          align = ui::HORIZONTAL | ui::EXPANSIVE;
        else if (dynamic_cast<ui::Button*>(row[i]))
          align = ui::HORIZONTAL | ui::TOP;
        else if (dynamic_cast<ui::Box*>(row[i]))
          // box children stretch cross axis, so pin the box or surplus
          // height balloons buttons inside (tab strips on shorter pages).
          align = ui::HORIZONTAL | ui::TOP;
        else if (row[i]->isExpansive())
          // expansive widgets (lua canvas) keep natural height too, or surplus
          // height from taller tab pages resizes the canvas per tab.
          align = ui::HORIZONTAL | ui::TOP;
        else
          align = ui::HORIZONTAL | ui::VERTICAL;
        m_grid->addChildInCell(row[i], cellSpan, 1, align);
        span = 1;
      }
    }

    setVisible(true);
    centerWindow();
    openWindow();
  }

    void onWindowResize() override {
      if (!m_raiseScriptEvents)
        return;
      script::Value event;
      event.push_back(id() + "_resize");
      event.push_back((double)size().w);
      event.push_back((double)size().h);
      app::AppScripting::raiseEvent(m_scriptFileName, event);
    }

  void closeWindow(bool raiseEvent, bool notifyManager){
    if (raiseEvent && m_raiseScriptEvents) {
      script::Value event;
      event.push_back(id() + "_close");
      app::AppScripting::raiseEvent(m_scriptFileName, event);
    }
    if (notifyManager) {
      manager()->_closeWindow(this, true);
    }
  }

private:
  // see setRaiseScriptEvents.
  bool m_raiseScriptEvents = true;
  bool m_isInline = false;
  std::list<std::vector<ui::Widget*>> m_children;
  std::string m_scriptFileName = app::AppScripting::getFileName();
  std::shared_ptr<ui::Grid> m_grid;
  std::unordered_map<std::string, ui::Widget*> m_namedWidgets;
};
}
