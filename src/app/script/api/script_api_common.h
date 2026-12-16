// LibreSprite
// Copyright (C) 2023-2026 LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

// Shared helpers for the delta `Extension`-based script API
//
// The old V8/Duktape engine wrapped doc objects with `getScriptObject(ptr)`
// and resolved `self` via `handle<T>()`. The delta engine instead keeps a
// `std::shared_ptr<void>` per JS wrapper and passes the raw pointer as `self`.
// Doc objects are owned by the document model (not by us), so we wrap them in
// a no-op-deleter shared_ptr: the wrapper "keeps a reference" without taking
// ownership. If the document is destroyed, a stale JS object calling a method
// is UB

#pragma once

#include <map>
#include <memory>

#include "app/color.h"
#include "app/document.h"
#include "app/script/app_scripting.h"
#include "app/transaction.h"
#include "app/ui_context.h"
#include "doc/color.h"
#include "doc/frame.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/mask.h"
#include "doc/pixel_format.h"
#include "doc/site.h"
#include "doc/sprite.h"

namespace script_api {

  // lua scripts use aseprite frame numbers (1-based); js keeps the
  // delta convention (0-based). convert at the api boundary only.
  inline bool luaFrameNumbers() {
    return app::AppScripting::currentLanguage() == "lua";
  }
  inline int frameFromScript(double v) {
    int f = (int)v;
    return luaFrameNumbers() ? f - 1 : f;
  }
  inline double frameToScript(int f) {
    return (double)(luaFrameNumbers() ? f + 1 : f);
  }

  // Stateless marker "sites" for proxy classes whose methods re-resolve the
  // active document on every access (instead of capturing a snapshot).
  struct SpriteSite {};
  // one shared instance so layer.parent == layer.sprite comparisons hold.
  inline std::shared_ptr<SpriteSite> sharedSpriteSite() {
    static std::shared_ptr<SpriteSite> site = std::make_shared<SpriteSite>();
    return site;
  }
  // null mask = live document mask; set = detached Selection() working copy.
  struct SelectionSite {
    std::shared_ptr<doc::Mask> mask;
  };
  struct PixelColorSite {};

  // image handles store the object id and resolve on every access.
  // a destroyed id is a clean script error, not a crash.
  struct ImageSite {
    doc::Site site;
    doc::ImageRef owned;
    doc::ObjectId imageId = doc::NullId;

    doc::Image* image() const {
      if (owned)
        return owned.get();
      if (imageId != doc::NullId)
        return doc::get<doc::Image>(imageId);
      return site.image();
    }
    std::shared_ptr<const doc::Cel> cel() const { return site.cel(); }
    bool isDetached() const { return !site.cel(); }
  };

  // joins the running app.transaction() scope when bound to this document;
  // otherwise makes the document active and owns one tx per call.
  struct DocumentTx {
    std::unique_ptr<app::Transaction> owned;
    app::Transaction* tx = nullptr;

    explicit DocumentTx(app::Document* doc) {
      if (!doc)
        throw std::runtime_error{"No document for this operation"};
      app::Transaction* external = app::AppScripting::activeTransaction();
      if (external && app::AppScripting::activeTransactionDocument() != doc)
        throw std::runtime_error{
          "the image's document is not the document the script's "
          "transaction scope is bound to"};
      if (external) {
        tx = external;
      } else {
        auto* ctx = app::UIContext::instance();
        if (!ctx)
          throw std::runtime_error{"No UI context is available"};
        ctx->setActiveDocument(doc);
        owned.reset(new app::Transaction(ctx, "Script Execution", app::ModifyDocument));
        tx = owned.get();
      }
    }

    void commit() {
      if (owned) {
        tx->commit();
        owned.reset();
      }
    }
  };

