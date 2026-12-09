// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// runtime support for .aseprite-extension packages carrying lua scripts.
// install, loadAll, rebuildMenus, unloadAll, in fixed order.

#pragma once

#include <string>

namespace app {

class ExtensionManager {
public:
  // user extensions root (created on demand).
  static std::string userExtensionsDir();

  // eval+init every newly found extension (safe to call repeatedly).
  static void loadAll();
  // refresh menu items for loaded extensions (call after menus exist).
  static void rebuildMenus();
  // reimports contributed .aseprite-keys after a shortcuts clear.
  // runs between the defaults and the user file, so user keys win.
  static void loadShortcutContributions();
  // exit(plugin) + save preferences for every loaded extension.
  static void unloadAll();

  // installs an .aseprite-extension file into the user extensions dir.
  // true for a script package; false means use the theme path.
  static bool installPackage(const std::string& zipPath);
};

} // namespace app
