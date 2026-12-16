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

#include "app/cmd/clear_image.h"
#include "app/cmd/copy_region.h"
#include "app/cmd/set_pixel.h"
#include "app/document.h"
#include "app/script/app_scripting.h"
#include "app/transaction.h"
#include "app/ui_context.h"
#include "base/base64.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/palette.h"
#include "gfx/point.h"
#include "gfx/rect.h"
#include "gfx/region.h"
#include "she/surface.h"
#include "she/system.h"
#include "ui/manager.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
  // The wrapper re-resolves the site's image on every call: a cel trim or a
  // canvas resize may replace (or remove) the image object underneath.
  doc::Image& resolveImage(script_api::ImageSite& site) {
    auto* img = site.image();
    if (!img)
      throw std::runtime_error{"No image at this site"};
    return *img;
  }

  // The script's Image is always a cel image (app.activeImage /
  // cel.image): the site's (document, layer, frame) slot resolves the
  // cel, and the cel's parent chain (cel -> layer -> sprite -> document)
  // gives the owning document.
  std::shared_ptr<const doc::Cel> imageCel(script_api::ImageSite& site) {
    auto cel = site.cel();
    if (!cel || !cel->image())
      throw std::runtime_error{"No image at this site"};
    return cel;
  }

  // Transaction for a raw image write: joins the script's active
  // app.transaction() scope when it is bound to the image's document
  // (the group commits as one undo step), otherwise makes the document
  // active (the sprite.save pattern) and owns a per-call Transaction
  // (one undo step per call). The own transaction is committed by
  // commit(); an escaping exception rolls it back (the Transaction dtor),
  // and the joined scope is committed by the scope itself.
  class ImageWriteTx {
  public:
    explicit ImageWriteTx(const std::shared_ptr<const doc::Cel>& cel)
      : m_doc(static_cast<app::Document*>(cel->document()))
      , m_tx(nullptr)
      , m_ownsTx(false)
    {
      if (!m_doc)
        throw std::runtime_error{"No document for this image"};
      app::Transaction* externalTx = app::AppScripting::activeTransaction();
      if (externalTx && app::AppScripting::activeTransactionDocument() != m_doc)
        throw std::runtime_error{
          "the image's document is not the document the script's "
          "transaction scope is bound to (the scope is bound to the "
          "document active when app.transaction started)"};
      if (externalTx) {
        m_tx = externalTx;
      } else {
        auto* ctx = app::UIContext::instance();
        if (!ctx)
          throw std::runtime_error{"No UI context is available"};
        // The Transaction binds to the context's active document's
        // undo history: make the image's document active first (the
        // same side effect as sprite.save).
        ctx->setActiveDocument(m_doc);
        m_ownTx.reset(new app::Transaction(ctx, "Script Execution", app::ModifyDocument));
        m_tx = m_ownTx.get();
        m_ownsTx = true;
      }
    }

    app::Transaction& tx() { return *m_tx; }
    app::Document* document() const { return m_doc; }
    void commit() {
      if (m_ownsTx) {
        m_tx->commit();
        m_ownsTx = false;
      }
    }

  private:
    app::Document* m_doc;
    std::unique_ptr<app::Transaction> m_ownTx;
    app::Transaction* m_tx;
    bool m_ownsTx;
  };
} // namespace

