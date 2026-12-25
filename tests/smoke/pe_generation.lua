-- golden generation check: Particle Effect presets must produce the same
-- pixels ALE produced when cross-checked against Aseprite (seed 1234).
local ext = os.getenv("PE_EXT") or "/home/stavros_final/.config/libresprite/extensions/particle-effect-generator"
local fixture = assert(os.getenv("SMOKE_PNG"), "SMOKE_PNG not set")
package.path = package.path .. ";" .. ext .. "/?.lua"

local Presets = require("pe.presets.presets")
local Exporter = require("pe.exporter")

local EXPECTED = {
  fire = {
    { 155, 37100, 26168, 11935, 26494 }, { 150, 35903, 25323, 11531, 25920 },
    { 159, 38169, 27321, 12477, 28020 }, { 161, 38549, 27250, 12427, 27190 },
    { 150, 35737, 24597, 11177, 24010 }, { 146, 34956, 24590, 11208, 24145 },
    { 150, 35930, 25454, 11612, 25233 }, { 141, 33620, 23200, 10540, 22831 },
    { 146, 34948, 24664, 11229, 24628 }, { 150, 35739, 24545, 11156, 23721 },
    { 151, 36189, 25677, 11690, 25782 }, { 148, 35326, 24531, 11165, 24438 },
  },
  rain = {
    { 116, 16883, 22686, 28443, 21543 }, { 117, 17224, 23039, 28773, 21900 },
    { 138, 20095, 26977, 33857, 25313 }, { 120, 17570, 23539, 29463, 21905 },
    { 113, 16314, 21993, 27654, 20432 }, { 105, 14933, 20232, 25611, 18849 },
    { 121, 17068, 23217, 29459, 21215 }, { 105, 15069, 20351, 25660, 19104 },
    { 137, 19927, 26762, 33600, 25314 }, { 126, 18006, 24365, 30769, 23477 },
    { 150, 21166, 28781, 36511, 27077 }, { 144, 20543, 27801, 35138, 25971 },
  },
}

local function celSums(cel)
  local img = cel.image
  local sr, sg, sb, sa, n = 0, 0, 0, 0, 0
  for y = 0, img.height - 1 do
    for x = 0, img.width - 1 do
      local px = img:getPixel(x, y)
      local a = app.pixelColor.rgbaA(px)
      if a > 0 then
        n = n + 1
        sr = sr + app.pixelColor.rgbaR(px)
        sg = sg + app.pixelColor.rgbaG(px)
        sb = sb + app.pixelColor.rgbaB(px)
        sa = sa + a
      end
    end
  end
  return { n, sr, sg, sb, sa }
end

local failures = 0
for _, presetId in ipairs({ "fire", "rain" }) do
  local ok, err = pcall(function()
    app:open(fixture)
    local sprite = app.activeSprite
    local config = Presets.defaultConfig(sprite.width, sprite.height, 12)
    config = Presets.apply(config, presetId)
    local genOk, genErr = Exporter.generate(sprite, config)
    assert(genOk, genErr)
    local layer = nil
    for _, l in ipairs(sprite.layers) do
      if l.name == config.outputLayerName then layer = l end
    end
    assert(layer, "particles layer missing")
    assert(#sprite.frames == 12, "frame count " .. #sprite.frames)
    for f = 1, 12 do
      local cel = layer:cel(f)
      assert(cel and cel.image, "missing cel frame " .. f)
      assert(cel.position.x == 0 and cel.position.y == 0, "cel pos frame " .. f)
      local got = celSums(cel)
      local want = EXPECTED[presetId][f]
      for i = 1, 5 do
        assert(got[i] == want[i], presetId .. " frame " .. f .. " field " .. i ..
          ": got " .. got[i] .. " want " .. want[i])
      end
    end
  end)
  if ok then
    print("SMOKE PASS pe_generation " .. presetId)
  else
    failures = failures + 1
    print("SMOKE FAIL pe_generation " .. presetId .. ": " .. tostring(err))
  end
end
print(failures == 0 and "SMOKE PASS pe_generation" or "SMOKE FAIL pe_generation")
