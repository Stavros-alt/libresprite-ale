// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// see extension_manager.h for the lifecycle overview.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/extension_manager.h"

#include "app/app.h"
#include "app/commands/command.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/file/extension_format.h"
#include "app/resource_finder.h"
#include "app/script/app_scripting.h"
#include "app/task_manager.h"
#include "app/ui/app_menuitem.h"
#include "app/ui/keyboard_shortcuts.h"
#include "app/app_menus.h"
#include "base/file_handle.h"
#include "base/fs.h"
#include "base/path.h"
#include "base/string.h"
#include "delta/JSON.hpp"
#include "ui/menu.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace app {
namespace {

// one plugin:newCommand call: id/title/group for the menu pass,
// plus onclick/onenabled function refs, stamped by the engine on crossing into C++.
struct PendingCommand {
  std::string id;
  std::string title;
  std::string group;
  bool separator = false;
};

struct LoadedExtension {
  std::string name;          // manifest "name" (sanitized, == dir name)
  std::string dir;           // extracted package dir
  std::string entryScript;   // first successfully loaded script (for exit())
  JSON::Value prefs;         // preferences table (plain JSON object)
  JSON::Value plugin;        // plugin table handed to init()
  std::vector<PendingCommand> commands;
  std::vector<std::string> keyFiles; // contributed .aseprite-keys paths
  std::vector<ui::Widget*> menuItems; // owned by the menus until removed
};

std::vector<LoadedExtension>& loaded() {
  static std::vector<LoadedExtension> exts;
  return exts;
}

LoadedExtension* findLoaded(const std::string& name) {
  for (auto& ext : loaded())
    if (ext.name == name)
      return &ext;
  return nullptr;
}

std::string sanitizeName(const std::string& name) {
  std::string out = name;
  for (char& ch : out)
    if (!std::isalnum((unsigned char)ch) && ch != '-' && ch != '_')
      ch = '_';
  if (out.empty())
    out = "extension";
  return out;
}

// foo/bar or ./foo resolves under extDir; leading ./ and / stripped.
std::string joinScriptPath(const std::string& dir, const std::string& path) {
  std::string rel = path;
  while (rel.compare(0, 2, "./") == 0)
    rel = rel.substr(2);
  while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\'))
    rel = rel.substr(1);
  return base::join_path(dir, base::fix_path_separators(rel));
}

JSON::Value loadPrefs(const std::string& dir) {
  JSON::Value prefs;
  prefs.object();
  std::string file = base::join_path(dir, "preferences.json");
  if (!base::is_file(file))
    return prefs;
  try {
    std::ifstream ifs(file);
    std::stringstream ss;
    ss << ifs.rdbuf();
    JSON::Value parsed = JSON::parse(ss.str());
    if (parsed.isObject())
      prefs = parsed;
  } catch (...) {
    // corrupt prefs file: start clean (overwritten on unload).
  }
  return prefs;
}

void savePrefs(const std::string& dir, JSON::Value& prefs) {
  try {
    std::ofstream ofs(base::join_path(dir, "preferences.json"),
                      std::ios::binary | std::ios::trunc);
    if (ofs.good())
      ofs << prefs.toJSON();
  } catch (...) {
  }
}

// surfaces a {exception = ...} result from a lua callback on the console.
void reportCallbackError(const char* what, JSON::Value& ret) {
  if (ret.isObject()) {
    auto& obj = ret.object();
    auto it = obj.find("exception");
    if (it != obj.end() && it->second.isString()) {
      AppScripting::consolePrint(std::string(what) + ": " + it->second.string());
      return;
    }
  }
}

class ExtensionCommand : public Command {
public:
  ExtensionCommand(const std::string& id, const std::string& title,
                   JSON::Value onclick, JSON::Value onenabled)
      : Command(id.c_str(), title.c_str(), CmdRecordableFlag),
        m_onclick{std::move(onclick)}, m_onenabled{std::move(onenabled)} {}

protected:
  void onExecute(Context* context) override {
    (void)context;
    JSON::Array args;
    JSON::Value ret = m_onclick(args);
    reportCallbackError(id().c_str(), ret);
  }

