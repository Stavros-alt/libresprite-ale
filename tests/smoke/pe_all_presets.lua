-- every built-in preset must generate on a fresh sprite, plus the sprite
-- stamp renderer variant that no preset selects by default.
local ext = os.getenv("PE_EXT") or "/home/stavros_final/.config/libresprite/extensions/particle-effect-generator"
local fixture = assert(os.getenv("SMOKE_PNG"), "SMOKE_PNG not set")
package.path = package.path .. ";" .. ext .. "/?.lua"

local Presets = require("pe.presets.presets")
local Exporter = require("pe.exporter")

local PRESETS = {
  "bubbles", "confetti", "embers", "fire", "fireflies", "heal", "hearts",
  "hit_splash", "leaves", "magic_aura", "poison", "portal", "rain", "sakura",
  "smoke", "snow", "sparks", "starfield",
}

-- exact opaque counts, seed 1234. fire and rain match aseprite pixel for pixel.
-- the rest pin current behavior so generation breaks loudly.
local GOLDENS = {
  bubbles = 2444, confetti = 1291, embers = 315, fire = 1807,
  fireflies = 1138, heal = 1136, hearts = 2349, hit_splash = 426,
  leaves = 1230, magic_aura = 82, poison = 2031, portal = 1305,
  rain = 1492, sakura = 1052, smoke = 2493, snow = 853,
  sparks = 725, starfield = 1182, ["sprite-renderer"] = 12288,
}

local function paintBlock(layer)
  local cel = layer:cel(1)
  for y = 6, 12 do
    for x = 6, 12 do
      cel.image:drawPixel(x, y, app.pixelColor.rgba(200, 40, 40, 255))
    end
  end
end

local function opaquePixels(layer, frames)
  local n = 0
  for f = 1, frames do
    local cel = layer:cel(f)
    if cel and cel.image then
      for y = 0, cel.image.height - 1 do
        for x = 0, cel.image.width - 1 do
          if app.pixelColor.rgbaA(cel.image:getPixel(x, y)) > 0 then n = n + 1 end
        end
      end
    end
  end
  return n
end

local function runCase(name, presetId, tweak)
  local ok, err = pcall(function()
    app:open(fixture)
    local sprite = app.activeSprite
    local baseName = app.activeLayer.name
    paintBlock(app.activeLayer)
    local config = Presets.defaultConfig(sprite.width, sprite.height, 12)
    config.emitterLayerName = baseName
    config.spriteLayerName = baseName
    config = Presets.apply(config, presetId)
    if tweak then tweak(config, baseName) end
    local genOk, genErr = Exporter.generate(sprite, config)
    assert(genOk, genErr)
    assert(#sprite.frames == config.frameCount,
      "frames " .. #sprite.frames .. " ~= " .. config.frameCount)
    local layer = nil
    for _, l in ipairs(sprite.layers) do
      if l.name == config.outputLayerName then layer = l end
    end
    assert(layer, "output layer missing")
    local n = opaquePixels(layer, #sprite.frames)
    assert(n > 0, "no particles painted")
    assert(n == GOLDENS[name],
      "opaque count " .. n .. " ~= golden " .. GOLDENS[name])
  end)
  print(ok and ("SMOKE PASS pe_all_presets " .. name) or
    ("SMOKE FAIL pe_all_presets " .. name .. ": " .. tostring(err)))
  return ok
end

local failures = 0
for _, id in ipairs(PRESETS) do
  if not runCase(id, id) then failures = failures + 1 end
end
if not runCase("sprite-renderer", "snow", function(config, baseName)
  config.rendererType = "sprite"
  config.spriteLayerName = baseName
  config.fadeIn = false
  config.fadeOut = false
end) then failures = failures + 1 end

print(failures == 0 and "SMOKE PASS pe_all_presets" or "SMOKE FAIL pe_all_presets")
