// LibreSprite | Copyright (C) 2023-2026 LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.
//

#if __has_include(<archive.h>)

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/extension_manager.h"
#include "app/file/file.h"
#include "app/file/file_format.h"
#include "app/file/format_options.h"
#include "app/pref/preferences.h"
#include "app/resource_finder.h"
#include "app/task_manager.h"
#include "base/file_handle.h"
#include "base/fs.h"
#include "base/path.h"
#include "delta/JSON.hpp"
#include "ui/alert.h"

#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

// Included last: on Windows, <archive_entry.h> drags in <windows.h>, whose
// macros (TRANSPARENT, IMAGE_BITMAP, DIFFERENCE, ...) collide with
// identically-named enum members in the headers above.
#include "app/file/extension_format.h"

namespace app {

using namespace base;

class ExtensionFormat : public FileFormat {
  const char* onGetName() const override { return "aseprite-extension"; }
  const char* onGetExtensions() const override { return "aseprite-extension"; }
  int onGetFlags() const override {
    return FILE_SUPPORT_LOAD;
  }

  bool onLoad(FileOp* fop) override;
  bool onSave(FileOp* fop) override {return false;}
};

static FileFormat::Regular<ExtensionFormat> ff{"extension"};

bool ExtensionFormat::onLoad(FileOp* fop)
{
  if (fop->isOneFrame())
    return false;

  auto filename = fop->filename();

  // script packages install into the user extensions dir; anything
  // else keeps the legacy theme path below.
  if (ExtensionManager::installPackage(filename))
    return true;

  {
    std::vector<std::pair<std::string, std::string>> themes;
    try {
      FileHandle peek(open_file_with_exception(filename, "rb"));
      Archive peekArchive{peek.get()};
      JSON::Value manifest = JSON::parse(peekArchive.readFile("package.json"));
      if (manifest.isObject()) {
        auto& mobj = manifest.object();
        auto contribIt = mobj.find("contributes");
        if (contribIt != mobj.end() && contribIt->second.isObject()) {
          auto& cobj = contribIt->second.object();
          auto themesIt = cobj.find("themes");
          if (themesIt != cobj.end() && themesIt->second.isArray()) {
            for (auto& themeVal : themesIt->second.array()) {
              if (!themeVal.isObject())
                continue;
              auto& tobj = themeVal.object();
              auto getStr = [&](const char* key) -> std::string {
                auto it = tobj.find(key);
                return (it != tobj.end() && it->second.isString())
                  ? it->second.string() : std::string{};
              };
              std::string path = getStr("path");
              while (path.compare(0, 2, "./") == 0)
                path = path.substr(2);
              while (!path.empty() && (path[0] == '/' || path[0] == '\\'))
                path = path.substr(1);
              if (path.empty())
                continue;
              std::string id = getStr("id");
              if (id.empty()) {
                auto cut = path.find_last_of("/\\");
                id = (cut == std::string::npos) ? path : path.substr(cut + 1);
              }
              for (char& ch : id)
                if (!std::isalnum((unsigned char)ch) && ch != '-' && ch != '_')
                  ch = '_';
              if (!id.empty())
                themes.emplace_back(id, path);
            }
          }
        }
      }
    } catch (...) {
    }

    if (!themes.empty()) {
      std::string skins;
      {
        ResourceFinder rf;
        rf.includeDataDir("skins");
        skins = rf.defaultFilename();
      }
      base::make_all_directories(skins);

      // wrapper folders aren't loadable skins
      auto wrapperName = base::replace_extension(base::get_file_name(filename), "");
      wrapperName.pop_back();
      auto wrapperPath = skins + base::path_separator + wrapperName;
      if (base::is_file(base::join_path(wrapperPath, "package.json"))) {
        std::error_code ec;
        std::filesystem::remove_all(wrapperPath, ec);
      }

      auto stagingPath = extension_format_detail::makeStagingDirectory(skins);
      try {
        FileHandle handle(open_file_with_exception(filename, "rb"));
        Archive archive{handle.get()};
        archive.extractTo(stagingPath);
        for (auto& theme : themes) {
          auto src = base::join_path(stagingPath,
                                     base::fix_path_separators(theme.second));
          auto dest = skins + base::path_separator + theme.first;
          if (!base::is_directory(src))
            continue;
          if (base::is_directory(dest)) {
            std::error_code ec;
            std::filesystem::remove_all(dest, ec);
          }
          base::move_file(src, dest);
        }
      } catch (...) {
        std::error_code ec;
        std::filesystem::remove_all(stagingPath, ec);
        throw;
      }
      {
        std::error_code ec;
        std::filesystem::remove_all(stagingPath, ec);
      }

      auto selected = themes.front().first;
      if (selected != Preferences::instance().theme.selected()) {
        TaskManager::instance().delayed([=]{
          Preferences::instance().theme.selected(selected);
          ui::Alert::show(PACKAGE "<<You must restart the program to see the selected theme" "||&OK");
        });
      }
      return true;
    }
  }

  FileHandle handle(open_file_with_exception(filename, "rb"));
  Archive archive{handle.get()};

  std::string skins;
  {
    ResourceFinder rf;
    rf.includeDataDir("skins");
    skins = rf.defaultFilename();
  }

  auto themeName = base::replace_extension(base::get_file_name(filename), "");
  themeName.pop_back();

  auto themePath = skins + base::path_separator + themeName;
  if (!base::is_directory(themePath)) {
    // Extract into a fresh staging directory and atomically move it into
    // place instead of extracting straight into themePath: a concurrent
    // local process could otherwise plant a symlink inside the
    // just-mkdir'd, still-empty themePath before extraction writes into it.
    base::make_all_directories(skins);
    auto stagingPath = extension_format_detail::makeStagingDirectory(skins);
    try {
      archive.extractTo(stagingPath);
      base::move_file(stagingPath, themePath);
    }
    catch (...) {
      std::error_code ec;
      std::filesystem::remove_all(stagingPath, ec);
      throw;
    }
  }

  if (themeName != Preferences::instance().theme.selected()) {
    TaskManager::instance().delayed([=]{
      Preferences::instance().theme.selected(themeName);
      ui::Alert::show(PACKAGE "<<You must restart the program to see the selected theme" "||&OK");
    });
  }

  return true;
}

} // namespace app

#endif