  bool onEnabled(Context* context) override {
    (void)context;
    if (!m_onenabled.isFunction())
      return true;
    JSON::Array args;
    try {
      return m_onenabled(args).boolean();
    } catch (const std::exception& e) {
      AppScripting::consolePrint(std::string(id()) + " onenabled: " + e.what());
      return false;
    }
  }

private:
  JSON::Value m_onclick;
  JSON::Value m_onenabled;
};

} // namespace

std::string ExtensionManager::userExtensionsDir() {
  ResourceFinder rf;
  rf.includeUserDir("extensions");
  return rf.getFirstOrCreateDefault();
}

void ExtensionManager::loadAll() {
  std::string root = userExtensionsDir();
  if (!base::is_directory(root))
    return;

  for (const std::string& entry : base::list_files(root)) {
    std::string dir = base::join_path(root, entry);
    if (!base::is_directory(dir))
      continue;
    std::string manifestFile = base::join_path(dir, "package.json");
    if (!base::is_file(manifestFile))
      continue;

    JSON::Value manifest;
    try {
      std::ifstream ifs(manifestFile);
      std::stringstream ss;
      ss << ifs.rdbuf();
      manifest = JSON::parse(ss.str());
    } catch (...) {
      continue;
    }
    if (!manifest.isObject())
      continue;
    auto& mobj = manifest.object();
    auto nameIt = mobj.find("name");
    if (nameIt == mobj.end() || !nameIt->second.isString())
      continue;
    std::string name = sanitizeName(nameIt->second.string());
    if (findLoaded(name))
      continue; // idempotent across rescan/reload

    auto contribIt = mobj.find("contributes");
    if (contribIt == mobj.end() || !contribIt->second.isObject())
      continue;
    auto scriptsIt = contribIt->second.object().find("scripts");
    if (scriptsIt == contribIt->second.object().end() || !scriptsIt->second.isArray())
      continue;

    LoadedExtension ext;
    ext.name = name;
    ext.dir = dir;
    ext.prefs = loadPrefs(dir);

    // the plugin table: newCommand registers, preferences persist;
    // plain JSON, read back and saved at unload. no metatables needed.
    LoadedExtension* self = nullptr; // set after push (vector may move)
    {
      JSON::Value plugin;
      auto& pobj = plugin.object();
      pobj["preferences"] = ext.prefs;
      auto newCommandFn =
          std::make_shared<JSON::Function>([name](const JSON::Array& args) -> JSON::Value {
            LoadedExtension* ext = findLoaded(name);
            JSON::Value ret{JSON::Special::Undefined};
            if (!ext || args.empty())
              return ret;
            // colon calls pass the plugin table first, dot calls pass the spec.
            // take the first object arg carrying an id.
            JSON::Value specVal{JSON::Special::Undefined};
            for (auto& arg : args) {
              JSON::Value candidate = arg; // mutable copy (accessors mutate)
              if (!candidate.isObject())
                continue;
              auto& cobj = candidate.object();
              auto idIt = cobj.find("id");
              if (idIt != cobj.end() && idIt->second.isString()) {
                specVal = candidate;
                break;
              }
              if (specVal.isUndefined())
                specVal = candidate;
            }
            if (!specVal.isObject())
              return ret;
            auto& spec = specVal.object();
            auto getStr = [&](const char* key) -> std::string {
              auto it = spec.find(key);
              return (it != spec.end() && it->second.isString()) ? it->second.string()
                                                                : std::string{};
            };
            std::string id = getStr("id");
            std::string title = getStr("title");
            std::string group = getStr("group");
            auto onClickIt = spec.find("onclick");
            if (id.empty() || title.empty() || onClickIt == spec.end() ||
                !onClickIt->second.isFunction()) {
              AppScripting::consolePrint(name + ": newCommand needs {id, title, onclick}");
              return ret;
            }
            JSON::Value onenabled{JSON::Special::Undefined};
            auto onEnabledIt = spec.find("onenabled");
            if (onEnabledIt != spec.end() && onEnabledIt->second.isFunction())
              onenabled = onEnabledIt->second;
            auto* cmd = new ExtensionCommand(id, title, onClickIt->second, onenabled);
            if (!CommandsModule::instance()->registerCommand(cmd)) {
              delete cmd;
              AppScripting::consolePrint(name + ": command id already registered: " + id);
              return ret;
            }
            ext->commands.push_back({id, title, group});
            return ret;
          });
      pobj["newCommand"] = JSON::FunctionRef{newCommandFn};
      // menu groups only scope placement (first group token names the
      // menu); the commands land in the parent menu either way.
      auto menuGroupFn = std::make_shared<JSON::Function>(
          [](const JSON::Array&) -> JSON::Value {
            return JSON::Value{JSON::Special::Undefined};
          });
      pobj["newMenuGroup"] = JSON::FunctionRef{menuGroupFn};
      auto menuSeparatorFn = std::make_shared<JSON::Function>(
          [name](const JSON::Array& args) -> JSON::Value {
            LoadedExtension* ext = findLoaded(name);
            JSON::Value ret{JSON::Special::Undefined};
            if (!ext || args.empty())
              return ret;
            std::string group;
            for (auto& arg : args) {
              JSON::Value candidate = arg; // mutable copy (accessors mutate)
              if (!candidate.isObject())
                continue;
              auto& cobj = candidate.object();
              auto it = cobj.find("group");
              if (it != cobj.end() && it->second.isString()) {
                group = it->second.string();
                break;
              }
            }
            if (group.empty())
              return ret;
            ext->commands.push_back({"", "", group, true});
            return ret;
          });
      pobj["newMenuSeparator"] = JSON::FunctionRef{menuSeparatorFn};
      ext.plugin = plugin;
    }

    loaded().push_back(std::move(ext));
    self = &loaded().back();

    // eval entry scripts, calling init(plugin) for each.
    for (auto& scriptVal : scriptsIt->second.array()) {
      if (!scriptVal.isObject())
        continue;
      auto& sobj = scriptVal.object();
      auto pathIt = sobj.find("path");
      if (pathIt == sobj.end() || !pathIt->second.isString())
        continue;
      std::string script = joinScriptPath(self->dir, pathIt->second.string());
      std::string ext = base::string_to_lower(base::get_file_extension(script));
      if (ext != "lua")
        continue; // Aseprite extensions are Lua
      if (AppScripting::loadExtensionScript(script, self->plugin)) {
        if (self->entryScript.empty())
          self->entryScript = script;
      }
    }

    // key files load later, after the shortcuts table exists,
    // so a clear cannot wipe them.
    auto keysIt = contribIt->second.object().find("keys");
    if (keysIt != contribIt->second.object().end() && keysIt->second.isArray()) {
      for (auto& keyVal : keysIt->second.array()) {
        if (!keyVal.isObject())
          continue;
        auto& kobj = keyVal.object();
        auto pathIt = kobj.find("path");
        if (pathIt == kobj.end() || !pathIt->second.isString())
          continue;
        std::string keyFile = joinScriptPath(self->dir, pathIt->second.string());
        if (base::is_file(keyFile))
          self->keyFiles.push_back(keyFile);
      }
    }

    // drop extensions whose entry scripts all failed: nothing registered.
    if (self->entryScript.empty() && self->commands.empty()) {
      loaded().pop_back();
    }
  }
}

