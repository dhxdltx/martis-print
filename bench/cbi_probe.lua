-- cbi_probe.lua - run the real LuCI CBI model without a browser.
--
-- The test VM has no uhttpd and its LuCI is the ucode build, so the page can
-- never be rendered there. Instead we stub just enough of the CBI API to let
-- luasrc/model/cbi/martis-print.lua run for real: every Map/section/option call
-- lands in _opts, and the model's own logic (which type list, which defaults,
-- what the "effect" line says) is exercised unchanged.
--
-- Usage on the device:
--   lua /tmp/cbi_probe.lua [saved-type]
-- e.g. lua /tmp/cbi_probe.lua qpdl-z2
--
-- Prints: every option with its key list, and the resolved _pdl_effect text.

local saved_type = arg and arg[1] or nil

_opts = {}

translate = function(s) return s end
ListValue   = "ListValue"
Flag        = "Flag"
Value       = "Value"
DummyValue  = "DummyValue"
TypedSection = "TypedSection"
NamedSection = "NamedSection"

local function new_option(kind, name, title)
	local o = {
		kind = kind, name = name, title = title or "",
		values = {}, deps = {},
	}
	function o:value(k, v) self.values[#self.values + 1] = { k, v } end
	function o:depends(a, b) self.deps[#self.deps + 1] = { a, b } end
	function o:default(...) end
	_opts[#_opts + 1] = o
	return o
end

function Map(...)
	local m = {}
	function m:section(cls, name, title)
		return {
			option = function(_, k2, n2, t2)
				return new_option(k2, n2, t2)
			end,
		}
	end
	return m
end

-- The model asks uci for the saved type so it can describe the current
-- choice; give it the value under test instead of a real uci store.
local fake_uci = {
	cursor = function()
		return {
			get = function(_, cfg, sec, opt)
				if cfg == "martis-print" and sec == "print" and opt == "type" then
					return saved_type
				end
				return nil
			end,
		}
	end,
}
package.preload["luci.model.uci"] = function() return fake_uci end

local ok, err = pcall(dofile, "/usr/lib/lua/luci/model/cbi/martis-print.lua")
if not ok then
	print("MODEL LOAD FAILED: " .. tostring(err))
	os.exit(1)
end

print(string.format("model loaded, %d options", #_opts))
for _, o in ipairs(_opts) do
	print(string.format("  %-16s %-10s %d value(s)%s", o.name, o.kind, #o.values,
		o.title ~= "" and ("  title=" .. o.title) or ""))
	if o.name == "type" or o.name == "color" or o.name == "mode" then
		for _, kv in ipairs(o.values) do
			print(string.format("      %-10s %s", kv[1], kv[2]))
		end
	end
	if o.name == "_pdl_effect" or o.name == "_pdl_detect" then
		print("      -> " .. tostring(o.value))
	end
end
