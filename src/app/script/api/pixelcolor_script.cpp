// LibreSprite
// Copyright (C) 2021-2026  LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "doc/color.h"
#include "app/script/api/script_api_common.h"

#include <memory>

class PixelColorExtension : public Extension {
public:
  PixelColorExtension() {
    using namespace script_api;
    auto& clazz = addClass<void, PixelColorSite>("PixelColor");
    clazz.setConstructor() = []() -> std::shared_ptr<PixelColorSite> {
      static std::shared_ptr<PixelColorSite> site = std::make_shared<PixelColorSite>();
      return site;
    };

    clazz.addMethod("rgba") = [](PixelColorSite&, double r, double g, double b, JSON::Value& a) -> JSON::Value {
      uint8_t alpha = a.isUndefined() ? 0xFF : (uint8_t)static_cast<int>(a);
      return (double)doc::rgba((uint8_t)static_cast<int>(r),
                               (uint8_t)static_cast<int>(g),
                               (uint8_t)static_cast<int>(b), alpha);
    };
    clazz.addNumericMethod("rgba", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 3 && argc != 4)
        throw std::invalid_argument{"rgba expects r, g, b and optional a"};
      uint8_t alpha = argc == 4 ? (uint8_t)static_cast<int>(a[3]) : 0xFF;
      return {true, (double)doc::rgba((uint8_t)static_cast<int>(a[0]),
                                     (uint8_t)static_cast<int>(a[1]),
                                     (uint8_t)static_cast<int>(a[2]), alpha)};
    });

    clazz.addMethod("rgbaR") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::rgba_getr((uint32_t)c);
    };
    clazz.addNumericMethod("rgbaR", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"rgbaR expects one argument"};
      return {true, (double)doc::rgba_getr((uint32_t)a[0])};
    });
    clazz.addMethod("rgbaG") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::rgba_getg((uint32_t)c);
    };
    clazz.addNumericMethod("rgbaG", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"rgbaG expects one argument"};
      return {true, (double)doc::rgba_getg((uint32_t)a[0])};
    });
    clazz.addMethod("rgbaB") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::rgba_getb((uint32_t)c);
    };
    clazz.addNumericMethod("rgbaB", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"rgbaB expects one argument"};
      return {true, (double)doc::rgba_getb((uint32_t)a[0])};
    });
    clazz.addMethod("rgbaA") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::rgba_geta((uint32_t)c);
    };
    clazz.addNumericMethod("rgbaA", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"rgbaA expects one argument"};
      return {true, (double)doc::rgba_geta((uint32_t)a[0])};
    });

    clazz.addMethod("graya") = [](PixelColorSite&, double v, JSON::Value& a) -> JSON::Value {
      uint8_t alpha = a.isUndefined() ? 0xFF : (uint8_t)static_cast<int>(a);
      return (double)doc::graya((uint8_t)static_cast<int>(v), alpha);
    };
    clazz.addNumericMethod("graya", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1 && argc != 2)
        throw std::invalid_argument{"graya expects v and optional a"};
      uint8_t alpha = argc == 2 ? (uint8_t)static_cast<int>(a[1]) : 0xFF;
      return {true, (double)doc::graya((uint8_t)static_cast<int>(a[0]), alpha)};
    });
    clazz.addMethod("grayaV") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::graya_getv((uint16_t)c);
    };
    clazz.addNumericMethod("grayaV", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"grayaV expects one argument"};
      return {true, (double)doc::graya_getv((uint16_t)a[0])};
    });
    clazz.addMethod("grayaA") = [](PixelColorSite&, double c) -> JSON::Value {
      return (double)doc::graya_geta((uint16_t)c);
    };
    clazz.addNumericMethod("grayaA", [](void*, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 1)
        throw std::invalid_argument{"grayaA expects one argument"};
      return {true, (double)doc::graya_geta((uint16_t)a[0])};
    });
  }

  std::string init(const std::string& language, JSON::Value& settings) override {
    if (language != "js")
      return "";
    return "globalThis.pixelColor = new PixelColor();";
  }
};

static di::provide<Extension, PixelColorExtension> x{"pixelcolor"};
