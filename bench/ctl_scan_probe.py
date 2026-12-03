#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Offline harness for action_status_json() -- scan-optional round.

Runs the real controller source under Lua (lupa) with the handful of LuCI and
nixio modules it touches stubbed out, and prints what the status page would
receive for three deployments:

  print-only      no printscan, no SANE backend      (must be issue-free)
  helper-only     printscan, but no backend          (must flag the backend)
  scan-ready      printscan + libsane-hpljm1005      (scan controls on)

Usage:  python bench/ctl_scan_probe.py
"""
import os
import sys

from lupa import LuaRuntime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CTRL = os.path.join(ROOT, "luci-app-martis-print", "luasrc", "controller",
                    "martis-print.lua")

HARNESS = r"""
-- Minimal JSON encoder: enough for the status payload (arrays + objects +
-- strings/numbers/booleans), so the assertions run against the same shape the
-- browser sees rather than against an internal table.
local function enc(v)
	if type(v) == "table" then
		local n = #v
		local isarr = n > 0
		if not isarr then
			for _k in pairs(v) do isarr = false; break end
			isarr = true
			for _k in pairs(v) do
				if type(_k) ~= "number" then isarr = false end
			end
		end
		local out = {}
		if isarr then
			for _i = 1, n do out[#out + 1] = enc(v[_i]) end
			return "[" .. table.concat(out, ",") .. "]"
		end
		local keys = {}
		for k in pairs(v) do keys[#keys + 1] = tostring(k) end
		table.sort(keys)
		for _i, k in ipairs(keys) do
			out[#out + 1] = string.format("%q", k) .. ":" .. enc(v[k])
		end
		return "{" .. table.concat(out, ",") .. "}"
	elseif type(v) == "string" then
		return string.format("%q", v)
	elseif v == nil then
		return "null"
	else
		return tostring(v)
	end
end

FAKE = {}          -- path -> true for nixio.fs.access()
GLOBHITS = {}      -- pattern -> list of paths

package.loaded["nixio.fs"] = {
	access = function(p) return FAKE[p] or nil end,
	glob = function(pat)
		local list = GLOBHITS[pat]
		if not list then return function() return nil end end
		local i = 0
		return function()
			i = i + 1
			return list[i]
		end
	end,
	mkdirr = function() return true end,
}
package.loaded["luci.jsonc"] = { stringify = enc, parse = function() return nil end }
package.loaded["luci.util"] = { exec = function() return "" end }
package.loaded["luci.http"] = {
	prepare_content = function() end,
	status = function() end,
	formvalue = function() return nil end,
}

local upt = {}
package.loaded["luci.model.uci"] = { cursor = function() return upt end }
upt.get = function(_, _, opt) return nil end

package.loaded["luci.model.ipkg"] = { installed = function() return false end }

-- i18n: identity translate.
local i18n = { translate = function(s) return s end,
               setlanguage = function() end }
package.loaded["luci.i18n"] = i18n

-- The controller is a real LuCI module: it also reaches the `luci.*` globals
-- that luci.dispatcher installs, not only the require()d tables.
_G.luci = {
	util = package.loaded["luci.util"],
	http = package.loaded["luci.http"],
	jsonc = package.loaded["luci.jsonc"],
	model = { uci = package.loaded["luci.model.uci"] },
	i18n = i18n,
}

-- The controller calls module() (Lua 5.1 idiom); neutralise it so a modern
-- interpreter can load the file unchanged.
_SRC = _SRC:gsub('module%("luci%.controller%.martis%-print", package%.seeall%)',
                 'package.seeall = package.seeall or {}')

function run_case(name, fake, globhits)
	FAKE, GLOBHITS = fake, globhits
	_G.translate = i18n.translate
	local buf = {}
	package.loaded["luci.http"].write = function(s) buf[#buf + 1] = s end
	local chunk = assert((loadstring or load)(_SRC, "@controller"))
	chunk()
	-- module() shim means the functions landed in _G
	assert(action_status_json, "action_status_json not defined")
	action_status_json()
	return table.concat(buf)
end
"""


def lua_str(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "\\'") + "'"


def case(L, name, fake_paths, globs):
    fn = L.eval("run_case")
    # build Lua tables
    fake = L.table()
    for p in fake_paths:
        fake[p] = True
    gh = L.table()
    for pat, hits in globs.items():
        arr = L.table()
        for i, h in enumerate(hits, 1):
            arr[i] = h
        gh[pat] = arr
    return fn(name, fake, gh)


def main():
    src = open(CTRL, encoding="utf-8").read()
    L = LuaRuntime(unpack_returned_tuples=True)
    L.globals()._SRC = src
    L.execute(HARNESS)

    cases = [
        ("print-only", set(), {}),
        ("helper-only", {"/usr/bin/printscan"}, {}),
        ("scan-ready", {"/usr/bin/printscan"},
         {"/usr/lib/sane/libsane-*.so*":
          ["/usr/lib/sane/libsane-hpljm1005.so.1",
           "/usr/lib/sane/libsane-dll.so.1"],
          "/usr/lib/libsane.so*": ["/usr/lib/libsane.so.1"],
          "/usr/lib/libjpeg.so*": ["/usr/lib/libjpeg.so.8"],
          "/usr/lib/libpng*.so*": ["/usr/lib/libpng16.so.16"]}),
    ]

    rc = 0
    for name, fake, globs in cases:
        try:
            out = case(L, name, fake, globs)
        except Exception as exc:                      # noqa: BLE001
            print("FAIL  %-12s runtime error: %s" % (name, exc))
            rc = 1
            continue
        import json
        d = json.loads(out)
        sw = d["software"]
        scan = d["scan"]
        sd = sw.get("scan_deps", [])
        print("== %s" % name)
        print("   scan.ready = %s  tool = %s  backends = %s"
              % (scan["ready"], scan["tool"], scan["backends"]))
        print("   scan_deps  = %s"
              % ", ".join("%s:%s" % (e["pkg"], e["ok"]) for e in sd))
        print("   services   = %s" % ", ".join(s["name"] for s in sw["services"]))
        print("   issues     = %s" % (sw["issues"] or "(none)"))
        scanissues = [i for i in sw["issues"] if "scan" in i.lower() or "SANE" in i]
        if name == "print-only" and scanissues:
            print("   FAIL: print-only box reported scan issues")
            rc = 1
        if name == "helper-only" and not scanissues:
            print("   FAIL: missing SANE backend not reported")
            rc = 1
        if name == "scan-ready":
            if not scan["ready"]:
                print("   FAIL: scan should be ready")
                rc = 1
            if scan["backends"] != ["hpljm1005"]:
                print("   FAIL: dll backend must be filtered out")
                rc = 1
            if scanissues:
                print("   FAIL: ready box reported scan issues")
                rc = 1
    print("\nRESULT: %s" % ("pass" if rc == 0 else "fail"))
    return rc


if __name__ == "__main__":
    sys.exit(main())
