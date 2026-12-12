// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// See script_events.h for the delivery model.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/script/script_events.h"

#include "app/modules/editors.h"
#include "app/ui/editor/editor.h"
#include "app/pref/preferences.h"
#include "app/script/app_scripting.h"
#include "app/ui_context.h"
#include "app/ui/editor/standby_state.h"
#include "base/string.h"
#include "doc/context_observer.h"
#include "doc/document.h"
#include "doc/document_event.h"
#include "doc/document_observer.h"
#include "doc/documents_observer.h"
#include "app/document.h"
#include "app/document_undo.h"
#include "app/document_undo_observer.h"
#include "app/commands/command.h"

#include <algorithm>
#include <map>
#include <unordered_set>
#include <vector>

namespace app {
namespace {

struct Listener {
  int id = 0;
  std::string script; // owning env key (AppScripting::getFileName at :on)
  std::string kind;
  doc::Document* doc = nullptr; // change listeners only
  JSON::Value callback;
  int lastChangeGen = -1;
};

struct PendingEvent {
  int listenerId = 0;
  JSON::Value args;
  int gen = 0;
};

// one shared hub for UI context, preferences and open documents.
// registrations end when the listeners end; clearAll() drops the rest.
struct Hub : doc::ContextObserver,
             doc::DocumentsObserver,
             doc::DocumentObserver,
             app::DocumentUndoObserver {
  std::vector<Listener> listeners;
  std::vector<PendingEvent> pending;
  std::map<app::DocumentUndo*, doc::Document*> undoOwners;
  int nextId = 1;
  int undoDepth = 0;
  int toolStrokes = 0;
  int flushGen = 0;
  int undoAbsorbGen = -1;
  bool delivering = false;
  std::unordered_set<int> deliveredThisFlush;
  bool initialized = false;

  // held so the slots stay connected (obs::connection RAII).
  obs::connection fgConn;
  obs::connection bgConn;
  obs::connection beforeCmdConn;
  obs::connection afterCmdConn;

  static Hub& instance() {
    static Hub hub;
    return hub;
  }

  void ensureInit() {
    if (initialized)
      return;
    auto* ctx = UIContext::instance();
    if (!ctx)
      return;
    initialized = true;
    ctx->addObserver(this);
    ctx->documents().addObserver(this);
    for (doc::Document* doc : ctx->documents())
      observeDocument(doc);
    fgConn = Preferences::instance().colorBar.fgColor.AfterChange.connect(
        [this](const app::Color&) { queueKind("fgcolorchange", JSON::Value{}); });
    bgConn = Preferences::instance().colorBar.bgColor.AfterChange.connect(
        [this](const app::Color&) { queueKind("bgcolorchange", JSON::Value{}); });
    beforeCmdConn = ctx->BeforeCommandExecution.connect([this](CommandExecutionEvent& ev) {
      std::string name = ev.command() ? ev.command()->id() : std::string{};
      if (name == "Undo" || name == "Redo")
        ++undoDepth;
      JSON::Value args;
      args.object()["name"] = name;
      queueKind("beforecommand", args);
    });
    afterCmdConn = ctx->AfterCommandExecution.connect([this](CommandExecutionEvent& ev) {
      std::string name = ev.command() ? ev.command()->id() : std::string{};
      JSON::Value args;
      args.object()["name"] = name;
      queueKind("aftercommand", args);
      if ((name == "Undo" || name == "Redo") && undoDepth > 0)
        --undoDepth;
    });
  }

  // delivery carries current flush gen, queued outside delivery carries next gen
  int queueGen() const { return delivering ? flushGen : flushGen + 1; }

  void queueKind(const std::string& kind, JSON::Value args) {
    for (auto& l : listeners)
      if (l.kind == kind && !l.doc)
        pending.push_back({l.id, args, queueGen()});
  }

  void queueChange(doc::Document* doc, bool fromUndo, bool fromUndoAdd = false) {
    // handler writes echo back to listeners that already ran: drop here
    JSON::Value args;
    bool built = false;
    for (auto& l : listeners) {
      if (l.kind != "change" || l.doc != doc)
        continue;
      if (delivering && deliveredThisFlush.count(l.id))
        continue;
      if (!built) {
        args.object()["fromUndo"] = JSON::Value{fromUndo};
        built = true;
      }
      // undo adds right after a forced flush are that same change, tag with the flush gen
      int gen = (fromUndoAdd && undoAbsorbGen == flushGen) ? flushGen : queueGen();
      pending.push_back({l.id, args, gen});
    }
  }

  void observeDocument(doc::Document* doc) {
    doc->addObserver(this);
    auto* appDoc = static_cast<app::Document*>(doc);
    appDoc->undoHistory()->addObserver(this);
    undoOwners[appDoc->undoHistory()] = doc;
  }

  // doc::DocumentsObserver
  void onAddDocument(doc::Document* doc) override {
    observeDocument(doc);
  }
  void onRemoveDocument(doc::Document* doc) override {
    listeners.erase(std::remove_if(listeners.begin(), listeners.end(),
                                   [doc](const Listener& l) { return l.doc == doc; }),
                    listeners.end());
    auto* appDoc = static_cast<app::Document*>(doc);
    undoOwners.erase(appDoc->undoHistory());
    // pending items for dead listeners are dropped at flush.
  }

  // app::DocumentUndoObserver undo and redo always report fromUndo
  void onAddUndoState(app::DocumentUndo* history) override {
    auto it = undoOwners.find(history);
    if (it != undoOwners.end())
      queueChange(it->second, undoDepth > 0, true);
  }
  void onAfterUndo(app::DocumentUndo* history) override {
    auto it = undoOwners.find(history);
    if (it != undoOwners.end())
      queueChange(it->second, true);
  }
  void onAfterRedo(app::DocumentUndo* history) override {
    auto it = undoOwners.find(history);
    if (it != undoOwners.end())
      queueChange(it->second, true);
  }
  void onClearRedo(app::DocumentUndo*) override {}

  // doc::DocumentObserver content changes
  // preview changes no real pixels, never queue
  void onSpritePixelsModified(doc::DocumentEvent& ev) override { if (!ev.preview()) queueChange(ev.document(), undoDepth > 0); }
  void onAddCel(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onRemoveCel(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onCelMoved(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onCelPositionChanged(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onAddLayer(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onAfterRemoveLayer(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onLayerRestacked(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }
  void onSpriteSizeChanged(doc::DocumentEvent& ev) override { queueChange(ev.document(), undoDepth > 0); }

  // doc::ContextObserver
  void onActiveSiteChange(const doc::Site&) override {
    queueKind("sitechange", JSON::Value{});
  }
};

bool isAppKind(const std::string& kind) {
  return kind == "sitechange" || kind == "fgcolorchange" || kind == "bgcolorchange" ||
         kind == "beforecommand" || kind == "aftercommand";
}

} // namespace

int ScriptEvents::addListener(const std::string& script, const std::string& kind,
                              doc::Document* doc, script::Value callback) {
  if (!callback.isFunction())
    throw std::runtime_error{"events:on: callback must be a function"};
  if (doc) {
    if (kind != "change")
      throw std::runtime_error{"sprite.events only supports 'change', got '" + kind + "'"};
  } else if (!isAppKind(kind)) {
    throw std::runtime_error{"app.events: unknown event '" + kind + "'"};
  }
  Hub::instance().ensureInit();
  int id = Hub::instance().nextId++;
  Hub::instance().listeners.push_back({id, script, kind, doc, callback});
  return id;
}

bool ScriptEvents::removeListener(int id) {
  auto& listeners = Hub::instance().listeners;
  auto it = std::find_if(listeners.begin(), listeners.end(),
                         [id](const Listener& l) { return l.id == id; });
  if (it == listeners.end())
    return false;
  listeners.erase(it);
  return true;
}

void ScriptEvents::setToolStrokeActive(bool active) {
  auto& hub = Hub::instance();
  hub.toolStrokes += active ? 1 : -1;
  if (hub.toolStrokes < 0)
    hub.toolStrokes = 0;
}

void ScriptEvents::removeScriptListeners(const std::string& script) {
  auto& hub = Hub::instance();
  hub.listeners.erase(std::remove_if(hub.listeners.begin(), hub.listeners.end(),
                                    [&script](const Listener& l) { return l.script == script; }),
                      hub.listeners.end());
}

void ScriptEvents::clearAll() {
  Hub::instance().listeners.clear();
  Hub::instance().pending.clear();
  Hub::instance().undoDepth = 0;
}

void ScriptEvents::flush(bool force) {
  auto& hub = Hub::instance();
  if (hub.pending.empty())
    return;
  // never deliver content changes during a stroke
  // replacing the active cel corrupts tool loop finalization
  bool deferChange = hub.toolStrokes > 0;
  if (!deferChange && app::current_editor) {
    auto state = app::current_editor->getState();
    deferChange = !state || typeid(*state) != typeid(app::StandbyState);
  }
  std::vector<PendingEvent> due;
  std::vector<PendingEvent> held;
  due.swap(hub.pending);
  ++hub.flushGen;
  if (force)
    hub.undoAbsorbGen = hub.flushGen;
  hub.delivering = true;
  hub.deliveredThisFlush.clear();
  // coalescing: one run per listener per flush, repeats diff identical states
  std::unordered_set<int> synced;
  for (auto& ev : due) {
    auto it = std::find_if(hub.listeners.begin(), hub.listeners.end(),
                           [&ev](const Listener& l) { return l.id == ev.listenerId; });
    if (it == hub.listeners.end())
      continue; // unsubscribed (or env torn down) since queued
    const int listenerId = it->id;
    const bool isChange = it->kind == "change";
    if (isChange) {
      if (deferChange && !force) {
        held.push_back(std::move(ev));
        continue;
      }
      if (synced.count(listenerId)) {
        continue;
      }
      // own writes from the flush where this listener last ran
      if (ev.gen == it->lastChangeGen) {
        continue;
      }
    }
    JSON::Array args;
    args.push_back(ev.args);
    bool ok = false;
    try {
      JSON::Value ret = it->callback(args);
      if (ret.isObject()) {
        auto& obj = ret.object();
        if (obj.contains("exception") && obj["exception"].isString()) {
          AppScripting::consolePrint(obj["exception"].string());
          ok = false;
        } else {
          ok = true;
        }
      } else {
        ok = true;
      }
    } catch (const std::exception& e) {
      AppScripting::consolePrint(e.what());
    }
    if (ok && isChange) {
      synced.insert(listenerId);
      hub.deliveredThisFlush.insert(listenerId);
      // callback may have added listeners, find again before mutating
      auto it2 = std::find_if(hub.listeners.begin(), hub.listeners.end(),
                              [listenerId](const Listener& l) { return l.id == listenerId; });
      if (it2 != hub.listeners.end())
        it2->lastChangeGen = hub.flushGen;
    }
  }
  hub.delivering = false;
  hub.deliveredThisFlush.clear();
  for (auto& ev : held)
    hub.pending.push_back(std::move(ev));
}

} // namespace app