  // cel and layer handles store the object id and resolve on every access.
  // a deleted object is a clean script error instead of a crash.
  struct CelHandle { doc::ObjectId id; };
  struct LayerHandle { doc::ObjectId id; };
  inline doc::Cel* resolveCel(const CelHandle& h) {
    doc::Cel* cel = doc::get<doc::Cel>(h.id);
    if (!cel)
      throw std::runtime_error{"Tried to access a deleted 'Cel'"};
    return cel;
  }
  inline doc::Layer* resolveLayer(const LayerHandle& h) {
    doc::Layer* layer = doc::get<doc::Layer>(h.id);
    if (!layer)
      throw std::runtime_error{"Tried to access a deleted 'Layer'"};
    return layer;
  }
  // owning reference for tx calls (see resolveCelRef below).
  inline std::shared_ptr<CelHandle> wrapCel(doc::Cel* cel) {
    return std::make_shared<CelHandle>(CelHandle{cel->id()});
  }
  // one handle per layer id so repeated wraps yield the same script
  // object and == compares by identity; weak so dead layers fade out.
  inline std::shared_ptr<LayerHandle> wrapLayer(doc::Layer* layer) {
    static std::map<doc::ObjectId, std::weak_ptr<LayerHandle>> cache;
    auto& slot = cache[layer->id()];
    if (auto live = slot.lock())
      return live;
    auto handle = std::make_shared<LayerHandle>(LayerHandle{layer->id()});
    slot = handle;
    return handle;
  }

  // wrap a raw pointer in a shared_ptr with an empty deleter;
  // rules out undoable commands (dangles on destroy).
  template<typename T>
  std::shared_ptr<T> wrap(T* p) {
    return std::shared_ptr<T>(p, [](T*) {});
  }

  // find a live object by raw pointer (pointer compare only, safe on dead
  // objects). returns the owning cel, the live layer, or null.
  inline std::shared_ptr<doc::Cel> findLiveCel(doc::Sprite* sprite, doc::Cel* raw) {
    if (!sprite || !raw)
      return nullptr;
    for (doc::LayerIndex i(0); i < sprite->countLayers(); ++i) {
      doc::Layer* layer = sprite->indexToLayer(i);
      if (!layer || !layer->isImage())
        continue;
      auto* imgLayer = static_cast<doc::LayerImage*>(layer);
      for (doc::frame_t f(0); f < sprite->totalFrames(); ++f) {
        auto cel = imgLayer->cel(f);
        if (cel && cel.get() == raw)
          return cel;
      }
    }
    return nullptr;
  }

  inline doc::Layer* findLiveLayer(doc::Sprite* sprite, doc::Layer* raw) {
    if (!sprite || !raw)
      return nullptr;
    for (doc::LayerIndex i(0); i < sprite->countLayers(); ++i) {
      doc::Layer* layer = sprite->indexToLayer(i);
      if (layer == raw)
        return layer;
      if (layer && layer->isFolder()) {
        auto* folder = static_cast<doc::LayerFolder*>(layer);
        for (doc::Layer* child : folder->getLayersList())
          if (child == raw)
            return child;
      }
    }
    return nullptr;
  }

  inline std::shared_ptr<doc::Cel> resolveCelRef(const CelHandle& h) {
    doc::Cel* raw = resolveCel(h);
    doc::Sprite* spr = raw->sprite();
    if (auto live = findLiveCel(spr, raw))
      return live;
    throw std::runtime_error{"Tried to access a deleted 'Cel'"};
  }

  // a script color (Aseprite Lua `Color`). Wraps app::Color as a native
  // object with property access.
  struct CompatColor {
    app::Color color;
    CompatColor() = default;
    explicit CompatColor(const app::Color& c) : color{c} {}
  };

  // build a CompatColor from a color native, pixel int, or channel table; throws otherwise.
  CompatColor colorFromValue(JSON::Value& v);

  // native pixel value of a script color in the given image format.
  doc::color_t colorToPixel(const app::Color& c, doc::PixelFormat format);

  // HSL helpers (app::Color has no HSL type; computed via RGB).
  void rgbToHsl(int r, int g, int b, double& h, double& s, double& l);
  // true hsv (hue degrees, s/v in [0,1]). app::Color::getSaturation /
  // getValue report luma, so the wrapper computes HSV directly.
  void rgbToHsv(int r, int g, int b, double& h, double& s, double& v);
  app::Color hslToRgb(double h, double s, double l, int alpha);

} // namespace script_api
