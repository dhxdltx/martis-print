module("luci.controller.martis-print", package.seeall)

-- Current LuCI does not expose the underscore as a global: luci.dispatcher
-- defines it only inside its own module table, and a controller is a plain
-- `require`d file running in _G.  Without this binding every translate call
-- dies at run time with
--   attempt to call global '_' (a nil value)
-- which no syntax check catches.  (luci.cbi does the equivalent for CBI models,
-- which is why translate() works there without a binding.)
local _ = require("luci.i18n").translate

-- Base language is English; user-visible strings go through _() and the
-- po/<lang>/martis-print.po translation.  Keep this file non-ASCII-free --
-- scripts/check-i18n.sh enforces it.

-- Do NOT name a loop or throw-away variable with a bare underscore in this
-- file.  The underscore is the global translate() helper LuCI injects, and a
-- loop variable of that name becomes a *local number* for the whole loop body
-- -- every translate() call after that point dies at run time with
--   attempt to call local '_' (a number value)
-- which no syntax check and no linter flags, because shadowing is legal Lua.
-- Use an underscore plus a suffix (`_i`, `_h`) instead; scripts/check-i18n.sh
-- greps for this pattern and fails the build.
-- Services the UI is allowed to start/stop/restart/enable/disable.
-- NOTE: the daemon's init script is called "martis-print", which is not a
-- valid Lua identifier, so the key has to be bracketed. Writing it unbracketed
-- is a syntax error, not a subtle bug: the whole controller fails to load and
-- the menu entry disappears.
local SERVICE_ALLOW = {
	["martis-print"] = true,
	airsaned = true,
	["avahi-daemon"] = true,
}

-- Actions the UI may ask for.  A lookup table, NOT a pattern: Lua patterns
-- have no alternation operator, so the obvious-looking
--   act:match("^(start|stop|restart|enable|disable)$")
-- only ever matches the literal string "start|stop|restart|enable|disable".
-- Every button therefore answered {"ok":false,"error":"invalid"} and nothing
-- ever ran -- which is exactly the "the Start/Stop/Restart/Disable buttons do
-- nothing" report.  (POSIX regex in C has "|", Lua's own pattern syntax does
-- not; that is the whole trap.)
local SERVICE_ACTIONS = {
	start   = true,
	stop    = true,
	restart = true,
	enable  = true,
	disable = true,
}

-- Required packages for the whole stack to function.  `label` is a msgid shown
-- in the UI, `pkg` is the opkg package name we check for, `paths` are file
-- probes that also count as "present".
--
-- Why the file probes: a package name is not the same thing as a capability.
-- printserver-foo2 declares PROVIDES:=foo2xqx, so opkg has no record called
-- "foo2xqx" and luci.model.ipkg.installed("foo2xqx") answers nil while
-- /usr/bin/foo2xqx is right there.  Checking a name therefore reports "missing"
-- on a perfectly installed box.  Where a capability has a stable file, we trust
-- the file; the package name stays as a fallback for the rest.
--
-- NOTE: no printer *driver* package is listed here on purpose.  Drivers are
-- optional (see the Settings page, which hides the types whose encoder is not
-- installed): a box driving a PCL/PCL XL/PostScript printer needs none of them,
-- and a missing driver must not be reported as a broken installation.
--
-- Scanning packs live in SCAN_DEPS below for the same reason: this list is what
-- a print-only box must have, and printing works without any of the scan stack.
local REQUIRED_DEPS = {
	{ pkg = "kmod-usb-printer", label = "USB printer kernel module",
	  paths = { "/sys/module/usblp" } },
	{ pkg = "libusb-1.0-0",     label = "libusb (USB access)",
	  paths = { "/usr/lib/libusb-1.0.so*" } },
	{ pkg = "libavahi-client",  label = "Avahi client library (mDNS dependency)",
	  paths = { "/usr/lib/libavahi-client.so*" } },
	{ pkg = "avahi-daemon",     label = "Avahi daemon (mDNS discovery)",
	  paths = { "/usr/sbin/avahi-daemon" } },
	{ pkg = "printserver-gs",   label = "Ghostscript (PDF/PS rendering, bundled)",
	  paths = { "/usr/bin/gs" } },
}

