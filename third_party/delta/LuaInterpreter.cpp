// LibreSprite
// Copyright (C) 2026 LibreSprite contributors
//
// lua 5.4 engine behind delta's Interpreter interface: eval, value marshalling,
// flat class bindings, dofile rooted at the evaluated file's directory.

#include "Interpreter.hpp"
#include "Shared.hpp"
#include "di.hpp"

#include <cstring>
#include <iostream>
#include <list>
#include <memory>
#include <stdexcept>
#include <typeindex>
#include <unordered_map>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

namespace {

// holds a native object inside Lua userdata (placement new, __gc destroys).
struct LuaNative {
  std::shared_ptr<void> ptr;
  std::type_index type = typeid(void);
};

const char* kNativeMetatablePrefix = "libresprite.native:";

std::string metatableName(const std::string& className) {
  return std::string{kNativeMetatablePrefix} + className;
}

} // namespace

class LuaInterpreter : public Interpreter {
public:
  lua_State* L = nullptr;
  const void* token = nullptr;
  std::string currentDir; // dofile base: dir of the file under eval
  std::vector<int> luaFunctionRefs; // registry refs, freed at teardown

  // API functions live here so the C closures' upvalues stay valid.
  struct FunctionData {
    std::function<JSON::Value(JSON::Array&)> func;
    LuaInterpreter* owner = nullptr;
  };
  std::list<FunctionData> functionDataList;
  // heap copies of host callables handed to Lua; the source is often temporary.
  // freed at env teardown.
  std::vector<std::unique_ptr<JSON::Function>> functionCopies;

  // engine binding per class (created by addClass, filled by
  // addMethod/addGetSet as addExtension iterates the ExportableClass).
  struct LuaClassDef : public ClassDef {
    LuaInterpreter* owner = nullptr;
    std::string name;
    std::type_index base{typeid(void)};
    std::type_index derived{typeid(void)};
    ClassCtor ctor;
    std::unordered_map<std::string, std::function<JSON::Value(void*, JSON::Array&)>> methods;
    std::unordered_map<std::string, std::function<JSON::Value(void*)>> getters;
    std::unordered_map<std::string, std::function<void(void*, JSON::Value&)>> setters;
    std::unordered_map<std::string, JSON::NumericMethod> numericMethods;

    LuaClassDef(LuaInterpreter* owner, const std::string& name,
                std::type_index base, std::type_index derived,
                const ClassCtor& ctor)
        : ClassDef(ctor), owner{owner}, name{name},
          base{base}, derived{derived}, ctor{ctor} {}

    void publish();

    void addMethod(const std::string& mname,
                   const std::function<JSON::Value(void*, JSON::Array&)>& func) override {
      methods[mname] = func;
      publish();
    }
    void addNumericMethod(const std::string& mname,
                          const JSON::NumericMethod& func) override {
      numericMethods[mname] = func;
      publish();
    }
    void addGetSet(const std::string& mname,
                   const std::function<JSON::Value(void*)>& get,
                   const std::function<void(void*, JSON::Value&)>& set) override {
      if (get)
        getters[mname] = get;
      if (set)
        setters[mname] = set;
      publish();
    }
  };

  std::unordered_map<std::string, std::shared_ptr<LuaClassDef>> classDefs;
  std::unordered_map<std::type_index, LuaClassDef*> classDefByType;

