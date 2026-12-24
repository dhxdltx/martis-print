/*
 * hpm1136.c - SANE backend for HP LaserJet Professional M1136 MFP
 *
 * The M1136 (and its siblings M1132 / M1212nf, USB 03f0:042a) is a Marvell
 * "Tsunami" laser MFP.  Its scanner lives on a vendor-specific USB interface
 * (class/subclass/protocol ff/ff/ff) and speaks a big-endian message protocol
 * whose frames start with the bytes "ASP\x01" (0x41535001, the same magic the
 * older M1005 hpljm1005 backend uses).
 *
 * HPLIP supports the machine through its MIT-licensed SANE front end
 * (scan/sane/marvell.c) plus a closed-source plugin, bb_marvell-<arch>.so,
 * which implements the protocol.  HP only ships that plugin for x86/ARM, so
 * MIPS routers cannot use hpaio.  This file reimplements the wire protocol
 * over libusb based on the public HPLIP front end and static analysis of the
 * plugin's exported entry points.  No HP binary code is linked or copied.
 *
 * STATUS: verified working on a real M1136 MFP (user-confirmed 2026-12-24).
 * Written without local hardware from protocol analysis; colour paths were
 * not part of that confirmation and still deserve a hardware test.
 *
 * License: GPL-2.0-or-later (same as the vendored SANE scaffolding), with the
 * SANE linking exception inherited from sane-backends headers.
 */

#include "../include/sane/config.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <math.h>
#include <libusb.h>

#define BACKEND_NAME hpm1136
#include "../include/sane/sanei_backend.h"
#include "../include/sane/saneopts.h"

#define HP_VID 0x03f0
#define HP_PID 0x042a

#define MARV_MAGIC 0x41535001u
#define IO_TIMEOUT_MS 45000

/* Message ids seen in the bb_marvell protocol. */
#define M_LOCK        0x00
#define M_UNLOCK      0x01
#define M_START       0x02
#define M_END         0x03
#define M_CANCELLED   0x04
#define M_DATA_HDR    0x05
#define M_GET_SETTINGS 0x06
#define M_SET_SETTINGS 0x07
#define M_SET_DEFAULT 0x08
#define M_SETTINGS2   0x09
#define M_STATE_A     0x0a
#define M_STATE_B     0x0b
#define M_STATE_C     0x0c
#define M_STATE_D     0x0d
#define M_STATE_E     0x0e
#define M_ADF_QUERY   0x0f
#define M_RESET       0x15
#define M_NEXT_PAGE   0x18

#define MAX_PLANES 3
#define PLANE_CHUNK 0x7788c

typedef struct device_s
{
  struct device_s *next;
  char name[64];
  int bus;
  int address;
} device_s;

static device_s *devlist_head = NULL;
static const SANE_Device **sane_devlist = NULL;

typedef struct plane_s
{
  uint8_t *buf;
  size_t cap;
  size_t head;   /* consumed prefix */
  size_t len;    /* unconsumed bytes at buf[head..head+len) */
} plane_s;

typedef struct session_s
{
  char name[64];
  int bus;
  int address;

  libusb_device_handle *usb;
  int iface;
  unsigned char ep_in;
  unsigned char ep_out;
  int opened;
  int scanning;
  int cancel_flag;

  /* user options */
  int mode;          /* 1 Lineart, 2 Gray, 3 Color (HPLIP COLOR_ENTRY) */
  int dpi;
  int contrast;
  int tlx, tly, brx, bry;  /* SANE_Fixed, mm */
  int max_w, max_h;        /* SANE_Fixed, mm */

  /* protocol state */
  uint32_t settings[25];
  uint32_t dh[6];          /* 24-byte scan data header */
  int remaining;           /* unread bytes of current data payload */
  int pstate;              /* bb+0x80 */
  int pstate2;             /* bb+0x84 */
  int pstate3;             /* bb+0x88 */
  int flag_gg;             /* bb+0x77914 */
  int user_cancel;         /* marvell_session.is_user_cancel */

  plane_s plane[MAX_PLANES];

  /* row output */
  uint8_t *raw;            /* raw row buffer */
  size_t raw_cap;
  uint8_t *row;            /* converted row buffer */
  size_t row_cap;
  size_t row_len;
  size_t row_pos;
  int rows_done;
  int target_rows;
  int row_width;
} session_s;

/* ------------------------------------------------------------------ utils */

static uint32_t be32 (const uint8_t *p)
{
  return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
         ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

static void put_be32 (uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t) (v >> 24);
  p[1] = (uint8_t) (v >> 16);
  p[2] = (uint8_t) (v >> 8);
  p[3] = (uint8_t) v;
}

static int fixed_to_100in (int fixed)
{
  double mm = (double) fixed / 65536.0;
  return (int) lround (mm / 25.4 * 100.0);
}

static int px_from_fixed (int fixed, int dpi)
{
  double mm = (double) fixed / 65536.0;
  return (int) lround (mm / 25.4 * (double) dpi);
}

/* ------------------------------------------------------------- USB raw I/O */

static int usb_write_all (session_s *s, const void *data, size_t len)
{
  const uint8_t *p = (const uint8_t *) data;

  while (len > 0)
    {
      int xfer = 0;
      unsigned int chunk = len > 4096 ? 4096 : (unsigned int) len;
      int r = libusb_bulk_transfer (s->usb, s->ep_out, (unsigned char *) p,
                                    (int) chunk, &xfer, IO_TIMEOUT_MS);
      if (r != 0 || xfer <= 0)
        {
          DBG (1, "usb_write_all: bulk OUT failed r=%d xfer=%d\n", r, xfer);
          return -1;
        }
      p += xfer;
      len -= (size_t) xfer;
    }
  return 0;
}

