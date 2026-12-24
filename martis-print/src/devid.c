/*
 * devid.c - read the IEEE 1284 device ID and turn it into a print.type
 * recommendation. See devid.h for the why.
 *
 * This file is deliberately dependency-free (libc only) so it can be
 * exercised on a workstation with a hand-written device ID string, which is
 * how the recommendation table is tested without owning one printer of every
 * language.
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>

#include "devid.h"

/* ---------------------------------------------------------------- helpers */

static char *trim(char *s)
{
	while (*s && isspace((unsigned char)*s)) {
		s++;
	}
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1])) {
		*--e = '\0';
	}
	return s;
}

static void upcase(char *s)
{
	for (; *s; s++) {
		*s = (char)toupper((unsigned char)*s);
	}
}

/* Copy at most len-1 bytes, stopping at the first NUL. */
static void copy_field(char *dst, unsigned int len, const char *src)
{
	if (len == 0) {
		return;
	}
	unsigned int i = 0;
	for (; src[i] && i + 1 < len; i++) {
		dst[i] = src[i];
	}
	dst[i] = '\0';
}

/* Model name -> print.type. Matched as a substring against the upper-cased
 * model string, first hit wins, so specific patterns come first.
 *
 * This table takes priority over the CMD field, because on host-based
 * printers CMD lies: the LaserJet M1005 reports "MLC,PCL,PJL" and cannot
 * print a PCL file to save its life. Every entry below is a printer that
 * foomatic-db in the foo2zjs tree binds to one specific encoder
 * (foomatic-db/printer/<model>.xml -> foomatic-db/driver/<name>.xml), so the
 * traceable rather than folklore.
 */
