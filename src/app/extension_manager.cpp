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
#include <unordered_map>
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

struct PendingMenuGroup {
  std::string id;
  std::string title;
  std::string group;
};

struct LoadedExtension {
  std::string name;          // manifest "name" (sanitized, == dir name)
  std::string dir;           // extracted package dir
  std::string entryScript;   // first successfully loaded script (for exit())
  JSON::Value prefs;         // preferences table (plain JSON object)
  JSON::Value plugin;        // plugin table handed to init()
  std::vector<PendingCommand> commands;
  std::vector<PendingMenuGroup> groups;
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
                   JSON::Value onclick, JSON::Value onenabled,
                   JSON::Value onchecked)
      : Command(id.c_str(), title.c_str(), CmdRecordableFlag),
        m_onclick{std::move(onclick)}, m_onenabled{std::move(onenabled)},
        m_onchecked{std::move(onchecked)} {}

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

  bool onChecked(Context* context) override {
    (void)context;
    if (!m_onchecked.isFunction())
      return false;
    JSON::Array args;
    try {
      return m_onchecked(args).boolean();
    } catch (const std::exception& e) {
      AppScripting::consolePrint(std::string(id()) + " onchecked: " + e.what());
      return false;
    }
  }

private:
  JSON::Value m_onclick;
  JSON::Value m_onenabled;
  JSON::Value m_onchecked;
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
      // aseprite extensions resolve their modules relative to plugin.path.
      pobj["path"] = dir;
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
            JSON::Value onchecked{JSON::Special::Undefined};
            auto onCheckedIt = spec.find("onchecked");
            if (onCheckedIt != spec.end() && onCheckedIt->second.isFunction())
              onchecked = onCheckedIt->second;
            auto* cmd =
                new ExtensionCommand(id, title, onClickIt->second, onenabled, onchecked);
            if (!CommandsModule::instance()->registerCommand(cmd)) {
              delete cmd;
              AppScripting::consolePrint(name + ": command id already registered: " + id);
              return ret;
            }
            ext->commands.push_back({id, title, group});
            return ret;
          });
      pobj["newCommand"] = JSON::FunctionRef{newCommandFn};
      auto menuGroupFn = std::make_shared<JSON::Function>(
          [name](const JSON::Array& args) -> JSON::Value {
            LoadedExtension* ext = findLoaded(name);
            JSON::Value ret{JSON::Special::Undefined};
            if (!ext || args.empty())
              return ret;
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
            if (id.empty() || title.empty()) {
              AppScripting::consolePrint(name + ": newMenuGroup needs {id, title}");
              return ret;
            }
            ext->groups.push_back({id, title, getStr("group")});
            return ret;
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

    // key files load after the shortcuts table exists so a clear cannot wipe loaded keys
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
  ui::Menu* scriptList = menus->template getById<ui::Menu>("script_list");

  // whole string may be a menu id, else first token names the menu
  auto resolveTop = [&](const std::string& group) -> ui::Menu* {
    if (group.empty())
      return nullptr;
    if (auto* m = menus->template getById<ui::Menu>(group))
      return m;
    // aseprite edit_fx lands in the FX submenu, whose id differs here.
    if (group == "edit_fx")
      if (auto* m = menus->template getById<ui::Menu>("fx_popup"))
        return m;
    auto cut = group.find_first_of("_/");
    std::string menuId = (cut == std::string::npos) ? group : group.substr(0, cut);
    return menuId.empty() ? nullptr : menus->template getById<ui::Menu>(menuId);
  };
  // section groups insert after the item tagged "<group>_end" in gui.xml
  auto resolveAnchor = [&](const std::string& group,
                           ui::Menu* target) -> ui::Widget* {
    if (group.empty() || !target)
      return nullptr;
    auto* anchor = menus->template getById<ui::Widget>(group + "_end");
    if (!anchor)
      return nullptr;
    if (anchor->parent() == target)
      return anchor;
    // menu anchors register the submenu, map back to the owning item
    auto* sub = dynamic_cast<ui::Menu*>(anchor);
    auto* owner = sub ? sub->getOwnerMenuItem() : nullptr;
    return (owner && owner->parent() == target) ? anchor : nullptr;
  };
  std::unordered_map<ui::Widget*, int> insertedAtAnchor;
  auto insertItem = [&](ui::Menu* target, ui::Widget* item, ui::Widget* anchor) {
    auto& children = target->children();
    if (anchor) {
      int idx = -1;
      for (int i = 0; i < (int)children.size(); ++i) {
        auto* child = children[i];
        auto* mi = dynamic_cast<ui::MenuItem*>(child);
        if (child == anchor || (mi && mi->getSubmenu() == anchor))
          idx = i;
      }
      if (idx >= 0) {
        int& count = insertedAtAnchor[anchor];
        target->insertChild(idx + 1 + count++, item);
        return;
      }
    }
    // in script_list, insert before the trailing separator so the
    // script scanner trimming from the back never touches extension items.
    if (target == scriptList && !children.empty() &&
        children.back()->type() == ui::kSeparatorWidget)
      target->insertChild((int)children.size() - 1, item);
    else
      target->addChild(item);
  };

  for (auto& ext : loaded()) {
    for (ui::Widget* item : ext.menuItems) {
      if (item && item->parent())
        item->parent()->removeChild(item);
      delete item;
    }
    ext.menuItems.clear();

    // nested items are owned by the submenu tree, track only roots
    std::unordered_map<std::string, ui::Menu*> groupMenus;
    for (auto& group : ext.groups) {
      if (group.id.empty() || groupMenus.count(group.id))
        continue;
      ui::Menu* parent = nullptr;
      bool parentIsOwn = false;
      auto pit = groupMenus.find(group.group);
      if (pit != groupMenus.end()) {
        parent = pit->second;
        parentIsOwn = true;
      } else {
        parent = resolveTop(group.group);
      }
      if (!parent)
        parent = scriptList;
      if (!parent)
        continue;
      auto* item = new AppMenuItem(group.title.c_str(), nullptr, Params());
      auto* sub = new ui::Menu();
      item->setSubmenu(sub);
      insertItem(parent, item,
                 parentIsOwn ? nullptr : resolveAnchor(group.group, parent));
      if (!parentIsOwn)
        ext.menuItems.push_back(item);
      groupMenus[group.id] = sub;
    }

    for (auto& pending : ext.commands) {
      Command* cmd = nullptr;
      if (!pending.separator) {
        cmd = CommandsModule::instance()->getCommandByName(pending.id.c_str());
        if (!cmd)
          continue;
      }
      ui::Menu* target = nullptr;
      bool targetIsOwn = false;
      auto git = groupMenus.find(pending.group);
      if (git != groupMenus.end()) {
        target = git->second;
        targetIsOwn = true;
      } else {
        target = resolveTop(pending.group);
      }
      if (!target)
        target = scriptList;
      if (!target)
        continue;
      ui::Widget* item = pending.separator
          ? static_cast<ui::Widget*>(new ui::MenuSeparator)
          : static_cast<ui::Widget*>(new AppMenuItem(pending.title.c_str(), cmd, Params()));
      insertItem(target, item,
                 targetIsOwn ? nullptr : resolveAnchor(pending.group, target));
      if (!targetIsOwn)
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
    // fresh staging dir plus atomic move
    // upgrading removes any existing install first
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