  LuaInterpreter() {
    L = luaL_newstate();
    if (!L)
      throw std::runtime_error{"Failed to create Lua state"};
    luaL_openlibs(L);

    // identity memo: table with weak values in the registry.
    lua_newtable(L);
    lua_newtable(L); // metatable
    lua_pushstring(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    memoRef = luaL_ref(L, LUA_REGISTRYINDEX);

    // print(...) goes to stdout for scripts.
    lua_pushlightuserdata(L, this);
    lua_pushcclosure(L, &LuaInterpreter::luaPrint, 1);
    lua_setglobal(L, "print");

    // dofile resolves relative paths against the evaluated file's dir.
    lua_pushlightuserdata(L, this);
    lua_pushcclosure(L, &LuaInterpreter::luaDofile, 1);
    lua_setglobal(L, "dofile");
  }

  ~LuaInterpreter() override {
    if (L) {
      for (int ref : luaFunctionRefs)
        luaL_unref(L, LUA_REGISTRYINDEX, ref);
      lua_close(L);
      L = nullptr;
    }
  }

  void setToken(const void* tok) override { token = tok; }

  // interpreter interface

  JSON::Value eval(const std::string& script, const std::string& path,
                   EvalType type) override {
    (void)type; // Lua chunks have no module/script split
    TokenGuard tokenGuard{token};
    currentDir = dirOf(path);
    int status = luaL_loadstring(L, script.c_str());
    if (status != LUA_OK) {
      std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load error";
      lua_pop(L, 1);
      throw std::runtime_error{"Lua load error in " + path + ": " + err};
    }
    status = lua_pcall(L, 0, 1, 0);
    if (status != LUA_OK) {
      std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "runtime error";
      lua_pop(L, 1);
      throw std::runtime_error{"Lua error in " + path + ": " + err};
    }
    JSON::Value ret{JSON::Special::Undefined};
    luaToValue(-1, ret);
    lua_pop(L, 1);
    return ret;
  }

  void tick() override {
    // no async work, so tick() does nothing.
    TokenGuard tokenGuard{token};
  }

  void addGlobalValue(const std::string& name, JSON::Value& value) override {
    valueToLua(value);
    lua_setglobal(L, name.c_str());
  }

  void addAPIFunction(const std::string& name,
                      const std::function<JSON::Value(JSON::Array&)>& func) override {
    functionDataList.push_back({func, this});
    lua_pushlightuserdata(L, &functionDataList.back());
    lua_pushcclosure(L, &LuaInterpreter::apiFunctionEntry, 1);
    lua_setglobal(L, name.c_str());
  }

  void addModuleSearchPath(const std::string& dir) override {
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) {
      lua_pop(L, 1);
      return;
    }
    lua_getfield(L, -1, "path");
    const char* cur = lua_tostring(L, -1);
    std::string path = cur ? cur : "";
    path += ";" + dir + "/?.lua;" + dir + "/?/init.lua";
    lua_pop(L, 1);
    lua_pushstring(L, path.c_str());
    lua_setfield(L, -2, "path");
    lua_pop(L, 1);
  }

  void reportError(const std::exception& e) override {
    std::cerr << "Lua error: " << e.what() << std::endl;
  }

  ClassDef& addClass(const std::string& name, std::type_index base,
                     std::type_index derived, const ClassCtor& ctor) override {
    auto& def = classDefs[name];
    if (!def) {
      def = std::make_shared<LuaClassDef>(this, name, base, derived, ctor);
      classDefByType[derived] = def.get();

      // Class{...} forwards to Class.new(...), matching Aseprite's constructor syntax.
      lua_newtable(L); // class table
      lua_pushlightuserdata(L, def.get());
      lua_pushcclosure(L, &LuaInterpreter::classNew, 1);
      lua_setfield(L, -2, "new");
      lua_newtable(L); // class metatable
      lua_pushlightuserdata(L, def.get());
      lua_pushcclosure(L, &LuaInterpreter::classCall, 1);
      lua_setfield(L, -2, "__call");
      lua_setmetatable(L, -2);
      lua_setglobal(L, name.c_str());

      luaL_newmetatable(L, metatableName(name).c_str());
      lua_pushboolean(L, 1);
      lua_setfield(L, -2, "__libresprite_native");
      lua_newtable(L); // method table
      lua_setfield(L, -2, "__methods");
      lua_pushlightuserdata(L, def.get());
      lua_pushcclosure(L, &LuaInterpreter::instanceIndex, 1);
      lua_setfield(L, -2, "__index");
      lua_pushlightuserdata(L, def.get());
      lua_pushcclosure(L, &LuaInterpreter::instanceNewIndex, 1);
      lua_setfield(L, -2, "__newindex");
      lua_pushcfunction(L, &LuaInterpreter::instanceGC);
      lua_setfield(L, -2, "__gc");
      lua_pop(L, 1); // metatable
      def->publish();
    }
    return *def;
  }

  // marshalling: Lua to JSON::Value