static const struct {
	const char *needle;
	const char *type;
} model_map[] = {
	/* ---- HP XQX: M1005/M1120/M1132/M1136/P1005-P2014/M1212 ---
	 * The LaserJet Pro M1132/M1136/M1212/M1213/M1214/M1216/M1217
	 * report CMD "ZJS,HBS,PJL,ACL,HTTP". That ZJS token only names the
	 * Zenographics family: the stream these engines actually accept is
	 * XQX (foo2xqx), so the model entry has to win over the CMD token. */
	{ "M1005",           "xqx" },
	{ "M1004",           "xqx" },
	{ "M1006",           "xqx" },
	{ "M1120",           "xqx" },
	{ "M1132",           "xqx" },
	{ "M1136",           "xqx" },
	{ "M1212",           "xqx" },
	{ "M1213",           "xqx" },
	{ "M1214",           "xqx" },
	{ "M1216",           "xqx" },
	{ "M1217",           "xqx" },
	{ "LASERJET P1005",  "xqx" },
	{ "LASERJET P1006",  "xqx" },
	{ "LASERJET P1007",  "xqx" },
	{ "LASERJET P1008",  "xqx" },
	{ "LASERJET P1505",  "xqx" },
	{ "LASERJET P2014",  "xqx" },
	/* ---- HP ZjStream -z1: 1018/1020/1022/P2035/M1319 ----------- */
	{ "LASERJET 1018",   "zjs-z1" },
	{ "LASERJET 1020",   "zjs-z1" },
	{ "LASERJET 1022",   "zjs-z1" },
	{ "LASERJET P2035",  "zjs-z1" },
	{ "M1319",           "zjs-z1" },
	/* ---- HP ZjStream -z2: LaserJet Pro P1102/P1566/P1606dn ----- */
	{ "P1102",           "zjs-z2" },
	{ "P1566",           "zjs-z2" },
	{ "P1606",           "zjs-z2" },
	/* ---- HP ZjStream -z3: LaserJet Pro CP1025nw (colour) ------ */
	{ "CP1025",          "zjs-z3" },
	/* ---- HP ZjStream -z0: LaserJet 1000/1005 ------------------ */
	{ "LASERJET 1000",   "zjs" },
	{ "LASERJET 1005",   "zjs" },
	/* ---- HP Color LaserJet (ZjStream / OAK) ------------------- */
	{ "COLOR LASERJET 1500", "oak" },
	{ "COLOR LASERJET 1600", "hp" },
	{ "COLOR LASERJET 2600", "hp" },
	{ "CP1215",          "hp" },
	/* ---- Minolta / Konica Minolta ---------------------------- */
	{ "MAGICOLOR 2200",  "zjs" },
	{ "MAGICOLOR 2300",  "zjs" },
	{ "MAGICOLOR 2430",  "zjs" },
	{ "COLOR PAGEWORKS", "zjs" },
	/* foo2lava's own model list: -z0 2490/2530 + Phaser 6115MFP,
	 * -z1 2480 (Copies unimplemented there), -z2 16xx/4690 + Oki C110. */
	{ "MAGICOLOR 1600",  "lava-z2" },
	{ "MAGICOLOR 1680",  "lava-z2" },
	{ "MAGICOLOR 1690",  "lava-z2" },
	{ "MAGICOLOR 2480",  "lava-z1" },
	{ "MAGICOLOR 2490",  "lava" },
	{ "MAGICOLOR 2530",  "lava" },
	{ "MAGICOLOR 4690",  "lava-z2" },
	/* ---- Samsung SPL (SpliX) ---------------------------------
	 * Mono lasers. These report plenty of PCL in their CMD field and
	 * none of it works: like the M1005 they are host-based and only
	 * accept their own banded SPL stream. The 4x21S family is one
	 * dialect for the whole series - 4321/4321NS/4521/4521HS differ in
	 * fax/scanner hardware only, not in what the engine parses.
	 * Only the models whose PPD we actually ship are listed: a bare
	 * "SCX-" catch-all would route unrelated engines to the wrong
	 * dialect, which prints blank pages. */
	{ "SCX-4321",         "spl" },
	{ "SCX-4521",         "spl" },
	{ "SCX-4216",         "spl" },
	{ "SCX-4200",         "spl" },
	{ "SCX-4500",         "spl" },
	/* ---- Samsung QPDL ----------------------------------------
	 * The -z suffix is per model and is not cosmetic: the same binary
	 * speaks a different QPDL dialect to each series. Order matters -
	 * model_lookup() takes the first substring hit, so the specific
	 * models must precede the "CLP-"/"CLX-" catch-alls below. */
	{ "CLP-300",         "qpdl" },
	{ "CLP-600",         "qpdl-z1" },
	{ "CLP-610",         "qpdl-z2" },
	{ "CLP-620",         "qpdl-z3" },
	{ "CLP-310",         "qpdl-z2" },
	{ "CLP-315",         "qpdl-z2" },
	{ "CLP-325",         "qpdl-z2" },
	{ "CLP-365",         "qpdl-z3" },
	{ "CLX-2160",        "qpdl" },
	{ "CLX-3160",        "qpdl" },
	{ "CLX-3175",        "qpdl-z2" },
	{ "CLP-",            "qpdl" },
	{ "CLX-",            "qpdl" },
	/* ---- Lexmark SLX ----------------------------------------- */
	{ "LEXMARK C500",    "slx" },
	/* ---- Oki -------------------------------------------------- */
	{ "OKI C110",        "lava-z2" },
	{ "OKI C3",          "hiperc" },
	{ "OKI C5",          "hiperc" },
	{ "D-COLOR P160",    "hiperc" },
	/* ---- Xerox ------------------------------------------------ */
	{ "PHASER 6110",     "qpdl" },
	{ "PHASER 6115",     "lava" },
	{ "PHASER 6121",     "lava-z2" },
	{ "WORKCENTRE 3045", "hbpl2" },
	{ "WORKCENTRE 6015", "hbpl2" },
	/* ---- Brother HBP (host based, no page language at all) -----------
	 * These report "CMD:PJL,HBP" and, in the HL-2260's case, list GDI as
	 * their emulation. Beware of the token name: "HBP" here is Brother
	 * Host Based Printing, while the hbpl2 family is a Zebra-engine
	 * format - the two are unrelated and neither prints the other's
	 * stream. The encoder is brlaser (printserver-brlaser).
	 *
	 * Which side of the line each model falls on is taken from Brother's
	 * own datasheets for the HL-2200 series, not from the marketing blurb:
	 *
	 *   HL-2130 GDI | HL-2140 GDI | HL-2220 GDI | HL-2230 GDI
	 *   HL-2240/2240D GDI | HL-2260 GDI
	 *   HL-2250DN PCL6 | HL-2270DW PCL6 | HL-2280DW "GDI, PCL6"
	 *
	 * So the PCL6 machines go to pcl6 and are listed here anyway: several
	 * of them still advertise CMD:HBP alongside PCL6, and the model table
	 * is what beats that token (devid_suggest() checks it before parsing
	 * CMD). Native PCL XL needs no host rasterisation and is both faster
	 * and smaller on an MT7621, so it must win wherever it exists. */
	{ "HL-2130",         "brlaser" },
	{ "HL-2140",         "brlaser" },
	{ "HL-2220",         "brlaser" },
	{ "HL-2230",         "brlaser" },
	{ "HL-2240",         "brlaser" },
	{ "HL-2260",         "brlaser" },
	{ "HL-2250",         "pcl6"    },
	{ "HL-2270",         "pcl6"    },
	{ "HL-2280",         "pcl6"    },
	/* ---- Dell / Epson / Fuji Xerox (HBPL2) ------------------- */
	{ "DELL 1355",       "hbpl2" },
	{ "DELL C1765",      "hbpl2" },
	{ "ACULASER CX17",   "hbpl2" },
	{ "ACULASER M1400",  "hbpl2" },
	{ "DOCUPRINT CM205", "hbpl2" },
	{ "DOCUPRINT CM215", "hbpl2" },
	{ "DOCUPRINT M215",  "hbpl2" },
	{ "DOCUPRINT P205",  "hbpl2" },
	/* ---- Kyocera OAK ----------------------------------------- */
	{ "KM-1635",         "oak-z1" },
	{ "KM-2035",         "oak-z1" },
	{ NULL, NULL }
};