static int usb_read_all (session_s *s, void *data, size_t len)
{
  uint8_t *p = (uint8_t *) data;

  while (len > 0)
    {
      int xfer = 0;
      unsigned int chunk = len > 65536 ? 65536 : (unsigned int) len;
      int r = libusb_bulk_transfer (s->usb, s->ep_in, p, (int) chunk,
                                    &xfer, IO_TIMEOUT_MS);
      if (r != 0 || xfer <= 0)
        {
          DBG (1, "usb_read_all: bulk IN failed r=%d xfer=%d (want %lu)\n",
               r, xfer, (unsigned long) len);
          return -1;
        }
      p += xfer;
      len -= (size_t) xfer;
    }
  return 0;
}

typedef struct marv_hdr_s
{
  uint32_t magic;
  uint32_t type;
  uint32_t f2;
  uint32_t f3;
  uint32_t status;
  uint32_t len;
  uint32_t f6;
  uint32_t f7;
} marv_hdr_s;

static int read_header (session_s *s, marv_hdr_s *h)
{
  uint8_t b[32];

  if (usb_read_all (s, b, sizeof (b)) != 0)
    return -1;
  h->magic = be32 (b + 0);
  h->type = be32 (b + 4);
  h->f2 = be32 (b + 8);
  h->f3 = be32 (b + 12);
  h->status = be32 (b + 16);
  h->len = be32 (b + 20);
  h->f6 = be32 (b + 24);
  h->f7 = be32 (b + 28);
  DBG (3, "hdr: magic=%08x type=%u status=%u len=%u f2=%u f3=%u\n",
       h->magic, h->type, h->status, h->len, h->f2, h->f3);
  return 0;
}

static int send_header (session_s *s, uint32_t type, uint32_t len)
{
  uint8_t b[32];

  memset (b, 0, sizeof (b));
  put_be32 (b + 0, MARV_MAGIC);
  put_be32 (b + 4, type);
  put_be32 (b + 20, len);
  DBG (3, "send: type=%u len=%u\n", type, len);
  return usb_write_all (s, b, sizeof (b));
}

/* ------------------------------------------------------------- protocol */

static void parse_settings (session_s *s, const uint8_t *p)
{
  static const int offs[] = {
    0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x28,
    0x3c, 0x40, 0x44, 0x48, 0x4c, 0x50, 0x54, 0x58, 0x5c, 0x60
  };
  unsigned int i;

  memset (s->settings, 0, sizeof (s->settings));
  for (i = 0; i < sizeof (offs) / sizeof (offs[0]); i++)
    s->settings[offs[i] / 4] = be32 (p + offs[i]);
}

/*
 * Read one 32-byte message and handle side messages immediately, mirroring
 * the bb_marvell message dispatcher.  Returns 0 on success, -1 on error.
 */
static int msg_recv (session_s *s, marv_hdr_s *h)
{
  if (read_header (s, h) != 0)
    return -1;

  if (h->type != M_END && h->type != M_ADF_QUERY && h->status != 0)
    {
      DBG (1, "msg %u: non-zero status %u\n", h->type, h->status);
      return -1;
    }

  switch (h->type)
    {
    case M_DATA_HDR:
      {
        uint8_t b[24];
        int i;
        if (usb_read_all (s, b, sizeof (b)) != 0)
          return -1;
        for (i = 0; i < 6; i++)
          s->dh[i] = be32 (b + i * 4);
        s->remaining = (int) h->len - 24;
        if (s->remaining < 0)
          s->remaining = 0;
        DBG (2, "data header: h0=%u h1=%u h2=%u h3=%u width=%u stride=%u "
             "payload=%d\n", s->dh[0], s->dh[1], s->dh[2], s->dh[3],
             s->dh[4], s->dh[5], s->remaining);
        return 0;
      }
    case M_GET_SETTINGS:
    case M_SETTINGS2:
      {
        uint8_t b[100];
        if (usb_read_all (s, b, sizeof (b)) != 0)
          return -1;
        parse_settings (s, b);
        if (h->type == M_SETTINGS2)
          s->pstate = 1;
        DBG (2, "settings: x=%u..%u y=%u..%u\n",
             s->settings[0x54 / 4], s->settings[0x5c / 4],
             s->settings[0x50 / 4], s->settings[0x58 / 4]);
        return 0;
      }
    case M_CANCELLED:
      s->user_cancel = 1;
      break;
    case M_STATE_A:
      s->pstate3 = 5;
      break;
    case M_STATE_B:
      s->pstate2 = 3;
      s->flag_gg = 1;
      break;
    case M_STATE_C:
      s->pstate = 2;
      break;
    case M_STATE_D:
      s->pstate3 = 6;
      break;
    case M_STATE_E:
      s->pstate2 = 4;
      break;
    default:
      break;
    }
  return 0;
}

static void plane_reset (session_s *s)
{
  int i;
  for (i = 0; i < MAX_PLANES; i++)
    {
      s->plane[i].head = 0;
      s->plane[i].len = 0;
    }
}

static int plane_append (session_s *s, int pi, const uint8_t *data, size_t len)
{
  plane_s *pl = &s->plane[pi];

  if (pl->head > 0 && pl->len > 0)
    memmove (pl->buf, pl->buf + pl->head, pl->len);
  pl->head = 0;

  if (pl->len + len > pl->cap)
    {
      size_t ncap = pl->cap ? pl->cap : 65536;
      uint8_t *nb;
      while (ncap < pl->len + len)
        ncap *= 2;
      nb = realloc (pl->buf, ncap);
      if (!nb)
        return -1;
      pl->buf = nb;
      pl->cap = ncap;
    }
  memcpy (pl->buf + pl->len, data, len);
  pl->len += len;
  return 0;
}

