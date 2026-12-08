// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// `app.events` / `sprite.events` are stateless :on/:off handles;
// all state lives in the shared process ScriptEvents hub.

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "app/script/api/script_api_common.h"

#include "app/script/app_scripting.h"
#include "app/script/script_events.h"
#include "doc/document.h"

#include <memory>
#include <stdexcept>
#include <string>

class EventsExtension : public Extension {
public:
  EventsExtension() {
    auto& clazz = addClass<void, app::EventsBinding>("Events");
    clazz.setConstructor() = []() -> std::shared_ptr<void> {
      throw std::runtime_error{"Events cannot be constructed directly"};
    };

    clazz.addMethod("on") = [](app::EventsBinding& self, const std::string& kind,
                               JSON::Value& fn) -> JSON::Value {
      std::string script = app::AppScripting::getFileName();
      return (double)app::ScriptEvents::addListener(script, kind, self.doc, fn);
    };

    clazz.addMethod("off") = [](app::EventsBinding&, double id) -> JSON::Value {
      return JSON::Value{app::ScriptEvents::removeListener((int)id)};
    };
  }
};

static di::provide<Extension, EventsExtension> eventsExt{"events"};