-- Optional scan stack.  Reported on the status page, but never counted as a
-- fault unless scanning is actually in use (printscan or a SANE backend is
-- installed).  A print-only deployment is a supported configuration, not a
-- broken one, so it must not be greeted by three red "missing dependency"
-- lines for libraries that only the test-scan button needs.
local SCAN_DEPS = {
	{ pkg = "libsane",       label = "SANE libraries (scan support)",
	  paths = { "/usr/lib/libsane.so*" } },
	{ pkg = "libjpeg-turbo", label = "libjpeg (scan images)",
	  paths = { "/usr/lib/libjpeg.so*" } },
	{ pkg = "libpng",        label = "libpng (scan images)",
	  paths = { "/usr/lib/libpng*.so*" } },
}

-- Services the UI monitors / controls, in display order.
-- `init` marks a service as optional: it is only listed when its init script
-- is installed.  airsaned belongs to the optional scan chain, and showing
-- "eSCL scan service: not enabled" on a box that never installed it looks like
-- a fault the user is expected to fix.
local MONITORED_SERVICES = {
	{ name = "avahi-daemon", label = "Avahi service (mDNS discovery)" },
	{ name = "martis-print",  label = "Print status service" },
	{ name = "airsaned",     label = "eSCL scan service (AirScan)",
	  init = "/etc/init.d/airsaned" },
}

-- Test scan: everything lives in tmpfs (/tmp), never on flash.
local SCAN_DIR   = "/tmp/scans"
local SCAN_STATE = "/tmp/scans/state.json"
local SCAN_PROG  = "/usr/bin/printscan"

-- Test print: the daemon owns the printer device and the job queue, so the
-- UI only drops a trigger file into its runtime directory and picks the page
-- up on the next poll. The test page itself is built by martis-print.
local PRINT_TEST_TRIGGER = "/var/run/martis-print/test-print"
local PRINT_TEST_DIR     = "/var/run/martis-print"

local function service_running(name)
	local jsonc = require "luci.jsonc"
	local r = luci.util.exec(
		"ubus call service list '{\"name\":\"" .. name .. "\"}' 2>/dev/null")
	if r and #r > 0 then
		local ok, d = pcall(jsonc.parse, r)
		if ok and d and d[name] and d[name].instances then
			for _i, inst in pairs(d[name].instances) do
				if inst.running then
					return true
				end
			end
		end
	end
	return false
end

local function service_enabled(name)
	-- Enabled == an /etc/rc.d/S<nn><name> symlink exists.
	-- '"$"' is quoted in the shell, so the anchor stays literal.  Written as a
	-- plain "$" on purpose: Lua 5.1 silently accepts "\$" as "$", but Lua 5.2+
	-- rejects the unknown escape, and this file should stay portable.
	local r = luci.util.exec(
		"ls /etc/rc.d/ 2>/dev/null | grep -q '^S[0-9].*" .. name .. "$' && echo yes")
	return r and r:match("yes") ~= nil
end

-- Some firmwares ship the Avahi daemon under a different package name
-- (e.g. Kwrt provides "avahi-dbus-daemon" instead of "avahi-daemon").
-- Map a logical dependency to the set of package names that satisfy it.
local DEP_PKG_ALIASES = {
	["avahi-daemon"] = { "avahi-daemon", "avahi-dbus-daemon" },
}

local function dep_installed(pkg)
	local ok, ipkg = pcall(require, "luci.model.ipkg")
	if not ok or not ipkg.installed then
		return false
	end
	local candidates = DEP_PKG_ALIASES[pkg] or { pkg }
	for _i, c in ipairs(candidates) do
		if ipkg.installed(c) then
			return true
		end
	end
	return false
end

-- A dependency counts as satisfied when opkg knows the package OR one of the
-- capability files exists (shell globs allowed).  The file side is what catches
-- PROVIDES/renamed packages and hand-installed binaries; the package side is
-- the fallback for things that leave no stable file behind.
--
-- nixio.fs.glob() returns an *iterator function* on this firmware's nixio (not
-- the table the documentation suggests), and older builds return a table, so
-- both shapes are accepted -- otherwise this throws inside the JSON action and
-- the whole status page dies with a 500.
local function glob_hit(pat)
	local okfs, fs = pcall(require, "nixio.fs")
	if not okfs or not fs.glob then
		return false
	end
	local hits = fs.glob(pat)
	if type(hits) == "function" then
		for _h in hits do
			return true
		end
		return false
	end
	return type(hits) == "table" and #hits > 0