/* Read the payload of the current data message into the right plane buffer. */
static int fetch_payload (session_s *s)
{
  int n = s->remaining;
  int pi = 0;
  uint8_t tmp[16384];

  if (n <= 0)
    return 0;

  if (s->mode == 3)
    {
      uint32_t h0 = s->dh[0];
      if (h0 == 10 || h0 == 12)
        pi = 0;
      else if (h0 == 4)
        pi = 1;
      else if (h0 == 5)
        pi = 2;
      else
        pi = 0;
    }

  DBG (3, "fetch_payload: %d bytes -> plane %d\n", n, pi);
  while (n > 0)
    {
      size_t chunk = (size_t) n > sizeof (tmp) ? sizeof (tmp) : (size_t) n;
      if (usb_read_all (s, tmp, chunk) != 0)
        return -1;
      if (plane_append (s, pi, tmp, chunk) != 0)
        return -1;
      n -= (int) chunk;
    }
  s->remaining = 0;
  return 0;
}

static size_t data_chunk (const session_s *s)
{
  uint32_t h3 = s->dh[3];
  uint32_t h4 = s->dh[4];
  uint32_t h5 = s->dh[5];
  size_t chunk = (size_t) h5 * (h3 ? h3 : 1);

  if (chunk == 0 || chunk < h4)
    chunk = h4;
  return chunk;
}

/* Consume `n` bytes from a plane buffer (never underflows). */
static void plane_consume (plane_s *pl, size_t n)
{
  if (n > pl->len)
    n = pl->len;
  pl->head += n;
  pl->len -= n;
  if (pl->len == 0)
    pl->head = 0;
}

/*
 * Turn one line/row from the plane buffers into raw pixels.
 * Returns number of bytes written (h4 for mono, 3*h4 for colour) or 0 if
 * more data is needed.
 */
static int produce_row (session_s *s, uint8_t *out, size_t outcap)
{
  uint32_t h0 = s->dh[0];
  uint32_t h4 = s->dh[4];
  size_t chunk = data_chunk (s);
  plane_s *p0 = &s->plane[0];
  plane_s *p1 = &s->plane[1];
  plane_s *p2 = &s->plane[2];

  if (h4 == 0)
    return 0;

  if (s->mode == 1 || s->mode == 2)
    {
      if (p0->len < chunk || outcap < h4)
        return 0;
      memcpy (out, p0->buf + p0->head, h4);
      if (h4 > chunk)  /* defensive: should not happen */
        memset (out + chunk, 0xff, h4 - chunk);
      plane_consume (p0, chunk);
      return (int) h4;
    }

  /* Colour */
  if (outcap < (size_t) h4 * 3)
    return 0;

  if (h0 == 10 || h0 == 12)
    {
      /* Three component rows packed back-to-back in plane 0.  Byte order
       * follows the bb_marvell 0x1341 routine: (row1, row2, row0). */
      if (p0->len < chunk * 3)
        return 0;
      for (uint32_t i = 0; i < h4; i++)
        {
          out[i * 3 + 0] = p0->buf[p0->head + chunk + i];
          out[i * 3 + 1] = p0->buf[p0->head + chunk * 2 + i];
          out[i * 3 + 2] = p0->buf[p0->head + i];
        }
      plane_consume (p0, chunk * 3);
      return (int) h4 * 3;
    }

  /* Separate R/G/B plane messages (layer codes 3,4,5 -> planes 0,1,2). */
  if (p0->len < chunk || p1->len < chunk || p2->len < chunk)
    return 0;
  for (uint32_t i = 0; i < h4; i++)
    {
      out[i * 3 + 0] = p0->buf[p0->head + i];
      out[i * 3 + 1] = p1->buf[p1->head + i];
      out[i * 3 + 2] = p2->buf[p2->head + i];
    }
  plane_consume (p0, chunk);
  plane_consume (p1, chunk);
  plane_consume (p2, chunk);
  return (int) h4 * 3;
}

static int ensure_raw (session_s *s, size_t need)
{
  if (need > s->raw_cap)
    {
      size_t ncap = s->raw_cap ? s->raw_cap : 65536;
      uint8_t *nb;
      while (ncap < need)
        ncap *= 2;
      nb = realloc (s->raw, ncap);
      if (!nb)
        return -1;
      s->raw = nb;
      s->raw_cap = ncap;
    }
  return 0;
}

/*
 * Fetch the next raw row.  Returns row bytes (>0), 0 on end of page,
 * or -1 on I/O error.  For Lineart/Gray the bytes are 8-bit gray, for
 * Colour they are interleaved RGB24.
 */
static int next_raw_row (session_s *s)
{
  for (;;)
    {
      int n;
      int need = (int) s->dh[4] * (s->mode == 3 ? 3 : 1);
      if (need > 0 && ensure_raw (s, (size_t) need) != 0)
        return -1;
      n = produce_row (s, s->raw, s->raw_cap);
      if (n > 0)
        return n;

      if (s->remaining > 0)
        {
          if (fetch_payload (s) != 0)
            return -1;
          continue;
        }

      if (s->pstate == 2 || s->pstate == 7 || s->pstate2 == 4)
        return 0;  /* end of page (mirrors get_image_data) */

      if (s->user_cancel)
        return 0;

      {
        marv_hdr_s h;
        if (msg_recv (s, &h) != 0)
          return -1;
      }
    }
}

/* ---------------------------------------------------------- protocol open */

static int proto_open (session_s *s)
{
  marv_hdr_s h;
  int32_t x1, x2, y1, y2;
  double wfix, hfix;

  if (send_header (s, M_SET_DEFAULT, 0) != 0)
    return -1;
  if (read_header (s, &h) != 0)
    return -1;
  if (h.type != M_SET_DEFAULT || h.status != 0)
    {
      DBG (1, "set_default failed type=%u status=%u; resetting\n",
           h.type, h.status);
      send_header (s, M_RESET, 0);
      sleep (1);
      return -1;
    }

  if (send_header (s, M_GET_SETTINGS, 0) != 0)
    return -1;
  do
    {
      if (msg_recv (s, &h) != 0)
        return -1;
    }
  while (h.type != M_GET_SETTINGS);

  /* The 100-byte settings block uses 1/100 inch units:
   *   +0x50 y1, +0x54 x1, +0x58 y2, +0x5c x2  (as used by bb_open) */
  y1 = (int32_t) s->settings[0x50 / 4];
  x1 = (int32_t) s->settings[0x54 / 4];
  y2 = (int32_t) s->settings[0x58 / 4];
  x2 = (int32_t) s->settings[0x5c / 4];

  wfix = (double) (x2 - x1) / 100.0 * 25.4 * 65536.0;
  hfix = (double) (y2 - y1) / 100.0 * 25.4 * 65536.0;
  if (wfix <= 0)
    wfix = 215.9 * 65536.0;
  if (hfix <= 0)
    hfix = 297.0 * 65536.0;

  s->max_w = (int) lround (wfix);
  s->max_h = (int) lround (hfix);
  s->tlx = 0;
  s->tly = 0;
  s->brx = s->max_w;
  s->bry = s->max_h;
  DBG (1, "defaults: %.1fx%.1f mm (x=%d..%d y=%d..%d)\n",
       (double) s->max_w / 65536.0, (double) s->max_h / 65536.0,
       x1, x2, y1, y2);
  return 0;
}