  void luaToValue(int idx, JSON::Value& out) {
    int t = lua_type(L, idx);
    switch (t) {
    case LUA_TNONE:
    case LUA_TNIL:
      out = JSON::Value{JSON::Special::Undefined};
      return;
    case LUA_TBOOLEAN:
      out = JSON::Value{lua_toboolean(L, idx) != 0};
      return;
    case LUA_TNUMBER:
      out = JSON::Value{(double)lua_tonumber(L, idx)};
      return;
    case LUA_TSTRING: {
      size_t len = 0;
      const char* s = lua_tolstring(L, idx, &len);
      out = JSON::Value{std::string{s, len}};
      return;
    }
    case LUA_TFUNCTION: {
      lua_pushvalue(L, idx);
      int ref = luaL_ref(L, LUA_REGISTRYINDEX);
      luaFunctionRefs.push_back(ref);
      const void* tok = Interpreter::currentToken();
      auto wrapper = [this, ref, tok](const JSON::Array& args) -> JSON::Value {
        TokenGuard tokenGuard{tok};
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        for (auto& arg : args)
          valueToLua(const_cast<JSON::Value&>(arg));
        if (lua_pcall(L, (int)args.size(), 1, 0) != LUA_OK) {
          std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "callback error";
          lua_pop(L, 1);
          JSON::Value ev;
          ev.object();
          ev["exception"] = std::string("Lua exception: ") + err;
          return ev;
        }
        JSON::Value ret{JSON::Special::Undefined};
        luaToValue(-1, ret);
        lua_pop(L, 1);
        return ret;
      };
      out = JSON::FunctionRef{std::move(wrapper), ref};
      return;
    }
    case LUA_TUSERDATA: {
      if (LuaNative* nat = testNative(idx)) {
        out = JSON::Value{JSON::NativeRef{nat->ptr, nat->type}};
        return;
      }
      out = JSON::Value{JSON::Special::Undefined};
      return;
    }
    case LUA_TTABLE: {
      int abs = lua_absindex(L, idx);
      // array iff keys are exactly 1..n with no other keys.
      lua_pushnil(L);
      bool isArray = true;
      size_t n = 0;
      while (lua_next(L, abs) != 0) {
        if (lua_type(L, -2) != LUA_TNUMBER || lua_tointeger(L, -2) != (lua_Integer)(n + 1))
          isArray = false;
        else
          ++n;
        lua_pop(L, 1);
      }
      if (isArray && n == (size_t)lua_rawlen(L, abs)) {
        auto arr = std::make_shared<JSON::Array>();
        arr->reserve(n);
        for (size_t i = 1; i <= n; ++i) {
          lua_rawgeti(L, abs, (lua_Integer)i);
          JSON::Value v;
          luaToValue(-1, v);
          arr->push_back(v);
          lua_pop(L, 1);
        }
        out = JSON::Value{arr};
        return;
      }
      auto obj = std::make_shared<JSON::Object>();
      lua_pushnil(L);
      while (lua_next(L, abs) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
          JSON::Value v;
          luaToValue(-1, v);
          (*obj)[lua_tostring(L, -2)] = v;
        }
        lua_pop(L, 1);
      }
      out = JSON::Value{obj};
      return;
    }
    default:
      out = JSON::Value{JSON::Special::Undefined};
      return;
    }
  }

  // marshalling: JSON::Value to Lua

  void valueToLua(JSON::Value& value) {
    if (value.isUndefined() || value.isNull()) {
      lua_pushnil(L);
      return;
    }
    if (value.isBoolean()) {
      lua_pushboolean(L, value.boolean() ? 1 : 0);
      return;
    }
    if (value.isNumber()) {
      lua_pushnumber(L, (lua_Number)value.number());
      return;
    }
    if (value.isString()) {
      auto& s = value.string();
      lua_pushlstring(L, s.c_str(), s.size());
      return;
    }
    if (value.isArray()) {
      auto& arr = value.array();
      lua_createtable(L, (int)arr.size(), 0);
      for (size_t i = 0; i < arr.size(); ++i) {
        valueToLua(arr[i]);
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
      }
      return;
    }
    if (value.isObject()) {
      auto& obj = value.object();
      lua_createtable(L, 0, (int)obj.size());
      for (auto& [key, val] : obj) {
        valueToLua(val);
        lua_setfield(L, -2, key.c_str());
      }
      return;
    }
    if (value.isByteArray()) {
      auto& vec = value.byteArray();
      lua_pushlstring(L, (const char*)vec.data(), vec.size());
      return;
    }
    if (value.isFunction()) {
      // wrap the host callable in a lua closure; the source is often temporary.
      // round trips double wrap but stay callable (no identity preserved).
      functionCopies.push_back(std::make_unique<JSON::Function>(value.function()));
      lua_pushlightuserdata(L, (void*)functionCopies.back().get());
      lua_pushlightuserdata(L, this);
      lua_pushcclosure(L, &LuaInterpreter::functionRefEntry, 2);
      return;
    }
    if (value.isNative()) {
      auto& [ptr, type] = value.native();
      auto it = classDefByType.find(type);
      if (it == classDefByType.end()) {
        std::cout << "No Lua class definition for type: " << type.name() << std::endl;
        lua_pushnil(L);
        return;
      }
      pushNative(it->second, ptr);
      return;
    }
    lua_pushnil(L);
  }

  // weak identity memo: repeated wraps of one C++ object yield one userdata,
  // so lua == mirrors object identity. keyed by raw pointer.
  int memoRef = LUA_NOREF;

  void pushNative(LuaClassDef* def, std::shared_ptr<void> ptr) {
    void* key = ptr.get(); // capture before the move below
    lua_rawgeti(L, LUA_REGISTRYINDEX, memoRef);
    lua_rawgetp(L, -1, key);
    if (!lua_isnil(L, -1)) {
      lua_remove(L, -2); // memo table; reuse the live userdata
      return;
    }
    lua_pop(L, 1); // nil; fall through and create
    // one user value per instance: the fallback table for the lua side
    // fields (instanceNewIndex) when no C++ setter exists.
    void* mem = lua_newuserdatauv(L, sizeof(LuaNative), 1);
    new (mem) LuaNative{std::move(ptr), def->derived};
    lua_newtable(L);
    lua_setuservalue(L, -2);
    luaL_getmetatable(L, metatableName(def->name).c_str());
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1); // dup userdata under the memo table
    lua_rawsetp(L, -3, key);
    lua_remove(L, -2); // memo table
  }

  // only userdata created by pushNative (whose metatable carries the
  // __libresprite_native marker) counts; foreign userdata is rejected.
  LuaNative* testNative(int idx) {
    if (lua_type(L, idx) != LUA_TUSERDATA)
      return nullptr;
    if (!lua_getmetatable(L, idx))
      return nullptr;
    lua_getfield(L, -1, "__libresprite_native");
    bool ours = lua_toboolean(L, -1) != 0;
    lua_pop(L, 2);
    if (!ours)
      return nullptr;
    return static_cast<LuaNative*>(lua_touserdata(L, idx));
  }

  // static C entry points

  static int luaPrint(lua_State* L) {
    int n = lua_gettop(L);
    std::string out;
    for (int i = 1; i <= n; ++i) {
      if (i > 1)
        out += "\t";
      size_t len = 0;
      const char* s = luaL_tolstring(L, i, &len);
      out.append(s, len);
      lua_pop(L, 1);
    }
    std::cout << out << std::endl;
    return 0;
  }

  static int luaDofile(lua_State* L) {
    auto* self = static_cast<LuaInterpreter*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* file = luaL_checkstring(L, 1);
    std::string path = file;
    if (!path.empty() && path[0] != '/' && self->currentDir != ".") {
      if (path.compare(0, 2, "./") == 0)
        path = self->currentDir + "/" + path.substr(2);
      else
        path = self->currentDir + "/" + path;
    }
    if (luaL_loadfile(L, path.c_str()) != LUA_OK)
      return lua_error(L);
    lua_remove(L, 1); // drop the path arg: standard dofile passes none
    // inherit the caller's dir for nested dofiles.
    std::string saved = self->currentDir;
    self->currentDir = dirOf(path);
    int status = lua_pcall(L, 0, LUA_MULTRET, 0);
    self->currentDir = saved;
    if (status != LUA_OK)
      return lua_error(L);
    return lua_gettop(L);
  }

  static int apiFunctionEntry(lua_State* L) {
    auto* data = static_cast<FunctionData*>(lua_touserdata(L, lua_upvalueindex(1)));
    int argc = lua_gettop(L);
    JSON::Array args;
    args.resize(argc);
    for (int i = 0; i < argc; ++i)
      data->owner->luaToValue(i + 1, args[i]);
    try {
      JSON::Value result = data->func(args);
      data->owner->valueToLua(result);
      return 1;
    } catch (const std::exception& e) {
      return luaL_error(L, "API function exception: %s", e.what());
    }
  }

  static int functionRefEntry(lua_State* L) {
    auto* fn = static_cast<JSON::Function*>(lua_touserdata(L, lua_upvalueindex(1)));
    auto* self = static_cast<LuaInterpreter*>(lua_touserdata(L, lua_upvalueindex(2)));
    int argc = lua_gettop(L);
    JSON::Array args;
    args.resize(argc);
    for (int i = 0; i < argc; ++i)
      self->luaToValue(i + 1, args[i]);
    try {
      JSON::Value result = (*fn)(args);
      self->valueToLua(result);
      return 1;
    } catch (const std::exception& e) {
      return luaL_error(L, "callback exception: %s", e.what());
    }
  }

  static int classNew(lua_State* L) {
    auto* def = static_cast<LuaClassDef*>(lua_touserdata(L, lua_upvalueindex(1)));
    int argc = lua_gettop(L);
    JSON::Array args;
    args.resize(argc);
    for (int i = 0; i < argc; ++i)
      def->owner->luaToValue(i + 1, args[i]);
    try {
      std::shared_ptr<void> native = def->ctor(args);
      def->owner->pushNative(def, std::move(native));
      return 1;
    } catch (const std::exception& e) {
      return luaL_error(L, "constructor exception: %s", e.what());
    }
  }

  static int classCall(lua_State* L) {
    lua_remove(L, 1);
    return classNew(L);
  }

  static LuaNative* checkNative(lua_State* L, int idx) {
    void* mem = lua_touserdata(L, idx);
    if (!mem)
      luaL_argerror(L, idx, "native object expected");
    return static_cast<LuaNative*>(mem);
  }

  // method dispatch: the call's first argument is always the instance
  // (colon or explicit). a missing or unknown first argument is a loud error.
  static int methodEntry(lua_State* L) {
    auto* def = static_cast<LuaClassDef*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* mname = lua_tostring(L, lua_upvalueindex(2));
    LuaNative* self = checkNative(L, 1);
    int argc = lua_gettop(L) - 1;
    if (lua_islightuserdata(L, lua_upvalueindex(4))) {
      auto* numFn = static_cast<JSON::NumericMethod*>(
          lua_touserdata(L, lua_upvalueindex(4)));
      if (numFn && argc <= 8) {
        double nums[8];
        bool allNum = true;
        for (int i = 0; i < argc; ++i) {
          if (lua_type(L, i + 2) != LUA_TNUMBER) {
            allNum = false;
            break;
          }
          nums[i] = lua_tonumber(L, i + 2);
        }
        if (allNum) {
          try {
            JSON::NumericResult r = (*numFn)(self->ptr.get(), nums, argc);
            if (r.hasValue)
              lua_pushnumber(L, r.value);
            else
              lua_pushnil(L);
            return 1;
          } catch (const std::exception& e) {
            return luaL_error(L, "method '%s' exception: %s", mname ? mname : "?", e.what());
          }
        }
      }
    }
    decltype(def->methods)::mapped_type* fn = nullptr;
    try {
      if (lua_islightuserdata(L, lua_upvalueindex(3)))
        fn = static_cast<decltype(def->methods)::mapped_type*>(
            lua_touserdata(L, lua_upvalueindex(3)));
      if (!fn) {
        auto it = def->methods.find(mname ? mname : "");
        if (it == def->methods.end())
          return luaL_error(L, "unknown method '%s'", mname ? mname : "?");
        fn = &it->second;
      }
    } catch (const std::exception& e) {
      return luaL_error(L, "method '%s' exception: %s", mname ? mname : "?", e.what());
    }
    // pooled per nesting depth so reentrant calls never share a buffer
    static thread_local std::vector<std::unique_ptr<JSON::Array>> argPool;
    static thread_local int argDepth = 0;
    if ((int)argPool.size() <= argDepth)
      argPool.push_back(std::make_unique<JSON::Array>());
    JSON::Array& args = *argPool[argDepth++];
    args.clear();
    args.resize(argc);
    for (int i = 0; i < argc; ++i)
      def->owner->luaToValue(i + 2, args[i]);
    try {
      JSON::Value result = (*fn)(self->ptr.get(), args);
      def->owner->valueToLua(result);
      --argDepth;
      return 1;
    } catch (const std::exception& e) {
      --argDepth;
      return luaL_error(L, "method '%s' exception: %s", mname ? mname : "?", e.what());
    }
  }

  static int instanceIndex(lua_State* L) {
    auto* def = static_cast<LuaClassDef*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* key = lua_tostring(L, 2);
    if (!key) {
      lua_pushnil(L);
      return 1;
    }
    // instance lua fields shadow C++ members (instanceNewIndex fallback).
    // the prelude relies on this for dot call wrappers.
    if (lua_getuservalue(L, 1) == LUA_TTABLE) {
      lua_pushvalue(L, 2);
      if (lua_rawget(L, -2) != LUA_TNIL) {
        lua_remove(L, -2);
        return 1;
      }
      lua_pop(L, 2);
    } else {
      lua_pop(L, 1);
    }
    auto mit = def->methods.find(key);
    auto nit = def->numericMethods.find(key);
    if (mit != def->methods.end() || nit != def->numericMethods.end()) {
      lua_pushlightuserdata(L, def);
      lua_pushstring(L, key);
      lua_pushlightuserdata(L, mit != def->methods.end() ? (void*)&mit->second : nullptr);
      lua_pushlightuserdata(L, nit != def->numericMethods.end() ? (void*)&nit->second : nullptr);
      lua_pushcclosure(L, &LuaInterpreter::methodEntry, 4);
      return 1;
    }
    auto git = def->getters.find(key);
    if (git != def->getters.end()) {
      try {
        LuaNative* self = checkNative(L, 1);
        JSON::Value result = git->second(self->ptr.get());
        def->owner->valueToLua(result);
        return 1;
      } catch (const std::exception& e) {
        return luaL_error(L, "getter '%s' exception: %s", key, e.what());
      }
    }
    lua_pushnil(L);
    return 1;
  }

  static int instanceNewIndex(lua_State* L) {
    auto* def = static_cast<LuaClassDef*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* key = lua_tostring(L, 2);
    if (!key)
      return luaL_error(L, "property name must be a string");
    auto sit = def->setters.find(key);
    if (sit != def->setters.end()) {
      try {
        LuaNative* self = checkNative(L, 1);
        JSON::Value v;
        def->owner->luaToValue(3, v);
        sit->second(self->ptr.get(), v);
        return 0;
      } catch (const std::exception& e) {
        return luaL_error(L, "setter '%s' exception: %s", key, e.what());
      }
    }
    // no C++ setter: plain lua field on the instance's user value.
    if (lua_getuservalue(L, 1) != LUA_TTABLE) {
      lua_pop(L, 1);
      return luaL_error(L, "no setter for '%s'", key);
    }
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    return 0;
  }

  static int instanceGC(lua_State* L) {
    LuaNative* nat = static_cast<LuaNative*>(lua_touserdata(L, 1));
    nat->~LuaNative();
    return 0;
  }

  static std::string dirOf(const std::string& path) {
    auto pos = path.find_last_of("/\\");
    if (pos == std::string::npos)
      return ".";
    if (pos == 0)
      return "/";
    return path.substr(0, pos);
  }
};

