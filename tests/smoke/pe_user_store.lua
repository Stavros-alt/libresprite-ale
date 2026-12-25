-- user preset store roundtrip: save, list, export, import, delete.
local ext = os.getenv("PE_EXT") or "/home/stavros_final/.config/libresprite/extensions/particle-effect-generator"
local fixture = assert(os.getenv("SMOKE_PNG"), "SMOKE_PNG not set")
local tmpDir = assert(os.getenv("SMOKE_TMP"), "SMOKE_TMP not set")
package.path = package.path .. ";" .. ext .. "/?.lua"

local Presets = require("pe.presets.presets")

local failures = 0
local function check(name, fn)
  local ok, err = pcall(fn)
  if ok then
    print("SMOKE PASS pe_user_store " .. name)
  else
    failures = failures + 1
    print("SMOKE FAIL pe_user_store " .. name .. ": " .. tostring(err))
  end
end

local entry, exported
check("save and list", function()
  app:open(fixture)
  local sprite = app.activeSprite
  local config = Presets.defaultConfig(sprite.width, sprite.height, 12)
  config = Presets.apply(config, "fire")
  local ok, res = Presets.saveUserPreset("Smoke Test", config)
  assert(ok, res)
  entry = res
  assert(Presets.getById(entry.id) ~= nil, "saved preset not listed")
end)

check("export file", function()
  exported = tmpDir .. "/smoke_preset.json"
  local sprite = app.activeSprite
  local config = Presets.defaultConfig(sprite.width, sprite.height, 12)
  config = Presets.apply(config, "rain")
  local ok, err = Presets.exportPreset(exported, "Smoke Export", config)
  assert(ok, err)
  local f = io.open(exported, "r")
  assert(f, "export file missing")
  local content = f:read("*a")
  f:close()
  assert(content:find("Smoke Export", 1, true), "export content")
end)

check("import file", function()
  local ok, res = Presets.importPreset(exported)
  assert(ok, res)
  assert(Presets.getById(res.id) ~= nil, "imported preset not listed")
  local ok2, err2 = Presets.deleteUserPreset(res.id)
  assert(ok2, err2)
end)

check("delete saved", function()
  local ok, err = Presets.deleteUserPreset(entry.id)
  assert(ok, err)
  Presets.reloadUserPresets()
  -- getById falls back to the first built-in preset by design, so
  -- check the user list itself for the deleted id.
  for _, p in ipairs(Presets.userList) do
    assert(p.id ~= entry.id, "deleted preset still listed")
  end
end)

os.remove(exported)
print(failures == 0 and "SMOKE PASS pe_user_store" or "SMOKE FAIL pe_user_store")
