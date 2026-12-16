// LibreSprite
// Copyright (C) 2015-2016  David Capello
// Copyright (C) 2023-2026 LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "app/script/api/script_api_common.h"
#include "app/script/api/widget_script.h"

#include "app/app.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/document.h"
#include "app/commands/command.h"
#include "app/modules/editors.h"
#include "app/pref/preferences.h"
#include "app/tools/tool.h"
#include "app/tools/tool_box.h"
#include "doc/layer.h"
#include "app/script/app_scripting.h"
#include "app/script/script_events.h"
#include "app/script/script_permissions.h"
#include "app/ui/editor/editor.h"
#include "app/ui/timeline.h"
#include "app/ui_context.h"
#include "app/util/freetype_utils.h"
#include "base/launcher.h"
#include "doc/document.h"
#include "doc/site.h"
#include "she/she.h"
#include "ui/alert.h"
#include "ui/manager.h"

#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

class AppObject {
public:
  static app::Document* activeDocument() {
    return app::UIContext::instance()->activeDocument();
  }
};

class AppExtension : public Extension {
public:
  AppExtension() {
    auto& clazz = addClass<void, AppObject>("App");
    clazz.setConstructor() = []() -> std::shared_ptr<AppObject> {
      return std::make_shared<AppObject>();
    };

    clazz.addGetter("activeFrameNumber") = [](AppObject&) -> JSON::Value {
      if (!app::current_editor)
        return (double)0;
      return (double)app::current_editor->getSite().frame();
    };

    clazz.addGetter("activeLayerNumber") = [](AppObject&) -> JSON::Value {
      if (!app::current_editor)
        return (double)0;
      return (double)static_cast<int>(app::current_editor->getSite().layerIndex());
    };

    // The wrapper re-resolves its site's image on every call (see ImageSite):
    // a stroke's cel trim or a canvas resize may replace the image object.
    clazz.addGetter("activeImage") = [](AppObject&) -> JSON::Value {
      if (!app::current_editor)
        return JSON::Value{JSON::Special::Null};
      auto site = app::current_editor->getSite();
      if (!site.image())
        return JSON::Value{JSON::Special::Null};
      auto imgSite = std::make_shared<script_api::ImageSite>(site);
      imgSite->imageId = site.image()->id();
      return JSON::makeNative(imgSite);
    };

    // the SpriteSite proxy resolves the active document on every access, so one shared
    // stateless instance keeps Lua == stable across accesses.
    clazz.addGetter("activeSprite") = [](AppObject&) -> JSON::Value {
      if (!AppObject::activeDocument())
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::sharedSpriteSite());
    };