void ExtensionManager::loadShortcutContributions() {
  auto* shortcuts = app::KeyboardShortcuts::instance();
  if (!shortcuts)
    return;
  for (auto& ext : loaded())
    for (auto& keyFile : ext.keyFiles)
      shortcuts->importFile(keyFile, app::KeySource::UserDefined);
}

void ExtensionManager::rebuildMenus() {
  AppMenus* menus = AppMenus::instance();
  if (!menus)
    return;

  for (auto& ext : loaded()) {
    for (ui::Widget* item : ext.menuItems) {
      if (item && item->parent())
        item->parent()->removeChild(item);
      delete item;
    }
    ext.menuItems.clear();

    for (auto& pending : ext.commands) {
      Command* cmd = nullptr;
      if (!pending.separator) {
        cmd = CommandsModule::instance()->getCommandByName(pending.id.c_str());
        if (!cmd)
          continue;
      }
      ui::Menu* target = nullptr;
      // Aseprite menu groups are "<menu>_<section>": the first token
      // names the top level menu (ids defined in data/gui.xml).
      std::string group = pending.group;
      auto cut = group.find_first_of("_/");
      std::string menuId = (cut == std::string::npos) ? group : group.substr(0, cut);
      if (!menuId.empty())
        target = menus->template getById<ui::Menu>(menuId);
      if (!target)
        target = menus->template getById<ui::Menu>("script_list");
      if (!target)
        continue;
      ui::Widget* item = pending.separator
          ? static_cast<ui::Widget*>(new ui::MenuSeparator)
          : static_cast<ui::Widget*>(new AppMenuItem(pending.title.c_str(), cmd, Params()));
      // in script_list, insert before the trailing separator so the
      // script scanner trimming from the back never touches extension items.
      auto& children = target->children();
      if (!children.empty() && children.back()->type() == ui::kSeparatorWidget)
        target->insertChild((int)children.size() - 1, item);
      else
        target->addChild(item);
      ext.menuItems.push_back(item);
    }
  }
}

