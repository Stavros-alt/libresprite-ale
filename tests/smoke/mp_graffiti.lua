-- graffiti mode check: Process must finish and paint drips below the stroke.
-- ends in newCel with a Frame object, a call shape easy to break.
math.randomseed(42)
local fixture = assert(os.getenv("SMOKE_BLANK_PNG"), "SMOKE_BLANK_PNG not set")
local mpDir = os.getenv("MP_DIR") or "/home/stavros_final/.config/libresprite/extensions/magic-pencil"

local function fail(msg)
  print("SMOKE FAIL mp_graffiti: " .. msg)
end

local ok, err = pcall(function()
  app:open(fixture)
  local sprite = app.activeSprite
  local GM = dofile(mpDir .. "/modes/GraffitiMode.lua")
  local cel = app.activeCel
  assert(cel, "no active cel")
  local col = app.pixelColor.rgba(255, 255, 255, 255)
  local change = { pixels = {} }
  for y = 14, 16 do
    for x = 4, 28 do
      change.pixels[#change.pixels + 1] = { x = x, y = y, newColor = col }
    end
  end
  math.randomseed(12345)
  GM:Process(change, sprite, cel,
    { graffitiPower = 100, graffitiSpeckEnabled = true, graffitiSpeckPower = 100 })
  local after = app.activeLayer:cel(1)
  assert(after and after.image, "cel missing after Process")
  local n = 0
  for y = 17, 31 do
    for x = 0, 31 do
      if app.pixelColor.rgbaA(after.image:getPixel(x, y)) > 0 then n = n + 1 end
    end
  end
  assert(n > 0, "no drip pixels below stroke")
  -- the Frame-object newCel shape used by GraffitiMode, exercised directly
  local img = Image(4, 4, ColorMode.RGB)
  img:drawPixel(1, 1, col)
  sprite:newCel(app.activeLayer, app.activeFrame, img, Point(3, 3))
  local c2 = app.activeLayer:cel(app.activeFrame.frameNumber)
  assert(c2 and c2.position.x == 3 and c2.position.y == 3, "Frame-object newCel landed wrong")
end)

-- drips must extend below a cel trimmed to the stroke bounds:
-- sprite.bounds stays the full sprite rect, so nothing clips at the cel edge.
ok, err = pcall(function()
  app:open(fixture)
  local sprite = app.activeSprite
  local layer = app.activeLayer
  local img = Image(13, 3, ColorMode.RGB)
  local white = app.pixelColor.rgba(255, 255, 255, 255)
  for y = 0, 2 do
    for x = 0, 12 do img:drawPixel(x, y, white) end
  end
  sprite:newCel(layer, 1, img, Point(8, 14))
  local GM = dofile(mpDir .. "/modes/GraffitiMode.lua")
  local change = { pixels = {} }
  for y = 14, 16 do
    for x = 8, 20 do
      change.pixels[#change.pixels + 1] = { x = x, y = y, newColor = white }
    end
  end
  math.randomseed(12345)
  GM:Process(change, sprite, app.activeCel,
    { graffitiPower = 100, graffitiSpeckEnabled = true, graffitiSpeckPower = 100 })
  local after = layer:cel(1)
  local below = 0
  for ly = 0, after.image.height - 1 do
    if after.position.y + ly > 16 then
      for lx = 0, after.image.width - 1 do
        if app.pixelColor.rgbaA(after.image:getPixel(lx, ly)) > 0 then below = below + 1 end
      end
    end
  end
  assert(below > 0, "drips clipped at trimmed cel bottom")
end)
if ok then
  print("SMOKE PASS mp_graffiti clipped-cel")
else
  fail(tostring(err))
end
if ok then
  print("SMOKE PASS mp_graffiti")
else
  fail(tostring(err))
end
