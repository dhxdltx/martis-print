#ifndef DEVID_H
#define DEVID_H

/*
 * devid - what the attached printer says about itself.
 *
 * Every USB printer exposes an IEEE 1284 device ID string, which the kernel
 * publishes as /sys/class/usbmisc/lpN/device/ieee1284_id:
 *
 *   MFG:Hewlett-Packard;MDL:HP LaserJet M1005;CMD:MLC,PCL,PJL;CLS:PRINTER;
 *
 * CMD is the interesting field: it lists the page description languages the
 * printer claims to understand. That is exactly the question print.type asks
 * ("what does this printer speak?"), so for an unknown model we can derive a
 * sensible default instead of asking the user to guess.
 *
 * CMD is a *claim*, not the truth. Host-based printers routinely advertise a
 * language they cannot actually print: the M1005 reports "MLC,PCL,PJL" and
 * still produces blank pages from a PCL file. That is why a model table takes
 * priority - see devid_suggest().
 *
 * Only the vendor strings are parsed; this module never touches the USB bus,
 * so it is safe to run while a job owns the device node.
 */

typedef struct {
	char mfg[64];
	char mdl[96];
	char cmd[160];
	char cls[48];
} devid_t;

/* Usual sysfs path for a device node: /dev/usb/lp0 ->
 * /sys/class/usbmisc/lp0/device/ieee1284_id. Returns 0 on success. */
int devid_path_for(const char *devnode, char *out, unsigned int len);

/* Read and parse the file. Returns 0 on success, -1 when the file is not
 * there (no printer / not usblp), -2 when it exists but carries no usable
 * field (some bridges return an empty string). */
int devid_read(const char *path, devid_t *out);

/* Parse an in-memory device ID. Tolerant on purpose: keys are matched
 * case-insensitively, the NUL/CR/LF padding the kernel appends is dropped,
 * unknown keys and malformed items are ignored. */
void devid_parse(const char *raw, devid_t *out);

/* Recommend a print.type value for this device.
 *
 * Order of evidence, strongest first:
 *   1. the model name, matched against the table of printers whose encoder
 *      foomatic-db binds explicitly (this is what makes the M1005 work);
 *   2. a CMD token that names a raster protocol directly (MLC, ZJS, QPDL,
 *      SLX, LAVA, HBPL2, HIPERC, OAK);
 *   3. the standard page languages in CMD (PCL XL, PCL5c, PCL5e, PCL5, PS).
 *
 * model_hint may be NULL; when given (the USB product string) it is used as a
 * second opinion on the model name.
 *
 * Returns NULL when there is nothing to go on - the caller must then keep
 * whatever type it already had rather than silently changing the behaviour of
 * a working installation. */
const char *devid_suggest(const devid_t *d, const char *model_hint);

/* Whether the engine is colour: 1 yes, 0 no, -1 the model string says nothing.
 * Only meaningful for the printer families that ship both kinds; families
 * that are always one or the other are decided by the type table instead. */
int devid_colour_hint(const devid_t *d, const char *model_hint);

/* Protocols we can recognise but cannot drive, returned as a short token so
 * the UI can explain the situation instead of letting the user print a blank
 * page and wonder why.
 *
 * Today that is "capt" (Canon LBP2900/LBP3000/LBP6000/LBP6018 and relatives).
 * CAPT needs a bidirectional USB channel: the driver reads status and buffer
 * back from the printer mid-job. This pipeline is a write-only pipe, so the
 * job would die at the first handshake even with the encoder installed.
 * See Canon-CAPT-支持评估.md.
 *
 * Returns NULL when the device is not one of those. */
const char *devid_unsupported(const devid_t *d, const char *model_hint);

#endif
