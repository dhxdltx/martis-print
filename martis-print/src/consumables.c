#include "consumables.h"
#include <string.h>

static consumable_backend_t *g_backends = NULL;

void cons_register_backend(consumable_backend_t *b)
{
	b->next = g_backends;
	g_backends = b;
}

/* Built-in backends are defined in the backend_*.c files. */
extern consumable_backend_t m1005_backend;
extern consumable_backend_t snmp_backend;

/*
 * Universal "no counting chip" catch-all backend.
 *
 * The overwhelming majority of printers expose no consumable counting chip and
 * therefore cannot report toner / ink levels. This backend is probed LAST
 * (it is registered FIRST, and backends are iterated head-to-tail) and matches
 * ANY printer, guaranteeing that every device which is not served by an
 * explicit chip-reading backend (M1005, pre-2008 small lasers, ink-tank
 * printers, dot-matrix and label printers, ...) is uniformly reported as
 * "no counting chip". The daemon never reads a printer's model string to
 * decide support; the outcome is decided solely by the registered backends.
 */
static int nochip_probe(const char *usb_id, const char *model)
{
	(void)usb_id;
	(void)model;
	return 1; /* matches every printer as a last-resort backend */
}

static int nochip_collect(cons_report_t *rep)
{
	cons_mark_unsupported(rep);
	return 0;
}

static consumable_backend_t nochip_backend = {
	.id      = "no-chip-default",
	.match   = NULL,
	.probe   = nochip_probe,
	.collect = nochip_collect,
};

void cons_mark_unsupported(cons_report_t *rep)
{
	rep->consumables_supported = 0;
	rep->n_slots = 0;
}

void cons_register_builtins(void)
{
	/*
	 * Registration order matters: backends are tried from the most recently
	 * registered (head) to the oldest (tail). We register the catch-all FIRST
	 * so it ends up at the TAIL and is only reached when no specific backend
	 * (SNMP, M1005, ...) has already claimed the device.
	 */
	cons_register_backend(&nochip_backend);
	cons_register_backend(&m1005_backend);
	cons_register_backend(&snmp_backend);
}

int cons_collect(const char *usb_id, const char *model, cons_report_t *rep)
{
	memset(rep, 0, sizeof(*rep));
	if (model) {
		strncpy(rep->model, model, sizeof(rep->model) - 1);
	}
	if (usb_id) {
		strncpy(rep->usb_id, usb_id, sizeof(rep->usb_id) - 1);
	}

	for (consumable_backend_t *b = g_backends; b; b = b->next) {
		if (b->probe && b->probe(usb_id, model)) {
			strncpy(rep->backend, b->id, sizeof(rep->backend) - 1);
			if (b->collect) {
				b->collect(rep);
			}
			return 0;
		}
	}

	/*
	 * The no-chip-default backend always matches, so this point is
	 * unreachable. Kept as a defensive safety net: any device without a
	 * chip-reading backend is unsupported.
	 */
	cons_mark_unsupported(rep);
	return 0;
}
