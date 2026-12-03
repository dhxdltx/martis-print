#include "consumables.h"
#include <string.h>
#include <stdlib.h>

/*
 * Generic SNMP consumables backend (Printer-MIB).
 *
 * This is the extension point for printers that DO have a consumables counting
 * chip and speak the standard Printer-MIB over SNMP. It is compiled in but only
 * activates when PRINTER_SNMP_HOST is set (e.g. via UCI "snmp_host"), so it
 * never hijacks a model that already has a dedicated backend such as the M1005.
 *
 * OIDs used:
 *   markerColorantName 1.3.6.1.2.1.43.11.1.1.6.<i>
 *   markerLevel        1.3.6.1.2.1.43.11.1.1.9.<i>  (-3 / -2 = unknown)
 *
 * Build with WITH_SNMP=1 and install snmp-utils for snmpget.
 */

#ifdef HAVE_SNMP

static int run_snmp(const char *host, const char *oid, char *out, size_t outsz)
{
	char cmd[512];
	snprintf(cmd, sizeof(cmd),
	         "snmpget -v1 -c public -Oqv -t1 -r1 %s %s 2>/dev/null", host, oid);
	FILE *p = popen(cmd, "r");
	if (!p) {
		return -1;
	}
	size_t n = fread(out, 1, outsz - 1, p);
	out[n] = '\0';
	pclose(p);
	/* strip surrounding quotes / whitespace */
	char *s = out;
	while (*s == '"' || *s == ' ' || *s == '\n') s++;
	memmove(out, s, strlen(s) + 1);
	size_t L = strlen(out);
	while (L && (out[L - 1] == '"' || out[L - 1] == '\n' ||
	             out[L - 1] == ' ' || out[L - 1] == '\r')) {
		out[--L] = '\0';
	}
	return 0;
}

static int snmp_probe(const char *usb_id, const char *model)
{
	(void)usb_id;
	(void)model;
	/* Only act when an operator has pointed us at a printer via SNMP. */
	return getenv("PRINTER_SNMP_HOST") != NULL ? 1 : 0;
}

static int snmp_collect(cons_report_t *rep)
{
	const char *host = getenv("PRINTER_SNMP_HOST");
	if (!host) {
		rep->consumables_supported = 0;
		return 0;
	}
	rep->consumables_supported = 1;

	char name[64];
	char lvl[32];
	for (int i = 1; i <= CONS_MAX_SLOTS && (size_t)i <= CONS_MAX_SLOTS; i++) {
		char oid[64];
		snprintf(oid, sizeof(oid), "1.3.6.1.2.1.43.11.1.1.6.%d", i);
		if (run_snmp(host, oid, name, sizeof(name)) != 0 || name[0] == '\0') {
			break;
		}
		snprintf(oid, sizeof(oid), "1.3.6.1.2.1.43.11.1.1.9.%d", i);
		if (run_snmp(host, oid, lvl, sizeof(lvl)) != 0) {
			break;
		}
		int pct = atoi(lvl);
		if (pct < 0) {
			pct = -1; /* unknown per Printer-MIB */
		}

		cons_slot_t *s = &rep->slots[rep->n_slots++];
		s->level = pct;
		strncpy(s->name, name, sizeof(s->name) - 1);
		/* Heuristic: inkjet colorants usually name a colour; everything
		 * else is treated as toner for the UI colour scheme. */
		if (strcasestr(name, "ink") || strcasestr(name, "cyan") ||
		    strcasestr(name, "magenta") || strcasestr(name, "yellow")) {
			s->type = CONS_TYPE_INK;
		} else {
			s->type = CONS_TYPE_TONER;
		}
	}
	return 0;
}

#else /* !HAVE_SNMP */

/* Compiled without SNMP: registered as an inert template backend so the
 * registration pattern is visible and the build stays self-contained. */
static int snmp_probe(const char *usb_id, const char *model)
{
	(void)usb_id;
	(void)model;
	return 0;
}

static int snmp_collect(cons_report_t *rep)
{
	(void)rep;
	return 0;
}

#endif /* HAVE_SNMP */

consumable_backend_t snmp_backend = {
	.id    = "snmp-generic",
	.match = NULL,
	.probe = snmp_probe,
	.collect = snmp_collect,
};
