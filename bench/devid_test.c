/*
 * devid_test.c - check the IEEE 1284 parser and the print.type recommendation
 * table without owning a printer of every language.
 *
 * Build & run from the repo root (any Linux/macOS host with gcc):
 *
 *   gcc -O1 -Wall -Wextra -I martis-print/src -o /tmp/devid_test \
 *       bench/devid_test.c martis-print/src/devid.c && /tmp/devid_test
 *
 * The device ID strings below are written to the IEEE 1284 layout the kernel
 * returns ("KEY:VALUE;KEY:VALUE;"), with CMD sets as those model families
 * commonly advertise them. The expected types are not guesses: every one is
 * the encoder that foomatic-db (in the foo2zjs tree) binds to that model.
 *
 * Two rules matter more than any single row:
 *   - the model table beats CMD, because host-based firmware lies about its
 *     languages (LaserJet M1005 claims PCL and cannot print it);
 *   - an unknown host-based protocol we have no encoder for returns NULL
 *     rather than guessing, so a working install is never reconfigured into
 *     printing blank pages.
 */

#include <stdio.h>
#include <string.h>

#include "devid.h"

struct tc {
	const char *what;
	const char *raw;
	const char *want;      /* expected devid_suggest() result, NULL = none */
	const char *want_mdl;  /* expected MDL field (NULL = don't care)         */
	int         want_col;  /* expected devid_colour_hint(), -1 = don't care  */
	const char *want_un;   /* expected devid_unsupported(), NULL = supported */
};

static struct tc cases[] = {
	/* --- host-based: the model table must win over CMD ------------------ */
	{ "M1005 (reports MLC,PCL,PJL but cannot print PCL)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet M1005;CMD:MLC,PCL,PJL;CLS:PRINTER;",
	  "xqx", "HP LaserJet M1005", 0 },
	{ "LaserJet 1020 (no CMD at all)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CLS:PRINTER;",
	  "zjs-z1", "HP LaserJet 1020", 0 },
	{ "LaserJet 1018 (MLC token would say xqx, table says -z1)",
	  "MFG:HP;MDL:HP LaserJet 1018;CMD:MLC,PCL;CLS:PRINTER;",
	  "zjs-z1", "HP LaserJet 1018", 0 },
	{ "LaserJet 1005 (ZjStream -z0, not the M1005 family)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet 1005;CMD:MLC,PCL;CLS:PRINTER;",
	  "zjs", "HP LaserJet 1005", 0 },
	{ "LaserJet P1102 (ZjStream -z2)",
	  "MFG:HP;MDL:HP LaserJet Pro P1102;CMD:PCL,PCLXL,PJL;CLS:PRINTER;",
	  "zjs-z2", "HP LaserJet Pro P1102", 0 },
	{ "LaserJet Pro CP1025nw (ZjStream -z3, colour)",
	  "MFG:HP;MDL:HP LaserJet Pro CP1025nw;CMD:PCL,PCLXL,PJL;CLS:PRINTER;",
	  "zjs-z3", "HP LaserJet Pro CP1025nw", 1 },
	{ "Color LaserJet CP1215 (foo2hp)",
	  "MFG:HP;MDL:HP Color LaserJet CP1215;CMD:PCL,PCLXL;CLS:PRINTER;",
	  "hp", "HP Color LaserJet CP1215", 1 },
	{ "Color LaserJet 1500 (OAK)",
	  "MFG:HP;MDL:HP Color LaserJet 1500;CMD:PCL;CLS:PRINTER;",
	  "oak", "HP Color LaserJet 1500", 1 },
	{ "Samsung CLP-315 (QPDL -z2: the dialect of the 310/315/325 series)",
	  "MFG:Samsung;MDL:Samsung CLP-315 Series;CMD:QPDL;CLS:PRINTER;",
	  "qpdl-z2", "Samsung CLP-315 Series", 1 },
	{ "Samsung CLP-300 (QPDL -z0)",
	  "MFG:Samsung;MDL:Samsung CLP-300 Series;CMD:QPDL;CLS:PRINTER;",
	  "qpdl", "Samsung CLP-300 Series", 1 },
	{ "Samsung CLP-620 (QPDL -z3)",
	  "MFG:Samsung;MDL:Samsung CLP-620 Series;CMD:QPDL;CLS:PRINTER;",
	  "qpdl-z3", "Samsung CLP-620 Series", 1 },
	{ "Samsung CLX-3185 (QPDL MFP)",
	  "MFG:Samsung;MDL:CLX-3185 Series;CMD:QPDL;CLS:PRINTER;",
	  "qpdl", "CLX-3185 Series", 1 },
	{ "Oki C3400n (Hiperc)",
	  "MFG:OKI DATA;MDL:OKI C3400n;CMD:HIPERC;CLS:PRINTER;",
	  "hiperc", "OKI C3400n", -1 },
	{ "Kyocera KM-1635 (OAK -z1, rotated 90 deg)",
	  "MFG:Kyocera;MDL:KM-1635;CMD:PCL;CLS:PRINTER;",
	  "oak-z1", "KM-1635", -1 },
	{ "Kyocera KM-2035 (OAK -z1)",
	  "MFG:Kyocera;MDL:KM-2035;CMD:PCL;CLS:PRINTER;",
	  "oak-z1", "KM-2035", -1 },
	{ "KM magicolor 2530 DL (LAVA -z0)",
	  "MFG:KONICA MINOLTA;MDL:magicolor 2530 DL;CMD:LAVA;CLS:PRINTER;",
	  "lava", "magicolor 2530 DL", 1 },
	{ "KM magicolor 1600W (LAVA -z2)",
	  "MFG:KONICA MINOLTA;MDL:magicolor 1600W;CMD:LAVA;CLS:PRINTER;",
	  "lava-z2", "magicolor 1600W", 1 },
	{ "KM magicolor 2480 MF (LAVA -z1)",
	  "MFG:KONICA MINOLTA;MDL:magicolor 2480 MF;CMD:LAVA;CLS:PRINTER;",
	  "lava-z1", "magicolor 2480 MF", 1 },
	{ "Minolta magicolor 2300 DL (ZjStream, colour engine)",
	  "MFG:Minolta;MDL:magicolor 2300 DL;CMD:ZJS;CLS:PRINTER;",
	  "zjs", "magicolor 2300 DL", 1 },
	{ "Dell 1355 (HBPL2)",
	  "MFG:Dell;MDL:Dell 1355;CMD:HBPL2;CLS:PRINTER;",
	  "hbpl2", "Dell 1355", -1 },
	{ "Lexmark C500 (SLX)",
	  "MFG:Lexmark;MDL:Lexmark C500;CMD:SLX;CLS:PRINTER;",
	  "slx", "Lexmark C500", -1 },

