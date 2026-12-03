-- Probe the new "legacy" device dropdown and the effect line, using the same
-- stub-Map trick as devprobe_cbi.lua so the real model logic runs on device.
local MODEL = arg[1] or "/usr/lib/lua/luci/model/cbi/martis-print.lua"

local sections = {}
local function mkopt(sec, name)
	local o = { option = name, vals = {}, deps = {} }
	function o:value(k, v) self.vals[#self.vals + 1] = tostring(k) .. " | " .. tostring(v) end
	function o:depends(a, b) self.deps[#self.deps + 1] = a .. "=" .. b end
	sec.children[#sec.children + 1] = o
	return o
end
local function mksec(name)
	local s = { name = name, children = {} }
	function s:option(cls, n) return mkopt(self, n) end
	sections[#sections + 1] = s
	return s
end
function Map(name) 
	local m = { children = {} }
	function m:section(cls, n) return mksec(n) end
	return m
end

Flag, Value, ListValue, DummyValue, TypedSection = "flag", "value", "list", "dummy", "typed"
function translate(s) return s end

local ok, err = xpcall(function() return dofile(MODEL) end, debug.traceback)
if not ok then print("MODEL-FAIL: " .. tostring(err)); os.exit(1) end

local function find(sec, name)
	for _, o in ipairs(sec.children) do
		if o.option == name then return o end
	end
end

for _, s in ipairs(sections) do
	if s.name == "print" then
		local t = find(s, "type")
		if t then print("[type] " .. #t.vals .. " options") end
		for _, nm in ipairs({ "legacy_dev", "_legacy_missing" }) do
			local o = find(s, nm)
			if o then
				print("[" .. nm .. "] " .. #o.vals .. " value(s)")
				for _, v in ipairs(o.vals) do print("    " .. v) end
				if type(o.value) == "string" then print("    value: " .. o.value) end
				print("    depends: " .. table.concat(o.deps, ","))
			end
		end
		local e = find(s, "_pdl_effect")
		if e and type(e.value) == "string" then print("[_pdl_effect] " .. e.value) end
	end
end
