local i = require("luci.i18n")
i.setlanguage("zh-cn")
local tparser = require "luci.template.parser"
local keys = { "主机渲染", "xqx", "针式", "Martis" }
local seen = {}
for _, kw in ipairs(keys) do seen[kw] = 0 end
tparser.get_translations(function(k, v)
	if type(v) ~= "string" then return end
	for _, kw in ipairs(keys) do
		if v:find(kw, 1, true) then
			seen[kw] = seen[kw] + 1
			if kw == "主机渲染" or (kw == "xqx" and #v < 60) then
				print(string.format("%-10s %s", kw, v))
			end
		end
	end
end)
for _, kw in ipairs(keys) do
	print(string.format("count %-10s %d", kw, seen[kw]))
end
