local sk = require("skapi")

local NAME = "keystroke_visualizer"
local MAX_KEYS = 6

local keys = {}
local held = {}
local display = ""
local shown = ""

local function format_keys()
  local parts = {}
  for i = 1, #keys do
    local entry = keys[i]
    parts[i] = entry.count > 1 and (entry.label .. " " .. entry.count .. "x") or entry.label
  end
  return table.concat(parts, " ")
end

local function poll()
  while true do
    local ok, ev = sk.key_poll()
    if not ok then
      break
    end
    if ev.down then
      if not held[ev.vk] and not ev["repeat"] then
        held[ev.vk] = true
        local label = sk.hotkey_to_string({ vk = ev.vk, mods = ev.mods }) or ""
        if label ~= "" then
          local last = keys[#keys]
          if last and last.label == label then
            last.count = last.count + 1
          else
            keys[#keys + 1] = { label = label, count = 1 }
            while #keys > MAX_KEYS do
              table.remove(keys, 1)
            end
          end
          display = format_keys()
        end
      end
    else
      held[ev.vk] = nil
    end
  end
  if display ~= shown then
    sk.message({ name = NAME, message = display })
    shown = display
  end
end

local function toggle()
  if sk.overlay_active(NAME) then
    sk.overlay_dismiss(NAME)
    return
  end
  keys = {}
  held = {}
  display = ""
  shown = ""
  sk.overlay({
      name = NAME,
      slot = sk.BOTTOM_CENTER,
      message = "",
      render = poll,
      fps = 10,
  })
end

sk.feature_add({
    display_name = "Key Visualizer",
    on_action = toggle,
    type = "Feature",
})
