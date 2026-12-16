// LibreSprite
// Copyright (C) 2021-2026  LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "app/script/api/script_api_common.h"

#include "app/document.h"
#include "app/document_api.h"
#include "app/transaction.h"
#include "app/ui_context.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/sprite.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

// `Layer` wraps a `doc::Layer` (a snapshot of a specific layer, obtained via
// `sprite.layer(i)`).
class LayerExtension : public Extension {
public:
  LayerExtension() {
    auto& clazz = addClass<void, script_api::LayerHandle>("Layer");
    clazz.setConstructor() = []() -> std::shared_ptr<void> {
      throw std::runtime_error{"Layer cannot be constructed directly"};
    };

    clazz.addGetter("name") = [](script_api::LayerHandle& h) -> JSON::Value {
      return std::string{script_api::resolveLayer(h)->name()};
    };
    clazz.addSetter("name") = [](script_api::LayerHandle& h, JSON::Value& v) {
      script_api::resolveLayer(h)->setName(static_cast<std::string>(v));
    };

    clazz.addGetter("isImage") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isImage();
    };
    clazz.addGetter("isGroup") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isFolder();
    };
    // children of a group folder (empty array for image layers).
    clazz.addGetter("layers") = [](script_api::LayerHandle& h) -> JSON::Value {
      JSON::Value arr;
      auto& a = arr.array();
      auto* layer = script_api::resolveLayer(h);
      if (layer->isFolder()) {
        for (auto* child : static_cast<doc::LayerFolder*>(layer)->getLayersList())
          a.push_back(JSON::makeNative(script_api::wrapLayer(child)));
      }
      return arr;
    };
    clazz.addGetter("sprite") = [](script_api::LayerHandle&) -> JSON::Value {
      return JSON::makeNative(script_api::sharedSpriteSite());
    };
    clazz.addGetter("isBackground") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isBackground();
    };
    clazz.addGetter("isTransparent") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isTransparent();
    };

    clazz.addGetter("isVisible") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isVisible();
    };
    clazz.addSetter("isVisible") = [](script_api::LayerHandle& h, JSON::Value& v) {
      script_api::resolveLayer(h)->setVisible(static_cast<bool>(v));
    };

    clazz.addGetter("isEditable") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isEditable();
    };
    clazz.addSetter("isEditable") = [](script_api::LayerHandle& h, JSON::Value& v) {
      script_api::resolveLayer(h)->setEditable(static_cast<bool>(v));
    };

    clazz.addGetter("isMovable") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isMovable();
    };
    clazz.addGetter("isContinuous") = [](script_api::LayerHandle& h) -> JSON::Value {
      return script_api::resolveLayer(h)->isContinuous();
    };
    clazz.addGetter("flags") = [](script_api::LayerHandle& h) -> JSON::Value {
      return (double)static_cast<int>(script_api::resolveLayer(h)->flags());
    };

    clazz.addGetter("celCount") = [](script_api::LayerHandle& h) -> JSON::Value {
      doc::Layer* layer = script_api::resolveLayer(h);
      if (layer->isImage())
        return (double)static_cast<doc::LayerImage*>(layer)->getCelsCount();
      return 0.0;
    };

    clazz.addMethod("cel") = [](script_api::LayerHandle& h, double i) -> JSON::Value {
      doc::Layer* layer = script_api::resolveLayer(h);
      if (!layer->isImage())
        return JSON::Value{JSON::Special::Null};
      int frame = script_api::frameFromScript(i);
      if (frame < 0)
        return JSON::Value{JSON::Special::Null};
      auto cel = static_cast<doc::LayerImage*>(layer)->cel((doc::frame_t)frame);
      if (!cel)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::wrapCel(cel.get()));
    };

    // the ASSERT in DocumentApi::addCel is debug only, so the wrapper checks
    // the preconditions and throws (surfaces as a script exception).
    clazz.addMethod("createCel") = [](script_api::LayerHandle& h, double i) -> JSON::Value {
      doc::Layer* layer = script_api::resolveLayer(h);
      if (!layer->isImage())
        throw std::runtime_error{"createCel: not an image layer"};
      auto frame = static_cast<doc::frame_t>(script_api::frameFromScript(i));
      auto* li = static_cast<doc::LayerImage*>(layer);
      auto* sprite = li->sprite();
      if (frame < 0 || frame >= sprite->totalFrames())
        throw std::runtime_error{"createCel: frame out of range"};
      if (li->cel(frame) != nullptr)
        throw std::runtime_error{"createCel: a cel already exists at this frame"};

      app::Transaction tx(app::UIContext::instance(), "Script Execution", app::ModifyDocument);
      auto* doc = static_cast<app::Document*>(sprite->document());
      doc::ImageRef image(doc::Image::create(sprite->pixelFormat(), sprite->width(), sprite->height()));
      auto cel = doc->getApi(tx).addCel(li, frame, image);
      tx.commit();
      return JSON::makeNative(script_api::wrapCel(cel.get()));
    };

    clazz.addGetter("isTilemap") = [](script_api::LayerHandle&) -> JSON::Value {
      return false; // no tilemap support.
    };

    // stackIndex: position within the parent folder, 0 = bottom (first).
    // only relative use matters; getter and setter agree on a convention.
    clazz.addGetter("stackIndex") = [](script_api::LayerHandle& h) -> JSON::Value {
      doc::Layer* layer = script_api::resolveLayer(h);
      doc::LayerFolder* parent = layer->parent();
      if (!parent)
        return 0.0;
      int i = 0;
      for (doc::Layer* sibling : parent->getLayersList()) {
        if (sibling == layer)
          return script_api::frameToScript(i);
        ++i;
      }
      return script_api::frameToScript(0);
    };
    clazz.addSetter("stackIndex") = [](script_api::LayerHandle& h, JSON::Value& v) {
      doc::Layer* live = script_api::resolveLayer(h);
      doc::LayerFolder* parent = live->parent();
      if (!parent)
        return;
      std::vector<doc::Layer*> siblings(parent->getLayersList().begin(),
                                         parent->getLayersList().end());
      siblings.erase(std::remove(siblings.begin(), siblings.end(), live), siblings.end());
      int want = script_api::frameFromScript(v.number());
      int i = std::clamp(want, 0, (int)siblings.size());
      auto* doc = static_cast<app::Document*>(live->sprite()->document());
      script_api::DocumentTx tx(doc);
      auto api = doc->getApi(*tx.tx);
      if (i >= (int)siblings.size()) {
        if (!siblings.empty())
          api.restackLayerAfter(live, siblings.back());
      } else if (i == 0) {
        api.restackLayerBefore(live, siblings.front());
      } else {
        api.restackLayerAfter(live, siblings[i - 1]);
      }
      tx.commit();
    };

    clazz.addGetter("parent") = [](script_api::LayerHandle& h) -> JSON::Value {
      auto* layer = script_api::resolveLayer(h);
      doc::LayerFolder* parent = layer->parent();
      if (!parent)
        return JSON::Value{JSON::Special::Null};
      // lua follows aseprite: a top-level layer's parent is the sprite.
      if (script_api::luaFrameNumbers() && parent == layer->sprite()->folder())
        return JSON::makeNative(script_api::sharedSpriteSite());
      return JSON::makeNative(script_api::wrapLayer(static_cast<doc::Layer*>(parent)));
    };
    clazz.addSetter("parent") = [](script_api::LayerHandle& h, JSON::Value& v) {
      if (!v.isNative())
        return; // nil (top level) or unknown: do nothing.
      doc::Layer* live = script_api::resolveLayer(h);
      auto& [ptr, type] = v.native();
      doc::LayerFolder* folder = nullptr;
      if (ptr && type == typeid(script_api::SpriteSite)) {
        // assigning the sprite moves the layer to the top level (lua).
        if (script_api::luaFrameNumbers())
          folder = live->sprite()->folder();
      }
      else if (ptr && type == typeid(script_api::LayerHandle)) {
        folder = dynamic_cast<doc::LayerFolder*>(script_api::resolveLayer(
            *static_cast<script_api::LayerHandle*>(ptr.get())));
      }
      if (folder)
        folder = static_cast<doc::LayerFolder*>(
            script_api::findLiveLayer(live->sprite(), folder));
      if (!folder || folder == live->parent())
        return;
      auto* doc = static_cast<app::Document*>(live->sprite()->document());
      script_api::DocumentTx tx(doc);
      auto api = doc->getApi(*tx.tx);
      api.removeLayer(live);
      api.addLayer(folder, live, folder->getLastLayer());
      tx.commit();
    };
  }
};

static di::provide<Extension, LayerExtension> x{"layer"};
