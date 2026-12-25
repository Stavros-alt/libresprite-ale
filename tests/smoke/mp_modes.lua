-- every Magic Pencil mode's Process runs on a synthesized stroke change
-- and applies the mode effect (or, for Regular/Selection, the documented outcome).
math.randomseed(7)
local fixture = assert(os.getenv("SMOKE_BLANK_PNG"), "SMOKE_BLANK_PNG not set")
local mpDir = os.getenv("MP_DIR") or "/home/stavros_final/.config/libresprite/extensions/magic-pencil"
local modesDir = mpDir .. "/modes"

local function col(r, g, b) return app.pixelColor.rgba(r, g, b, 255) end

local function prepare()
  app:open(fixture)
  local sprite = app.activeSprite
  local layer = app.activeLayer
  local img = Image(32, 32, ColorMode.RGB)
  for y = 14, 18 do
    for x = 8, 20 do
      img:drawPixel(x, y, col(128, 128, 128))
    end
  end
  sprite:newCel(layer, 1, img, Point(0, 0))
  return sprite, layer
end

local WHITE = Color{ r = 255, g = 255, b = 255, a = 255 }

local function blockPixels(c)
  local pixels = {}
  for y = 14, 18 do
    for x = 8, 20 do
      pixels[#pixels + 1] = { x = x, y = y, newColor = c, color = c, oldColor = col(128, 128, 128) }
    end
  end
  return pixels
end

local function pixelSum(layer)
  local cel = layer:cel(1)
  local sr, sg, sb = 0, 0, 0
  for y = 0, cel.image.height - 1 do
    for x = 0, cel.image.width - 1 do
      local px = cel.image:getPixel(x, y)
      sr = sr + app.pixelColor.rgbaR(px)
      sg = sg + app.pixelColor.rgbaG(px)
      sb = sb + app.pixelColor.rgbaB(px)
    end
  end
  return sr, sg, sb, cel
end

local function loadMode(name)
  return dofile(modesDir .. "/" .. name .. ".lua")
end

local failures = 0
local function case(name, fn)
  local ok, err = pcall(fn)
  if ok then
    print("SMOKE PASS mp_modes " .. name)
  else
    failures = failures + 1
    print("SMOKE FAIL mp_modes " .. name .. ": " .. tostring(err))
  end
end

local function process(modeName, params, pixelColor)
  local sprite, layer = prepare()
  local mode = loadMode(modeName)
  if mode.Process == nil then return sprite, layer, nil end
  local change = {
    pixels = blockPixels(pixelColor or WHITE),
    bounds = Rectangle(8, 14, 13, 5),
    leftPressed = true,
    rightPressed = false,
  }
  mode:Process(change, sprite, app.activeCel, params or {})
  return sprite, layer, mode
end

case("Regular", function()
  local mode = loadMode("RegularMode")
  assert(mode ~= nil, "RegularMode failed to load")
  -- RegularMode deliberately defines no Process (pass-through mode).
end)

case("Desaturate", function()
  local _, layer = process("DesaturateMode", { indexedMode = false })
  local cel = layer:cel(1)
  local px = cel.image:getPixel(10, 16)
  local r, g, b = app.pixelColor.rgbaR(px), app.pixelColor.rgbaG(px), app.pixelColor.rgbaB(px)
  assert(r == g and g == b, "not gray: " .. r .. "," .. g .. "," .. b)
end)

case("Colorize", function()
  app.fgColor = Color{ r = 255, g = 0, b = 0, a = 255 }
  local _, layer = process("ColorizeMode", { indexedMode = false })
  local cel = layer:cel(1)
  local px = cel.image:getPixel(10, 16)
  assert(app.pixelColor.rgbaR(px) > app.pixelColor.rgbaG(px), "not reddened")
end)

case("Shift", function()
  local _, layer = process("ShiftMode", {
    shiftFirstPercentage = 50, shiftSecondPercentage = 0, shiftThirdPercentage = 0,
    colorModel = "RGB", shiftFirstOption = true, shiftSecondOption = false,
    shiftThirdOption = false, indexedMode = false,
  })
  local cel = layer:cel(1)
  local px = cel.image:getPixel(10, 16)
  assert(app.pixelColor.rgbaR(px) > 128, "red not shifted up: " .. app.pixelColor.rgbaR(px))
end)

case("Mix", function()
  local _, layer = process("MixMode", { indexedMode = false })
  local r = pixelSum(layer)
  assert(r > 128 * 65, "mix did not brighten toward newColor")
end)

case("MixProportional", function()
  local _, layer = process("MixProportionalMode", { indexedMode = false })
  local r = pixelSum(layer)
  assert(r > 128 * 65, "mix-proportional did not brighten toward newColor")
end)

case("OutlineLive", function()
  local _, layer = process("OutlineLiveMode", {
    outlineErasingEnable = false,
    outlineColor = Color{ r = 0, g = 0, b = 0, a = 255 },
    outlineSize = 1, outlineOtherColors = true, indexedMode = false,
  })
  local cel = layer:cel(1)
  local black = 0
  for y = 0, 31 do
    for x = 0, 31 do
      local px = cel.image:getPixel(x, y)
      if app.pixelColor.rgbaA(px) > 0 and app.pixelColor.rgbaR(px) == 0
        and app.pixelColor.rgbaG(px) == 0 and app.pixelColor.rgbaB(px) == 0 then
        black = black + 1
      end
    end
  end
  assert(black > 0, "no outline pixels")
end)

case("Outline", function()
  app.fgColor = Color{ r = 0, g = 0, b = 255, a = 255 }
  local _, layer = process("OutlineMode", { indexedMode = false })
  local _, _, b1 = pixelSum(layer)
  assert(b1 > 128 * 65, "outline color not applied")
end)

case("Selection", function()
  local sprite = process("SelectionMode", {})
  assert(not sprite.selection.isEmpty, "selection still empty")
end)

case("Cut", function()
  local sprite = prepare()
  local before = #sprite.layers
  local mode = loadMode("CutMode")
  local change = {
    pixels = blockPixels(WHITE),
    bounds = Rectangle(8, 14, 13, 5),
    leftPressed = true, rightPressed = false,
  }
  mode:Process(change, sprite, app.activeCel, {})
  assert(#sprite.layers == before + 1, "cut did not create a layer")
end)

case("Merge", function()
  -- the layer underneath must exist before the stroke layer becomes
  -- active, matching how the dialog invokes Process.
  app:open(fixture)
  local sprite = app.activeSprite
  local below = sprite:newLayer()
  below.name = "Below"
  local belowImg = Image(32, 32, ColorMode.RGB)
  belowImg:drawPixel(10, 16, col(0, 0, 255))
  sprite:newCel(below, 1, belowImg, Point(0, 0))
  local top = sprite:newLayer()
  top.name = "Top"
  local topImg = Image(32, 32, ColorMode.RGB)
  for y = 14, 18 do
    for x = 8, 20 do topImg:drawPixel(x, y, col(128, 128, 128)) end
  end
  sprite:newCel(top, 1, topImg, Point(0, 0))
  local before = #sprite.layers
  local mode = loadMode("MergeMode")
  local change = {
    pixels = blockPixels(WHITE),
    bounds = Rectangle(8, 14, 13, 5),
    leftPressed = true, rightPressed = false,
  }
  mode:Process(change, sprite, app.activeCel, {})
  assert(#sprite.layers == before + 1, "merged layer not created")
  local merged = nil
  for _, l in ipairs(sprite.layers) do
    if l.name == "Merged Content" then merged = l end
  end
  assert(merged, "no Merged Content layer")
  local cel = merged:cel(1)
  assert(cel and cel.image, "merged layer has no cel")
  local opaque = 0
  for y = 0, cel.image.height - 1 do
    for x = 0, cel.image.width - 1 do
      if app.pixelColor.rgbaA(cel.image:getPixel(x, y)) > 0 then opaque = opaque + 1 end
    end
  end
  assert(opaque > 0, "merged cel empty")
end)

print(failures == 0 and "SMOKE PASS mp_modes" or "SMOKE FAIL mp_modes")
