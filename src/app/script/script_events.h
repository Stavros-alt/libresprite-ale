// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// reactive event bus for scripts: app events plus document changes,
// with :on/:off handles and fromUndo marking.
//
// delivery is deferred to the script tick (GUI) and the headless pump;
// script writes never run inside a running handler.

#pragma once

#include <string>

#include "script/value.h"

namespace doc {
class Document;
}

namespace app {

// native behind `app.events` (doc == nullptr) and `sprite.events`
// (doc = the sprite's document); stateless, hub keyed by owning script.
struct EventsBinding {
  doc::Document* doc = nullptr;
};

class ScriptEvents {
public:
  // Registers a listener for the running script (script = env key);
  // returns the numeric handle, throws on misuse.
  static int addListener(const std::string& script, const std::string& kind,
                         doc::Document* doc, script::Value callback);
  static bool removeListener(int id);
  // Drops every listener (and queued event) of one script env.
  static void removeScriptListeners(const std::string& script);
  // Drops everything (app shutdown, before env teardown).
  static void clearAll();
  // Delivers queued events; held `change` events stay held during a stroke
  // unless forced (one forced pass at gesture end joins the open transaction).
  static void flush(bool force = false);
  // the tool loop sets this for the whole gesture so change events defer
  // until the release flush even when the editor looks idle mid stroke.
  static void setToolStrokeActive(bool active);
};

} // namespace app
