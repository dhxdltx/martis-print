-- Base language is English; every user-visible string is a translate() msgid
-- so that po/<lang>/martis-print.po supplies the localised text.  Keep this
-- file free of non-ASCII characters: scripts/check-i18n.sh enforces it, because
-- one hard-coded Chinese label means the English UI silently stays Chinese.

m = Map("martis-print", translate("martisprint"),
	translate("Share a legacy USB printer for mobile printing (AirPrint / Mopria) " ..
	          "and scanning (eSCL / AirScan), and display consumable levels."))

s = m:section(TypedSection, "main", translate("Services"))
s.anonymous = true

en = s:option(Flag, "enabled", translate("Enable print server"))
en.default = "1"

sc = s:option(Flag, "enable_scan", translate("Enable eSCL scanning (AirScan)"))
sc.default = "1"
sc:depends("enabled", "1")

sf = s:option(Value, "status_file", translate("Status file"))
sf.default = "/var/run/martis-print/status.json"

sh = s:option(Value, "snmp_host", translate("SNMP host for chip-equipped printers"))
sh.optional = true
sh:depends("enabled", "1")
sh.description = translate("Only needed for printers that report consumables via SNMP.")

ug = s:option(Flag, "usb_guard", translate("Re-bind the USB printer interface after a scan"))
ug.default = "1"
ug:depends("enabled", "1")
ug.description = translate("SANE/eSCL scanning resets the USB device and detaches the printer " ..
	"driver, which leaves printing dead until the cable is re-plugged. Keeping this on " ..
	"re-binds usblp automatically, so scanning does not break printing.")

-- ---------------------------------------------------------------------------
-- Printer configuration (shared by raw 9100 and IPP/AirPrint)
--
-- Everything that describes the printer itself or how jobs are converted
-- lives here, independent of which network service accepts the job.  The
-- 9100 service section further down carries only its own switch + port;
-- gating these fields on the 9100 switch used to hide the very settings the
-- IPP endpoint depends on.
-- ---------------------------------------------------------------------------
p = m:section(TypedSection, "print", translate("Printer configuration"))
p.anonymous = true
p.description = translate("Printer device, language and rendering settings. They apply to every print service (raw 9100 and IPP/AirPrint) and stay visible even when one of the services is disabled.")

pd = p:option(Value, "device", translate("Printer device node"))
pd.default = "/dev/usb/lp0"
pd.optional = true

pm = p:option(ListValue, "mode", translate("Processing mode"))
pm:value("auto", translate("auto - decide per job (recommended)"))
pm:value("raw", translate("raw - pass the data through unchanged"))
-- The stored value stays "xqx" for compatibility with existing configs and
-- with the daemon's -m parser; only the label says what it really means.
-- "xqx" here is the historical name of "render on the host and encode", not
-- the HP XQX printer family (that is a printer *type*, listed below).
pm:value("xqx", translate("host rendering - always convert before sending"))
pm.default = "auto"