    clazz.addGetter("activeDocument") = [](AppObject&) -> JSON::Value {
      auto* doc = AppObject::activeDocument();
      if (!doc)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::wrap<doc::Document>(doc));
    };

    clazz.addGetter("activeCel") = [](AppObject&) -> JSON::Value {
      if (!app::current_editor)
        return JSON::Value{JSON::Special::Null};
      auto cel = app::current_editor->getSite().cel();
      if (!cel)
        return JSON::Value{JSON::Special::Null};
      // id handle resolved on every access, never a dangling raw pointer.
      return JSON::makeNative(script_api::wrapCel(const_cast<doc::Cel*>(cel.get())));
    };

    clazz.addGetter("activeLayer") = [](AppObject&) -> JSON::Value {
      if (!app::current_editor)
        return JSON::Value{JSON::Special::Null};
      doc::Layer* layer =
          const_cast<doc::Layer*>(app::current_editor->getSite().layer());
      if (!layer)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::wrapLayer(layer));
    };
    clazz.addSetter("activeLayer") = [](AppObject&, JSON::Value& v) {
      if (!app::current_editor || !v.isNative())
        return;
      auto& [ptr, type] = v.native();
      auto* sprite = app::current_editor->getSite().sprite();
      if (type != typeid(script_api::LayerHandle) || !ptr || !sprite)
        return;
      doc::Layer* live = script_api::resolveLayer(
          *static_cast<script_api::LayerHandle*>(ptr.get()));
      if (live)
        app::current_editor->setLayer(live);
    };

    clazz.addGetter("activeFrame") = [](AppObject&) -> JSON::Value {
      JSON::Value frame;
      int current = app::current_editor
                        ? (int)app::current_editor->getSite().frame()
                        : 0;
      frame.object()["frameNumber"] = script_api::frameToScript(current);
      return frame;
    };

    // alert{table} returns the clicked index from one, zero when dismissed.
    clazz.addMethod("alert") = [](AppObject&, JSON::Value& arg) -> JSON::Value {
      // headless runs have no one to click: pretend the first button won.
      if (!ui::Manager::getDefault() || app::App::instance()->isHeadless())
        return 1.0;
      std::string title;
      std::string text;
      std::vector<std::string> buttons;
      if (arg.isObject()) {
        auto& obj = arg.object();
        auto field = [&obj](const char* key) {
          auto it = obj.find(key);
          return (it != obj.end() && it->second.isString()) ? it->second.string()
                                                           : std::string{};
        };
        title = field("title");
        text = field("text");
        auto it = obj.find("buttons");
        if (it != obj.end() && it->second.isArray())
          for (auto& b : it->second.array())
            buttons.push_back(b.isString() ? b.string() : b.toString());
      }
      else {
        text = arg.isString() ? arg.string() : arg.toString();
      }
      if (buttons.empty())
        buttons.push_back("OK");
      // alert format: title<<body||&Button1||&Button2.
      std::string format;
      if (!title.empty())
        format += title + "<<";
      format += text;
      for (auto& b : buttons)
        format += "||&" + b;
      int ret = ui::Alert::show("%s", format.c_str());
      return (double)ret;
    };

    clazz.addGetter("tool") = [](AppObject&) -> JSON::Value {
      JSON::Value tool;
      auto* active = app::App::instance()->activeTool();
      tool.object()["id"] = active ? active->getId() : std::string{};
      return tool;
    };

    clazz.addGetter("fgColor") = [](AppObject&) -> JSON::Value {
      return JSON::makeNative(std::make_shared<script_api::CompatColor>(
          app::Preferences::instance().colorBar.fgColor()));
    };
    clazz.addSetter("fgColor") = [](AppObject&, JSON::Value& v) {
      try {
        app::Preferences::instance().colorBar.fgColor(
            script_api::colorFromValue(v).color);
      } catch (...) {
      }
    };

    clazz.addGetter("bgColor") = [](AppObject&) -> JSON::Value {
      return JSON::makeNative(std::make_shared<script_api::CompatColor>(
          app::Preferences::instance().colorBar.bgColor()));
    };
    clazz.addSetter("bgColor") = [](AppObject&, JSON::Value& v) {
      try {
        app::Preferences::instance().colorBar.bgColor(
            script_api::colorFromValue(v).color);
      } catch (...) {
      }
    };

    clazz.addGetter("apiVersion") = [](AppObject&) -> JSON::Value {
      return 22.0;
    };

    clazz.addGetter("events") = [](AppObject&) -> JSON::Value {
      return JSON::makeNative(std::make_shared<app::EventsBinding>());
    };

    clazz.addGetter("preferences") = [](AppObject&) -> JSON::Value {
      JSON::Value prefs;
      auto& o = prefs.object();
      o["general"].object()["ui_scale"] =
          (double)app::Preferences::instance().experimental.uiScale();
      auto toolFn = std::make_shared<JSON::Function>([](const JSON::Array& args) -> JSON::Value {
        JSON::Value toolPref;
        std::string id;
        if (!args.empty()) {
          JSON::Value idVal = args[0]; // mutable copy (accessors mutate)
          if (idVal.isString())
            id = idVal.string();
        }
        auto* tool = app::App::instance()->toolBox()->getToolById(id);
        int size = 1;
        if (tool)
          size = app::Preferences::instance().tool(tool).brush.size();
        toolPref.object()["brush"].object()["size"] = (double)size;
        return toolPref;
      });
      o["tool"] = JSON::FunctionRef{toolFn};
      return prefs;
    };

    clazz.addMethod("undo") = [](AppObject&) -> JSON::Value {
      auto* ctx = app::UIContext::instance();
      if (!ctx)
        return JSON::Value{false};
      auto* undo =
          app::CommandsModule::instance()->getCommandByName(app::CommandId::Undo);
      if (!undo || !undo->isEnabled(ctx))
        return JSON::Value{false};
      ctx->executeCommand(undo);
      return JSON::Value{true};
    };

    clazz.addMethod("refresh") = [](AppObject&) -> JSON::Value {
      ui::Manager::getDefault()->invalidate();
      return JSON::Value{JSON::Special::Undefined};
    };

    clazz.addMethod("transaction") = [](AppObject&, JSON::Value& a,
                                          JSON::Value& b) -> JSON::Value {
      JSON::Value* fn = nullptr;
      if (a.isFunction())
        fn = &a;
      else if (b.isFunction())
        fn = &b;
      if (!fn)
        throw std::runtime_error{"app.transaction: function expected"};
      std::string key = app::AppScripting::enterTransaction();
      bool commit = false;
      try {
        JSON::Array args;
        JSON::Value ret = (*fn)(args);
        if (ret.isObject()) {
          auto& obj = ret.object();
          auto it = obj.find("exception");
          if (it != obj.end() && it->second.isString())
            throw std::runtime_error{it->second.string()};
        }
        commit = true;
        app::AppScripting::leaveTransaction(key, true);
        return ret;
      } catch (...) {
        if (!commit)
          app::AppScripting::leaveTransaction(key, false);
        throw;
      }
    };

    // timeline range cels, falling back to the active cel with no range.
    clazz.addGetter("range") = [](AppObject&) -> JSON::Value {
      auto cels = std::make_shared<JSON::Array>();
      auto* timeline =
          app::App::instance() ? app::App::instance()->timeline() : nullptr;
      if (timeline) {
        if (auto* doc = AppObject::activeDocument()) {
          if (doc::Sprite* sprite = doc->sprite()) {
            auto range = timeline->range();
            if (range.enabled()) {
              for (int i = (int)range.layerBegin(); i <= (int)range.layerEnd(); ++i) {
                doc::Layer* layer = sprite->indexToLayer((doc::LayerIndex)i);
                if (!layer)
                  continue;
                for (doc::frame_t f = range.frameBegin(); f <= range.frameEnd(); ++f) {
                  if (std::shared_ptr<doc::Cel> cel = layer->cel(f))
                    cels->push_back(JSON::makeNative(script_api::wrapCel(cel.get())));
                }
              }
            }
          }
        }
      }
      if (cels->empty() && app::current_editor) {
        auto site = app::current_editor->getSite();
        if (site.cel())
          cels->push_back(
              JSON::makeNative(script_api::wrapCel(const_cast<doc::Cel*>(site.cel().get()))));
      }
      return JSON::makeObject(
          {{"cels", JSON::Value{cels}}, {"isEmpty", cels->empty()}});
    };

    clazz.addGetter("version") = [](AppObject&) -> JSON::Value {
      return std::string{VERSION};
    };

    clazz.addGetter("platform") = [](AppObject&) -> JSON::Value {
      #ifdef EMSCRIPTEN
      return std::string{"emscripten"};
      #elif defined(_WIN32)
      return std::string{"windows"};
      #elif defined(__APPLE__)
      return std::string{"macos"};
      #elif defined(ANDROID)
      return std::string{"android"};
      #else
      return std::string{"linux"};
      #endif
    };

    clazz.addGetter("isHeadless") = [](AppObject&) -> JSON::Value {
      return JSON::Value{app::App::instance()->isHeadless()};
    };

    clazz.addMethod("open") = [](AppObject&, const std::string& fn) -> JSON::Value {
      if (fn.empty())
        return JSON::Value{JSON::Special::Null};
      auto* ctx = app::UIContext::instance();
      auto* oldDoc = ctx->activeDocument();
      auto* openCmd = app::CommandsModule::instance()->getCommandByName(app::CommandId::OpenFile);
      app::Params params;
      params.set("filename", fn.c_str());
      ctx->executeCommand(openCmd, params);
      auto* newDoc = ctx->activeDocument();
      if (newDoc == oldDoc)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::wrap<doc::Document>(newDoc));
    };

    // A script-controlled target is an RCE risk; it is gated on the
    // per-script, user-approved app.launch permission (the same grant
    // covers child_process.spawn/exec).
    clazz.addMethod("launch") = [](AppObject&, const std::string& cmd) -> JSON::Value {
      if (!app::ScriptPermissions::check(app::ScriptPermissions::kAppLaunch)) {
        app::AppScripting::consolePrint(app::ScriptPermissions::denyMessage(app::ScriptPermissions::kAppLaunch));
        return JSON::Value{false};
      }
      return base::launcher::open_file(cmd);
    };

    clazz.addMethod("redraw") = [](AppObject&) -> JSON::Value {
      ui::Manager::getDefault()->invalidate();
      return JSON::Value{JSON::Special::Undefined};
    };

    // takeScreenshot(filename) -> saves the whole UI (the display surface,
    // which also contains the dialogs) as a PNG. Returns false when there
    // is no display (no ui::Manager). Headless runs capture the virtual
    // surface of the dummy video driver.
    clazz.addMethod("takeScreenshot") = [](AppObject&, const std::string& fileName) -> JSON::Value {
      auto* mgr = ui::Manager::getDefault();
      if (!mgr || !mgr->getDisplay())
        return false;
      she::Surface* src = mgr->getDisplay()->getSurface();
      if (!src || src->width() <= 0 || src->height() <= 0)
        return false;

      auto surface = std::shared_ptr<she::Surface>(
        she::instance()->createRgbaSurface(src->width(), src->height()),
        [](she::Surface* s) { s->dispose(); });
      if (!surface)
        return false;

      src->blitTo(surface.get(), 0, 0, 0, 0, src->width(), src->height());

      auto png = she::instance()->encodeSurfaceAsPNG(surface.get());
      if (png.empty())
        throw std::runtime_error{"Failed to encode screenshot as PNG"};

      std::ofstream file(fileName, std::ios::binary | std::ios::trunc);
      if (!file.good())
        throw std::runtime_error{"Unable to open file for writing: " + fileName};
      file.write(reinterpret_cast<const char*>(png.data()),
                 static_cast<std::streamsize>(png.size()));
      if (!file.good())
        throw std::runtime_error{"Failed while writing file: " + fileName};
      return true;
    };

    // createDialog() -> a new Dialog object. The dialog is built (grid layout
    // + openWindow) after the current eval finishes (see DialogObject).
    // Requires a ui::Manager: headless --batch/--shell runs create one on
    // the dummy video driver (the dialog is painted into the virtual
    // surface), so it returns null only when no manager exists at all.
    clazz.addMethod("createDialog") = [](AppObject&, const std::string& id) -> JSON::Value {
      if (!ui::Manager::getDefault())
        return JSON::Value{JSON::Special::Null};

      auto dobj = std::make_shared<DialogObject>();
      if (!id.empty())
          dobj->dialog()->setId(id.c_str());

      return JSON::makeNative(dobj);
    };

    // listFonts() -> the .ttf/.otf files in the system font
    // directories (the same set the GUI's font picker lists), as
    // absolute paths. Empty array when none are found. Pass a path
    // to tools.text's font option.
    clazz.addMethod("listFonts") = [](AppObject&) -> JSON::Value {
      JSON::Value arr;
      auto& a = arr.array();
      for (const auto& path : app::list_system_fonts())
        a.push_back(JSON::Value{path});
      return arr;
    };

    // app.critical support (the JS glue is in the boot script below):
    // __criticalEnter() increments the calling script's env critical
    // counter and returns the env key to pass to __criticalLeave() (""
    // when no script token is active: a no-op). While the counter is > 0
    // a re-run of the script is refused (the env is not torn down), so an
    // async continuation of the script cannot outlive its env.
    addFunction("__criticalEnter") = []() -> JSON::Value {
      return app::AppScripting::enterCritical();
    };

    addFunction("__criticalLeave") = [](const std::string& file) -> JSON::Value {
      app::AppScripting::leaveCritical(file);
      return JSON::Value{JSON::Special::Undefined};
    };

    // app.transaction support (the JS glue is in the boot script below):
    // __transactionEnter() opens the calling script's transaction scope
    // (or joins the outer one when nested) and returns the env key to
    // pass to __transactionLeave() ("" when no script env is active: a
    // no-op). While the scope is open, the script's tools.* calls join
    // its transaction, so the group commits as one undo step. The scope
    // also holds the env's critical counter, so a re-run of the script
    // is refused while it is open (the env is not torn down), as with
    // app.critical.
    addFunction("__transactionEnter") = []() -> JSON::Value {
      return app::AppScripting::enterTransaction();
    };

    addFunction("__transactionLeave") = [](const std::string& file, bool commit) -> JSON::Value {
      app::AppScripting::leaveTransaction(file, commit);
      return JSON::Value{JSON::Special::Undefined};
    };
  }

  std::string init(const std::string& language, JSON::Value&) override {
    if (language == "lua")
      return R"(
      app = App.new()
      app.pixelColor = PixelColor.new()
      -- Aseprite calls these dot style with no self; wrap the methods.
      do
        local _app = app
        local _undo, _refresh, _alert = app.undo, app.refresh, app.alert
        app.undo = function() return _undo(_app) end
        app.refresh = function() return _refresh(_app) end
        app.alert = function(...) return _alert(_app, ...) end
      end
      -- same for app.pixelColor: detached captures carry no receiver,
      -- so bind once; detached, dot and colon calls then work.
      do
        local _pc = app.pixelColor
        app.pixelColor = {
          rgba = function(...) return _pc:rgba(...) end,
          rgbaR = function(...) return _pc:rgbaR(...) end,
          rgbaG = function(...) return _pc:rgbaG(...) end,
          rgbaB = function(...) return _pc:rgbaB(...) end,
          rgbaA = function(...) return _pc:rgbaA(...) end,
          graya = function(...) return _pc:graya(...) end,
          grayaV = function(...) return _pc:grayaV(...) end,
          grayaA = function(...) return _pc:grayaA(...) end,
        }
      end
      -- Aseprite's Color (the "Color" global is the dialog color button
      -- widget; the value type registers as ScriptColor).
      Color = ScriptColor
      -- Aseprite's declarative Dialog (the "Dialog" global is the
      -- imperative JS dialog class; the Lua builder is LuaDialog).
      Dialog = LuaDialog
      -- Aseprite ColorMode values (pixel format ordinals; TILEMAP is a
      -- sentinel: this fork has no tilemap layers).
      ColorMode = { RGB = 0, GRAYSCALE = 1, INDEXED = 2, BITMAP = 3, TILEMAP = -1 }
      -- Aseprite enum tables used by declarative dialogs and canvases.
      Align = { LEFT = 0, CENTER = 1, RIGHT = 2 }
      MouseButton = { LEFT = 1, MIDDLE = 2, RIGHT = 3 }
      -- Aseprite app.fs subset (sync; lua has no Promise layer here).
      app.fs = {
        joinPath = function(a, b)
          if a == nil or a == "" then return b end
          if b == nil or b == "" then return a end
          if string.sub(b, 1, 1) == "/" then return b end
          return (string.gsub(a, "/+$", "")) .. "/" .. b
        end,
        userConfigPath = __userConfigPath(),
        makeAllDirectories = function(p) return __makeAllDirectories(p) end,
      }
      -- app.transaction(name?, fn): runs fn with a shared transaction so
      -- the group's writes commit as one undo step (a throwing fn rolls back).
      app.transaction = function(name, fn)
        if fn == nil then fn = name end
        if type(fn) ~= "function" then
          error("app.transaction: fn must be a function")
        end
        local key = __transactionEnter()
        local ok, err = pcall(fn)
        __transactionLeave(key, ok and true or false)
        if not ok then error(err) end
      end
      -- Aseprite Timer{interval, ontick} over the tick pump timers.
      -- interval is seconds (Aseprite convention); setInterval takes ms.
      Timer = {}
      function Timer.new(spec)
        local t = { interval = spec.interval or 1, ontick = spec.ontick, _id = nil }
        function t:start()
          if self._id == nil and self.ontick ~= nil then
            self._id = setInterval(self.ontick, math.floor(self.interval * 1000))
          end
        end
        function t:stop()
          if self._id ~= nil then
            clearInterval(self._id)
            self._id = nil
          end
        end
        return t
      end
      setmetatable(Timer, { __call = function(_, spec) return Timer.new(spec) end })
    )";
    if (language != "js")
      return "";
    return R"(
      globalThis.app = new App();
      // Lazily expose the pixelColor / command globals as sub-objects (the
      // same instances as the top-level globals). Resolved on access so the
      // order in which the other extensions' boot scripts run doesn't matter.
      Object.defineProperty(app, "pixelColor", {
        configurable: true, get: function() { return globalThis.pixelColor; }
      });
      Object.defineProperty(app, "command", {
        configurable: true, get: function() { return globalThis.command; }
      });
      Object.defineProperty(app, "tools", {
        configurable: true, get: function() { return globalThis.tools; }
      });
      // Yield to the event loop: a Promise resolved on the next tick (the
      // timer extension fires it). Scripts use `await app.yield()`.
      app.yield = function() {
        return new Promise(function(resolve) { setTimeout(resolve, 0); });
      };
      // Run fn (sync or async) with the env protected from teardown: while
      // fn runs - including any async work it awaits - a re-run of the
      // script is refused and the env is not torn down, so an async
      // continuation cannot outlive its env. Returns fn's result (a
      // Promise when fn is async), so callers can `await app.critical(...)`.
      app.critical = function(fn) {
        if (typeof fn !== "function")
          throw new TypeError("app.critical: fn must be a function");
        const key = __criticalEnter();
        let result;
        try {
          result = fn();
        } catch (err) {
          __criticalLeave(key);
          throw err;
        }
        // Async fn: hold the counter across the async window, release it on
        // settle (resolve or reject - a rejecting fn must not leave the
        // counter set). The value / rejection is passed through.
        if (key && result && typeof result.then === "function")
          return result.then(
            v => { __criticalLeave(key); return v; },
            e => { __criticalLeave(key); throw e; }
          );
        // Sync fn: the counter is only held during the call.
        __criticalLeave(key);
        return result;
      };
      // Run fn (sync or async) with a shared transaction: all tools.*
      // calls inside fn join the transaction and commit as one undo
      // step when fn settles (a throwing fn rolls the whole group back,
      // the document is exactly as before the call). Returns fn's
      // result (a Promise when fn is async), so callers can
      // `await app.transaction(...)`.
      app.transaction = function(fn) {
        if (typeof fn !== "function")
          throw new TypeError("app.transaction: fn must be a function");
        const key = __transactionEnter();
        let result;
        try {
          result = fn();
        } catch (err) {
          __transactionLeave(key, false); // abort: roll back the group
          throw err;
        }
        // Async fn: hold the scope across the async window, settle it
        // on resolve (commit) or reject (rollback). The value /
        // rejection is passed through.
        if (key && result && typeof result.then === "function")
          return result.then(
            v => { __transactionLeave(key, true); return v; },
            e => { __transactionLeave(key, false); throw e; }
          );
        // Sync fn: commit on success.
        __transactionLeave(key, true);
        return result;
      };
    )";
  }
};

static di::provide<Extension, AppExtension> appExt{"app"};
