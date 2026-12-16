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

#include "app/cmd/copy_region.h"
#include "app/cmd/set_sprite_size.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/document.h"
#include "app/document_api.h"
#include "app/script/script_events.h"
#include "app/file/palette_file.h"
#include "app/transaction.h"
#include "app/ui_context.h"
#include "doc/cel.h"
#include "doc/document.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/sprite.h"
#include "gfx/point.h"
#include "gfx/rect.h"

#include <memory>
#include <stdexcept>
#include <string>

// `Sprite` is a stateless *proxy*: every access re-resolves the active
// document's sprite (mirroring the old `AppScriptObject::updateSite()`), so
// the `sprite` global always tracks the active document rather than a
// snapshot. Sub-objects (`layer`, `palette`, `cel`, `image`) are wrapped
// snapshots of the specific doc objects.
namespace {
  app::Document* activeDocument() {
    return app::UIContext::instance()->activeDocument();
  }
  doc::Sprite* activeSprite() {
    auto* doc = activeDocument();
    if (!doc)
      throw std::runtime_error{"No active document"};
    return doc->sprite();
  }
} // namespace

class SpriteExtension : public Extension {
public:
  SpriteExtension() {
    using namespace script_api;
    auto& clazz = addClass<void, SpriteSite>("Sprite");
    clazz.setConstructor() = []() -> std::shared_ptr<SpriteSite> {
      return sharedSpriteSite();
    };

    clazz.addGetter("layerCount") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->countLayers();
    };

