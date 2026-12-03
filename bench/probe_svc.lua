-- Reproduce the "service status and control" endpoint off-screen on the
-- device, without a LuCI login.
--
--   MODE=form lua /tmp/probe_svc.lua restart   -- urlencoded body (old LuCI XHR)
--   MODE=json lua /tmp/probe_svc.lua restart   -- JSON body (current LuCI XHR)
--
-- The point is to see what action_service() answers and whether the
-- /etc/init.d call actually runs, so the failure can be attributed to the
-- front end (encoding) or the back end (exec).
local CTRL = os.getenv("CTRL") or "/usr/lib/lua/luci/controller/martis-print.lua"
local MODE = os.getenv("MODE") or "json"
local ACT  = arg[1] or "restart"
local SVC  = arg[2] or "martis-print"

package.path = "/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua;" .. package.path
require "luci.config"
require "luci.i18n"
require "luci.http"

local util = require "luci.util"

local buf = {}
luci.http.prepare_content = function() end
luci.http.write = function(s) buf[#buf + 1] = s end

print("MODE=" .. MODE .. " ACT=" .. ACT .. " SVC=" .. SVC)

-- Keep the real exec: if it is broken we want to see that, not hide it.
local ok0, r0 = pcall(function() return util.exec("/etc/init.d/" .. SVC .. " " .. ACT .. " >/dev/null 2>&1; echo $?") end)
print("util.exec direct -> " .. tostring(ok0) .. " [" .. tostring(r0) .. "]")

local ok, err = pcall(dofile, CTRL)
if not ok then print("CTRL-LOAD-FAIL: " .. tostring(err)); os.exit(1) end
local mod = require "luci.controller.martis-print"

if MODE == "form" then
	luci.http.formvalue = function(k)
		return ({ service = SVC, action = ACT })[k]
	end
	luci.http.content = function()
		return "service=" .. SVC .. "&action=" .. ACT
	end
	luci.http.getenv = function(k)
		if k == "CONTENT_TYPE" then return "application/x-www-form-urlencoded" end
	end
else
	luci.http.formvalue = function() return nil end
	luci.http.content = function()
		return string.format('{"service":"%s","action":"%s"}', SVC, ACT)
	end
	luci.http.getenv = function(k)
		if k == "CONTENT_TYPE" then return "application/json" end
	end
end

local ok2, err2 = pcall(mod.action_service)
if not ok2 then print("CALL-FAIL: " .. tostring(err2)); os.exit(1) end
print("RESPONSE: " .. table.concat(buf))
