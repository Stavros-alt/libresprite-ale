-- API surface matrix: the Lua behaviors extensions rely on (dialog widgets,
-- modify roundtrips, frame conversions, color/image helpers).
local fixture = assert(os.getenv("SMOKE_PNG"), "SMOKE_PNG not set")
app:open(fixture)
local sprite = app.activeSprite
local layer = app.activeLayer

local failures = 0
local function check(name, fn)
  local ok, err = pcall(fn)
  if ok then
    print("SMOKE PASS dialog_matrix " .. name)
  else
    failures = failures + 1
    print("SMOKE FAIL dialog_matrix " .. name .. ": " .. tostring(err))
  end
end

check("color short keys", function()
  local c = Color{ r = 1, g = 2, b = 3, a = 4 }
  assert(c.red == 1 and c.green == 2 and c.blue == 3 and c.alpha == 4, "short keys")
  local c2 = Color{ red = 10, green = 20, blue = 30, alpha = 40 }
  assert(c2.red == 10 and c2.alpha == 40, "long keys")
end)

check("sprite layers/frames", function()
  assert(type(sprite.layers) == "table" and #sprite.layers >= 1, "layers")
  assert(type(sprite.frames) == "table" and #sprite.frames == 1, "frames")
  assert(sprite.frames[1].frameNumber == 1, "frameNumber lua 1-based")
  assert(type(sprite.newEmptyFrame) == "function", "newEmptyFrame")
  assert(sprite.transparentColor ~= nil, "transparentColor")
  assert(layer.isGroup == false, "isGroup")
  assert(type(layer.layers) == "table", "layer.layers")
  assert(layer.parent == layer.parent, "parent identity")
end)

check("frame conversions", function()
  assert(layer:cel(1) ~= nil, "cel(1) is first frame")
  assert(layer:cel(0) == nil, "cel(0) out of range in lua")
  assert(app.activeFrame.frameNumber == 1, "activeFrame.frameNumber")
end)

check("image helpers", function()
  local img = Image(4, 4, ColorMode.RGB)
  assert(img:isEmpty() == true, "isEmpty on blank")
  img:drawPixel(1, 1, app.pixelColor.rgba(9, 8, 7, 255))
  assert(img:isEmpty() == false, "isEmpty after draw")
  assert(img.spec ~= nil and img.spec.transparentColor ~= nil, "spec")
  local bg = Image(sprite.width, sprite.height, ColorMode.RGB)
  bg:drawSprite(sprite, 1)
  assert(app.pixelColor.rgbaA(bg:getPixel(0, 0)) > 0, "drawSprite painted")
end)

check("dialog widgets and modify", function()
  local dlg = Dialog{ title = "matrix" }
  dlg:tab{ id = "t1", text = "One" }
  dlg:entry{ id = "e", label = "E:", text = "hello" }
  dlg:number{ id = "n", label = "N:", text = "2.5", decimals = 2 }
  dlg:number{ id = "i", label = "I:", text = "3", decimals = 0 }
  dlg:color{ id = "c", label = "C:", color = Color{ r = 10, g = 20, b = 30, a = 255 } }
  dlg:combobox{ id = "cb", label = "CB:", option = "A", options = { "A", "B" } }
  dlg:check{ id = "chk", text = "Check", selected = false }
  dlg:canvas{ id = "cv", width = 32, height = 32, onpaint = function(ev)
    local gc = ev.context
    gc.color = Color{ r = 255, g = 0, b = 0, a = 255 }
    gc:fillRect(Rectangle(0, 0, 32, 32))
  end }
  dlg:button{ id = "b", text = "Play" }
  dlg:endtabs{ id = "tabs", selected = "t1" }

  dlg:modify{ id = "e", text = "world" }
  assert(dlg.data.e == "world", "entry modify text: " .. tostring(dlg.data.e))
  dlg:modify{ id = "n", text = "3.75" }
  assert(dlg.data.n == 3.75, "decimal modify: " .. tostring(dlg.data.n))
  dlg:modify{ id = "i", text = "7" }
  assert(dlg.data.i == 7, "int modify: " .. tostring(dlg.data.i))
  dlg:modify{ id = "c", color = Color{ r = 1, g = 2, b = 3, a = 255 } }
  local cc = dlg.data.c
  assert(cc.red == 1 and cc.green == 2 and cc.blue == 3, "color modify")
  dlg:modify{ id = "cb", options = { "X", "Y" }, option = "Y" }
  assert(dlg.data.cb == "Y", "combo options modify: " .. tostring(dlg.data.cb))
  dlg:modify{ id = "b", text = "Pause" }
  dlg:modify{ id = "chk", selected = true }
  assert(dlg.data.chk == true, "check modify selected")
  assert(dlg.data.b == false, "button data default")
  dlg:modify{ id = "n", visible = false }
  dlg:repaint()
end)

check("timer and fs", function()
  assert(type(Timer) == "table", "Timer")
  assert(app.fs and app.fs.joinPath("/tmp", "x") == "/tmp/x", "joinPath")
  assert(app.fs.userConfigPath ~= nil and app.fs.userConfigPath ~= "", "userConfigPath")
end)

check("newCel both frame forms", function()
  local img = Image(4, 4, ColorMode.RGB)
  img:drawPixel(1, 1, app.pixelColor.rgba(255, 0, 0, 255))
  sprite:newCel(layer, app.activeFrame, img, Point(2, 2))
  local c1 = layer:cel(1)
  assert(c1.position.x == 2 and c1.position.y == 2, "object form pos")
  sprite:newCel(layer, 1, img, Point(5, 5))
  local c2 = layer:cel(1)
  assert(c2.position.x == 5 and c2.position.y == 5, "number form pos")
end)

print(failures == 0 and "SMOKE PASS dialog_matrix" or "SMOKE FAIL dialog_matrix")