static int proto_start (session_s *s)
{
  marv_hdr_s h;
  uint8_t p[100];
  uint32_t mode = (uint32_t) s->mode;

  plane_reset (s);
  memset (s->dh, 0, sizeof (s->dh));
  s->remaining = 0;
  s->pstate = 0;
  s->pstate2 = 0;
  s->pstate3 = 0;
  s->flag_gg = 0;
  s->user_cancel = 0;

  if (send_header (s, M_LOCK, 0) != 0)
    return -1;
  do
    {
      if (msg_recv (s, &h) != 0)
        return -1;
    }
  while (h.type != M_LOCK);

  memset (p, 0, sizeof (p));
  put_be32 (p + 0x00, 0x16);        /* fixed header of scan_job_settings */
  put_be32 (p + 0x04, 6);
  put_be32 (p + 0x08, (uint32_t) s->contrast);
  put_be32 (p + 0x0c, (uint32_t) s->dpi);
  put_be32 (p + 0x10, 1);
  put_be32 (p + 0x14, 1);
  put_be32 (p + 0x18, 1);
  put_be32 (p + 0x1c, 1);
  put_be32 (p + 0x28, 8);
  /* bb_marvell packs the geometry in (y1, x1, y2, x2) order. */
  put_be32 (p + 0x40, (uint32_t) fixed_to_100in (s->tly));
  put_be32 (p + 0x44, (uint32_t) fixed_to_100in (s->tlx));
  put_be32 (p + 0x48, (uint32_t) fixed_to_100in (s->bry));
  put_be32 (p + 0x4c, (uint32_t) fixed_to_100in (s->brx));
  put_be32 (p + 0x50, s->settings[0x50 / 4]);
  put_be32 (p + 0x54, s->settings[0x54 / 4]);
  put_be32 (p + 0x58, s->settings[0x58 / 4]);
  put_be32 (p + 0x5c, s->settings[0x5c / 4]);
  put_be32 (p + 0x3c, mode == 3 ? 2u : 6u);
  put_be32 (p + 0x60, mode == 3 ? 1u : 0u);

  if (send_header (s, M_SET_SETTINGS, 100) != 0)
    return -1;
  if (usb_write_all (s, p, sizeof (p)) != 0)
    return -1;
  do
    {
      if (msg_recv (s, &h) != 0)
        return -1;
    }
  while (h.type != M_SET_SETTINGS);

  if (send_header (s, M_START, 0) != 0)
    return -1;
  do
    {
      if (msg_recv (s, &h) != 0)
        return -1;
    }
  while (h.type != M_START);

  while (s->remaining == 0)
    {
      if (msg_recv (s, &h) != 0)
        return -1;
    }
  return 0;
}

static void proto_end_scan (session_s *s, int io_error)
{
  marv_hdr_s h;

  if (!s->opened)
    return;

  if (!io_error && (s->pstate == 1 || s->pstate == 7))
    {
      if (send_header (s, M_END, 0) == 0)
        {
          for (;;)
            {
              if (msg_recv (s, &h) != 0)
                break;
              if (h.type == M_END || h.type == M_CANCELLED)
                break;
              if (h.type == M_DATA_HDR && s->remaining > 0)
                {
                  if (fetch_payload (s) != 0)
                    break;
                }
            }
        }
    }
  else
    {
      if (send_header (s, M_UNLOCK, 0) == 0)
        {
          for (;;)
            {
              if (msg_recv (s, &h) != 0)
                break;
              if (h.type == M_UNLOCK)
                break;
            }
        }
    }

  s->remaining = 0;
  s->pstate = 0;
  s->pstate2 = 0;
  s->pstate3 = 0;
  s->user_cancel = 0;
}

/* ------------------------------------------------------------- SANE API */

SANE_Status
sane_init (SANE_Int *version_code, SANE_Auth_Callback authorize)
{
  (void) authorize;
  if (version_code)
    *version_code = SANE_VERSION_CODE (SANE_CURRENT_MAJOR, SANE_CURRENT_MINOR,
                                      0);
  DBG_INIT ();
  libusb_init (NULL);
  return SANE_STATUS_GOOD;
}

void
sane_exit (void)
{
  device_s *d = devlist_head;
  while (d)
    {
      device_s *n = d->next;
      free (d);
      d = n;
    }
  devlist_head = NULL;
  free (sane_devlist);
  sane_devlist = NULL;
  libusb_exit (NULL);
}

