local i = require("luci.i18n")
i.setlanguage("zh-cn")
local n = 0
i.dump(function() end)
local rv = {}
-- dump 只导出 table；这里改用 get_translations 的等价方式：直接遍历
local tparser = require "luci.template.parser"
tparser.get_translations(function(k, v)
	if type(v) == "string" and (v:find("针式") or v:find("Martis")) then
		n = n + 1
		print(string.format("[%d] %s  =>  %s", n, k:sub(1, 60), v))
	end
end)
print("hits:", n)