end

local function dep_present(e)
	for _i, pat in ipairs(e.paths or {}) do
		if glob_hit(pat) then
			return true
		end
	end
	return dep_installed(e.pkg)
end

-- Which SANE backends are installed, e.g. {"hpljm1005", "net"}.
--
-- Probed by file, not by package name, because there is no single name to
-- depend on: every backend ships exactly one /usr/lib/sane/libsane-<name>.so,
-- while the packaging differs (sane-backend-hpljm1005 here, sane-hpljm1005 in
-- other feeds, a hand-built .so is equally valid).  libsane-dll is SANE's own
-- loader, not a device backend, so it is filtered out.
local function scan_backends()
	local out, seen = {}, {}
	local okfs, fs = pcall(require, "nixio.fs")
	if not okfs or not fs.glob then
		return out
	end
	local function add(p)
		local name = p:match("libsane%-(.+)%.so")
		if not name or name == "dll" or seen[name] then
			return
		end
		seen[name] = true
		out[#out + 1] = name
	end
	local hits = fs.glob("/usr/lib/sane/libsane-*.so*")
	if type(hits) == "function" then
		for _h in hits do
			add(_h)
		end
	elseif type(hits) == "table" then
		for _i, p in ipairs(hits) do
			add(p)
		end
	end
	table.sort(out)
	return out
end

-- ---------------------------------------------------------------------------
-- Request parameters: form-encoded *and* JSON
--
-- This firmware's LuCI ships a rewritten client library.  XHR.post() now
-- serialises the data object as JSON with Content-Type: application/json and
-- returns a promise; the older helper posted application/x-www-form-
-- urlencoded and took a callback.  luci.http.formvalue() only understands the
-- form-encoded body, so on a current firmware every formvalue() in a JSON POST
-- is nil and an endpoint written against the old helper (service control, test
-- scan) sees nothing at all -- it cannot even tell which service was meant.
--
-- Accept both shapes: use the JSON object when the body is JSON, fall back to
-- the ordinary form value otherwise.  The body is parsed at most once, and
-- only when it actually starts with "{".
-- ---------------------------------------------------------------------------
local json_args_done, json_args = false, nil

local function json_args_table()
	if json_args_done then
		return json_args
	end
	json_args_done = true

	local okc, body = pcall(luci.http.content)
	if not okc or type(body) ~= "string" or body:sub(1, 1) ~= "{" then
		return nil
	end
	local okj, jsonc = pcall(require, "luci.jsonc")
	if not okj then
		return nil
	end
	local okp, d = pcall(jsonc.parse, body)
	if okp and type(d) == "table" then
		json_args = d
	end
	return json_args
end

local function content_type()
	local ok, ct = pcall(luci.http.getenv, "CONTENT_TYPE")
	if ok and type(ct) == "string" then
		return ct:lower()
	end
	return ""
end

-- Order matters: for a JSON body the JSON table is read first, because
-- formvalue() may already have consumed the stream.
local function req_param(name, default)
	if content_type():find("json", 1, true) then
		local t = json_args_table()
		if t and t[name] ~= nil then
			return t[name]
		end
	end

	local okf, v = pcall(luci.http.formvalue, name)
	if okf and v ~= nil then
		return v
	end

	local t = json_args_table()
	if t and t[name] ~= nil then
		return t[name]
	end

	return default
end

function index()
	entry({"admin", "services", "martis-print"},
		alias("admin", "services", "martis-print", "status"),
		_("martisprint"), 60).dependent = false

	entry({"admin", "services", "martis-print", "status"},
		template("martis-print/status"), _("Status"), 1)
	entry({"admin", "services", "martis-print", "config"},
		cbi("martis-print"), _("Settings"), 2)

	entry({"admin", "services", "martis-print", "status_json"},
		call("action_status_json"), nil).leaf = true
	entry({"admin", "services", "martis-print", "service"},
		call("action_service"), nil).leaf = true

	-- Test print (built-in PostScript page through the daemon's own queue)
	entry({"admin", "services", "martis-print", "print_test"},
		call("action_print_test"), nil).leaf = true

	-- Test scan (SANE -> BMP, RAM only)
	entry({"admin", "services", "martis-print", "scan_start"},
		call("action_scan_start"), nil).leaf = true
	entry({"admin", "services", "martis-print", "scan_state"},
		call("action_scan_state"), nil).leaf = true
	entry({"admin", "services", "martis-print", "scan_image"},
		call("action_scan_image"), nil).leaf = true
	entry({"admin", "services", "martis-print", "scan_clean"},
		call("action_scan_clean"), nil).leaf = true
end

function action_status_json()
	local fs = require "nixio.fs"
	local jsonc = require "luci.jsonc"
	local uci = require("luci.model.uci").cursor()

	local path = uci:get("martis-print", "main", "status_file")
		or "/var/run/martis-print/status.json"

	local data = {
		printers = {},
		printer_count = 0,
		updated = 0,
		connection_state = "unknown",
		error = "",
		job = {},
		software = { deps = {}, scan_deps = {}, services = {}, issues = {} },
	}
	local d = nil
	if fs.access(path) then
		local f = io.open(path, "r")
		if f then
			local ok, pd = pcall(jsonc.parse, f:read("*a"))
			f:close()
			if ok and pd then
				d = pd
			end
		end
	end

	if d then
		if d.printers then
			data.printers = d.printers
		elseif d.model or d.usb_id then
			-- legacy single-printer object emitted by older daemons
			data.printers = { d }
		end
		data.updated = d.updated or 0
		data.connection_state = d.connection_state or "unknown"
		data.error = d.error or ""
		-- Rendering configuration + what the printer says about itself.
		-- These are top-level keys of status.json and were previously dropped
		-- here, which is why the status page never showed the printer type.
		data.printer_type = d.printer_type
		data.printer_type_requested = d.printer_type_requested
		data.printer_color = d.printer_color
		data.resolution = d.resolution
		-- Empty for every type except "legacy", where the actual gs device
		-- name (and therefore the real raster grid) is only known at
		-- runtime -- the CBI cannot infer it from the type alone.
		data.gs_device = d.gs_device
		data.render = d.render
		data.workers = d.workers
		data.device_status_raw = d.device_status_raw
		data.printer_id = d.printer_id
		-- Job counters/errors. The test print button uses total/failed/
		-- active/last_error to report whether the page actually went out.
		if type(d.job) == "table" then
			data.job = d.job
		end
	else
		-- Status file missing or unparseable: the daemon is not providing
		-- data. Report it as an error rather than implying "no printer".
		data.connection_state = "error"
		data.error = _("The status file is missing or cannot be parsed (the print status service may not be running)")
	end

	-- Staleness guard: if the daemon has not refreshed the snapshot within the
	-- expected window, the service is likely down (or a network exception
	-- prevented the read). Treat the data as unavailable.
	local now = os.time()
	if data.connection_state ~= "initializing" and data.updated and data.updated > 0 then
		if (now - data.updated) > 75 then
			data.connection_state = "error"
			data.error = _("Status has not been refreshed in time; the print status service may have stopped")
		end
	end

	data.printer_count = #data.printers

	-- Scan availability is computed once and reused by the dependency block,
	-- the service block and the scan block below.  "In use" means the helper
	-- or at least one backend is present: only then is a missing piece worth
	-- reporting as a fault.  Neither present = a print-only installation.
	local scan_tool     = fs.access(SCAN_PROG) ~= nil
	local scan_backend  = scan_backends()
	local scan_in_use   = scan_tool or #scan_backend > 0

	-- Software working status: dependency installation checks.
	-- Printer drivers are deliberately NOT part of this list: they are optional
	-- per printer type, and their absence is signalled by the Settings page
	-- (types whose encoder is missing are hidden there) instead of looking like
	-- a broken installation here.
	local issues = {}
	for _i, e in ipairs(REQUIRED_DEPS) do
		local ok = dep_present(e)
		local label = _(e.label)
		table.insert(data.software.deps, { pkg = e.pkg, label = label, ok = ok })
		if not ok then
			table.insert(issues,
				string.format(_("Missing dependency: %s (%s)"), label, e.pkg))
		end
	end

	-- Scan stack: always listed so the page can say what is installed, but a
	-- gap only becomes an issue once scanning is actually being used.
	for _i, e in ipairs(SCAN_DEPS) do
		local ok = dep_present(e)
		local label = _(e.label)
		table.insert(data.software.scan_deps, { pkg = e.pkg, label = label, ok = ok })
		if scan_in_use and not ok then
			table.insert(issues,
				string.format(_("Missing dependency: %s (%s)"), label, e.pkg))
		end
	end
	if scan_tool and #scan_backend == 0 then
		table.insert(issues, _("The scan helper is installed but no SANE backend is; " ..
			"install the backend that matches your scanner (for an HP LaserJet M1005 " ..
			"that is sane-backend-hpljm1005)"))
	end

	-- Software working status: service running / enabled checks.
	for _i, s in ipairs(MONITORED_SERVICES) do
		-- Optional services are only monitored when they are installed.
		if not s.init or fs.access(s.init) then
			local running = service_running(s.name)
			local enabled = service_enabled(s.name)
			local label = _(s.label)
			table.insert(data.software.services, {
				name = s.name, label = label,
				running = running, enabled = enabled,
			})
			if enabled and not running then
				table.insert(issues,
					string.format(_("Service not running: %s"), label))
			end
			if not enabled then
				table.insert(issues,
					string.format(_("Service not enabled: %s"), label))
			end
		end
	end
	data.software.issues = issues

	-- Test scan support.  Scanning is optional, so the page only builds the
	-- scan controls when the helper *and* at least one backend are present;
	-- otherwise it explains what to install instead of offering buttons that
	-- would fail.  `ready` keeps that decision in one place so the template
	-- does not have to re-derive it.
	data.scan = {
		tool     = scan_tool,
		backends = scan_backend,
		ready    = scan_tool and #scan_backend > 0,
		dir      = SCAN_DIR,
		keep_minutes = tonumber(uci:get("martis-print", "scan", "keep_minutes")) or 10,
	}

	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify(data))
end

-- ---------------------------------------------------------------------------
-- Test scan (SANE -> BMP, written to /tmp only)
-- ---------------------------------------------------------------------------
local function scan_tool_installed()
	local fs = require "nixio.fs"
	return fs.access(SCAN_PROG) ~= nil
end

-- Drop results older than the configured retention window.  Everything here
-- lives in tmpfs, so this is about not eating the router's RAM, not flash.
local function scan_purge(keep_minutes)
	keep_minutes = tonumber(keep_minutes) or 10
	if keep_minutes < 1 then
		keep_minutes = 1
	end
	luci.util.exec("find " .. SCAN_DIR .. " -maxdepth 1 -name '*.bmp' -mmin +" ..
	               tostring(keep_minutes) .. " -delete 2>/dev/null")
end

-- Start a scan in the background and answer immediately; the browser then
-- polls scan_state (a scan takes seconds to tens of seconds, far longer than
-- a request should block).
function action_scan_start()
	local jsonc = require "luci.jsonc"
	local fs = require "nixio.fs"
	local uci = require("luci.model.uci").cursor()

	local res = { ok = false, error = "" }

	if not scan_tool_installed() then
		res.error = _("The scan helper printscan is not installed (opkg install printscan)")
	else
		fs.mkdirr(SCAN_DIR)
		scan_purge(uci:get("martis-print", "scan", "keep_minutes"))

		local dpi = tonumber(req_param("dpi")) or
			tonumber(uci:get("martis-print", "scan", "dpi")) or 200
		if dpi < 75 then dpi = 75 end
		if dpi > 600 then dpi = 600 end

		local mode = req_param("mode") or
			uci:get("martis-print", "scan", "mode") or "gray"
		if mode ~= "color" then mode = "gray" end

		local out = string.format("%s/scan-%d.bmp", SCAN_DIR, os.time())

		-- Remove a stale state file so polling cannot show the previous run.
		os.remove(SCAN_STATE)

		-- Backgrounded on purpose: the shell exits at once, printscan keeps
		-- running with its own stdout/stderr (no inherited pipe to block us).
		local cmd = string.format(
			"%s -o '%s' -S '%s' -r %d -m %s >%s/last.log 2>&1 &",
			SCAN_PROG, out, SCAN_STATE, dpi, mode, SCAN_DIR)
		luci.util.exec(cmd)

		res.ok   = true
		res.file = out
		res.dpi  = dpi
		res.mode = mode
	end

	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify(res))
