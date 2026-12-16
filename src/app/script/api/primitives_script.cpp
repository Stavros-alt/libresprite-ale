// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// value types mirroring aseprite: Color, Point, Rectangle (also usable from JS).
// the lua call syntax needs the engine __call mapping plus the prelude.

#include "delta/Extension.hpp"
#include "delta/JSON.hpp"
#include "di.hpp"
#include "app/script/api/script_api_common.h"

#include "doc/pixel_format.h"
#include "gfx/point.h"
#include "gfx/rect.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>

namespace script_api {

namespace {

double numField(JSON::Object& obj, const char* key, double def) {
  auto it = obj.find(key);
  if (it != obj.end() && it->second.isNumber())
    return it->second.number();
  return def;
}

bool hasField(JSON::Object& obj, const char* key) {
  auto it = obj.find(key);
  return it != obj.end() && !it->second.isUndefined() && !it->second.isNull();
}

} // namespace

void rgbToHsv(int r, int g, int b, double& h, double& s, double& v) {
  double rd = r / 255.0, gd = g / 255.0, bd = b / 255.0;
  double mx = std::max({rd, gd, bd}), mn = std::min({rd, gd, bd});
  v = mx;
  double d = mx - mn;
  s = (mx == 0.0) ? 0.0 : d / mx;
  if (d == 0.0) {
    h = 0.0;
    return;
  }
  if (mx == rd)
    h = (gd - bd) / d + (gd < bd ? 6.0 : 0.0);
  else if (mx == gd)
    h = (bd - rd) / d + 2.0;
  else
    h = (rd - gd) / d + 4.0;
  h *= 60.0;
}

void rgbToHsl(int r, int g, int b, double& h, double& s, double& l) {
  double rd = r / 255.0, gd = g / 255.0, bd = b / 255.0;
  double mx = std::max({rd, gd, bd}), mn = std::min({rd, gd, bd});
  l = (mx + mn) / 2.0;
  if (mx == mn) {
    h = 0.0;
    s = 0.0;
    return;
  }
  double d = mx - mn;
  s = (l > 0.5) ? d / (2.0 - mx - mn) : d / (mx + mn);
  if (mx == rd)
    h = (gd - bd) / d + (gd < bd ? 6.0 : 0.0);
  else if (mx == gd)
    h = (bd - rd) / d + 2.0;
  else
    h = (rd - gd) / d + 4.0;
  h *= 60.0;
}

app::Color hslToRgb(double h, double s, double l, int alpha) {
  h = std::fmod(h, 360.0);
  if (h < 0.0)
    h += 360.0;
  s = std::clamp(s, 0.0, 1.0);
  l = std::clamp(l, 0.0, 1.0);
  double c = (1.0 - std::fabs(2.0 * l - 1.0)) * s;
  double x = c * (1.0 - std::fabs(std::fmod(h / 60.0, 2.0) - 1.0));
  double m = l - c / 2.0;
  double rd = 0.0, gd = 0.0, bd = 0.0;
  if (h < 60.0) {
    rd = c;
    gd = x;
  } else if (h < 120.0) {
    rd = x;
    gd = c;
  } else if (h < 180.0) {
    gd = c;
    bd = x;
  } else if (h < 240.0) {
    gd = x;
    bd = c;
  } else if (h < 300.0) {
    rd = x;
    bd = c;
  } else {
    rd = c;
    bd = x;
  }
  return app::Color::fromRgb((int)std::round((rd + m) * 255.0),
                             (int)std::round((gd + m) * 255.0),
                             (int)std::round((bd + m) * 255.0), alpha);
}

CompatColor colorFromValue(JSON::Value& v) {
  // a Color native round trips by copy.
  if (v.isNative()) {
    auto& [ptr, type] = v.native();
    if (type == typeid(CompatColor))
      return CompatColor(*static_cast<CompatColor*>(ptr.get()));
  }
  // a pixel integer is an RGBA value.
  if (v.isNumber()) {
    uint32_t p = (uint32_t)v.number();
    return CompatColor(app::Color::fromRgb(doc::rgba_getr(p), doc::rgba_getg(p),
                                           doc::rgba_getb(p), doc::rgba_geta(p)));
  }
  if (v.isObject()) {
    auto& obj = v.object();
    int alpha = hasField(obj, "alpha") ? (int)numField(obj, "alpha", 255)
                : hasField(obj, "a")    ? (int)numField(obj, "a", 255)
                                        : 255;
    // aseprite scripts use short {r,g,b,a} keys alongside the long forms.
    if (hasField(obj, "red") || hasField(obj, "green") || hasField(obj, "blue") ||
        hasField(obj, "r") || hasField(obj, "g") || hasField(obj, "b")) {
      auto chan = [&obj](const char* full, const char* shortk) {
        return (int)(hasField(obj, full) ? numField(obj, full, 0)
                                         : numField(obj, shortk, 0));
      };
      return CompatColor(app::Color::fromRgb(chan("red", "r"), chan("green", "g"),
                                             chan("blue", "b"), alpha));
    }
    if (hasField(obj, "gray"))
      return CompatColor(
          app::Color::fromGray((int)numField(obj, "gray", 0), alpha));
    if (hasField(obj, "index"))
      return CompatColor(app::Color::fromIndex((int)numField(obj, "index", 0)));
    if (hasField(obj, "hue") && hasField(obj, "saturation") &&
        (hasField(obj, "value") || hasField(obj, "lightness"))) {
      double hue = numField(obj, "hue", 0.0);
      double sat = numField(obj, "saturation", 0.0);
      if (hasField(obj, "value"))
        return CompatColor(app::Color::fromHsv(hue, sat * 100.0,
                                               numField(obj, "value", 0.0) * 100.0,
                                               alpha));
      return CompatColor(hslToRgb(hue, sat, numField(obj, "lightness", 0.0), alpha));
    }
  }
  throw std::runtime_error{"Color: expected {red,green,blue[,alpha]}, "
                           "{gray[,alpha]}, {index}, {hue,saturation,value[,alpha]}, "
                           "{hue,saturation,lightness[,alpha]}, or a pixel value"};
}

doc::color_t colorToPixel(const app::Color& c, doc::PixelFormat format) {
  switch (format) {
  case doc::IMAGE_INDEXED:
    if (c.getType() == app::Color::IndexType)
      return (doc::color_t)c.getIndex();
    break;
  case doc::IMAGE_GRAYSCALE:
    return doc::graya(c.getGray(), c.getAlpha());
  case doc::IMAGE_BITMAP:
    return (doc::color_t)(c.getAlpha() > 0 ? 1 : 0);
  case doc::IMAGE_RGB:
  default:
    break;
  }
  if (c.getType() == app::Color::MaskType)
    return doc::rgba(0, 0, 0, 0);
  return doc::rgba(c.getRed(), c.getGreen(), c.getBlue(), c.getAlpha());
}

} // namespace script_api

