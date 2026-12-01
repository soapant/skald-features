local sk = require("skapi")

local NAME = "mouse_hints"
local GRID_COLS = 43
local GRID_ROWS = 43
local HINT_KEYS = "abcdefghijklmnopqrstuvwxyz"
local FONT_SIZE = 13
local MAX_HINTS = 4096

local FG_COLOR = sk.rgb(225, 228, 236)
local MATCH_COLOR = sk.rgb(130, 170, 255)

local hints = {}
local hint_count = 0
local typed = ""
local active = false
local widget = nil
local pending_click_x = 0
local pending_click_y = 0

local function label_at(index)
  local n = #HINT_KEYS
  if n <= 0 or index <= 0 then
    return ""
  end

  local rem = index - 1
  local len = 1
  local block = n
  while rem >= block and len < 3 do
    rem = rem - block
    len = len + 1
    block = block * n
  end

  local out = {}
  for i = len, 1, -1 do
    out[i] = HINT_KEYS:sub((rem % n) + 1, (rem % n) + 1)
    rem = math.floor(rem / n)
  end
  return table.concat(out)
end

local function build_hints()
  hints = {}
  hint_count = 0
  local sw = sk.screen_width()
  local sh = sk.screen_height()
  local cols = GRID_COLS > 1 and GRID_COLS or 1
  local rows = GRID_ROWS > 1 and GRID_ROWS or 1
  local cell_w = math.floor(sw / cols)
  local cell_h = math.floor(sh / rows)
  if cell_w < 1 then cell_w = 1 end
  if cell_h < 1 then cell_h = 1 end

  local count = cols * rows
  if count > MAX_HINTS then count = MAX_HINTS end

  for row = 0, rows - 1 do
    for col = 0, cols - 1 do
      if hint_count >= count then break end
      local x = col * cell_w
      local y = row * cell_h
      hint_count = hint_count + 1
      hints[hint_count] = {
        label = label_at(hint_count),
        x = x + 30,
        y = y + 10,
      }
    end
  end
end

local function is_match(hint)
  return #typed == 0 or hint.label:sub(1, #typed) == typed
end

local function click_pending()
  sk.mouse_click_at_rel({x = pending_click_x, y = pending_click_y})
end

local function finish(target_x, target_y, has_target)
  active = false
  typed = ""
  if widget then
    sk.widget_destroy(widget)
    widget = nil
  end
  if has_target then
    pending_click_x = target_x + FONT_SIZE
    pending_click_y = target_y + 2
    sk.timer_after(0.05, click_pending)
  end
end

local function handle_key(key)
  if not key or not key.down or key["repeat"] then return end
  if (key.mods & (sk.CTRL | sk.ALT | sk.SUPER)) ~= 0 then return end

  if key.vk == sk.KEY_ESCAPE then
    finish(0, 0, false)
    return
  end

  if key.vk == sk.KEY_BACKSPACE then
    if #typed > 0 then typed = typed:sub(1, #typed - 1) end
    return
  end

  if key.vk == sk.KEY_ENTER then
    if #typed > 0 then
      for i = 1, hint_count do
        if hints[i].label == typed then
          finish(hints[i].x, hints[i].y, true)
          return
        end
      end
    end
    return
  end

  if key.vk < 65 or key.vk > 90 then return end
  local ch = string.char(key.vk - 65 + 97)
  if not string.find(HINT_KEYS, ch, 1, true) then return end
  if #typed + 1 >= 32 then return end

  typed = typed .. ch

  local match_count = 0
  local match_x = 0
  local match_y = 0
  for i = 1, hint_count do
    if is_match(hints[i]) then
      match_count = match_count + 1
      match_x = hints[i].x
      match_y = hints[i].y
    end
  end
  if match_count == 0 then
    typed = ""
  elseif match_count == 1 then
    finish(match_x, match_y, true)
  end
end

local function draw_hints()
  for i = 1, hint_count do
    local hint = hints[i]
    local color = is_match(hint) and MATCH_COLOR or FG_COLOR
    sk.text_draw({
      text = hint.label,
      x = hint.x,
      y = hint.y,
      color = color,
      align = "LEFT",
      font_size = FONT_SIZE,
    })
  end

  if #typed > 0 then
    sk.text_draw_centered({
      text = typed,
      x = 0,
      y = 4,
      w = sk.screen_width(),
      h = FONT_SIZE + 8,
      color = MATCH_COLOR,
      font_size = FONT_SIZE + 2,
    })
  end
end

local function render()
  while active do
    local ok, key = sk.widget_poll_key(widget)
    if not ok then break end
    handle_key(key)
  end
  if active then draw_hints() end
end

local function activate()
  if active then return end
  build_hints()
  typed = ""
  active = true
  widget = sk.widget({
    name = NAME,
    x = math.floor(sk.screen_width() / 2),
    y = math.floor(sk.screen_height() / 2),
    w = sk.screen_width(),
    h = sk.screen_height(),
    fps = 15,
    capture_keys = true,
    render = render,
    monitor_name = "auto",
    no_bg = true,
  })
end

sk.feature_add({display_name = "Mouse Hints", on_action = activate})