SANE_Status
sane_get_devices (const SANE_Device ***device_list, SANE_Bool local_only)
{
  libusb_device **list = NULL;
  ssize_t cnt, i;
  int found = 0;
  device_s *d;

  (void) local_only;

  while (devlist_head)
    {
      d = devlist_head;
      devlist_head = d->next;
      free (d);
    }
  free (sane_devlist);
  sane_devlist = NULL;

  cnt = libusb_get_device_list (NULL, &list);
  if (cnt < 0)
    return SANE_STATUS_IO_ERROR;

  for (i = 0; i < cnt; i++)
    {
      struct libusb_device_descriptor desc;
      if (libusb_get_device_descriptor (list[i], &desc) != 0)
        continue;
      if (desc.idVendor != HP_VID || desc.idProduct != HP_PID)
        continue;
      d = calloc (1, sizeof (*d));
      if (!d)
        break;
      d->bus = libusb_get_bus_number (list[i]);
      d->address = libusb_get_device_address (list[i]);
      snprintf (d->name, sizeof (d->name), "hpm1136:%03d:%03d",
                d->bus, d->address);
      d->next = devlist_head;
      devlist_head = d;
      found++;
    }
  libusb_free_device_list (list, 1);

  sane_devlist = calloc ((size_t) found + 1, sizeof (*sane_devlist));
  if (!sane_devlist)
    return SANE_STATUS_NO_MEM;
  {
    int idx = 0;
    for (d = devlist_head; d; d = d->next)
      {
        SANE_Device *sd = calloc (1, sizeof (*sd));
        if (!sd)
          break;
        sd->name = strdup (d->name);
        sd->vendor = strdup ("Hewlett-Packard");
        sd->model = strdup ("LaserJet Professional M1136 MFP");
        sd->type = strdup ("multi-function peripheral");
        sane_devlist[idx++] = sd;
      }
  }

  if (device_list)
    *device_list = sane_devlist;
  return SANE_STATUS_GOOD;
}

static int find_scan_interface (libusb_device *dev, int *iface,
                                unsigned char *ep_in, unsigned char *ep_out)
{
  struct libusb_config_descriptor *cfg = NULL;
  int found = 0;

  if (libusb_get_config_descriptor (dev, 0, &cfg) != 0)
    return -1;

  for (int i = 0; i < cfg->bNumInterfaces && !found; i++)
    {
      const struct libusb_interface_descriptor *alt =
        &cfg->interface[i].altsetting[0];
      if (alt->bInterfaceClass == 0xff && alt->bInterfaceSubClass == 0xff &&
          alt->bInterfaceProtocol == 0xff)
        {
          unsigned char in = 0, out = 0;
          for (int e = 0; e < alt->bNumEndpoints; e++)
            {
              const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
              if ((ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) !=
                  LIBUSB_TRANSFER_TYPE_BULK)
                continue;
              if (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN)
                in = ep->bEndpointAddress;
              else
                out = ep->bEndpointAddress;
            }
          if (in && out)
            {
              *iface = alt->bInterfaceNumber;
              *ep_in = in;
              *ep_out = out;
              found = 1;
            }
        }
    }
  libusb_free_config_descriptor (cfg);
  return found ? 0 : -1;
}

SANE_Status
sane_open (SANE_String_Const name, SANE_Handle *handle)
{
  session_s *s;
  device_s *d;
  libusb_device **list = NULL;
  ssize_t cnt, i;
  libusb_device *target = NULL;

  if (!devlist_head)
    sane_get_devices (NULL, SANE_FALSE);

  for (d = devlist_head; d; d = d->next)
    if (!strcmp (d->name, name))
      break;
  if (!d)
    {
      DBG (1, "sane_open: unknown device '%s'\n", name);
      return SANE_STATUS_INVAL;
    }

  cnt = libusb_get_device_list (NULL, &list);
  if (cnt < 0)
    return SANE_STATUS_IO_ERROR;
  for (i = 0; i < cnt; i++)
    {
      if (libusb_get_bus_number (list[i]) == d->bus &&
          libusb_get_device_address (list[i]) == d->address)
        {
          target = list[i];
          break;
        }
    }
  if (!target)
    {
      libusb_free_device_list (list, 1);
      return SANE_STATUS_IO_ERROR;
    }

  s = calloc (1, sizeof (*s));
  if (!s)
    {
      libusb_free_device_list (list, 1);
      return SANE_STATUS_NO_MEM;
    }
  snprintf (s->name, sizeof (s->name), "%s", d->name);
  s->bus = d->bus;
  s->address = d->address;

  if (libusb_open (target, &s->usb) != 0)
    {
      libusb_free_device_list (list, 1);
      free (s);
      return SANE_STATUS_IO_ERROR;
    }
  libusb_free_device_list (list, 1);

  if (find_scan_interface (target, &s->iface, &s->ep_in, &s->ep_out) != 0)
    {
      DBG (1, "sane_open: no ff/ff/ff scan interface on %s\n", name);
      libusb_close (s->usb);
      free (s);
      return SANE_STATUS_UNSUPPORTED;
    }

  if (libusb_kernel_driver_active (s->usb, s->iface) == 1)
    libusb_detach_kernel_driver (s->usb, s->iface);
  if (libusb_claim_interface (s->usb, s->iface) != 0)
    {
      DBG (1, "sane_open: cannot claim interface %d\n", s->iface);
      libusb_close (s->usb);
      free (s);
      return SANE_STATUS_DEVICE_BUSY;
    }
  s->opened = 1;

  /* default options (same defaults as HPLIP's marvell.c) */
  s->mode = 1;       /* Lineart */
  s->dpi = 75;
  s->contrast = 6;
  s->max_w = (int) (215.9 * 65536.0);
  s->max_h = (int) (297.0 * 65536.0);
  s->tlx = s->tly = 0;
  s->brx = s->max_w;
  s->bry = s->max_h;

  if (proto_open (s) != 0)
    {
      DBG (1, "sane_open: protocol handshake failed\n");
      libusb_release_interface (s->usb, s->iface);
      libusb_close (s->usb);
      free (s);
      return SANE_STATUS_IO_ERROR;
    }

  *handle = s;
  return SANE_STATUS_GOOD;
}

void
sane_close (SANE_Handle h)
{
  session_s *s = (session_s *) h;
  int i;

  if (!s)
    return;
  if (s->scanning)
    proto_end_scan (s, 0);
  for (i = 0; i < MAX_PLANES; i++)
    free (s->plane[i].buf);
  free (s->raw);
  free (s->row);
  if (s->opened)
    {
      libusb_release_interface (s->usb, s->iface);
      libusb_close (s->usb);
    }
  free (s);
}