/* CMD tokens that name the protocol directly. Used when the model is not in
 * the table above - a rebadged or newer printer that still reports honestly.
 * Tokens for host-based protocols we have no encoder for (CAPT, LIDIL, GDI)
 * are deliberately absent: guessing xqx there would produce blank pages, so
 * the caller keeps whatever the user configured.
 *
 * SPL comes last on purpose. A colour Samsung often advertises "QPDL,SPL" and
 * only the QPDL one drives its engine, so the earlier entry has to win.
 *
 * HBP is not in this table: the token means different things depending on the
 * vendor (Brother Host Based Printing vs. the Zebra-derivative HBPL family),
 * so it is resolved in devid_suggest() where MFG is available. */
static const struct {
	const char *tok;
	const char *type;
} cmd_tokens[] = {
	{ "MLC",    "xqx"    },   /* M1005 family */
	{ "ZJS",    "zjs"    },
	{ "ZJ",     "zjs"    },
	{ "QPDL",   "qpdl"   },
	{ "SLX",    "slx"    },
	{ "LAVA",   "lava"   },
	{ "HBPL2",  "hbpl2"  },
	{ "HIPERC", "hiperc" },
	{ "OAKT",   "oak"    },
	{ "OAK",    "oak"    },
	{ "SPL",    "spl"    },
	{ NULL, NULL }
};

static const char *model_lookup(const char *model_up)
{
	for (int i = 0; model_map[i].needle; i++) {
		if (strstr(model_up, model_map[i].needle)) {
			return model_map[i].type;
		}
	}
	return NULL;
}

/* A couple of CMD tokens mean different protocols depending on who made the
 * printer, so the manufacturer has to be available at that point. */
static int is_brother(const devid_t *d)
{
	char mfg[64];

	if (!d || !d->mfg[0]) {
		return 0;
	}
	copy_field(mfg, sizeof(mfg), d->mfg);
	upcase(mfg);
	return strstr(mfg, "BROTHER") != NULL;
}

/* Colour is never guessed from CMD alone (printers routinely advertise PCL XL
 * without saying whether the engine is colour), so the model string is the
 * only hint we take. A miss here only means the user sees grayscale output and
 * has to pick a "c" variant or set print.color=1 by hand - see the note in the
 * LuCI page. */
static int model_looks_colour(const char *model_up)
{
	static const char *marks[] = { "COLOR", "COLOUR", "CLJ", "CP1", "CP2",
	                               "CM1", "MAGICOLOR", "MFP M2",
	                               /* series that only exist as colour */
	                               "CLP-", "CLX-", "D-COLOR",
	                               "ACULASER CX", "DOCUPRINT C",
	                               NULL };
	for (int i = 0; marks[i]; i++) {
		if (strstr(model_up, marks[i])) {
			return 1;
		}
	}
	return 0;
}

/* ---------------------------------------------------------------- parsing */

