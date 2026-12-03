#ifndef CONSUMABLES_H
#define CONSUMABLES_H

#include <stddef.h>

/*
 * Generic consumables (toner / ink) abstraction layer.
 *
 * Design principle — "no counting chip" is the UNIFORM DEFAULT, not a special
 * case:
 *
 *   * A printer is reported as consumables_supported = 1 ONLY when an explicit
 *     backend (e.g. the SNMP/Printer-MIB backend, or a future vendor backend)
 *     actually reads real levels from a counting chip.
 *   * Every other printer — HP LaserJet M1005, the vast majority of pre-2008
 *     small lasers (Canon / Brother / HP / Xerox), modern ink-tank
 *     (EcoTank / MegaTank / ThinkTank) printers, all dot-matrix printers and
 *     all label printers — exposes NO consumable counting chip and therefore
 *     cannot report levels. These are handled uniformly by the built-in
 *     "no-chip-default" catch-all backend, which marks them unsupported so the
 *     LuCI UI shows a single, unified message instead of attempting a
 *     per-model consumable lookup.
 *
 * The daemon never tries to read consumable levels from a printer's model
 * string; support is decided strictly by the registered backends above.
 *
 * To add support for a new printer WITH a consumables chip, implement a new
 * backend (see backend_snmp.c for a generic Printer-MIB example) and register
 * it in consumables.c:cons_register_builtins(). No other code needs to change.
 */

#define CONS_MAX_SLOTS 8

typedef enum {
	CONS_TYPE_UNKNOWN = 0,
	CONS_TYPE_TONER,   /* monochrome laser / LED */
	CONS_TYPE_INK,     /* inkjet colorant */
	CONS_TYPE_DRUM,    /* imaging drum */
	CONS_TYPE_WASTE,   /* waste / maintenance box */
	CONS_TYPE_OTHER
} cons_type_t;

typedef struct {
	cons_type_t type;          /* what this slot contains                 */
	char name[32];             /* localized-agnostic label, e.g. "Black"  */
	int  level;                /* 0..100 percent, -1 if unknown          */
} cons_slot_t;

typedef struct {
	char model[64];            /* detected printer model string           */
	char usb_id[16];           /* "VVVV:PPPP" USB vendor/product id      */
	char backend[32];          /* id of the backend that served this dev  */
	int  consumables_supported;/* 0 => no counting chip (uniform default) */
	cons_slot_t slots[CONS_MAX_SLOTS];
	size_t n_slots;
} cons_report_t;

typedef struct consumable_backend {
	const char *id;            /* backend identifier, e.g. "hp-m1005"      */
	const char *match;        /* USB id "VVVV:PPPP" or model substring    */
	int  (*probe)(const char *usb_id, const char *model);
	int  (*collect)(cons_report_t *rep);
	struct consumable_backend *next;
} consumable_backend_t;

/* Register a backend. Backends are tried in reverse registration order. */
void cons_register_backend(consumable_backend_t *b);

/*
 * Mark a report as "no counting chip" (the uniform default for any printer
 * that is not served by an explicit chip-reading backend). Sets
 * consumables_supported = 0 and clears any slots. The backend id is preserved
 * so the UI can still show which rule produced the result.
 */
void cons_mark_unsupported(cons_report_t *rep);

/* Register all built-in backends. Call once at startup. */
void cons_register_builtins(void);

/*
 * Fill `rep` for the printer identified by usb_id / model.
 * Returns 0 on success. If no backend matches, the report is left with
 * consumables_supported = 0 (generic "unsupported" fallback).
 */
int cons_collect(const char *usb_id, const char *model, cons_report_t *rep);

#endif /* CONSUMABLES_H */