end

-- Current scan state (mirror of /tmp/scans/state.json + the image name).
function action_scan_state()
	local jsonc = require "luci.jsonc"
	local fs = require "nixio.fs"

	local data = { installed = scan_tool_installed(), status = "idle" }
	if fs.access(SCAN_STATE) then
		local f = io.open(SCAN_STATE, "r")
		if f then
			local ok, d = pcall(jsonc.parse, f:read("*a"))
			f:close()
			if ok and d then
				data = d
				data.installed = scan_tool_installed()
			end
		end
	end
	if data.file and data.file ~= "" then
		data.image = data.file:match("([^/]+)$")
	end

	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify(data))
end

-- Serve one BMP out of /tmp/scans.  The name is validated so this endpoint can
-- never be used to read arbitrary files (no path separators, .bmp only).
function action_scan_image()
	local fs = require "nixio.fs"
	local name = luci.http.formvalue("f") or ""
	if not name:match("^[%w%.%-_]+%.bmp$") then
		luci.http.status(400, "Bad Request")
		return
	end
	local path = SCAN_DIR .. "/" .. name
	local st = fs.stat(path)
	if not st then
		luci.http.status(404, "Not Found")
		return
	end
	luci.http.prepare_content("image/bmp")
	luci.http.write(fs.readfile(path) or "")
