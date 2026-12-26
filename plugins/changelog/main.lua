-- Shows the notes below once after HomRec is updated to NOTES_VERSION.
-- Edit the three values for each release.
local NOTES_VERSION = "3.1.7"
local TITLE = "Happy New Year!"
local NOTES = [[
Changed:
NVENC preset

Fixed:
Paused recordings
Export timeouts
FFmpeg logs
NVENC memory
Writer thread
Conversion threads
Idle auto-pause

Added:
Update button

]]

local function show()
  homrec.show_list_window(TITLE, "HomRec v" .. NOTES_VERSION .. " released", NOTES, "show")
end

function on_load()
  homrec.register_command("clog", "clog | clog show true|false", function(raw)
    local arg = raw:match("^%S+%s*(.-)%s*$"):lower()
    if arg == "" then
      show()
    elseif arg == "show true" then
      homrec.store_set("show", "1")
      homrec.store_set("seen", "") -- show again on the next start
      homrec.print("changelog window: on")
    elseif arg == "show false" then
      homrec.store_set("show", "0")
      homrec.print("changelog window: off")
    else
      homrec.print("usage: clog | clog show true|false")
    end
  end)

  if homrec.app_version() == NOTES_VERSION
      and homrec.store_get("show", "1") ~= "0"
      and homrec.store_get("seen") ~= NOTES_VERSION then
    homrec.store_set("seen", NOTES_VERSION)
    show()
  end
end