static const SANE_String_Const mode_list[] = {
  SANE_VALUE_SCAN_MODE_LINEART,
  SANE_VALUE_SCAN_MODE_GRAY,
  SANE_VALUE_SCAN_MODE_COLOR,
  NULL
};

static const SANE_String_Const source_list[] = {
  "Flatbed",
  NULL
};

static const SANE_Int resolution_list[] = {
  7, 75, 100, 150, 200, 300, 600, 1200
};

enum
{
  OPT_COUNT = 0,
  OPT_MODE,
  OPT_RESOLUTION,
  OPT_SOURCE,
  OPT_CONTRAST,
  OPT_TL_X,
  OPT_TL_Y,
  OPT_BR_X,
  OPT_BR_Y,
  OPT_NUM
};

const SANE_Option_Descriptor *
sane_get_option_descriptor (SANE_Handle h, SANE_Int option)
{
  session_s *s = (session_s *) h;
  static SANE_Option_Descriptor opt[OPT_NUM];
  static int init_done = 0;
  static SANE_Range contrast_range = { 1, 11, 0 };
  static SANE_Range x_range, y_range;

  if (option < 0 || option >= OPT_NUM)
    return NULL;

  if (!init_done)
    {
      memset (opt, 0, sizeof (opt));

      opt[OPT_COUNT].name = "option-cnt";
      opt[OPT_COUNT].title = SANE_TITLE_NUM_OPTIONS;
      opt[OPT_COUNT].desc = SANE_DESC_NUM_OPTIONS;
      opt[OPT_COUNT].type = SANE_TYPE_INT;
      opt[OPT_COUNT].cap = SANE_CAP_SOFT_DETECT;
      opt[OPT_COUNT].size = sizeof (SANE_Int);

      opt[OPT_MODE].name = SANE_NAME_SCAN_MODE;
      opt[OPT_MODE].title = SANE_TITLE_SCAN_MODE;
      opt[OPT_MODE].desc = SANE_DESC_SCAN_MODE;
      opt[OPT_MODE].type = SANE_TYPE_STRING;
      opt[OPT_MODE].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_MODE].size = 32;
      opt[OPT_MODE].constraint_type = SANE_CONSTRAINT_STRING_LIST;
      opt[OPT_MODE].constraint.string_list = mode_list;

      opt[OPT_RESOLUTION].name = SANE_NAME_SCAN_RESOLUTION;
      opt[OPT_RESOLUTION].title = SANE_TITLE_SCAN_RESOLUTION;
      opt[OPT_RESOLUTION].desc = SANE_DESC_SCAN_RESOLUTION;
      opt[OPT_RESOLUTION].type = SANE_TYPE_INT;
      opt[OPT_RESOLUTION].unit = SANE_UNIT_DPI;
      opt[OPT_RESOLUTION].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_RESOLUTION].size = sizeof (SANE_Int);
      opt[OPT_RESOLUTION].constraint_type = SANE_CONSTRAINT_WORD_LIST;
      opt[OPT_RESOLUTION].constraint.word_list = resolution_list;

      opt[OPT_SOURCE].name = SANE_NAME_SCAN_SOURCE;
      opt[OPT_SOURCE].title = SANE_TITLE_SCAN_SOURCE;
      opt[OPT_SOURCE].desc = SANE_DESC_SCAN_SOURCE;
      opt[OPT_SOURCE].type = SANE_TYPE_STRING;
      opt[OPT_SOURCE].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_SOURCE].size = 32;
      opt[OPT_SOURCE].constraint_type = SANE_CONSTRAINT_STRING_LIST;
      opt[OPT_SOURCE].constraint.string_list = source_list;

      opt[OPT_CONTRAST].name = "contrast";
      opt[OPT_CONTRAST].title = "Contrast";
      opt[OPT_CONTRAST].desc = "Contrast (1-11)";
      opt[OPT_CONTRAST].type = SANE_TYPE_INT;
      opt[OPT_CONTRAST].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT |
                              SANE_CAP_ADVANCED;
      opt[OPT_CONTRAST].size = sizeof (SANE_Int);
      opt[OPT_CONTRAST].constraint_type = SANE_CONSTRAINT_RANGE;
      opt[OPT_CONTRAST].constraint.range = &contrast_range;

      opt[OPT_TL_X].name = SANE_NAME_SCAN_TL_X;
      opt[OPT_TL_X].title = SANE_TITLE_SCAN_TL_X;
      opt[OPT_TL_X].desc = SANE_DESC_SCAN_TL_X;
      opt[OPT_TL_X].type = SANE_TYPE_FIXED;
      opt[OPT_TL_X].unit = SANE_UNIT_MM;
      opt[OPT_TL_X].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_TL_X].size = sizeof (SANE_Fixed);
      opt[OPT_TL_X].constraint_type = SANE_CONSTRAINT_RANGE;
      opt[OPT_TL_X].constraint.range = &x_range;

      opt[OPT_TL_Y].name = SANE_NAME_SCAN_TL_Y;
      opt[OPT_TL_Y].title = SANE_TITLE_SCAN_TL_Y;
      opt[OPT_TL_Y].desc = SANE_DESC_SCAN_TL_Y;
      opt[OPT_TL_Y].type = SANE_TYPE_FIXED;
      opt[OPT_TL_Y].unit = SANE_UNIT_MM;
      opt[OPT_TL_Y].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_TL_Y].size = sizeof (SANE_Fixed);
      opt[OPT_TL_Y].constraint_type = SANE_CONSTRAINT_RANGE;
      opt[OPT_TL_Y].constraint.range = &y_range;

      opt[OPT_BR_X].name = SANE_NAME_SCAN_BR_X;
      opt[OPT_BR_X].title = SANE_TITLE_SCAN_BR_X;
      opt[OPT_BR_X].desc = SANE_DESC_SCAN_BR_X;
      opt[OPT_BR_X].type = SANE_TYPE_FIXED;
      opt[OPT_BR_X].unit = SANE_UNIT_MM;
      opt[OPT_BR_X].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_BR_X].size = sizeof (SANE_Fixed);
      opt[OPT_BR_X].constraint_type = SANE_CONSTRAINT_RANGE;
      opt[OPT_BR_X].constraint.range = &x_range;

      opt[OPT_BR_Y].name = SANE_NAME_SCAN_BR_Y;
      opt[OPT_BR_Y].title = SANE_TITLE_SCAN_BR_Y;
      opt[OPT_BR_Y].desc = SANE_DESC_SCAN_BR_Y;
      opt[OPT_BR_Y].type = SANE_TYPE_FIXED;
      opt[OPT_BR_Y].unit = SANE_UNIT_MM;
      opt[OPT_BR_Y].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
      opt[OPT_BR_Y].size = sizeof (SANE_Fixed);
      opt[OPT_BR_Y].constraint_type = SANE_CONSTRAINT_RANGE;
      opt[OPT_BR_Y].constraint.range = &y_range;

      init_done = 1;
    }

  /* geometry ranges depend on the current session */
  x_range.min = 0;
  x_range.max = s->max_w;
  x_range.quant = 0;
  y_range.min = 0;
  y_range.max = s->max_h;
  y_range.quant = 0;

  return &opt[option];
}

