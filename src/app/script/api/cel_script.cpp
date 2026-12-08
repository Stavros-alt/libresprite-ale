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

#include "app/document_api.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/site.h"
#include "gfx/point.h"
#include "gfx/rect.h"

#include <memory>

class CelExtension : public Extension {
public:
  CelExtension() {
    auto& clazz = addClass<void, script_api::CelHandle>("Cel");
    clazz.setConstructor() = []() -> std::shared_ptr<void> {
      throw std::runtime_error{"Cel cannot be constructed directly"};
    };

    clazz.addGetter("x") = [](script_api::CelHandle& h) -> JSON::Value {
      return (double)script_api::resolveCel(h)->x();
    };
    clazz.addSetter("x") = [](script_api::CelHandle& h, JSON::Value& v) {
      doc::Cel* cel = script_api::resolveCel(h);
      cel->setPosition(static_cast<int>(v), cel->y());
    };

    clazz.addGetter("y") = [](script_api::CelHandle& h) -> JSON::Value {
      return (double)script_api::resolveCel(h)->y();
    };
    clazz.addSetter("y") = [](script_api::CelHandle& h, JSON::Value& v) {
      doc::Cel* cel = script_api::resolveCel(h);
      cel->setPosition(cel->x(), static_cast<int>(v));
    };

    // fresh site plus the image id; resolution happens on use.
    clazz.addGetter("image") = [](script_api::CelHandle& h) -> JSON::Value {
      doc::Cel* cel = script_api::resolveCel(h);
      if (!cel->image())
        return JSON::Value{JSON::Special::Null};
      doc::Site site;
      site.document(cel->document());
      site.sprite(cel->sprite());
      site.layer(cel->layer());
      site.frame(cel->frame());
      auto imgSite = std::make_shared<script_api::ImageSite>(site);
      imgSite->imageId = cel->image()->id();
      return JSON::makeNative(imgSite);
    };

    clazz.addGetter("frame") = [](script_api::CelHandle& h) -> JSON::Value {
      return (double)script_api::resolveCel(h)->frame();
    };

    clazz.addGetter("layer") = [](script_api::CelHandle& h) -> JSON::Value {
      doc::Layer* layer = script_api::resolveCel(h)->layer();
      if (!layer)
        return JSON::Value{JSON::Special::Null};
      return JSON::makeNative(script_api::wrapLayer(layer));
    };

    clazz.addGetter("sprite") = [](script_api::CelHandle&) -> JSON::Value {
      // stateless proxy like app.activeSprite: resolves on every access.
      static std::shared_ptr<script_api::SpriteSite> site =
          std::make_shared<script_api::SpriteSite>();
      return JSON::makeNative(site);
    };

    clazz.addGetter("position") = [](script_api::CelHandle& h) -> JSON::Value {
      doc::Cel* cel = script_api::resolveCel(h);
      return JSON::makeNative(std::make_shared<gfx::Point>(cel->x(), cel->y()));
    };
    clazz.addSetter("position") = [](script_api::CelHandle& h, JSON::Value& v) {
      doc::Cel* cel = script_api::resolveCel(h);
      gfx::Point pos(cel->x(), cel->y());
      if (v.isNative()) {
        auto& [ptr, type] = v.native();
        if (type == typeid(gfx::Point) && ptr)
          pos = *static_cast<gfx::Point*>(ptr.get());
      } else if (v.isObject()) {
        auto& obj = v.object();
        auto ix = obj.find("x");
        auto iy = obj.find("y");
        if (ix != obj.end() && ix->second.isNumber())
          pos.x = (int)ix->second.number();
        if (iy != obj.end() && iy->second.isNumber())
          pos.y = (int)iy->second.number();
      }
      auto* spr = cel->sprite();
      auto celRef = script_api::resolveCelRef(h);
      if (!celRef)
        throw std::runtime_error{"cel no longer exists"};
      auto* doc = static_cast<app::Document*>(cel->document());
      script_api::DocumentTx tx(doc);
      doc->getApi(*tx.tx).setCelPosition(spr, celRef, pos.x, pos.y);
      tx.commit();
    };

    clazz.addGetter("bounds") = [](script_api::CelHandle& h) -> JSON::Value {
      doc::Cel* cel = script_api::resolveCel(h);
      gfx::Rect bounds(cel->x(), cel->y(), 0, 0);
      if (cel->image())
        bounds = gfx::Rect(cel->x(), cel->y(), cel->image()->width(), cel->image()->height());
      return JSON::makeNative(std::make_shared<gfx::Rect>(bounds));
    };

    clazz.addSetter("image") = [](script_api::CelHandle& h, JSON::Value& v) {
      if (!v.isNative())
        return;
      doc::Cel* cel = script_api::resolveCel(h);
      if (!v.isNative())
        return;
      auto& [ptr, type] = v.native();
      if (type != typeid(script_api::ImageSite) || !ptr)
        return;
      auto* site = static_cast<script_api::ImageSite*>(ptr.get());
      doc::Image* newImage = site->image();
      if (!newImage || newImage == cel->image())
        return;
      // copy the pixels; a deleted source cel would dangle the site.
      // (same crash class as deleteCel).
      doc::ImageRef newRef;
      if (site->owned)
        newRef = site->owned;
      else
        newRef = doc::ImageRef(doc::Image::createCopy(newImage));
      auto* doc = static_cast<app::Document*>(cel->document());
      script_api::DocumentTx tx(doc);
      doc->getApi(*tx.tx).replaceImage(cel->sprite(), cel->imageRef(), newRef);
      tx.commit();
    };

    clazz.addMethod("setPosition") = [](script_api::CelHandle& h, double x, double y) -> JSON::Value {
      script_api::resolveCel(h)->setPosition((int)x, (int)y);
      return {};
    };
  }
};

static di::provide<Extension, CelExtension> x{"cel"};