class PrimitivesExtension : public Extension {
public:
  PrimitivesExtension() {
    using namespace script_api;

    // registered as ScriptColor: the dialog already owns a Color global.
    // the prelude aliases Color back once all extensions are registered.
    auto& color = addClass<void, CompatColor>("ScriptColor");
    color.setConstructor() = [](JSON::Value& v) -> std::shared_ptr<void> {
      if (v.isUndefined())
        return std::make_shared<CompatColor>();
      return std::make_shared<CompatColor>(colorFromValue(v));
    };

    // channel accessors. RGB channels read through the converter so HSV
    // colors report the RGB equivalent (and vice versa below).
    color.addGetter("red") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getRed();
    };
    color.addSetter("red") = [](CompatColor& self, JSON::Value& v) {
      self.color = app::Color::fromRgb((int)v.number(), self.color.getGreen(),
                                       self.color.getBlue(), self.color.getAlpha());
    };
    color.addGetter("green") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getGreen();
    };
    color.addSetter("green") = [](CompatColor& self, JSON::Value& v) {
      self.color = app::Color::fromRgb(self.color.getRed(), (int)v.number(),
                                       self.color.getBlue(), self.color.getAlpha());
    };
    color.addGetter("blue") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getBlue();
    };
    color.addSetter("blue") = [](CompatColor& self, JSON::Value& v) {
      self.color = app::Color::fromRgb(self.color.getRed(), self.color.getGreen(),
                                       (int)v.number(), self.color.getAlpha());
    };
    color.addGetter("alpha") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getAlpha();
    };
    color.addSetter("alpha") = [](CompatColor& self, JSON::Value& v) {
      int a = (int)v.number();
      switch (self.color.getType()) {
      case app::Color::RgbType:
        self.color = app::Color::fromRgb(self.color.getRed(), self.color.getGreen(),
                                         self.color.getBlue(), a);
        break;
      case app::Color::GrayType:
        self.color = app::Color::fromGray(self.color.getGray(), a);
        break;
      case app::Color::HsvType: {
        double h = 0.0, s = 0.0, v = 0.0;
        rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, v);
        self.color = app::Color::fromHsv(h, s * 100.0, v * 100.0, a);
        break;
      }
      default:
        break;
      }
    };
    color.addGetter("gray") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getGray();
    };
    color.addGetter("index") = [](CompatColor& self) -> JSON::Value {
      return (double)self.color.getIndex();
    };
    color.addGetter("rgbaPixel") = [](CompatColor& self) -> JSON::Value {
      return (double)colorToPixel(self.color, doc::IMAGE_RGB);
    };
    // hsv properties use the lua scale (hue degrees, s/v in [0,1]),
    // computed from RGB (app::Color's own accessors report luma).
    color.addGetter("hsvHue") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, v = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, v);
      return h;
    };
    color.addSetter("hsvHue") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, vv = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, vv);
      self.color = app::Color::fromHsv(v.number(), s * 100.0, vv * 100.0,
                                        self.color.getAlpha());
    };
    color.addGetter("hsvSaturation") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, v = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, v);
      return s;
    };
    color.addSetter("hsvSaturation") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, vv = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, vv);
      self.color = app::Color::fromHsv(h, v.number() * 100.0, vv * 100.0,
                                        self.color.getAlpha());
    };
    color.addGetter("hsvValue") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, v = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, v);
      return v;
    };
    color.addSetter("hsvValue") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, vv = 0.0;
      rgbToHsv(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, vv);
      self.color = app::Color::fromHsv(h, s * 100.0, v.number() * 100.0,
                                        self.color.getAlpha());
    };
    color.addGetter("hslHue") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      return h;
    };
    color.addSetter("hslHue") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      self.color = hslToRgb(v.number(), s, l, self.color.getAlpha());
    };
    color.addGetter("hslSaturation") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      return s;
    };
    color.addSetter("hslSaturation") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      self.color = hslToRgb(h, v.number(), l, self.color.getAlpha());
    };
    color.addGetter("hslLightness") = [](CompatColor& self) -> JSON::Value {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      return l;
    };
    color.addSetter("hslLightness") = [](CompatColor& self, JSON::Value& v) {
      double h = 0.0, s = 0.0, l = 0.0;
      rgbToHsl(self.color.getRed(), self.color.getGreen(), self.color.getBlue(), h, s, l);
      self.color = hslToRgb(h, s, v.number(), self.color.getAlpha());
    };

    auto& point = addClass<void, gfx::Point>("Point");
    point.setConstructor() = [](JSON::Value& xVal, JSON::Value& yVal) -> std::shared_ptr<void> {
      if (xVal.isObject()) {
        auto& obj = xVal.object();
        return std::make_shared<gfx::Point>((int)numField(obj, "x", 0),
                                            (int)numField(obj, "y", 0));
      }
      int x = xVal.isNumber() ? (int)xVal.number() : 0;
      int y = yVal.isNumber() ? (int)yVal.number() : 0;
      return std::make_shared<gfx::Point>(x, y);
    };
    point.addGetter("x") = [](gfx::Point& self) -> JSON::Value {
      return (double)self.x;
    };
    point.addSetter("x") = [](gfx::Point& self, JSON::Value& v) {
      self.x = (int)v.number();
    };
    point.addGetter("y") = [](gfx::Point& self) -> JSON::Value {
      return (double)self.y;
    };
    point.addSetter("y") = [](gfx::Point& self, JSON::Value& v) {
      self.y = (int)v.number();
    };
    point.addMethod("__add") = [](gfx::Point& self, JSON::Value& other) -> JSON::Value {
      int x = 0, y = 0;
      if (other.isNative()) {
        auto& [ptr, type] = other.native();
        if (type == typeid(gfx::Point) && ptr) {
          auto pos = *static_cast<gfx::Point*>(ptr.get());
          x = pos.x;
          y = pos.y;
        }
      } else if (other.isObject()) {
        auto& obj = other.object();
        x = (int)numField(obj, "x", 0);
        y = (int)numField(obj, "y", 0);
      }
      return JSON::makeNative(std::make_shared<gfx::Point>(self.x + x, self.y + y));
    };

    auto& rect = addClass<void, gfx::Rect>("Rectangle");
    rect.setConstructor() = [](JSON::Value& a, JSON::Value& b, JSON::Value& c,
                               JSON::Value& d) -> std::shared_ptr<void> {
      if (a.isNative()) {
        auto& [ptr, type] = a.native();
        if (type == typeid(gfx::Rect) && ptr)
          return std::make_shared<gfx::Rect>(*static_cast<gfx::Rect*>(ptr.get()));
      }
      if (a.isObject()) {
        auto& obj = a.object();
        return std::make_shared<gfx::Rect>((int)numField(obj, "x", 0), (int)numField(obj, "y", 0),
                                           (int)numField(obj, "width", 0),
                                           (int)numField(obj, "height", 0));
      }
      if (a.isNumber() && b.isNumber() && c.isNumber() && d.isNumber())
        return std::make_shared<gfx::Rect>((int)a.number(), (int)b.number(), (int)c.number(),
                                           (int)d.number());
      return std::make_shared<gfx::Rect>();
    };
    rect.addGetter("x") = [](gfx::Rect& self) -> JSON::Value {
      return (double)self.x;
    };
    rect.addSetter("x") = [](gfx::Rect& self, JSON::Value& v) {
      self.x = (int)v.number();
    };
    rect.addGetter("y") = [](gfx::Rect& self) -> JSON::Value {
      return (double)self.y;
    };
    rect.addSetter("y") = [](gfx::Rect& self, JSON::Value& v) {
      self.y = (int)v.number();
    };
    rect.addGetter("width") = [](gfx::Rect& self) -> JSON::Value {
      return (double)self.w;
    };
    rect.addSetter("width") = [](gfx::Rect& self, JSON::Value& v) {
      self.w = (int)v.number();
    };
    rect.addGetter("height") = [](gfx::Rect& self) -> JSON::Value {
      return (double)self.h;
    };
    rect.addSetter("height") = [](gfx::Rect& self, JSON::Value& v) {
      self.h = (int)v.number();
    };
    rect.addMethod("union") = [](gfx::Rect& self, JSON::Value& other) -> JSON::Value {
      gfx::Rect o = self;
      if (other.isNative()) {
        auto& [ptr, type] = other.native();
        if (type == typeid(gfx::Rect))
          o = *static_cast<gfx::Rect*>(ptr.get());
      } else if (other.isObject()) {
        auto& obj = other.object();
        o = gfx::Rect((int)numField(obj, "x", 0), (int)numField(obj, "y", 0),
                      (int)numField(obj, "width", 0), (int)numField(obj, "height", 0));
      }
      return JSON::makeNative(std::make_shared<gfx::Rect>(self.createUnion(o)));
    };
    rect.addMethod("intersect") = [](gfx::Rect& self, JSON::Value& other) -> JSON::Value {
      gfx::Rect o = self;
      if (other.isNative()) {
        auto& [ptr, type] = other.native();
        if (type == typeid(gfx::Rect))
          o = *static_cast<gfx::Rect*>(ptr.get());
      } else if (other.isObject()) {
        auto& obj = other.object();
        o = gfx::Rect((int)numField(obj, "x", 0), (int)numField(obj, "y", 0),
                      (int)numField(obj, "width", 0), (int)numField(obj, "height", 0));
      }
      return JSON::makeNative(std::make_shared<gfx::Rect>(self.createIntersection(o)));
    };
    rect.addGetter("origin") = [](gfx::Rect& self) -> JSON::Value {
      return JSON::makeNative(std::make_shared<gfx::Point>(self.x, self.y));
    };
    rect.addMethod("contains") = [](gfx::Rect& self, JSON::Value& a,
                                      JSON::Value& b) -> JSON::Value {
      if (a.isNumber() && b.isNumber())
        return self.contains((int)a.number(), (int)b.number());
      gfx::Rect o = self;
      JSON::Value* rectVal = a.isNative() || a.isObject() ? &a : &b;
      if (rectVal->isNative()) {
        auto& [ptr, type] = rectVal->native();
        if (type == typeid(gfx::Rect) && ptr)
          o = *static_cast<gfx::Rect*>(ptr.get());
      } else if (rectVal->isObject()) {
        auto& obj = rectVal->object();
        o = gfx::Rect((int)numField(obj, "x", 0), (int)numField(obj, "y", 0),
                      (int)numField(obj, "width", 0), (int)numField(obj, "height", 0));
      }
      return self.contains(o);
    };
    rect.addMethod("intersects") = [](gfx::Rect& self, JSON::Value& other) -> JSON::Value {
      gfx::Rect o = self;
      if (other.isNative()) {
        auto& [ptr, type] = other.native();
        if (type == typeid(gfx::Rect) && ptr)
          o = *static_cast<gfx::Rect*>(ptr.get());
      } else if (other.isObject()) {
        auto& obj = other.object();
        o = gfx::Rect((int)numField(obj, "x", 0), (int)numField(obj, "y", 0),
                      (int)numField(obj, "width", 0), (int)numField(obj, "height", 0));
      }
      return self.intersects(o);
    };
  }
};

static di::provide<Extension, PrimitivesExtension> primitivesExt{"primitives"};
