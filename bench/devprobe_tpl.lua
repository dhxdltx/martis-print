-- Emulate just enough of the ucode Lua bridge to render our view template on
-- the device, so a Lua-level fault in the template shows up as a plain error
-- message instead of a 500 page we cannot reach without a LuCI login.
--
--   REQUEST_METHOD=GET SCRIPT_NAME=/cgi-bin/luci \
--   PATH_INFO=/admin/services/martis-print/status lua /tmp/devprobe_tpl.lua
package.path = "/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua;" .. package.path

local function build_url(...)
	local parts = { ... }
	local out = { "/cgi-bin/luci" }
	for _, p in ipairs(parts) do
		if type(p) == "table" then
			for _, q in ipairs(p) do out[#out + 1] = tostring(q) end
		else
			out[#out + 1] = tostring(p)
		end
	end
	return table.concat(out, "/")
end

_G.L = {
	http  = require "luci.http",
	-- The ucode bridge supplies the output sink: luci.template's viewns falls
	-- back to _G[key] or L[key], and "write" is expected to live on L.
	write = function(s) io.write(s) end,
	media = "/luci-static/bootstrap",
	ctx = {
		request_path = { "admin", "services", "martis-print", "status" },
		request_args = {},
		authsession  = "probe",
		authtoken    = "probe",
	},
	dispatcher = {
		lang            = os.getenv("PROBE_LANG") or "en",
		build_url       = build_url,
		menu_json       = function() return "{}" end,
		error404        = function() end,
		error500        = function() end,
		is_authenticated = function() return nil end,
	},
	include = function(name, scope)
		io.write("<!-- include:" .. tostring(name) .. " -->\n")
	end,
}

local ok, tpl = pcall(require, "luci.template")
print("require luci.template ->", ok, tostring(tpl))
if not ok then os.exit(1) end

-- Language is what the real dispatcher would have set before rendering.
require("luci.i18n").setlanguage(_G.L.dispatcher.lang)

local ok2, err = pcall(tpl.render, "martis-print/status", {})
print("\n=== render martis-print/status ->", ok2, tostring(err))