    clazz.addGetter("totalFrames") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->totalFrames();
    };

    clazz.addGetter("filename") = [](SpriteSite&) -> JSON::Value {
      return std::string{activeSprite()->document()->filename()};
    };

    clazz.addGetter("width") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->width();
    };
    clazz.addSetter("width") = [](SpriteSite&, JSON::Value& v) {
      auto* spr = activeSprite();
      app::Transaction tx(app::UIContext::instance(), "Script Execution", app::ModifyDocument);
      tx.execute(new app::cmd::SetSpriteSize(spr, static_cast<int>(v), spr->height()));
      tx.commit();
    };

    clazz.addGetter("height") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->height();
    };
    clazz.addSetter("height") = [](SpriteSite&, JSON::Value& v) {
      auto* spr = activeSprite();
      app::Transaction tx(app::UIContext::instance(), "Script Execution", app::ModifyDocument);
      tx.execute(new app::cmd::SetSpriteSize(spr, spr->width(), static_cast<int>(v)));
      tx.commit();
    };

    clazz.addGetter("colorMode") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->pixelFormat();
    };

    // top level layers (groups included; children hang off layer.layers).
    clazz.addGetter("layers") = [](SpriteSite&) -> JSON::Value {
      JSON::Value arr;
      auto& a = arr.array();
      for (auto* layer : activeSprite()->folder()->getLayersList())
        a.push_back(JSON::makeNative(wrapLayer(layer)));
      return arr;
    };

    // plain frame descriptors with frameNumber in script language numbering.
    clazz.addGetter("frames") = [](SpriteSite&) -> JSON::Value {
      JSON::Value arr;
      auto& a = arr.array();
      int total = (int)activeSprite()->totalFrames();
      for (int i = 0; i < total; ++i) {
        JSON::Value frame;
        frame.object()["frameNumber"] = frameToScript(i);
        a.push_back(frame);
      }
      return arr;
    };

    clazz.addGetter("transparentColor") = [](SpriteSite&) -> JSON::Value {
      return (double)activeSprite()->transparentColor();
    };

    clazz.addGetter("selection") = [](SpriteSite&) -> JSON::Value {
      return JSON::makeNative(std::make_shared<SelectionSite>());
    };

    clazz.addGetter("events") = [](SpriteSite&) -> JSON::Value {
      auto binding = std::make_shared<app::EventsBinding>();
      binding->doc = activeSprite()->document();
      return JSON::makeNative(binding);
    };

    clazz.addGetter("palette") = [](SpriteSite&) -> JSON::Value {
      return JSON::makeNative(wrap(activeSprite()->palette(0)));
    };

    clazz.addMethod("layer") = [](SpriteSite&, double i) -> JSON::Value {
      auto* layer = activeSprite()->indexToLayer(doc::LayerIndex((int)i));
      if (!layer)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(wrapLayer(layer));
    };

    // In the proxy model each mutation commits its own transaction, so there
    // is no persistent transaction to commit here. Kept as a no-op for
    // backward compatibility with the old API.
    clazz.addMethod("commit") = [](SpriteSite&) -> JSON::Value {
      return {};
    };

    clazz.addMethod("resize") = [](SpriteSite&, double w, double h) -> JSON::Value {
      auto* spr = activeSprite();
      app::Transaction tx(app::UIContext::instance(), "Script Execution", app::ModifyDocument);
      tx.execute(new app::cmd::SetSpriteSize(spr, (int)w, (int)h));
      tx.commit();
      return {};
    };

    // The old implementation was disabled (its body was commented out); kept
    // as a no-op for API compatibility.
    clazz.addMethod("crop") = [](SpriteSite&, double, double, double, double) -> JSON::Value {
      return {};
    };

    clazz.addMethod("save") = [](SpriteSite&) -> JSON::Value {
      auto* doc = activeDocument();
      auto* uiCtx = app::UIContext::instance();
      uiCtx->setActiveDocument(doc);
      auto* saveCommand = app::CommandsModule::instance()->getCommandByName(app::CommandId::SaveFile);
      uiCtx->executeCommand(saveCommand);
      return {};
    };

    clazz.addMethod("saveAs") = [](SpriteSite&, const std::string& fileName, bool asCopy) -> JSON::Value {
      auto* doc = activeDocument();
      auto* uiCtx = app::UIContext::instance();
      uiCtx->setActiveDocument(doc);
      auto commandName = asCopy ? app::CommandId::SaveFileCopyAs : app::CommandId::SaveFile;
      auto* saveCommand = app::CommandsModule::instance()->getCommandByName(commandName);
      app::Params params;
      if (asCopy) {
        params.set("filename", fileName.c_str());
      } else if (!fileName.empty()) {
        doc->setFilename(fileName);
      }
      uiCtx->executeCommand(saveCommand, params);
      return {};
    };

    clazz.addMethod("loadPalette") = [](SpriteSite&, const std::string& fileName) -> JSON::Value {
      auto* doc = activeDocument();
      auto palette = app::load_palette(fileName.c_str());
      if (palette) {
        app::Transaction tx(app::UIContext::instance(), "Script Execution", app::ModifyDocument);
        doc->getApi(tx).setPalette(activeSprite(), 0, palette.get());
        tx.commit();
      }
      return {};
    };

    clazz.addGetter("bounds") = [](SpriteSite&) -> JSON::Value {
      auto* spr = activeSprite();
      // lua follows aseprite: sprite.bounds is always the sprite rect.
      // js keeps the content union meaning.
      if (luaFrameNumbers())
        return JSON::makeNative(
            std::make_shared<gfx::Rect>(gfx::Rect(0, 0, spr->width(), spr->height())));
      gfx::Rect bounds(0, 0, 0, 0);
      bool first = true;
      for (doc::LayerIndex i(0); i < spr->countLayers(); ++i) {
        auto* layer = spr->indexToLayer(i);
        if (!layer || !layer->isImage())
          continue;
        auto* imgLayer = static_cast<doc::LayerImage*>(layer);
        for (doc::frame_t f(0); f < spr->totalFrames(); ++f) {
          auto cel = imgLayer->cel(f);
          if (!cel || !cel->image() || cel->image()->width() <= 0 ||
              cel->image()->height() <= 0)
            continue;
          gfx::Rect r(cel->x(), cel->y(), cel->image()->width(), cel->image()->height());
          bounds = first ? r : bounds.createUnion(r);
          first = false;
        }
      }
      return JSON::makeNative(std::make_shared<gfx::Rect>(bounds));
    };

    clazz.addGetter("palettes") = [](SpriteSite&) -> JSON::Value {
      JSON::Value arr;
      arr.array().push_back(JSON::makeNative(wrap(activeSprite()->palette(0))));
      return arr;
    };

    clazz.addMethod("newLayer") = [](SpriteSite&) -> JSON::Value {
      auto* spr = activeSprite();
      auto* doc = activeDocument();
      DocumentTx tx(doc);
      doc::LayerImage* layer = doc->getApi(*tx.tx).newLayer(spr, "Layer");
      tx.commit();
      // upcast: methods are registered on the base Layer class.
      return JSON::makeNative(wrapLayer(layer));
    };

    // appends one empty frame at the end (aseprite newEmptyFrame).
    clazz.addMethod("newEmptyFrame") = [](SpriteSite&) -> JSON::Value {
      auto* spr = activeSprite();
      auto* doc = activeDocument();
      DocumentTx tx(doc);
      doc->getApi(*tx.tx).addEmptyFrame(spr, (doc::frame_t)spr->totalFrames());
      tx.commit();
      JSON::Value frame;
      frame.object()["frameNumber"] = frameToScript((int)spr->totalFrames() - 1);
      return frame;
    };

    // frame arg: a frame number or a Frame descriptor object.
    clazz.addMethod("newCel") = [](SpriteSite&, JSON::Value& layerVal, JSON::Value& frameArg,
                                    JSON::Value& imageVal, JSON::Value& posVal) -> JSON::Value {
      auto* doc = activeDocument();
      double frameNum = 0;
      if (frameArg.isNumber()) {
        frameNum = frameArg.number();
      }
      else if (frameArg.isObject()) {
        auto it = frameArg.object().find("frameNumber");
        if (it != frameArg.object().end() && it->second.isNumber())
          frameNum = it->second.number();
      }
      int frame = frameFromScript(frameNum);
      if (frame < 0 || frame >= (int)activeSprite()->totalFrames())
        throw std::runtime_error{"newCel: frame out of range"};
      if (!layerVal.isNative())
        throw std::runtime_error{"newCel: layer expected"};
      auto& [layerPtr, layerType] = layerVal.native();
      doc::Layer* layer = (layerPtr && layerType == typeid(LayerHandle))
                                ? resolveLayer(*static_cast<LayerHandle*>(layerPtr.get()))
                                : nullptr;
      auto* imgLayer = layer && layer->isImage() ? static_cast<doc::LayerImage*>(layer)
                                                  : nullptr;
      if (!imgLayer)
        throw std::runtime_error{"newCel: image layer expected"};
      doc::ImageRef imageRef;
      if (imageVal.isNative()) {
        auto& [imgPtr, imgType] = imageVal.native();
        if (imgType == typeid(ImageSite)) {
          auto* site = static_cast<ImageSite*>(imgPtr.get());
          if (site->owned)
            imageRef = site->owned; // transfer shared ownership
          else if (site->image()) {
            // copy the pixels; a deleted source cel would dangle the site.
            imageRef = doc::ImageRef(doc::Image::createCopy(site->image()));
          }
        }
      }
      if (!imageRef)
        throw std::runtime_error{"newCel: image expected"};
      gfx::Point pos(0, 0);
      if (posVal.isNative()) {
        auto& [posPtr, posType] = posVal.native();
        if (posType == typeid(gfx::Point))
          pos = *static_cast<gfx::Point*>(posPtr.get());
      } else if (posVal.isObject()) {
        auto& obj = posVal.object();
        auto ix = obj.find("x");
        auto iy = obj.find("y");
        if (ix != obj.end() && ix->second.isNumber())
          pos.x = (int)ix->second.number();
        if (iy != obj.end() && iy->second.isNumber())
          pos.y = (int)iy->second.number();
      }
      DocumentTx tx(doc);
      auto existing = imgLayer->cel((doc::frame_t)frame);
      // background layers reuse the existing cel: clear, then copy pixels in.
      // a second cel at the same frame breaks removeCel's frame lookup.
      if (imgLayer->isBackground() && existing) {
        doc->getApi(*tx.tx).clearCel(imgLayer, (doc::frame_t)frame);
        tx.tx->execute(new app::cmd::CopyRegion(
            existing->image(), imageRef.get(),
            gfx::Region(gfx::Rect(0, 0, imageRef->width(), imageRef->height())),
            pos, false));
        tx.commit();
        return JSON::makeNative(script_api::wrapCel(existing.get()));
      }
      // transparent layers: replace the existing cel object, if any
      // (the whole swap stays one undo step inside the tx).
      if (existing != nullptr)
        doc->getApi(*tx.tx).clearCel(imgLayer, (doc::frame_t)frame);
      auto cel = doc->getApi(*tx.tx).addCel(imgLayer, (doc::frame_t)frame, imageRef);
      cel->setPosition(pos.x, pos.y);
      tx.commit();
      // id handle resolved on every access, never dangling.
      return JSON::makeNative(script_api::wrapCel(cel.get()));
    };

    clazz.addMethod("deleteCel") = [](SpriteSite&, JSON::Value& celVal) -> JSON::Value {
      auto* doc = activeDocument();
      if (!celVal.isNative())
        throw std::runtime_error{"deleteCel: cel expected"};
      auto& [celPtr, celType] = celVal.native();
      if (!celPtr || celType != typeid(CelHandle))
        throw std::runtime_error{"deleteCel: cel expected"};
      // id resolve: a deleted cel is a clean error, not a crash.
      auto cel = script_api::resolveCelRef(
          *static_cast<CelHandle*>(celPtr.get()));
      DocumentTx tx(doc);
      doc->getApi(*tx.tx).clearCel(cel);
      tx.commit();
      return {};
    };
  }

  std::string init(const std::string& language, JSON::Value& settings) override {
    if (language != "js")
      return "";
    return "globalThis.sprite = new Sprite();";
  }
};

static di::provide<Extension, SpriteExtension> x{"sprite"};