	/* --- page description languages ------------------------------------ */
	{ "P4515x (PCL + PCL XL + PostScript)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet P4515x;CMD:PCL,PCLXL,POSTSCRIPT;CLS:PRINTER;",
	  "pcl6", "HP LaserJet P4515x", 0 },
	{ "LaserJet 4000 (PCL + PostScript, no PCL XL)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet 4000 Series;CMD:PCL,POSTSCRIPT;CLS:PRINTER;",
	  "pcl5e", "HP LaserJet 4000 Series", 0 },
	{ "LaserJet III (vanilla PCL5)",
	  "MFG:Hewlett-Packard;MDL:HP LaserJet III;CMD:PCL5;CLS:PRINTER;",
	  "pcl5", "HP LaserJet III", 0 },
	{ "Colour PCL XL (CP1515n)",
	  "MFG:Hewlett-Packard;MDL:HP Color LaserJet CP1515n;CMD:PCL,PCLXL,POSTSCRIPT;CLS:PRINTER;",
	  "pcl6c", "HP Color LaserJet CP1515n", 1 },
	{ "Colour LaserJet 5 (PCL5c + PCL5e)",
	  "MFG:Hewlett-Packard;MDL:HP Color LaserJet 5;CMD:PCL5C,PCL5E;CLS:PRINTER;",
	  "pcl5c", "HP Color LaserJet 5", 1 },
	{ "PostScript only",
	  "MFG:QMS;MDL:magicolor 2;CMD:POSTSCRIPT;CLS:PRINTER;",
	  "ps", "magicolor 2", 1 },
	{ "PS3 alias",
	  "MFG:Brother;MDL:HL-5250DN;CMD:PCLXL,PS3;CLS:PRINTER;",
	  "pcl6", "HL-5250DN", 0 },