void devid_parse(const char *raw, devid_t *out)
{
	memset(out, 0, sizeof(*out));
	if (!raw || !*raw) {
		return;
	}

	/* The kernel hands back the raw descriptor, padded with NULs and often
	 * with a trailing LF. Keep printable ASCII only, so a stray NUL cannot
	 * truncate the item we are looking at. */
	char buf[512];
	unsigned int n = 0;
	for (const char *p = raw; *p && n + 1 < sizeof(buf); p++) {
		unsigned char c = (unsigned char)*p;
		if (c == '\r' || c == '\n' || c == '\t') {
			continue;
		}
		if (c < 0x20 || c > 0x7e) {
			continue;
		}
		buf[n++] = (char)c;
	}
	buf[n] = '\0';

	/* Items are "KEY:VALUE" separated by ';'. */
	char *save = NULL;
	for (char *item = strtok_r(buf, ";", &save); item;
	     item = strtok_r(NULL, ";", &save)) {
		char *colon = strchr(item, ':');
		if (!colon) {
			continue;
		}
		*colon = '\0';
		char *key = trim(item);
		char *val = trim(colon + 1);
		if (!strcasecmp(key, "MFG")) {
			copy_field(out->mfg, sizeof(out->mfg), val);
		} else if (!strcasecmp(key, "MDL")) {
			copy_field(out->mdl, sizeof(out->mdl), val);
		} else if (!strcasecmp(key, "CMD")) {
			copy_field(out->cmd, sizeof(out->cmd), val);
		} else if (!strcasecmp(key, "CLS")) {
			copy_field(out->cls, sizeof(out->cls), val);
		}
	}
}

int devid_path_for(const char *devnode, char *out, unsigned int len)
{
	if (!devnode || !*devnode || !out || len < 32) {
		return -1;
	}
	const char *base = strrchr(devnode, '/');
	base = base ? base + 1 : devnode;
	if (!*base) {
		return -1;
	}
	int rc = snprintf(out, len, "/sys/class/usbmisc/%s/device/ieee1284_id",
	                  base);
	if (rc < 0 || (unsigned int)rc >= len) {
		return -1;
	}
	return 0;
}

int devid_read(const char *path, devid_t *out)
{
	memset(out, 0, sizeof(*out));
	if (!path || !*path) {
		return -1;
	}
	FILE *f = fopen(path, "r");
	if (!f) {
		return -1;
	}
	char raw[512];
	size_t got = fread(raw, 1, sizeof(raw) - 1, f);
	fclose(f);
	raw[got] = '\0';

	devid_parse(raw, out);
	if (!out->mfg[0] && !out->mdl[0] && !out->cmd[0]) {
		return -2;
	}
	return 0;
}

/* ------------------------------------------------------------ suggestion */

/* Upper-case a copy of the model string, preferring MDL over the hint. */
static void model_string(const devid_t *d, const char *model_hint,
                         char *out, unsigned int len)
{
	out[0] = '\0';
	if (d && d->mdl[0]) {
		copy_field(out, len, d->mdl);
	} else if (model_hint && *model_hint) {
		copy_field(out, len, model_hint);
	}
	upcase(out);
}