SANE_Status
sane_control_option (SANE_Handle h, SANE_Int option, SANE_Action action,
                     void *value, SANE_Int *info)
{
  session_s *s = (session_s *) h;
  SANE_Int *iv = (SANE_Int *) value;
  int set_info = 0;

  if (info)
    *info = 0;

  if (action == SANE_ACTION_SET_AUTO)
    {
      switch (option)
        {
        case OPT_MODE:
          s->mode = 1;
          set_info |= SANE_INFO_RELOAD_PARAMS | SANE_INFO_RELOAD_OPTIONS;
          break;
        case OPT_RESOLUTION:
          s->dpi = 75;
          set_info |= SANE_INFO_RELOAD_PARAMS;
          break;
        case OPT_SOURCE:
          break;
        case OPT_CONTRAST:
          s->contrast = 6;
          break;
        case OPT_TL_X:
          s->tlx = 0;
          set_info |= SANE_INFO_RELOAD_PARAMS;
          break;
        case OPT_TL_Y:
          s->tly = 0;
          set_info |= SANE_INFO_RELOAD_PARAMS;
          break;
        case OPT_BR_X:
          s->brx = s->max_w;
          set_info |= SANE_INFO_RELOAD_PARAMS;
          break;
        case OPT_BR_Y:
          s->bry = s->max_h;
          set_info |= SANE_INFO_RELOAD_PARAMS;
          break;
        default:
          return SANE_STATUS_INVAL;
        }
      if (info)
        *info = set_info;
      return SANE_STATUS_GOOD;
    }

  switch (option)
    {
    case OPT_COUNT:
      if (action == SANE_ACTION_GET_VALUE)
        {
          *iv = OPT_NUM;
          return SANE_STATUS_GOOD;
        }
      return SANE_STATUS_INVAL;

    case OPT_MODE:
      if (action == SANE_ACTION_GET_VALUE)
        {
          strcpy ((char *) value, mode_list[s->mode - 1]);
          return SANE_STATUS_GOOD;
        }
      for (int i = 0; i < 3; i++)
        if (!strcasecmp ((char *) value, mode_list[i]))
          {
            s->mode = i + 1;
            if (info)
              *info = SANE_INFO_RELOAD_PARAMS | SANE_INFO_RELOAD_OPTIONS;
            return SANE_STATUS_GOOD;
          }
      return SANE_STATUS_INVAL;

    case OPT_RESOLUTION:
      if (action == SANE_ACTION_GET_VALUE)
        {
          *iv = s->dpi;
          return SANE_STATUS_GOOD;
        }
      for (unsigned int i = 1; i <= (unsigned int) resolution_list[0]; i++)
        if (resolution_list[i] == *iv)
          {
            s->dpi = *iv;
            if (info)
              *info = SANE_INFO_RELOAD_PARAMS;
            return SANE_STATUS_GOOD;
          }
      s->dpi = resolution_list[1];
      if (info)
        *info = SANE_INFO_RELOAD_PARAMS;
      return SANE_STATUS_GOOD;

    case OPT_SOURCE:
      if (action == SANE_ACTION_GET_VALUE)
        {
          strcpy ((char *) value, "Flatbed");
          return SANE_STATUS_GOOD;
        }
      if (!strcasecmp ((char *) value, "Flatbed"))
        return SANE_STATUS_GOOD;
      return SANE_STATUS_INVAL;

    case OPT_CONTRAST:
      if (action == SANE_ACTION_GET_VALUE)
        {
          *iv = s->contrast;
          return SANE_STATUS_GOOD;
        }
      if (*iv >= 1 && *iv <= 11)
        s->contrast = *iv;
      else
        s->contrast = 6;
      return SANE_STATUS_GOOD;

    case OPT_TL_X:
    case OPT_TL_Y:
    case OPT_BR_X:
    case OPT_BR_Y:
      {
        SANE_Fixed v = *(SANE_Fixed *) value;
        int max = (option == OPT_TL_X || option == OPT_BR_X) ? s->max_w
                                                              : s->max_h;
        if (action == SANE_ACTION_GET_VALUE)
          {
            switch (option)
              {
              case OPT_TL_X: *(SANE_Fixed *) value = s->tlx; break;
              case OPT_TL_Y: *(SANE_Fixed *) value = s->tly; break;
              case OPT_BR_X: *(SANE_Fixed *) value = s->brx; break;
              case OPT_BR_Y: *(SANE_Fixed *) value = s->bry; break;
              }
            return SANE_STATUS_GOOD;
          }
        if (v < 0)
          v = 0;
        if (v > max)
          v = max;
        switch (option)
          {
          case OPT_TL_X: s->tlx = v; break;
          case OPT_TL_Y: s->tly = v; break;
          case OPT_BR_X: s->brx = v; break;
          case OPT_BR_Y: s->bry = v; break;
          }
        if (info)
          *info = SANE_INFO_RELOAD_PARAMS;
        return SANE_STATUS_GOOD;
      }

    default:
      return SANE_STATUS_INVAL;
    }
}