	/* --- Brother HBP: host-based, nothing but brlaser drives them ------ */
	{ "HL-2130 (GDI, same engine family as the 2140)",
	  "MFG:Brother;CMD:PJL,HBP;MDL:HL-2130 series;CLS:PRINTER;",
	  "brlaser", "HL-2130 series", 0, NULL },
	{ "HL-2140 (CMD:PJL,HBP - Brother Host Based Printing)",
	  "MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;",
	  "brlaser", "HL-2140 series", 0, NULL },
	{ "HL-2240D (same, 'D' is duplex hardware only)",
	  "MFG:Brother;CMD:PJL,HBP;MDL:HL-2240D series;CLS:PRINTER;",
	  "brlaser", "HL-2240D series", 0, NULL },
	{ "HL-2260 (datasheet lists GDI, no CMD:HBP in some firmwares)",
	  "MFG:Brother;CMD:PJL,GDI;MDL:HL-2260;CLS:PRINTER;",
	  "brlaser", "HL-2260", 0, NULL },
	/* The token-vs-vendor trap: bare "HBP" on a Brother is Host Based
	 * Printing (brlaser); on a Zebra-engine Dell/Xerox it is HBPL2. Getting
	 * this backwards prints nothing at all, so both directions are pinned. */
	{ "unknown Brother reporting bare HBP (no model row)",
	  "MFG:Brother;CMD:PJL,HBP;MDL:HL-5370DW;CLS:PRINTER;",
	  "brlaser", "HL-5370DW", 0, NULL },
	{ "unknown non-Brother reporting bare HBP -> must stay hbpl2",
	  "MFG:Generic;CMD:PJL,HBP;MDL:Label Engine 4;CLS:PRINTER;",
	  "hbpl2", "Label Engine 4", -1, NULL },
	/* The other half of the family has real PCL6 (Brother's datasheet, not
	 * the brochure). PCL6 wins over the HBP token they also advertise:
	 * native PCL XL skips host rasterisation entirely. */
	{ "HL-2250DN (PCL6 per datasheet, even if CMD also says HBP)",
	  "MFG:Brother;CMD:PJL,HBP,PCLXL;MDL:HL-2250DN series;CLS:PRINTER;",
	  "pcl6", "HL-2250DN series", 0, NULL },
	{ "HL-2270DW (PCL6)",
	  "MFG:Brother;CMD:PJL,HBP,PCLXL;MDL:HL-2270DW series;CLS:PRINTER;",
	  "pcl6", "HL-2270DW series", 0, NULL },
	{ "HL-2280DW ('GDI, PCL6' -> use the real language)",
	  "MFG:Brother;CMD:PJL,HBP,PCLXL;MDL:HL-2280DW;CLS:PRINTER;",
	  "pcl6", "HL-2280DW", 0, NULL },

	/* --- host-based protocols we have no encoder for: say nothing ------- */
	{ "Samsung SCX-4200 (SPL: shipped by printserver-spl since 2026-10-28)",
	  "MFG:Samsung;MDL:SCX-4200 Series;CMD:SPL;CLS:PRINTER;",
	  "spl", "SCX-4200 Series", 0, NULL },
	{ "bare SPL token with an unknown model (cmd_tokens path)",
	  "MFG:Samsung;MDL:SCX-4600 Series;CMD:SPL;CLS:PRINTER;",
	  "spl", "SCX-4600 Series", 0, NULL },
	/* Canon CAPT: recognised and named, but not driven - the pipeline is
	 * write-only and rastertocapt needs the back-channel mid-job. */
	{ "Canon LBP2900 (CAPT: recognised, deliberately unsupported)",
	  "MFG:Canon;MDL:LBP2900;CMD:CAPT;CLS:PRINTER;",
	  NULL, "LBP2900", 0, "capt" },
	{ "Canon LBP6018 (CAPT, hyphenated model so only the name can match)",
	  "MFG:Canon;MDL:LBP-6018;CLS:PRINTER;",
	  NULL, "LBP-6018", 0, "capt" },
	{ "Canon LBP 2900 (space instead of hyphen)",
	  "MFG:Canon;MDL:Canon LBP 2900;CLS:PRINTER;",
	  NULL, "Canon LBP 2900", 0, "capt" },
	{ "Canon MF3228 (CAPT MFP)",
	  "MFG:Canon;MDL:MF3228;CMD:CAPT;CLS:PRINTER;",
	  NULL, "MF3228", 0, "capt" },
	/* A PCL printer must never be flagged: the name table is a fallback for
	 * firmware that omits CMD:CAPT, not a licence to guess. */
	{ "Canon LBP810 (real PCL5e engine, not CAPT)",
	  "MFG:Canon;MDL:LBP-810;CMD:PCL5E;CLS:PRINTER;",
	  "pcl5e", "LBP-810", 0, NULL },
	{ "Canon i-SENSYS LBP6030 (CAPT successor, not in the CAPT list)",
	  "MFG:Canon;MDL:LBP6030;CMD:PCL,PCLXL;CLS:PRINTER;",
	  "pcl6", "LBP6030", 0, NULL },

