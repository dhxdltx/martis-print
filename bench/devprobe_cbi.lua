-- Render the CBI model through a stub Map/section/option so the *real* model
-- logic runs on the device without a LuCI login. Shows what the Settings page
-- would put in the "printer type" dropdown, and whether any type was hidden
-- because its driver is missing.
--
--   lua /tmp/devprobe_cbi.lua [model.lua]
local MODEL = arg[1] or "/usr/lib/lua/luci/model/cbi/martis-print.lua"

local sections = {}

local function mkopt(sec, cls, name, title)
	local o = { option = name, title = title, vals = {}, deps = {} }
	function o:value(k, v) self.vals[#self.vals + 1] = tostring(k) .. " | " .. tostring(v) end
	function o:depends(a, b) self.deps[#self.deps + 1] = a .. "=" .. b end
	sec.children[#sec.children + 1] = o
	return o
end

local function mksec(name, title)
	local s = { name = name, title = title, children = {} }
	function s:option(cls, n, t) return mkopt(self, cls, n, t) end
	sections[#sections + 1] = s
	return s
end

function Map(name, title)
	local m = { children = {} }
	function m:section(cls, n, t) return mksec(n, t) end
	return m
end

Flag, Value, ListValue, DummyValue, TypedSection = "flag", "value", "list", "dummy", "typed"
function translate(s) return s end

local ok, err = xpcall(function() return dofile(MODEL) end, debug.traceback)
if not ok then
	print("MODEL-FAIL: " .. tostring(err))
	os.exit(1)
end
print("MODEL-OK  sections=" .. #sections)

local function find(sec, name)
	for _, o in ipairs(sec.children) do
		if o.option == name then return o end
	end
end

for _, s in ipairs(sections) do
	if s.name == "print" then
		local t = find(s, "type")
		if t then
			print(string.format("[type]  %d options (incl. auto), default=%s",
				#t.vals, tostring(t.default)))
			local hidden = 0
			for _, v in ipairs(t.vals) do
				if v:find("driver not installed") then hidden = hidden + 1 end
				print("    " .. v)
			end
			print("[type]  labels flagged 'driver not installed': " .. hidden)
			print("[type]  description: " .. tostring(t.description))
		end
		local md = find(s, "mode")
		if md then
			print("[mode]  " .. #md.vals .. " options, default=" .. tostring(md.default))
			for _, v in ipairs(md.vals) do print("    " .. v) end
		end
		for _, nm in ipairs({ "spl_ppd", "_spl_ppd_missing" }) do
			local o = find(s, nm)
			if o then
				print("[" .. nm .. "] " .. #o.vals .. " value(s)")
				for _, v in ipairs(o.vals) do print("    " .. v) end
				if type(o.value) == "string" then print("    value: " .. o.value) end
			end
		end
		for _, nm in ipairs({ "_pdl_detect", "_pdl_effect" }) do
			local o = find(s, nm)
			if o and type(o.value) == "string" then
				print("[" .. nm .. "] " .. o.value)
			end
		end
	end
end