const char *devid_suggest(const devid_t *d, const char *model_hint)
{
	char model[160];
	model_string(d, model_hint, model, sizeof(model));

	/* 1. Known model wins over everything. Host-based firmware lies about
	 * its languages in CMD (the M1005 claims PCL), and for the models in
	 * the table we know exactly which encoder the vendor firmware speaks. */
	if (model[0]) {
		const char *t = model_lookup(model);
		if (t) {
			return t;
		}
	}

	char cmd[160];
	cmd[0] = '\0';
	if (d && d->cmd[0]) {
		copy_field(cmd, sizeof(cmd), d->cmd);
		upcase(cmd);
	}

	int colour = model_looks_colour(model);
	int brother = is_brother(d);
	int xl = 0, pcl5c = 0, pcl5e = 0, pcl5v = 0, pcl = 0, ps = 0;

	char *save = NULL;
	for (char *tok = strtok_r(cmd, ",", &save); tok;
	     tok = strtok_r(NULL, ",", &save)) {
		char *t = trim(tok);
		if (!*t) {
			continue;
		}

		/* "HBP" is Brother Host Based Printing: the engine has no page
		 * language, so the host rasterises (brlaser). On anything else
		 * the same token is read as the Zebra-derived HBPL family, which
		 * is what this code did before Brother support existed - those
		 * devices do not appear in the model table above, so nothing
		 * documented changes behaviour. */
		if (!strcmp(t, "HBP")) {
			return brother ? "brlaser" : "hbpl2";
		}

		/* 2. A token that names a raster protocol we have an encoder
		 * for settles it: no page language is involved at all. */
		for (int i = 0; cmd_tokens[i].tok; i++) {
			if (!strcmp(t, cmd_tokens[i].tok)) {
				return cmd_tokens[i].type;
			}
		}

		if (!strcmp(t, "PCLXL") || !strcmp(t, "PCL6")) {
			xl = 1;
		} else if (!strcmp(t, "PCL5C")) {
			pcl5c = 1;
		} else if (!strcmp(t, "PCL5E")) {
			pcl5e = 1;
		} else if (!strcmp(t, "PCL5")) {
			/* Vanilla PCL5 is a LaserJet III-era engine: it has no 600 dpi
			 * and no PCL5e features, so do NOT route it to ljet4. */
			pcl5v = 1;
		} else if (!strcmp(t, "PCL")) {
			/* Unversioned "PCL" is what most post-1995 lasers report; treat
			 * it as PCL5e (600 dpi) - the safe common denominator. */
			pcl = 1;
		} else if (!strcmp(t, "POSTSCRIPT") || !strcmp(t, "PS") ||
		           !strcmp(t, "PS2") || !strcmp(t, "PS3")) {
			ps = 1;
		}
	}

	/* 3. Standard page description languages. Prefer the printer's native
	 * language over an emulation: PCL XL is usually the fastest path and
	 * produces the smallest jobs, while PostScript is often an emulator on
	 * printers that also claim PCL. */
	if (xl) {
		return colour ? "pcl6c" : "pcl6";
	}
	if (pcl5c) {
		return "pcl5c";     /* claiming 5c implies a colour engine */
	}
	if (pcl5e) {
		return colour ? "pcl5c" : "pcl5e";
	}
	if (pcl5v) {
		return colour ? "pcl5c" : "pcl5";
	}
	if (pcl) {
		return colour ? "pcl5c" : "pcl5e";
	}
	if (ps) {
		return "ps";
	}
	return NULL;
}

int devid_colour_hint(const devid_t *d, const char *model_hint)
{
	char model[160];
	model_string(d, model_hint, model, sizeof(model));
	if (!model[0]) {
		return -1;
	}
	return model_looks_colour(model) ? 1 : 0;
}

/* ------------------------------------------------- unsupported protocols */

/* The CAPT models captdriver documents as working. Listed by name rather than
 * as a "LBP" catch-all on purpose: claiming to recognise a machine we cannot
 * drive is worse than saying nothing. */
static const char *const capt_models[] = {
	"LBP2900", "LBP3000", "LBP3010", "LBP3050", "LBP3100", "LBP3108",
	"LBP3150", "LBP6000", "LBP6018", "MF3228",
	NULL
};

/* Drop '-' and spaces so "LBP-2900", "LBP2900" and "LBP 2900" all hit one
 * table entry: device IDs are inconsistent about the hyphen. */
static void normalise_model(const char *in, char *out, unsigned int len)
{
	unsigned int n = 0;

	for (const char *p = in; *p && n + 1 < len; p++) {
		if (*p == '-' || *p == ' ' || *p == '\t') {
			continue;
		}
		out[n++] = (char)toupper((unsigned char)*p);
	}
	out[n] = '\0';
}

const char *devid_unsupported(const devid_t *d, const char *model_hint)
{
	/* CMD is the primary signal: every CAPT engine advertises the token,
	 * and a printer that says CAPT cannot print anything else. */
	if (d && d->cmd[0]) {
		char cmd[160];
		char *save = NULL;

		copy_field(cmd, sizeof(cmd), d->cmd);
		upcase(cmd);
		for (char *tok = strtok_r(cmd, ",", &save); tok;
		     tok = strtok_r(NULL, ",", &save)) {
			if (!strcmp(trim(tok), "CAPT")) {
				return "capt";
			}
		}
	}

	/* Fallback for the models whose device ID omits CMD:CAPT. */
	char model[160];
	char norm[128];

	model_string(d, model_hint, model, sizeof(model));
	if (!model[0]) {
		return NULL;
	}
	normalise_model(model, norm, sizeof(norm));
	for (int i = 0; capt_models[i]; i++) {
		if (strstr(norm, capt_models[i])) {
			return "capt";
		}
	}
	return NULL;
}