class ImageExtension : public Extension {
public:
  ImageExtension() {
    using namespace script_api;
    auto& clazz = addClass<void, ImageSite>("Image");
    clazz.setConstructor() = [](JSON::Value& wVal, JSON::Value& hVal,
                                 JSON::Value& modeVal) -> std::shared_ptr<void> {
      if (wVal.isNative()) {
        auto& [ptr, type] = wVal.native();
        if (type == typeid(ImageSite) && ptr) {
          doc::Image* src = static_cast<ImageSite*>(ptr.get())->image();
          gfx::Rect bounds(0, 0, src ? src->width() : 0, src ? src->height() : 0);
          if (hVal.isNative()) {
            auto& [bptr, btype] = hVal.native();
            if (btype == typeid(gfx::Rect) && bptr)
              bounds = *static_cast<gfx::Rect*>(bptr.get());
          }
          auto cropped = std::make_shared<ImageSite>();
          cropped->owned = doc::ImageRef(doc::Image::create(
              src ? src->pixelFormat() : doc::IMAGE_RGB, std::max(bounds.w, 1),
              std::max(bounds.h, 1)));
          if (src) {
            for (int y = 0; y < bounds.h; ++y)
              for (int x = 0; x < bounds.w; ++x)
                cropped->owned->putPixel(x, y, src->getPixel(bounds.x + x, bounds.y + y));
          }
          return cropped;
        }
      }
      int w = wVal.isNumber() ? (int)wVal.number() : 0;
      int h = hVal.isNumber() ? (int)hVal.number() : 0;
      doc::PixelFormat format = doc::IMAGE_RGB;
      if (modeVal.isNumber()) {
        int f = (int)modeVal.number();
        if (f >= doc::IMAGE_RGB && f <= doc::IMAGE_BITMAP)
          format = (doc::PixelFormat)f;
      }
      // 0x0 sizes clamp to 1x1; new images start cleared to transparent
      // (uninitialized pixels would leak heap garbage into composites).
      auto site = std::make_shared<ImageSite>();
      site->owned = doc::ImageRef(doc::Image::create(format, std::max(w, 1), std::max(h, 1)));
      doc::clear_image(site->owned.get(), 0);
      return site;
    };

    clazz.addMethod("shrinkBounds") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      int x0 = img.width(), y0 = img.height(), x1 = -1, y1 = -1;
      for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
          doc::color_t p = img.getPixel(x, y);
          bool empty = (img.pixelFormat() == doc::IMAGE_INDEXED) ? (p == 0)
                       : (img.pixelFormat() == doc::IMAGE_GRAYSCALE)
                         ? (doc::graya_getv(p) == 0 && doc::graya_geta(p) == 0)
                         : (doc::rgba_geta(p) == 0);
          if (!empty) {
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
          }
        }
      }
      if (x1 < 0)
        return JSON::makeNative(std::make_shared<gfx::Rect>(gfx::Rect(0, 0, 0, 0)));
      return JSON::makeNative(
          std::make_shared<gfx::Rect>(gfx::Rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1)));
    };

    clazz.addMethod("isEmpty") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
          doc::color_t p = img.getPixel(x, y);
          bool empty = (img.pixelFormat() == doc::IMAGE_INDEXED) ? (p == 0)
                       : (img.pixelFormat() == doc::IMAGE_GRAYSCALE)
                         ? (doc::graya_getv(p) == 0 && doc::graya_geta(p) == 0)
                         : (doc::rgba_geta(p) == 0);
          if (!empty)
            return false;
        }
      }
      return true;
    };

    clazz.addGetter("spec") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      JSON::Value spec;
      auto& o = spec.object();
      o["width"] = (double)img.width();
      o["height"] = (double)img.height();
      o["colorMode"] = (double)img.pixelFormat();
      o["transparentColor"] = site.cel() ? (double)site.cel()->sprite()->transparentColor() : 0.0;
      return spec;
    };

    // frame number follows the script language numbering,
    // like cel() and newCel().
    clazz.addMethod("drawSprite") = [](ImageSite& site, JSON::Value& spriteVal,
                                        JSON::Value& frameVal) -> JSON::Value {
      auto& img = resolveImage(site);
      (void)spriteVal; // SpriteSite is a stateless proxy for the active sprite.
      auto* ctx = app::UIContext::instance();
      auto* doc = ctx ? ctx->activeDocument() : nullptr;
      doc::Sprite* spr = doc ? doc->sprite() : nullptr;
      if (!spr)
        throw std::runtime_error{"drawSprite: no active sprite"};
      int frame = frameVal.isNumber() ? frameFromScript(frameVal.number()) : 0;
      frame = std::clamp(frame, 0, std::max(0, (int)spr->totalFrames() - 1));
      auto fr = (doc::frame_t)frame;
      auto* pal = spr->palette(fr);
      auto toRgba = [spr, pal](doc::Image* src, int x, int y) -> doc::color_t {
        doc::color_t p = src->getPixel(x, y);
        switch (src->pixelFormat()) {
        case doc::IMAGE_GRAYSCALE: {
          int v = doc::graya_getv(p);
          return doc::rgba(v, v, v, doc::graya_geta(p));
        }
        case doc::IMAGE_INDEXED:
          if (p == spr->transparentColor())
            return doc::rgba(0, 0, 0, 0);
          return pal ? pal->entry((int)p) : doc::rgba(0, 0, 0, 0);
        case doc::IMAGE_BITMAP:
          return p ? doc::rgba(255, 255, 255, 255) : doc::rgba(0, 0, 0, 0);
        default:
          return p;
        }
      };
      auto fromRgba = [pal](doc::color_t c, doc::PixelFormat f) -> doc::color_t {
        switch (f) {
        case doc::IMAGE_GRAYSCALE: {
          int v = (doc::rgba_getr(c) + doc::rgba_getg(c) + doc::rgba_getb(c)) / 3;
          return doc::graya(v, doc::rgba_geta(c));
        }
        case doc::IMAGE_BITMAP:
          return doc::rgba_geta(c) > 0 ? 1 : 0;
        case doc::IMAGE_INDEXED: {
          if (!pal)
            return 0;
          int r = doc::rgba_getr(c), g = doc::rgba_getg(c), b = doc::rgba_getb(c);
          int best = 0, bestd = 1 << 30;
          for (int i = 0; i < pal->size(); ++i) {
            doc::color_t e = pal->entry(i);
            int dr = doc::rgba_getr(e) - r, dg = doc::rgba_getg(e) - g, db = doc::rgba_getb(e) - b;
            int d = dr * dr + dg * dg + db * db;
            if (d < bestd) { bestd = d; best = i; }
          }
          return (doc::color_t)best;
        }
        default:
          return c;
        }
      };
      // cel backed images composite into a temp, then land in one undo step.
      auto dstCel = site.cel();
      std::shared_ptr<doc::Image> temp;
      doc::Image* work = &img;
      if (dstCel) {
        temp.reset(doc::Image::createCopy(&img));
        work = temp.get();
      }
      int offX = dstCel ? dstCel->x() : 0;
      int offY = dstCel ? dstCel->y() : 0;
      for (doc::LayerIndex li(0); li < spr->countLayers(); ++li) {
        auto* layer = spr->indexToLayer(li);
        if (!layer || !layer->isImage() || !layer->isVisible())
          continue;
        auto cel = static_cast<doc::LayerImage*>(layer)->cel(fr);
        if (!cel || !cel->image())
          continue;
        doc::Image* src = cel->image();
        int opacity = cel->opacity();
        for (int y = 0; y < src->height(); ++y) {
          for (int x = 0; x < src->width(); ++x) {
            int dx = cel->x() + x - offX;
            int dy = cel->y() + y - offY;
            if ((unsigned)dx >= (unsigned)work->width() || (unsigned)dy >= (unsigned)work->height())
              continue;
            doc::color_t spx = toRgba(src, x, y);
            int sa = doc::rgba_geta(spx) * opacity / 255;
            if (sa <= 0)
              continue;
            if (sa >= 255) {
              work->putPixel(dx, dy, fromRgba(spx, work->pixelFormat()));
              continue;
            }
            doc::color_t dpx = toRgba(work, dx, dy);
            int da = doc::rgba_geta(dpx);
            int outA = sa + da * (255 - sa) / 255;
            if (outA <= 0)
              continue;
            auto blend = [sa, da, outA](int s, int d) {
              return (s * sa + d * da * (255 - sa) / 255) / outA;
            };
            doc::color_t out = doc::rgba(blend(doc::rgba_getr(spx), doc::rgba_getr(dpx)),
                                         blend(doc::rgba_getg(spx), doc::rgba_getg(dpx)),
                                         blend(doc::rgba_getb(spx), doc::rgba_getb(dpx)), outA);
            work->putPixel(dx, dy, fromRgba(out, work->pixelFormat()));
          }
        }
      }
      if (temp) {
        auto cel = imageCel(site);
        ImageWriteTx tx(cel);
        tx.tx().execute(new app::cmd::CopyRegion(&img, temp.get(),
          gfx::Region(img.bounds()), gfx::Point(0, 0)));
        tx.commit();
        tx.document()->notifySpritePixelsModified(
          cel->sprite(),
          gfx::Region(gfx::Rect(cel->x(), cel->y(), img.width(), img.height())),
          cel->frame());
      }
      return {};
    };

    clazz.addMethod("clone") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      auto clone = std::make_shared<ImageSite>();
      clone->owned = doc::ImageRef(doc::Image::createCopy(&img));
      return JSON::makeNative(clone);
    };

    clazz.addMethod("drawPixel") = [](ImageSite& site, double x, double y,
                                       JSON::Value& colorVal) -> JSON::Value {
      auto& img = resolveImage(site);
      if ((unsigned)x >= (unsigned)img.width() || (unsigned)y >= (unsigned)img.height())
        return {};
      const int px = (int)x, py = (int)y;
      doc::color_t color = 0;
      JSON::Value colorCopy = colorVal; // mutable copy (accessors mutate)
      if (colorCopy.isNumber())
        color = (doc::color_t)colorCopy.number();
      else
        color = colorToPixel(colorFromValue(colorCopy).color, img.pixelFormat());
      if (auto cel = site.cel(); cel && cel->image()) {
        // backed by a site: undoable, joins the script's transaction scope.
        ImageWriteTx tx(imageCel(site));
        tx.tx().execute(new app::cmd::SetPixel(&img, px, py, color));
        tx.commit();
        tx.document()->notifySpritePixelsModified(
          cel->sprite(),
          gfx::Region(gfx::Rect(px + cel->x(), py + cel->y(), 1, 1)),
          cel->frame());
      } else {
        // detached (Image() ctor, clone()): no document, write directly.
        img.putPixel(px, py, color);
      }
      return {};
    };

    clazz.addMethod("drawImage") = [](ImageSite& site, JSON::Value& srcVal, JSON::Value& xVal,
                                       JSON::Value& yVal) -> JSON::Value {
      auto& img = resolveImage(site);
      doc::Image* src = nullptr;
      if (srcVal.isNative()) {
        auto& [ptr, type] = srcVal.native();
        if (type == typeid(ImageSite) && ptr)
          src = static_cast<ImageSite*>(ptr.get())->image();
      }
      if (!src)
        throw std::runtime_error{"drawImage: source image expected"};
      // position arrives as x/y numbers or a Point native; both forms occur in scripts.
      int dx = 0, dy = 0;
      if (xVal.isNative()) {
        auto& [posPtr, posType] = xVal.native();
        if (posType == typeid(gfx::Point) && posPtr) {
          auto pos = *static_cast<gfx::Point*>(posPtr.get());
          dx = pos.x;
          dy = pos.y;
        }
      } else {
        if (xVal.isNumber())
          dx = (int)xVal.number();
        if (yVal.isNumber())
          dy = (int)yVal.number();
      }
      gfx::Rect srcRect = src->bounds();
      gfx::Rect dstRect(dx, dy, srcRect.w, srcRect.h);
      gfx::Rect clipped = dstRect.createIntersection(img.bounds());
      if (clipped.w <= 0 || clipped.h <= 0)
        return {};
      srcRect = gfx::Rect(srcRect.x + (clipped.x - dstRect.x),
                            srcRect.y + (clipped.y - dstRect.y), clipped.w, clipped.h);
      if (auto cel = site.cel(); cel && cel->image()) {
        ImageWriteTx tx(imageCel(site));
        tx.tx().execute(new app::cmd::CopyRegion(&img, src, gfx::Region(srcRect),
                                                  gfx::Point(clipped.x, clipped.y)));
        tx.commit();
        tx.document()->notifySpritePixelsModified(
          cel->sprite(),
          gfx::Region(gfx::Rect(clipped.x + cel->x(), clipped.y + cel->y(),
                                 clipped.w, clipped.h)),
          cel->frame());
      } else if (src->pixelFormat() == img.pixelFormat()) {
        img.copy(src, gfx::Clip(clipped.x, clipped.y, srcRect.x, srcRect.y,
                                clipped.w, clipped.h));
      } else {
        for (int y = 0; y < clipped.h; ++y)
          for (int x = 0; x < clipped.w; ++x)
            img.putPixel(clipped.x + x, clipped.y + y,
                         src->getPixel(srcRect.x + x, srcRect.y + y));
      }
      return {};
    };

    clazz.addGetter("width") = [](ImageSite& site) -> JSON::Value {
      return (double)resolveImage(site).width();
    };
    clazz.addGetter("height") = [](ImageSite& site) -> JSON::Value {
      return (double)resolveImage(site).height();
    };
    clazz.addGetter("stride") = [](ImageSite& site) -> JSON::Value {
      return (double)resolveImage(site).getRowStrideSize();
    };
    clazz.addGetter("format") = [](ImageSite& site) -> JSON::Value {
      return (double)resolveImage(site).pixelFormat();
    };
    clazz.addGetter("colorMode") = [](ImageSite& site) -> JSON::Value {
      return (double)resolveImage(site).pixelFormat();
    };

    clazz.addMethod("getPixel") = [](ImageSite& site, double x, double y) -> JSON::Value {
      auto& img = resolveImage(site);
      // out of bounds reads back all bits set, like Aseprite (modes sample
      // neighbor pixels past the canvas edge, e.g. Merge at the border).
      if ((unsigned)x >= (unsigned)img.width() || (unsigned)y >= (unsigned)img.height())
        return (double)0xffffffff;
      return (double)img.getPixel((int)x, (int)y);
    };
    clazz.addNumericMethod("getPixel", [](void* selfPtr, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 2)
        throw std::invalid_argument{"getPixel expects x and y"};
      auto& site = *static_cast<ImageSite*>(selfPtr);
      auto& img = resolveImage(site);
      if ((unsigned)a[0] >= (unsigned)img.width() || (unsigned)a[1] >= (unsigned)img.height())
        return {true, (double)0xffffffff};
      return {true, (double)img.getPixel((int)a[0], (int)a[1])};
    });

    clazz.addMethod("putPixel") = [](ImageSite& site, double x, double y, double color) -> JSON::Value {
      auto& img = resolveImage(site);
      if ((unsigned)x < (unsigned)img.width() && (unsigned)y < (unsigned)img.height()) {
        const int px = (int)x, py = (int)y;
        auto cel = imageCel(site);
        ImageWriteTx tx(cel);
        tx.tx().execute(new app::cmd::SetPixel(&img, px, py, (doc::color_t)color));
        tx.commit();
        // The tool loop's equivalent is updateDirtyArea: the region is
        // sprite-space (the cel may be offset after a trim).
        tx.document()->notifySpritePixelsModified(
          cel->sprite(),
          gfx::Region(gfx::Rect(px + cel->x(), py + cel->y(), 1, 1)),
          cel->frame());
      }
      return {};
    };
    clazz.addNumericMethod("putPixel", [](void* selfPtr, const double* a, int argc) -> JSON::NumericResult {
      if (argc != 3)
        throw std::invalid_argument{"putPixel expects x, y and color"};
      auto& site = *static_cast<ImageSite*>(selfPtr);
      auto& img = resolveImage(site);
      if ((unsigned)a[0] < (unsigned)img.width() && (unsigned)a[1] < (unsigned)img.height()) {
        const int px = (int)a[0], py = (int)a[1];
        auto cel = imageCel(site);
        ImageWriteTx tx(cel);
        tx.tx().execute(new app::cmd::SetPixel(&img, px, py, (doc::color_t)a[2]));
        tx.commit();
        tx.document()->notifySpritePixelsModified(
          cel->sprite(),
          gfx::Region(gfx::Rect(px + cel->x(), py + cel->y(), 1, 1)),
          cel->frame());
      }
      return {};
    });

    clazz.addMethod("clear") = [](ImageSite& site, double color) -> JSON::Value {
      auto& img = resolveImage(site);
      auto cel = imageCel(site);
      ImageWriteTx tx(cel);
      tx.tx().execute(new app::cmd::ClearImage(&img, (doc::color_t)color));
      tx.commit();
      tx.document()->notifySpritePixelsModified(
        cel->sprite(),
        gfx::Region(gfx::Rect(cel->x(), cel->y(), img.width(), img.height())),
        cel->frame());
      return {};
    };

    clazz.addMethod("putImageData") = [](ImageSite& site, JSON::Value& data) -> JSON::Value {
      auto& img = resolveImage(site);
      auto& bytes = data.byteArray();
      if (bytes.size() != std::size_t(img.getRowStrideSize()) * img.height()) {
        std::cout << "Data size mismatch: " << bytes.size() << std::endl;
        return {};
      }
      auto cel = imageCel(site);
      // The script bytes go into a temporary image (one allocation per
      // call); CopyRegion::onExecute writes them into the cel image and
      // captures the old bytes (immediate getPixel visibility + undo).
      auto temp = std::shared_ptr<doc::Image>(
        doc::Image::create(img.pixelFormat(), img.width(), img.height()));
      std::memcpy(temp->getPixelAddress(0, 0), bytes.data(), bytes.size());
      ImageWriteTx tx(cel);
      tx.tx().execute(new app::cmd::CopyRegion(&img, temp.get(),
        gfx::Region(img.bounds()), gfx::Point(0, 0)));
      tx.commit();
      tx.document()->notifySpritePixelsModified(
        cel->sprite(),
        gfx::Region(gfx::Rect(cel->x(), cel->y(), img.width(), img.height())),
        cel->frame());
      if (auto* mgr = ui::Manager::getDefault())
        mgr->invalidate();
      return {};
    };

    clazz.addMethod("getImageData") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      auto* addr = img.getPixelAddress(0, 0);
      std::size_t size = std::size_t(img.getRowStrideSize()) * img.height();
      auto vec = std::make_shared<std::vector<uint8_t>>(addr, addr + size);
      return JSON::Value{vec};
    };

    clazz.addMethod("getPNGData") = [](ImageSite& site) -> JSON::Value {
      auto& img = resolveImage(site);
      auto w = img.width();
      auto h = img.height();
      std::shared_ptr<she::Surface> surface{
        she::instance()->createRgbaSurface(w, h),
        [](she::Surface* s) { s->dispose(); }
      };
      if (!surface)
        return std::string{};

      for (auto y = 0; y < h; ++y)
        for (auto x = 0; x < w; ++x)
          surface->putPixel(img.getPixel(x, y), x, y);

      auto png = she::instance()->encodeSurfaceAsPNG(surface.get());
      if (png.empty())
        throw std::runtime_error{"Failed to encode PNG data"};
      std::string encoded;
      base::encode_base64(png, encoded);
      return std::string{"data:image/png;base64,"} + encoded;
    };
  }
};

static di::provide<Extension, ImageExtension> x{"image"};