-- ---------------------------------------------------------------------------
-- Printer type (the target language)
--
-- print.type describes what the attached printer can parse, not what clients
-- send.  Choosing wrong shows up as blank or half-height pages, so this block
-- offers three things at once:
--   1. the language the printer reports about itself (USB IEEE 1284 device ID,
--      read into status.json by the daemon)
--   2. the drop-down
--   3. which render chain the saved type actually takes
-- All three come from the table below, so the explanation cannot drift away
-- from what the code does.
-- ---------------------------------------------------------------------------
-- Fields: { UCI value, drop-down label, actual render chain, resolution,
--           colour capability, parallel encoding }
--
-- The first 20 entries are "host-based printers": the printer has no page
-- description language of its own, so the host must rasterise every page and
-- wrap it in the vendor's private stream.  Each entry maps to one encoder of
-- the foo2zjs family (a few map to protocol variants of the same encoder via
-- -z); the model lists come from the upstream foomatic-db printer/*.xml, i.e.
-- combinations upstream vouches for rather than guesses.
--
-- The 6 standard entries are page description languages Ghostscript writes by
-- itself, with no encoding stage.  The 3 native entries are gs devices that
-- emit the printer's own command stream.
local PRINTER_TYPES = {
	-- ---- Host-based: raster + foo2xxx encoding ----
	-- "auto" in the colour column means "decided from the printer's
	-- self-reported IEEE 1284 device ID"; the "Colour printing" option below
	-- can override it.
	-- -z is not a cosmetic choice: the same encoder speaks different dialects
	-- to different model families, and the wrong one prints garbage or nothing.
	{ "xqx",     translate("Host-based - HP XQX: LaserJet M1005/M1120/M1132/M1136, P1005-P2014, M1212nf"),
	  translate("gs 1-bit bitmap -> foo2xqx"), "600 dpi", "mono", true },
	{ "zjs",     translate("Host-based - ZjStream -z0: Minolta magicolor 2200/2300/2430, LaserJet 1000/1005"),
	  translate("gs bitmap -> foo2zjs -z0"), "600 dpi", "auto", false },
	{ "zjs-z1",  translate("Host-based - ZjStream -z1: LaserJet 1018/1020/1022, P2035, M1319"),
	  translate("gs bitmap -> foo2zjs -z1"), "600 dpi", "mono", false },
	{ "zjs-z2",  translate("Host-based - ZjStream -z2: LaserJet Pro P1102/P1566/P1606dn"),
	  translate("gs bitmap -> foo2zjs -z2"), "600 dpi", "mono", false },
	{ "zjs-z3",  translate("Host-based - ZjStream -z3: LaserJet Pro CP1025nw"),
	  translate("gs CMYK bitmap -> foo2zjs -z3"), "600 dpi", "color", false },
	{ "hp",      translate("Host-based - HP ZjStream colour: Color LaserJet 1600/2600n/CP1215"),
	  translate("gs CMYK bitmap -> foo2hp"), "600 dpi", "color", false },
	{ "qpdl",    translate("Host-based - Samsung QPDL -z0: CLP-300, CLX-2160/3160, Xerox Phaser 6110"),
	  translate("gs CMYK bitmap -> foo2qpdl -z0"), "600 dpi", "color", false },
	{ "qpdl-z1", translate("Host-based - QPDL -z1: Samsung CLP-600"),
	  translate("gs CMYK bitmap -> foo2qpdl -z1"), "600 dpi", "color", false },
	{ "qpdl-z2", translate("Host-based - QPDL -z2: Samsung CLP-310/315/325/610, CLX-3175"),
	  translate("gs CMYK bitmap -> foo2qpdl -z2"), "600 dpi", "color", false },
	{ "qpdl-z3", translate("Host-based - QPDL -z3: Samsung CLP-365/620"),
	  translate("gs CMYK bitmap -> foo2qpdl -z3"), "600 dpi", "color", false },
	{ "slx",     translate("Host-based - Lexmark SLX: Lexmark C500"),
	  translate("gs CMYK bitmap -> foo2slx"), "600 dpi", "color", false },
	{ "lava",    translate("Host-based - LAVA -z0: KM magicolor 2490MF/2530DL, Xerox Phaser 6115MFP"),
	  translate("gs CMYK bitmap -> foo2lava -z0"), "600 dpi", "color", false },
	{ "lava-z1", translate("Host-based - LAVA -z1: KM magicolor 2480MF"),
	  translate("gs CMYK bitmap -> foo2lava -z1"), "600 dpi", "color", false },
	{ "lava-z2", translate("Host-based - LAVA -z2: KM magicolor 1600W/1680MF/1690MF/4690MF, Oki C110, Phaser 6121MFP"),
	  translate("gs CMYK bitmap -> foo2lava -z2"), "600 dpi", "color", false },
	{ "hbpl2",   translate("Host-based - HBPL2: Dell 1355/C1765, Epson AcuLaser, Fuji Xerox DocuPrint, Xerox 3045/6015"),
	  translate("gs bitmap -> foo2hbpl2"), "600 dpi", "auto", false },
	{ "hiperc",  translate("Host-based - Hiperc: Oki C301-C5800, Olivetti d-Color P160W"),
	  translate("gs bitmap -> foo2hiperc"), "600 dpi", "auto", false },
	{ "oak",     translate("Host-based - OAK -z0: HP Color LaserJet 1500"),
	  translate("gs CMYK bitmap -> foo2oak -z0"), "600 dpi", "color", false },
	{ "oak-z1",  translate("Host-based - OAK -z1: Kyocera KM-1635/KM-2035 (rotated 90 degrees)"),
	  translate("gs bitmap -> foo2oak -z1"), "600 dpi", "mono", false },
	-- SPL is Samsung's own mono laser stream protocol, not QPDL: no foo2
	-- encoder handles it, only SpliX does.  SpliX is a CUPS filter, so there is
	-- one extra bitmap -> CUPS raster conversion, and the model dialect lives
	-- in a PPD picked by the "SPL model" option below.
	{ "spl",     translate("Host-based - Samsung SPL: SCX-4x21S series (4321/4521/4321NS/4521HS), SCX-4200/4500"),
	  translate("gs bitmap -> pbm2raster -> rastertoqpdl (SpliX)"), "600 dpi", "mono", false },
	-- Brother's HBP/GDI models: the device ID says CMD:PJL,HBP, and the HL-2260
	-- datasheet states "print simulation language: GDI" -- the firmware carries
	-- no page language at all, so the host must rasterise.  The encoder is
	-- brlaser (an upstream CUPS filter; only its input side was replaced here).
	-- Do not confuse this with hbpl2: HBP is Brother Host Based Printing, hbpl2
	-- is a Zebra-derived format, and neither understands the other.
	-- Same-generation HL-2250DN / HL-2270DW / HL-2280DW are PCL6 per datasheet
	-- and are not listed here -- they belong under "pcl6" below.  When the
	-- printer has a native page language, letting it do the layout is both
	-- faster and lighter than host rasterisation.
	{ "brlaser", translate("Host-based - Brother HBP/GDI: HL-2130/2140/2220/2230/2240(D)/2260"),
	  translate("gs bitmap -> rastertobrlaser (PJL + PCL 1030)"), "600 dpi", "mono", false },

	-- ---- Standard languages: written by Ghostscript ----
	{ "pcl5",  translate("Standard - PCL5: LaserJet III era models (300 dpi ceiling)"),
	  translate("gs -sDEVICE=ljet3, UEL prefix added"), "300 dpi", "mono", false },
	{ "pcl5e", translate("Standard - PCL5e: LaserJet 4 and later (modern models marked PCL5 usually work too)"),
	  translate("gs -sDEVICE=ljet4, UEL prefix added"), "600 dpi", "mono", false },
	{ "pcl5c", translate("Standard - PCL5c colour: Color LaserJet 5 and similar"),
	  translate("gs -sDEVICE=cljet5pr, UEL prefix added"), "300 dpi", "color", false },
	{ "pcl6",  translate("Standard - PCL6 / PCL XL: LaserJet 4000 and later, P4515x, ..."),
	  translate("gs -sDEVICE=pxlmono (gs adds UEL itself, none appended)"), "600 dpi", "mono", false },
	{ "pcl6c", translate("Standard - PCL6 / PCL XL colour"),
	  translate("gs -sDEVICE=pxlcolor (gs adds UEL itself, none appended)"), "600 dpi", "color", false },
	{ "ps",    translate("Standard - PostScript: models that speak PS only"),
	  translate("gs -sDEVICE=ps2write; PS sent by clients is passed through unchanged"), "vector", "auto", false },

	-- ---- Ghostscript native drivers: neither PCL/PS nor host-based ----
	-- These machines get their own command stream straight from gs, with no
	-- encoder and no standard language.  Resolution is not a matter of taste:
	-- dot-matrix drivers interleave a fixed grid, so another value yields a
	-- skewed or half-height page rather than a softer one.  The resolution
	-- shown here is therefore a forced raster, not a ceiling.
	{ "hl1250", translate("Native - Brother HL-1250 series: HL-1050/1070/1250/1270N"),
	  translate("gs -sDEVICE=hl1250, fixed 1200x600"), "1200x600", "mono", false },
	{ "hl1240", translate("Native - Brother HL-1240 series: HL-1030/1240"),
	  translate("gs -sDEVICE=hl1240, fixed 600x600"), "600x600", "mono", false },
	{ "legacy", translate("Native - dot matrix / legacy inkjet / legacy laser: pick the model under Device below"),
	  translate("gs built-in drivers emit the printer command stream"), translate("forced per model"), "auto", false },
}

-- ---------------------------------------------------------------------------
-- Type -> driver capability
--
-- The printer type is not a feature of this software but a question of which
-- driver package is installed on this box.  The drop-down therefore only
-- offers entries that can really work: listing xqx without the foo2 encoder
-- installed only invites the user to select it and print blank pages.
--
-- The test uses the presence of the *binary*, not the package name, for two
-- reasons:
--   1. printserver-foo2 declares PROVIDES:=foo2xqx, so opkg has no record
--      named foo2xqx at all (/usr/lib/opkg/info/foo2xqx.* does not exist) --
--      testing for the package name reports "missing" for an installed
--      encoder.  That was the origin of the old "missing dependency: XQX
--      encoder" line on the status page.
--   2. A user may have deleted an encoder from /usr/bin, or unpacked a package
--      somewhere else to try it.
-- A binary that is there always runs, one that is absent never does; that is
-- more reliable than a package name.
--
-- The value is the encoder to probe for under /usr/bin; nil means a standard
-- PDL that needs no encoder.  spl is special: it also needs a bitmap bridge
-- and at least one PPD, see type_ready().
-- ---------------------------------------------------------------------------
local TYPE_REQUIRES = {
	["xqx"]     = "foo2xqx",
	["zjs"]     = "foo2zjs",   ["zjs-z1"]  = "foo2zjs",
	["zjs-z2"]  = "foo2zjs",   ["zjs-z3"]  = "foo2zjs",
	["hp"]      = "foo2hp",
	["qpdl"]    = "foo2qpdl",  ["qpdl-z1"] = "foo2qpdl",
	["qpdl-z2"] = "foo2qpdl",  ["qpdl-z3"] = "foo2qpdl",
	["slx"]     = "foo2slx",
	["lava"]    = "foo2lava",  ["lava-z1"] = "foo2lava",
	["lava-z2"] = "foo2lava",
	["hbpl2"]   = "foo2hbpl2",
	["hiperc"]  = "foo2hiperc",
	["oak"]     = "foo2oak",   ["oak-z1"]  = "foo2oak",
	["spl"]     = "!spl",
	["brlaser"] = "rastertobrlaser",
	-- gs native devices: no external encoder, but this gs build must really
	-- contain the device, otherwise the first job fails with "Unknown device".
	["hl1250"]  = "!gs:hl1250",
	["hl1240"]  = "!gs:hl1240",
	["legacy"]  = "!legacy",
}

-- Which package to install when something is missing (not every type maps to
-- a package of the same name).
local TYPE_PACKAGE = {
	["spl"]     = "printserver-spl",
	["brlaser"] = "printserver-brlaser",
	["hl1250"]  = "printserver-gs",
	["hl1240"]  = "printserver-gs",
	["legacy"]  = "printserver-gs",
}
local TYPE_PACKAGE_DEFAULT = "printserver-foo2"

-- spl picks its model dialect from a PPD, so an empty PPD directory makes spl
-- unusable.  That directory is scanned once here and reused below for both the
-- "SPL model" drop-down and the spl availability test.
local SPL_PPD_DIR = "/usr/share/martis-print/spl"
-- Known models get a human sentence; anything else (dropped in by the user)
-- shows its file name.
local SPL_PPD_HINT = {
	["scx4521f.ppd"] = translate("SCX-4x21S series - SCX-4321 / 4321NS / 4521 / 4521HS / 4521F"),
	["scx4216f.ppd"] = "SCX-4216F",
	["scx4200.ppd"]  = "SCX-4200",
	["scx4500.ppd"]  = "SCX-4500",
}
local spl_ppd_list = {}
do
	local okfs, fs = pcall(require, "nixio.fs")
	if okfs and fs.access(SPL_PPD_DIR) then
		for name in fs.dir(SPL_PPD_DIR) do
			if name:match("%.ppd$") then
				spl_ppd_list[#spl_ppd_list + 1] = name
			end
		end
		table.sort(spl_ppd_list)
	end
end

-- The device list this Ghostscript build actually contains, installed by
-- printserver-gs.  The type drop-down uses it to decide whether a native type
-- can work.  Without the file (older gs package) no decision is made and the
-- error reported at print time is left to speak, so a different upgrade order
-- does not silently remove a pile of options.
local GS_DEV_FILE = "/usr/share/martis-print/gs-devices.txt"
local gs_devices = {}
do
	local f = io.open(GS_DEV_FILE, "r")
	if f then
		for line in f:lines() do
			local dev = line:match("^(%S+)")
			if dev then
				gs_devices[dev] = true
			end
		end
		f:close()
	end
end
local function gs_has(dev)
	if next(gs_devices) == nil then
		return true
	end
	return gs_devices[dev] and true or false
end

-- Legacy device table.  The daemon reads the same file (martis-print/src/
-- printjob.c, legacy_load), so every device offered in the drop-down is a
-- device the renderer will really use -- the two cannot disagree.
-- Fields: device name, horizontal dpi, vertical dpi, colour, description.
local LEGACY_TSV = "/usr/share/martis-print/legacy/devices.tsv"
local legacy_list = {}
do
	local f = io.open(LEGACY_TSV, "r")
	if f then
		for line in f:lines() do
			if line:match("%S") and not line:match("^%s*#") then
				local dev, rx, ry, col, label =
					line:match("^(%S+)\t(%d+)\t(%d+)\t(%d+)\t(.-)\r?$")
				if dev and gs_has(dev) then
					legacy_list[#legacy_list + 1] =
						{ dev, rx, ry, tonumber(col), label }
				end
			end
		end
		f:close()
	end
end

-- Truthiness, not "~= nil": nixio.fs.access() has returned both nil and false
-- for "missing" across versions, and `false ~= nil` would quietly turn every
-- missing binary into "installed".
local function exists(path)
	local okfs, fs = pcall(require, "nixio.fs")
	if not okfs or not fs.access then
		return false
	end
	return fs.access(path) and true or false
end

-- 1 = this type can work here; nil = driver missing, with the reason attached
-- so it can be shown to the user.
local function type_ready(t)
	local need = TYPE_REQUIRES[t]
	if need == nil then
		return 1                       -- standard language: gs writes it itself
	end
	if need == "!spl" then
		if not exists("/usr/bin/rastertoqpdl") then
			return nil, translate("SpliX encoder rastertoqpdl is missing")
		end
		if not exists("/usr/bin/pbm2raster") then
			return nil, translate("Bitmap bridge pbm2raster is missing")
		end
		if #spl_ppd_list == 0 then
			return nil, string.format(
				translate("No model description file (%s/*.ppd)"), SPL_PPD_DIR)
		end
		return 1
	end
	if need == "!legacy" then
		if #legacy_list == 0 then
			return nil, translate("This Ghostscript build has no usable dot-matrix / legacy driver")
		end
		return 1
	end
	if need:match("^!gs:") then
		local dev = need:sub(5)
		if gs_has(dev) then
			return 1
		end
		return nil, string.format(
			translate("This Ghostscript build was compiled without the %s driver"), dev)
	end
	if exists("/usr/bin/" .. need) then
		return 1
	end
	return nil, string.format(
		translate("Encoder %s is missing"), "/usr/bin/" .. need)
end

-- What the daemon says about the attached printer (status.json > printer_id).
-- Read-only hint: it never changes the configuration by itself.
local function read_printer_id()
	local okfs, fs = pcall(require, "nixio.fs")
	local uci = require("luci.model.uci").cursor()
	local path = uci:get("martis-print", "main", "status_file")
		or "/var/run/martis-print/status.json"
	if not okfs or not fs.access(path) then
		return nil
	end
	local f = io.open(path, "r")
	if not f then
		return nil
	end
	local raw = f:read("*a")
	f:close()
	local okj, jsonc = pcall(require, "luci.jsonc")
	if not okj then
		return nil
	end
	local okp, d = pcall(jsonc.parse, raw)
	if not okp or type(d) ~= "table" then
		return nil
	end
	return d
end

local st = read_printer_id()
local pid = st and st.printer_id
-- Keep the default in step with /etc/config/martis-print (auto).  This used to
-- fall back to xqx, so a freshly installed box that had never saved a type
-- showed an invented xqx in "effect of the current type" -- making people
-- believe a PCL printer was misconfigured.
local cur_uci = require("luci.model.uci").cursor()
local cur_type = cur_uci:get("martis-print", "print", "type") or "auto"
local cur_ldev = cur_uci:get("martis-print", "print", "legacy_dev") or ""

pt = p:option(ListValue, "type", translate("Printer type (target language)"))
pt:value("auto", translate("auto - detect from what the printer reports (use this when unsure)"))

-- Only list types that can really work here: without the driver the entry is
-- hidden, because selecting it would only print blank pages.  The one
-- exception is the type already saved: ListValue submits only values present
-- in the list, so hiding it would let a single "Save" rewrite the setting
-- behind the user's back.  It stays in the list with a note appended saying
-- why it cannot work right now.
local hidden_types, hidden_pkgs = {}, {}
for _i, t in ipairs(PRINTER_TYPES) do
	local ready = type_ready(t[1])
	if ready then
		pt:value(t[1], t[2])
	elseif t[1] == cur_type then
		pt:value(t[1], t[2] .. translate(" (driver not installed, cannot print)"))
	else
		hidden_types[#hidden_types + 1] = t
		local pkg = TYPE_PACKAGE[t[1]] or TYPE_PACKAGE_DEFAULT
		hidden_pkgs[pkg] = (hidden_pkgs[pkg] or 0) + 1
	end
end
pt.default = "auto"

do
	local desc = translate("This selects the language the printer itself understands; PDF/PostScript/images sent by clients are converted into it before being sent on. The 'host-based' entries are printers that carry no page language at all and must be rasterised and encoded on the host (the foo2zjs family); the 'standard' entries are languages Ghostscript writes directly. A wrong choice prints blank or garbled pages -- check the 'language / PDL' line in the printer manual, or use auto and let the printer answer for itself. Restart the print service after saving.")

	local names = {}
	for pkg in pairs(hidden_pkgs) do
		names[#names + 1] = string.format("%s (%d)", pkg, hidden_pkgs[pkg])
	end
	table.sort(names)
	if #names > 0 then
		desc = desc .. " " .. string.format(
			translate("Drivers not installed on this machine: %s. The types that need them are hidden above -- install the package and reload this page."),
			table.concat(names, ", "))
	end
	if not exists("/usr/bin/gs") then
		desc = desc .. " " .. translate("Note: /usr/bin/gs is missing (printserver-gs is not installed), so PCL/PS types only work when clients send the printer's native data; PDF/PostScript cannot be converted.")
	end
	pt.description = desc
end


-- Colour engine: orthogonal to the language.  A colour printer driven as a
-- host-based type makes gs emit bitcmyk (four times the data), so forcing
-- colour on a mono box only wastes USB bandwidth -- hence the model decides by
-- default.
pc = p:option(ListValue, "color", translate("Colour printing"))
pc:value("auto", translate("auto - decide from the printer model (recommended)"))
pc:value("1", translate("yes - colour printer"))
pc:value("0", translate("no - monochrome printer"))
pc.default = "auto"
pc.description = translate("Affects only how host-based and PCL/PS targets are rendered: when on, Ghostscript emits CMYK bitmaps (bitcmyk), when off 1-bit monochrome ones (pbmraw). For colour the encoder also receives -c (its input is headerless CMYK planes) and -g width x height (a CMYK stream carries no size header); missing either one yields a short file header and nothing on paper. Models containing Color / magicolor / CLP- / CLX- are detected as colour automatically; for types that are inherently colour (qpdl / lava / hp ...) do not switch this off when the model cannot be detected. The 'Standard - PCL5c / PCL6c' entries are colour by definition and ignore this setting.")

local detect = p:option(DummyValue, "_pdl_detect", translate("What the printer reports"))
detect.description = translate("Comes from the printer's IEEE 1284 device ID (the CMD field lists the languages it claims), read periodically by the status daemon. This is advisory only and never changes the settings above; after swapping or plugging in a printer, restart the print service on the status page so it is detected again.")
if pid and pid.available then
	detect.value = string.format(
		translate("%s %s | reported languages: %s | suggested type: %s"),
		pid.mfg or "", pid.model or "",
		(pid.commands and pid.commands ~= "") and pid.commands
			or translate("(not reported)"),
		(pid.suggested_type and pid.suggested_type ~= "")
			and pid.suggested_type or translate("cannot be determined"))
else
	detect.value = translate("No self-reported information (printer not connected, or the status daemon is not running)")
end

-- Colour capability of the table entry, as a word for the UI.
local function colour_name(k)
	if k == "auto" then
		return translate("per model")
	elseif k == "color" then
		return translate("colour")
	end
	return translate("monochrome")
end

local effect = p:option(DummyValue, "_pdl_effect", translate("Effect of the current type"))
do
	local found = nil
	for _i, t in ipairs(PRINTER_TYPES) do
		if t[1] == cur_type then found = t end
	end
	if cur_type == "auto" then
		local resolved = st and st.printer_type
		effect.value = string.format(
			translate("auto - a type is chosen at start-up from what the printer reports (resolved to %s this time)"),
			(resolved and resolved ~= "") and resolved or translate("unknown"))
		-- auto can also land on a host-based type (an M1005 resolves to xqx).
		-- If that encoder is not installed, "detected successfully" turns into
		-- "nothing happens when I print", so say it here.
		if resolved and resolved ~= "" then
			local ready, why = type_ready(resolved)
			if not ready then
				effect.value = effect.value .. " " .. string.format(
					translate("| but the driver is missing: %s -- install %s, or pin the type to a standard language such as PCL/PS"),
					tostring(why),
					TYPE_PACKAGE[resolved] or TYPE_PACKAGE_DEFAULT)
			end
		end
	elseif found then
		-- The table says what this family can print; status.json says what is
		-- being rendered right now.  When the two differ the page must say so,
		-- otherwise "colour type rendered as mono" looks like a bug (it is
		-- almost always the "Colour printing" option below, or a printer that
		-- is not attached so no model could be detected).
		local want = found[5]
		local actual = nil
		if st and st.printer_color ~= nil then
			actual = st.printer_color == 1 and translate("colour")
				or translate("monochrome")
		end
		local colour = colour_name(want)
		if want == "auto" then
			colour = actual
				and string.format(
					translate("per model (currently rendering %s)"), actual)
				or translate("per model (decided from what the printer reports)")
		elseif actual and actual ~= colour then
			colour = string.format(
				translate("%s (currently rendering %s)"), colour, actual)
		end
		-- A legacy grid depends on the device picked below, so the table can
		-- only say "forced per model"; append the grid really used (the daemon
		-- writes it to status.json as gs_device).
		local res = found[4]
		if cur_type == "legacy" then
			local dev = cur_ldev
			for _i, d in ipairs(legacy_list) do
				if d[1] == cur_ldev then
					res = string.format("%sx%s (%s)", d[2], d[3], d[1])
				end
			end
			if not dev or dev == "" then
				res = res .. " " .. translate("(no device selected, epson will be used)")
			end
		end
		effect.value = string.format("%s | %s | %s | %s %s | %s",
			found[1], found[3], colour, translate("resolution"), res,
			found[6] and translate("parallel encoding enabled")
				or translate("parallel encoding disabled"))
		-- A saved type with a missing driver must be spelled out here: the user
		-- would otherwise only see "the printer does nothing" while the real
		-- cause is one uninstalled package.
		local ready, why = type_ready(cur_type)
		if not ready then
			effect.value = effect.value .. " " .. string.format(
				translate("| unavailable: %s -- install %s"),
				tostring(why),
				TYPE_PACKAGE[cur_type] or TYPE_PACKAGE_DEFAULT)
		end
	else
		effect.value = string.format(
			translate("Unknown type: %s"), tostring(cur_type))
	end
end

-- ---------------------------------------------------------------------------
-- SPL model (only meaningful when type = spl)
--
-- SpliX keeps the model dialect (ribbon size, QPDL version, document header
-- bytes, PJL wrapping, compression id) entirely in a PPD, so "switch to
-- another Samsung" here means "switch a PPD file" -- no rebuild.  The list is
-- whatever PPD directory is installed: drop the upstream PPD you need in
-- there, reload this page, and it can be selected.
-- The directory listing is shared with the availability test (type_ready)
-- above so the two cannot scan twice and disagree.
-- ---------------------------------------------------------------------------
local spl_ok, spl_why = type_ready("spl")
if spl_ok and #spl_ppd_list > 0 then
	sp = p:option(ListValue, "spl_ppd", translate("SPL model (Samsung mono laser only)"))
	for _i, name in ipairs(spl_ppd_list) do
		local hint = SPL_PPD_HINT[name]
		sp:value(name, hint and (hint .. " (" .. name .. ")") or name)
	end
	sp.default = "scx4521f.ppd"
	sp:depends("type", "spl")
	sp.description = string.format(
		translate("Only effective when the printer type is spl. Two SCX models in the same shell can carry different protocols, so a wrong choice prints blank pages rather than burning paper -- if nothing comes out, try another entry first. SCX-4321/4321NS/4521/4521HS are all the SCX-4x21S series (they differ only in fax/scan features), so pick the first entry. To support a model that is not listed, copy the matching .ppd from the upstream SpliX ppd/ directory into %s and reload this page -- no reinstall needed."),
		SPL_PPD_DIR)
else
	sp = p:option(DummyValue, "_spl_ppd_missing", translate("SPL model (Samsung mono laser only)"))
	sp:depends("type", "spl")
	sp.value = string.format(translate("SPL driver unavailable: %s"),
		tostring(spl_why or translate("printserver-spl is not installed")))
	sp.description = translate("The spl type needs printserver-spl for its encoder, bitmap bridge and model descriptions. Once that package is installed this page turns into a model drop-down; until then spl does not appear under 'Printer type', and a box already saved as spl shows here what is missing.")
end

-- ---------------------------------------------------------------------------
-- Specific model for the native drivers (gs emits the printer's own stream)
-- ---------------------------------------------------------------------------
-- Same idea as the SPL model above: the table lives in a data file and this
-- option only lists it.  The first entry is epson, the generic dot-matrix
-- driver.
local legacy_ok, legacy_why = type_ready("legacy")
if legacy_ok and #legacy_list > 0 then
	ld = p:option(ListValue, "legacy_dev", translate("Device (Ghostscript native driver)"))
	for _i, d in ipairs(legacy_list) do
		ld:value(d[1], string.format("%s [%sx%s%s]", d[5], d[2], d[3],
			d[4] == 1 and translate(", colour") or ""))
	end
	ld.default = "epson"
	ld:depends("type", "legacy")
	ld.description = string.format(
		translate("Only effective when the printer type is legacy. Each device has its own fixed raster grid (Epson dot matrix 240x72, HP DeskJet 1600 600x600, ...), so there is no rendering resolution to pick here -- a dot-matrix driver interleaves a fixed grid, and another value produces a skewed or half-height page rather than a blurry one. The list comes from %s and shows only devices really compiled into this Ghostscript build; add a model by editing that file, no reinstall needed."),
		LEGACY_TSV)
else
	ld = p:option(DummyValue, "_legacy_missing", translate("Device (Ghostscript native driver)"))
	ld:depends("type", "legacy")
	ld.value = string.format(translate("Native drivers unavailable: %s"),
		tostring(legacy_why or translate("printserver-gs is not installed")))
	ld.description = translate("The legacy type relies on Ghostscript's built-in drivers to emit dot-matrix / legacy inkjet command streams. Once printserver-gs is installed this page turns into a device drop-down; until then legacy does not appear under 'Printer type', and a box already saved as legacy shows here what is missing.")
end

-- Ghostscript re-rendering switch: the key knob for fast and slow hardware.
pn = p:option(Flag, "render", translate("Re-render documents with Ghostscript"))
pn.default = "1"
pn.description = translate("On: PDF/PostScript is rendered to a bitmap and then encoded for the printer -- best compatibility (AirPrint, iOS, Word, browsers all work), at a cost in CPU and RAM. Off: every byte goes straight to the printer (no gs, no encoder), cheapest, but PDF/PS jobs are rejected and clients must send the printer's native format.")

pr = p:option(ListValue, "resolution", translate("Rendering resolution"))
pr:value("300x300", translate("300 x 300 dpi (lowest resource use)"))
pr:value("600x600", translate("600 x 600 dpi (recommended)"))
pr:value("1200x600", translate("1200 x 600 dpi (sharpest)"))
pr.default = "600x600"
pr:depends("render", "1")
pr.description = translate("PCL5 (LaserJet III era) models cap at 300 dpi, so a higher value still renders at 300. PostScript is vector output and ignores this. The hl1250 / hl1240 / legacy types ignore it as well: their grid is fixed by the model (a dot-matrix driver interleaves a fixed grid, and another value skews the page) -- see the effect line above for the grid actually used.")

pa = p:option(Value, "paper", translate("Paper size"))
pa.default = "A4"
pa.optional = true
pa:depends("render", "1")

-- Parallel page preprocessing: while gs renders page N, foo2xqx is already
-- encoding pages N-1 and N-2 on other cores.
w = p:option(ListValue, "workers", translate("Parallel rendering processes"))
w:value("0", translate("auto (one per physical core, capped by free memory)"))
w:value("1", translate("1 - single-process pipeline (lowest memory)"))
w:value("2", "2")
w:value("3", "3")
w:value("4", "4")
w:value("6", "6")
w:value("8", translate("8 - maximum"))
w.default = "0"
w:depends("render", "1")
w:depends("type", "xqx")
w.description = translate("Only xqx (host-based/GDI) types have an encoding stage to parallelise: PS/PDF jobs are split across several foo2xqx processes encoding at the same time, shortening the wait before printing starts. PCL/PostScript types are written straight out by Ghostscript and have no such stage. Auto uses the number of physical cores (hyper-threading is not counted twice) and caps it by free RAM and /tmp headroom: 2 on a dual-core 128 MB MT7621, 4 to 8 on quad/octa-core ARM or x86. Each page costs about 8 MB at 600 dpi; when memory is tight or 1200 dpi is selected it drops to 1 (parallelism off).")

-- ---------------------------------------------------------------------------
-- Raw 9100 print service (switch + port only; shared settings are above)
-- ---------------------------------------------------------------------------
r = m:section(TypedSection, "print", translate("Legacy Print Service (Port 9100)"))
r.anonymous = true

pe = r:option(Flag, "enabled", translate("Enable the raw 9100 print service"))
pe.default = "1"

pp = r:option(Value, "port", translate("Port"))
pp.datatype = "port"
pp.default = "9100"
pp:depends("enabled", "1")

-- ---------------------------------------------------------------------------
-- IPP / AirPrint identity (F3: the printer name clients display)
-- ---------------------------------------------------------------------------
i = m:section(TypedSection, "ipp", translate("AirPrint / Mopria printer"))
i.anonymous = true
i.description = translate("These are the details phones and computers show in the print dialog. Changes take effect immediately after saving (the status daemon is restarted so the announcement is refreshed).")

ie = i:option(Flag, "enabled", translate("Enable IPP (AirPrint / Mopria)"))
ie.default = "1"

ip = i:option(Value, "port", translate("IPP port"))
ip.datatype = "port"
ip.default = "631"
ip:depends("enabled", "1")

iname = i:option(Value, "name", translate("Display name (the printer name clients see)"))
iname.default = "Martis Print"
iname:depends("enabled", "1")
iname.rmempty = false
iname.description = translate("Written to both the IPP printer-name and the mDNS (Bonjour) service name, e.g. 'Office printer, second floor'. Keep it under 40 characters.")

imodel = i:option(Value, "model", translate("Model description"))
imodel.default = "HP LaserJet M1005"
imodel.optional = true
imodel:depends("enabled", "1")
imodel.description = translate("Shown in the client's model / type field.")

iloc = i:option(Value, "location", translate("Location"))
iloc.default = "OpenWrt"
iloc.optional = true
iloc:depends("enabled", "1")

iuuid = i:option(Value, "uuid", translate("UUID"))
iuuid.optional = true
iuuid:depends("enabled", "1")
iuuid.description = translate("Leave empty to derive a stable UUID from the LAN MAC address, so clients keep recognising the same printer after a reboot.")

iau = i:option(Flag, "accept_unknown", translate("Accept unknown binary documents (pass through to printer)"))
iau.default = "0"
iau:depends("enabled", "1")
iau.description = translate("Off by default. An IPP document whose format matches neither its MIME type " ..
	"nor its first bytes is normally refused with document-format-error and saved to " ..
	"/tmp/martis-unknown.bin. With this on, such bytes from a client listed in 'Allowed client IPs' " ..
	"are sent to the printer unchanged, so a legacy client that can only use IPP can deliver the " ..
	"printer's native stream (for example HP QXQ from an old Windows XP driver). This turns the IPP " ..
	"port into a second raw 9100 port for arbitrary binary data; enable it only for known clients in " ..
	"a special environment. No effect in 'host rendering' (print.mode=xqx).")

iauip = i:option(Value, "accept_unknown_ips", translate("Allowed client IPs for unknown documents"))
iauip.optional = true
iauip:depends("enabled", "1")
iauip:depends("accept_unknown", "1")
iauip.description = translate("Comma- or space-separated IPv4 / IPv6 addresses or CIDR prefixes, " ..
	"e.g. '192.168.1.50, 192.168.1.0/24'. Only clients from this list may have unrecognised " ..
	"documents passed straight to the printer; every other client still gets document-format-error. " ..
	"Empty means no client is allowed. This list does not restrict recognised formats or normal IPP " ..
	"printing.")

-- ---------------------------------------------------------------------------
-- Defaults for the test scan
-- ---------------------------------------------------------------------------
t = m:section(TypedSection, "scan", translate("Test scan (LuCI)"))
t.anonymous = true
t.description = translate("Defaults for the 'Test scan' button on the status page. Results are written to RAM only (/tmp/scans) and removed after the retention time below, so flash is never used.")

-- Scanning is optional: this package deliberately does not depend on the scan
-- helper or on any SANE backend (backends are per scanner model).  Say so here
-- rather than letting the defaults look broken on a print-only box.
local _scanfs = require("nixio.fs")
if not _scanfs.access("/usr/bin/printscan") then
	t.description = t.description .. " " ..
		translate("The scan helper (printscan) and a SANE backend are not installed on this device, so these defaults have no effect yet. Scanning is optional; printing does not depend on it.")
end

td = t:option(ListValue, "dpi", translate("Resolution"))
td:value("100", "100 dpi")
td:value("200", "200 dpi")
td:value("300", "300 dpi")
td:value("600", "600 dpi")
td.default = "200"

tm = t:option(ListValue, "mode", translate("Colour mode"))
tm:value("gray", translate("grayscale"))
tm:value("color", translate("colour"))
tm.default = "gray"

tk = t:option(Value, "keep_minutes", translate("Keep results (minutes)"))
tk.datatype = "uinteger"
tk.default = "10"

return m