	/* --- nothing to go on: must NOT silently change a working setup ----- */
	{ "unknown model, no CMD",
	  "MFG:Generic;MDL:Unknown Printer 3000;CLS:PRINTER;",
	  NULL, "Unknown Printer 3000", 0 },
	{ "empty string", "", NULL, NULL, -1 },

	/* --- robustness ---------------------------------------------------- */
	{ "lowercase keys, CRLF and trailing junk",
	  "mfg:Brother\r\n;mdl:HL-2040 series\r\n;cmd:PCL\r\n;",
	  "pcl5e", "HL-2040 series", 0 },
	{ "kernel NUL padding after the last field",
	  "MFG:HP;MDL:HP LaserJet 1018;CMD:MLC,PCL;CLS:PRINTER;\0\0\0\0",
	  "zjs-z1", "HP LaserJet 1018", 0 },
};

int main(void)
{
	int fail = 0;
	size_t n = sizeof(cases) / sizeof(cases[0]);

	for (size_t i = 0; i < n; i++) {
		struct tc *t = &cases[i];
		devid_t d;
		devid_parse(t->raw, &d);
		const char *got = devid_suggest(&d, NULL);

		int ok = 1;
		if (!t->want) {
			ok = (got == NULL);
		} else {
			ok = got && !strcmp(got, t->want);
		}
		if (t->want_mdl && strcmp(d.mdl, t->want_mdl)) {
			ok = 0;
		}
		int col = devid_colour_hint(&d, NULL);
		if (t->want_col >= 0 && col != t->want_col) {
			ok = 0;
		}
		const char *un = devid_unsupported(&d, NULL);
		if (t->want_un) {
			if (!un || strcmp(un, t->want_un)) {
				ok = 0;
			}
		} else if (un) {
			ok = 0;         /* flagged a machine we can actually drive */
		}
		if (!ok) {
			fail++;
		}
		printf("%s  %-52s want=%-8s got=%-8s col=%2d un=%-5s mdl=\"%s\"\n",
		       ok ? "ok  " : "FAIL", t->what,
		       t->want ? t->want : "(none)",
		       got ? got : "(none)", col,
		       un ? un : "-", d.mdl);
	}

	/* devid_path_for: the sysfs path is derived from the device node, and a
	 * path that is not a /dev node must be refused rather than guessed. */
	char p[128];
	struct { const char *dev; const char *want; } paths[] = {
		{ "/dev/usb/lp0", "/sys/class/usbmisc/lp0/device/ieee1284_id" },
		{ "/dev/usb/lp1", "/sys/class/usbmisc/lp1/device/ieee1284_id" },
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		int rc = devid_path_for(paths[i].dev, p, sizeof(p));
		int ok = rc == 0 && !strcmp(p, paths[i].want);
		if (!ok) {
			fail++;
		}
		printf("%s  path_for(%-12s) -> %s\n", ok ? "ok  " : "FAIL",
		       paths[i].dev, rc == 0 ? p : "(error)");
	}

	printf("\n%zu cases, %d failure(s)\n", n, fail);
	return fail ? 1 : 0;
}
