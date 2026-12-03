-- Run the real action_status_json() on the device (no LuCI login needed) and
-- print the bits this round touches: the dependency list (must no longer
-- contain foo2xqx), the issue list and whether the daemon data came through.
--
--   lua /tmp/devprobe_ctrl.lua [/usr/lib/lua/luci/controller/martis-print.lua]
local CTRL = arg[1] or "/usr/lib/lua/luci/controller/martis-print.lua"

package.path = "/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua;" .. package.path
require "luci.config"
require "luci.i18n"
function translate(s) return s end
local util = require "luci.util"
require "luci.http"

local buf = {}
luci.http.prepare_content = function() end
luci.http.write = function(s) buf[#buf + 1] = s end

-- Keep the real luci.util.exec: the service probes need it, and if it is
-- broken we want to see that rather than hide it behind a stub.
local ok0, err0 = pcall(function() return util.exec("echo probe") end)
print("luci.util.exec -> " .. tostring(ok0) .. " " .. tostring(err0))

local ok, err = pcall(dofile, CTRL)
if not ok then print("CTRL-LOAD-FAIL: " .. tostring(err)); os.exit(1) end

local mod = require "luci.controller.martis-print"
local ok2, err2 = pcall(mod.action_status_json)
if not ok2 then print("CALL-FAIL: " .. tostring(err2)); os.exit(1) end

local out = table.concat(buf)
print("json bytes = " .. #out)
print("contains foo2xqx -> " .. tostring(out:find("foo2xqx", 1, true) ~= nil))

-- deps: pull every {"label":..,"pkg":..,"ok":..} triple in order
if os.getenv("DUMP") then print(out) end
print("--- deps ---")
local n = 0
for okflag, pkg, label in out:gmatch('"ok":(%a+),"pkg":"(.-)","label":"(.-)"') do
	n = n + 1
	print(string.format("  %-24s %-22s ok=%s", pkg, label, okflag))
end
if n == 0 then print("  (no deps parsed -- check the JSON shape)") end

print("--- issues ---")
local cnt = 0
for s in out:gmatch('"issues":%[(.-)%]') do
	for item in s:gmatch('"(.-)"') do
		cnt = cnt + 1
		print("  - " .. item)
	end
end
print("  (" .. cnt .. " issue(s))")

print("--- services ---")
for label, running in out:gmatch('"label":"(.-)","running":(%a+)') do
	print(string.format("  %-32s running=%s", label, running))
end

print("--- printer_type ---")
print("  " .. (out:match('"printer_type":"(.-)"') or "(missing)"))