void ExtensionManager::unloadAll() {
  for (auto& ext : loaded()) {
    if (!ext.entryScript.empty())
      AppScripting::unloadExtensionScript(ext.entryScript, ext.plugin);
    // the plugin table carries preferences through Lua and back.
    try {
      auto& pobj = ext.plugin.object();
      auto it = pobj.find("preferences");
      if (it != pobj.end())
        savePrefs(ext.dir, it->second);
      else
        savePrefs(ext.dir, ext.prefs);
    } catch (...) {
      savePrefs(ext.dir, ext.prefs);
    }
  }
  loaded().clear();
}

bool ExtensionManager::installPackage(const std::string& zipPath) {
#if __has_include(<archive.h>)
  // peek at the manifest without extracting.
  base::FileHandle handle(base::open_file_with_exception(zipPath.c_str(), "rb"));
  Archive archive{handle.get()};
  std::string manifestText;
  try {
    manifestText = archive.readFile("package.json");
  } catch (...) {
    return false; // no manifest: not a script package
  }
  JSON::Value manifest;
  try {
    manifest = JSON::parse(manifestText);
  } catch (...) {
    return false;
  }
  if (!manifest.isObject())
    return false;
  auto& mobj = manifest.object();
  auto contribIt = mobj.find("contributes");
  if (contribIt == mobj.end() || !contribIt->second.isObject())
    return false;
  auto& cobj = contribIt->second.object();
  if (!cobj.count("scripts"))
    return false; // theme (or unknown): legacy path handles it
  auto scriptsIt = cobj.find("scripts");
  if (!scriptsIt->second.isArray() || scriptsIt->second.array().empty())
    return false;

  std::string name = "extension";
  auto nameIt = mobj.find("name");
  if (nameIt != mobj.end() && nameIt->second.isString() && !nameIt->second.string().empty())
    name = sanitizeName(nameIt->second.string());

  std::string root = userExtensionsDir();
  std::string dest = base::join_path(root, name);
  {
    // fresh staging dir + atomic move (same rationale as the theme
    // path): upgrading removes any existing install first.
    base::make_all_directories(root);
    auto staging = extension_format_detail::makeStagingDirectory(root);
    try {
      base::FileHandle h2(base::open_file_with_exception(zipPath.c_str(), "rb"));
      Archive a2{h2.get()};
      a2.extractTo(staging);
      std::error_code ec;
      if (base::is_directory(dest))
        std::filesystem::remove_all(dest, ec);
      base::move_file(staging, dest);
    } catch (...) {
      std::error_code ec;
      std::filesystem::remove_all(staging, ec);
      throw;
    }
  }

  // the install happens off the UI thread; loading runs on the UI thread.
  // menus exist only in GUI mode (headless runs use commands directly).
  TaskManager::instance().delayed([=] {
    ExtensionManager::loadAll();
    if (App::instance()->isGui())
      AppMenus::instance()->rebuildScriptsList();
  });
  return true;
#else
  (void)zipPath;
  return false;
#endif
}

} // namespace app
