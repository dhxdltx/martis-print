-- Probe: what luci.model.ipkg.installed() really does on this firmware.
-- Run on the device:  lua /tmp/devprobe_ipkg.lua
package.path = "/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua;" .. package.path

local function try(...)
	local r = { pcall(...) }
	return r[1], r[2]
end

local ok, m = try(require, "luci.model.ipkg")
print("require luci.model.ipkg ->", ok, tostring(m))
if ok then
	for _, p in ipairs({ "foo2xqx", "printserver-foo2", "martis-print", "printserver-spl", "printserver-gs" }) do
		local o, r = try(m.installed, p)
		print(string.format("  installed(%s) -> %s %s", p, tostring(o), tostring(r)))
	end
end

-- What does the pkg database actually look like?
local f = io.open("/usr/lib/opkg/info/printserver-foo2.list", "r")
print("printserver-foo2.list:", f and "exists" or "MISSING")
if f then f:close() end
f = io.open("/usr/lib/opkg/info/foo2xqx.list", "r")
print("foo2xqx.list:", f and "exists" or "MISSING")
if f then f:close() end

-- The binaries a capability-based probe would look at.
local fs = require "nixio.fs"
for _, p in ipairs({
	"/usr/bin/foo2xqx", "/usr/bin/foo2zjs", "/usr/bin/foo2qpdl",
	"/usr/bin/rastertoqpdl", "/usr/bin/pbm2raster", "/usr/bin/gs",
	"/usr/share/martis-print/spl",
}) do
	print(string.format("access(%s) -> %s", p, tostring(fs.access(p))))
end
