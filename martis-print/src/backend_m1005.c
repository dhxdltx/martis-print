#include "consumables.h"
#include <string.h>

/*
 * HP LaserJet M1005 MFP (USB id: 03f0:3b17)
 *
 * This is a host-rendered (XQX) laser MFP with NO consumables counting chip
 * and NO toner-level channel. It is registered here as an explicit, named
 * example of a "no-chip" printer, but its outcome is identical to the generic
 * no-chip-default backend: it simply marks the report unsupported so the LuCI
 * UI shows the unified "no counting chip" message rather than a bogus value.
 *
 * The M1005 is one of MANY such printers (pre-2008 small lasers, ink-tank,
 * dot-matrix and label printers). They are all handled uniformly — nothing in
 * this file is special-cased beyond giving the device a clear backend id.
 */

#define M1005_USB_ID "03f0:3b17"

static int m1005_probe(const char *usb_id, const char *model)
{
	if (usb_id && strcmp(usb_id, M1005_USB_ID) == 0) {
		return 1;
	}
	if (model && strstr(model, "HP LaserJet M1005")) {
		return 1;
	}
	return 0;
}

static int m1005_collect(cons_report_t *rep)
{
	/* No consumables channel available on this device — uniform default. */
	cons_mark_unsupported(rep);
	return 0;
}

consumable_backend_t m1005_backend = {
	.id    = "hp-m1005",
	.match = M1005_USB_ID,
	.probe = m1005_probe,
	.collect = m1005_collect,
};