void LuaInterpreter::LuaClassDef::publish() {
  // refresh the metatable's method table: one C closure per method
  // (self is passed explicitly by the `:` call syntax).
  lua_State* L = owner->L;
  luaL_getmetatable(L, metatableName(name).c_str());
  if (lua_isnil(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  lua_getfield(L, -1, "__methods");
  if (!lua_istable(L, -1)) {
    lua_pop(L, 2);
    return;
  }
  for (auto& [mname, fn] : methods) {
    (void)fn;
    auto nit = numericMethods.find(mname);
    lua_pushlightuserdata(L, this);
    lua_pushstring(L, mname.c_str());
    lua_pushlightuserdata(L, &fn);
    lua_pushlightuserdata(L, nit != numericMethods.end() ? (void*)&nit->second : nullptr);
    lua_pushcclosure(L, &LuaInterpreter::methodEntry, 4);
    // dunder methods are metamethods: same (self, ...) calling convention.
    if (mname.size() > 2 && mname[0] == '_' && mname[1] == '_')
      lua_setfield(L, -3, mname.c_str());
    else
      lua_setfield(L, -2, mname.c_str());
  }
  for (auto& [mname, fn] : numericMethods) {
    if (methods.count(mname))
      continue;
    lua_pushlightuserdata(L, this);
    lua_pushstring(L, mname.c_str());
    lua_pushlightuserdata(L, nullptr);
    lua_pushlightuserdata(L, &fn);
    lua_pushcclosure(L, &LuaInterpreter::methodEntry, 4);
    lua_setfield(L, -2, mname.c_str());
  }
  lua_pop(L, 2);
}

static di::provide<Interpreter, LuaInterpreter> luaEngine{"lua"};