static void compute_params (session_s *s, SANE_Parameters *params)
{
  int w = px_from_fixed (s->brx - s->tlx, s->dpi);
  int h = px_from_fixed (s->bry - s->tly, s->dpi);
  if (w < 1)
    w = 1;
  if (h < 1)
    h = 1;
  if (s->scanning && s->dh[4] > 0)
    w = (int) s->dh[4];

  params->last_frame = SANE_TRUE;
  if (s->mode == 3)
    {
      params->format = SANE_FRAME_RGB;
      params->depth = 8;
      params->bytes_per_line = w * 3;
    }
  else if (s->mode == 2)
    {
      params->format = SANE_FRAME_GRAY;
      params->depth = 8;
      params->bytes_per_line = w;
    }
  else
    {
      params->format = SANE_FRAME_GRAY;
      params->depth = 1;
      params->bytes_per_line = (w + 7) / 8;
    }
  params->pixels_per_line = w;
  params->lines = h;
}

SANE_Status
sane_get_parameters (SANE_Handle h, SANE_Parameters *params)
{
  compute_params ((session_s *) h, params);
  return SANE_STATUS_GOOD;
}

static int ensure_row (session_s *s, size_t need)
{
  if (need > s->row_cap)
    {
      size_t ncap = s->row_cap ? s->row_cap : 65536;
      uint8_t *nb;
      while (ncap < need)
        ncap *= 2;
      nb = realloc (s->row, ncap);
      if (!nb)
        return -1;
      s->row = nb;
      s->row_cap = ncap;
    }
  return 0;
}

static size_t pack_lineart (const uint8_t *gray, int w, uint8_t *out)
{
  size_t n = (size_t) (w + 7) / 8;
  memset (out, 0, n);
  for (int i = 0; i < w; i++)
    if (gray[i] < 128)
      out[i >> 3] |= (uint8_t) (0x80 >> (i & 7));
  return n;
}

SANE_Status
sane_start (SANE_Handle h)
{
  session_s *s = (session_s *) h;
  SANE_Parameters p;

  if (s->scanning)
    {
      proto_end_scan (s, 0);
      s->scanning = 0;
    }
  if (s->brx <= s->tlx || s->bry <= s->tly)
    return SANE_STATUS_INVAL;

  compute_params (s, &p);
  s->target_rows = p.lines;
  s->rows_done = 0;
  s->row_len = 0;
  s->row_pos = 0;
  s->row_width = p.pixels_per_line;

  if (proto_start (s) != 0)
    {
      proto_end_scan (s, 1);
      return SANE_STATUS_IO_ERROR;
    }
  s->scanning = 1;
  return SANE_STATUS_GOOD;
}

SANE_Status
sane_read (SANE_Handle h, SANE_Byte *buf, SANE_Int maxlen, SANE_Int *length)
{
  session_s *s = (session_s *) h;
  size_t copied = 0;

  *length = 0;
  if (!s || !s->scanning)
    return SANE_STATUS_INVAL;

  while (maxlen > 0)
    {
      if (s->row_pos < s->row_len)
        {
          size_t avail = s->row_len - s->row_pos;
          size_t take = avail > (size_t) maxlen ? (size_t) maxlen : avail;
          memcpy (buf + copied, s->row + s->row_pos, take);
          s->row_pos += take;
          copied += take;
          maxlen -= (SANE_Int) take;
          continue;
        }

      if (s->rows_done >= s->target_rows)
        {
          *length = (SANE_Int) copied;
          return SANE_STATUS_EOF;
        }

      {
        int n = next_raw_row (s);
        if (n < 0)
          {
            s->scanning = 0;
            proto_end_scan (s, 1);
            *length = (SANE_Int) copied;
            return SANE_STATUS_IO_ERROR;
          }
        if (n == 0)
          {
            /* Device signalled end before all rows: report EOF cleanly. */
            *length = (SANE_Int) copied;
            return SANE_STATUS_EOF;
          }

        if (s->mode == 1)
          {
            /* Lineart: device gives 8-bit gray, pack (MSB first, 1=black). */
            size_t need = (size_t) (n + 7) / 8;
            if (ensure_row (s, need) != 0)
              {
                *length = (SANE_Int) copied;
                return SANE_STATUS_NO_MEM;
              }
            s->row_len = pack_lineart (s->raw, n, s->row);
          }
        else
          {
            if (ensure_row (s, (size_t) n) != 0)
              {
                *length = (SANE_Int) copied;
                return SANE_STATUS_NO_MEM;
              }
            memcpy (s->row, s->raw, (size_t) n);
            s->row_len = (size_t) n;
          }
        s->row_pos = 0;
        s->row_width = (int) s->dh[4];
        s->rows_done++;
      }
    }

  *length = (SANE_Int) copied;
  return copied ? SANE_STATUS_GOOD : SANE_STATUS_GOOD;
}

void
sane_cancel (SANE_Handle h)
{
  session_s *s = (session_s *) h;
  if (!s)
    return;
  if (s->scanning)
    proto_end_scan (s, 0);
  s->scanning = 0;
  s->row_len = 0;
  s->row_pos = 0;
  plane_reset (s);
}

SANE_Status
sane_set_io_mode (SANE_Handle h, SANE_Bool nb)
{
  (void) h;
  (void) nb;
  return SANE_STATUS_UNSUPPORTED;
}

SANE_Status
sane_get_select_fd (SANE_Handle h, SANE_Int *fd)
{
  (void) h;
  (void) fd;
  return SANE_STATUS_UNSUPPORTED;
}