end

function action_scan_clean()
	local jsonc = require "luci.jsonc"
	luci.util.exec("find " .. SCAN_DIR .. " -maxdepth 1 -name '*.bmp' -delete 2>/dev/null")
	os.remove(SCAN_STATE)
	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify({ ok = true }))
end

-- Test print: ask the daemon to print its built-in page. The daemon watches
-- PRINT_TEST_TRIGGER on its poll loop and queues the page like any client job
-- (same gs/encoder pipeline), so this also works when the 9100 and IPP
-- listeners are switched off.
function action_print_test()
	local jsonc = require "luci.jsonc"
	local fs = require "nixio.fs"
	local res = { ok = false, error = "" }

	if fs.access("/usr/bin/martis-print") == nil then
		res.error = _("The print daemon martis-print is not installed")
	elseif not service_running("martis-print") then
		res.error = _("The print status service is not running")
	elseif fs.access(PRINT_TEST_DIR) == nil then
		res.error = _("The print status directory is missing (the print status service may not be running)")
	else
		local okw, werr = fs.writefile(PRINT_TEST_TRIGGER, tostring(os.time()) .. "\n")
		if okw then
			res.ok = true
		else
			res.error = string.format(_("Cannot write the test print request: %s"),
				tostring(werr or "?"))
		end
	end

	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify(res))
end

function action_service()
	local jsonc = require "luci.jsonc"

	local name = tostring(req_param("service", ""))
	local act  = tostring(req_param("action", ""))

	local ok   = false
	local code = nil
	local err  = "invalid"
	-- Human readable on purpose: the page shows this text verbatim, so the
	-- user learns which of the two things went wrong instead of "invalid".
	local msg  = _("Unknown service or action")

	if SERVICE_ALLOW[name] and SERVICE_ACTIONS[act] then
		-- The init script's chatter is dropped, but its exit status is kept:
		-- without it "the button did nothing" and "the service refuses to
		-- start" look identical from the outside.
		local r = luci.util.exec(
			"/etc/init.d/" .. name .. " " .. act .. " >/dev/null 2>&1; echo $?")
		code = tonumber(tostring(r or ""):match("(%d+)"))
		ok = (code == 0)
		if ok then
			err, msg = "", ""
		else
			err = "failed"
			msg = string.format(_("The command failed (exit code %s)"),
				code and tostring(code) or "?")
		end
	end

	luci.http.prepare_content("application/json")
	luci.http.write(jsonc.stringify({
		ok = ok, error = err, message = msg,
		service = name, action = act, code = code,
	}))
end
