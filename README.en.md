# Martis Print

[简体中文](README.md) ｜ **English**

Turns a USB-only legacy printer into a wireless print **and** scan server that
phones and PCs can use directly. It runs on OpenWrt, is configured through LuCI,
and speaks nothing but standard protocols — **IPP / AirPrint** and **eSCL** — so
clients need no dedicated app, driver or vendor tool.

> Intro video (Bilibili): <https://www.bilibili.com/video/BV1Wx2xz5E5n>

> The project takes its name from the author's handle, **Martis**. What it does
> is small: make a USB-only printer speak the protocols that today's phones and
> PCs already know.

Tested Hardware:
|Device|Model|Spec|
|----|----|---|
|MIPSLE|Xiaomi R3G|Mediatek MT7621AT 880MHz Dual Core,256MB RAM,128MB Flash，USB 3.0|
|X86-64|HP t420 thin Client|AMD GX-209JA 1GHz Dual Core,2GB RAM,8GB USB Flash,USB2.0|
|Printer|HP LaserJet M1005|Laser,Monochrome,MFP,USB,Host-Rendered|
|Printer|HP LaserJet Professional M1136 MFP|Laser,Monochrome,MFP,USB,Host-Rendered (hardware provided by @伟大的博弈)|

## At a glance

| Capability | Protocol / port | Clients |
|---|---|---|
| Wireless printing | IPP / AirPrint · TCP **631** | Native print dialogs on iOS, macOS, Windows, Android |
| Driverless raster printing | IPP · PWG Raster (`image/pwg-raster`) / Apple URF (`image/urf`) | Windows IPP class driver, macOS / iOS AirPrint |
| Raw printing | Raw (JetDirect) · TCP **9100** | Legacy drivers, `nc`, scripts |
| Wireless scanning | eSCL / AirScan · TCP **8090** | NAPS2, Mopria Scan, iOS Files / Notes |
| Status & consumables | HTTP REST + LuCI | Browser |
| Discovery | mDNS / DNS-SD (`_ipp._tcp`, `_uscan._tcp`) | Shows up automatically, no IP to type |

## Features

### Printing

- **Input formats**: PDF, PostScript, JPEG, plus the driverless rasters
  **PWG Raster** (`image/pwg-raster`, PWG 5102.4 — Windows IPP class driver /
  Mopria) and **Apple URF** (`image/urf` — macOS / iOS AirPrint);
  `application/octet-stream` is recognised by magic bytes. Bytes nothing
  recognises are refused with `0x040a` and saved to `/tmp/martis-unknown.bin`;
  only `print.mode=raw`, or `ipp.accept_unknown=1` with the client listed in
  `ipp.accept_unknown_ips` (off by default, special environments), passes
  them straight to the printer.
  PWG / URF are decoded
  server-side to PBM and handed straight to the encoder stage **without
  Ghostscript** (details in Known limitations #7).
- **29 printer types.** `print.type` describes what the **attached printer**
  understands, not what clients send; clients always send PDF or PS and the
  server converts.
  - **20 host-based types** — the printer has no page description language, so
    the host rasterises each page and wraps it in the vendor's private stream:
    18 dialect entries across 9 foo2 encoders, plus SpliX (SPL) and brlaser
    (Brother HBP/GDI).
  - **6 standard languages** — PCL5, PCL5c, PCL5e, PCL XL, PCL XL colour and
    PostScript, all written directly by Ghostscript from `printserver-gs` with
    **no encoder package at all**.
  - **3 native drivers** — Brother HL-1250, HL-1240, and a `legacy` entry
    covering 19 older engines (dot-matrix, 1990s inkjets, old lasers).
- **`print.type=auto` (default)** reads the printer's IEEE 1284 device ID and
  picks from its `CMD` field. Host-based models (the M1005 family)
  **short-circuit to `xqx` before CMD is even looked at** — their firmware
  claims PCL while being unable to print a PCL file, so trusting CMD there
  means blank pages. Samsung's mono SCX line gets the same treatment, except
  the answer is `spl`. Everything else follows PCL XL > PCL5e > PCL5 >
  PostScript, and an uninformative ID keeps `xqx`, so existing installs do not
  change behaviour on upgrade.
- **Printable-area rendering** (`print.margin`, **5 mm on every edge** by
  default). A laser engine grips the sheet and pulls it past the transfer
  point, so the outermost millimetres never get toner. Measured on the M1005:
  a page fitted exactly to the sheet edge **lost 5 mm at the bottom and kept a
  5 mm white band at the top** — the image lands about 5 mm low. gs now draws
  into the printable area and `-dFitPage` fits the page inside it, so an A2 or a
  phone-landscape PDF lands **whole**; the price is a page ~5 % smaller (A4's
  210×297 mm becomes 200×287 mm, the same ballpark as a CUPS driver). `"0"`
  restores full-sheet 1:1 output (byte-identical to the old behaviour for A4 on
  A4), for printers that really do print edge to edge.
- **Page-parallel preprocessing.** While gs renders page N, several encoder
  processes handle the earlier pages on other cores, and the pages are
  reassembled into one in-order job. Measured on MT7621: 24 text pages
  **41.65 s → 25.19 s**, output **byte-identical**. The worker count follows the
  number of physical cores (SMT siblings are not counted twice) and is capped by
  free RAM and `/tmp` headroom; `-T` or `print.workers` overrides it, `1`
  restores the single-process pipeline.
- **Works without any encoder package.** `martis-print` does not depend on
  `printserver-foo2`: a PCL / PostScript printer runs with `martis-print` plus
  `printserver-gs` alone. The LuCI dropdown lists only the types whose driver is
  installed (30 entries fully installed, 7 with no driver package), and a
  saved-but-unavailable type stays in the list greyed out rather than being
  dropped — otherwise the next save would silently rewrite the user's config.

### Scanning (optional)

- Standard **eSCL / AirScan** with mDNS advertisement; NAPS2 and Mopria find it
  without an IP address.
- SANE backends are chosen per scanner model; **the UI package binds no
  backend**, and a box without `libsane` still prints.
- Scanning resets the USB device; `usb_guard` re-binds the print driver
  afterwards, otherwise one scan would leave printing dead until replugged.

### UI and consumables

- The UI is **English-based**, with Chinese in a separate language package
  (`luci-i18n-martis-print-zh-cn`). `scripts/check-i18n.sh` fails CI if
  `luasrc/` contains a single non-ASCII byte.
- Consumables go through a **pluggable backend layer** (`consumables.h`:
  `probe()` + `collect()`). "No counting chip" is the **uniform default**: the
  M1005, most pre-2008 small lasers, ink-tank printers, dot-matrix and label
  printers all report "this printer does not expose consumable levels" instead
  of inventing a number.

## Supported printer types (29)

| `print.type` | Printers | Pipeline |
|---|---|---|
| `xqx` | HP LaserJet M1005 / M1120 / M1132 / M1136, P1005–P2014, M1212nf | `pbmraw` → `foo2xqx` |
| `zjs` / `zjs-z1` / `zjs-z2` | LJ 1000/1005 + magicolor 2200–2430 · LJ 1018–1022 · LJ Pro P1102–P1606 | `pbmraw` → `foo2zjs -z0/-z1/-z2` |
| `zjs-z3` | LJ Pro CP1025nw (colour) | `bitcmyk` → `foo2zjs -z3` |
| `hp` | Color LaserJet 1600 / 2600n / CP1215 | `bitcmyk` → `foo2hp` |
| `qpdl` / `-z1` / `-z2` / `-z3` | Samsung CLP-300 / 600 / 310–610 / 365–620, CLX-2160–3175, Phaser 6110 | `bitcmyk` → `foo2qpdl -zN` |
| `lava` / `-z1` / `-z2` | KM magicolor 2490–2530 / 2480 / 1600–4690, Oki C110, Phaser 6115–6121 | `bitcmyk` → `foo2lava -zN` |
| `slx` | Lexmark C500 | `bitcmyk` → `foo2slx` |
| `hbpl2` | Dell 1355 / C1765, Epson AcuLaser, Fuji Xerox DocuPrint, Xerox 3045/6015 | `bitcmyk` → `foo2hbpl2` |
| `hiperc` | Oki C301–C5800, Olivetti d-Color P160W | `bitcmyk` → `foo2hiperc` |
| `oak` / `oak-z1` | HP Color LaserJet 1500 / Kyocera KM-1635, KM-2035 (rotated 90°) | `bitcmyk` → `foo2oak` |
| `spl` | Samsung SCX-4321 / 4321NS / 4521 / 4521HS, SCX-4200 / 4216F / 4500 | `pbmraw` → `pbm2raster` → `rastertoqpdl` |
| `brlaser` | Brother HL-2130 / 2140 / 2220 / 2230 / 2240 / 2260 | `pbmraw` → `rastertobrlaser` |
| `pcl5` | LaserJet III era (300 dpi ceiling) | `ljet3` (UEL prepended) |
| `pcl5e` | LaserJet 4 and later | `ljet4` |
| `pcl5c` | Colour PCL5 (Color LaserJet 5) | `cljet5pr` |
| `pcl6` | PCL XL mono (e.g. P4515x) | `pxlmono` (own UEL + PJL) |
| `pcl6c` | PCL XL colour | `pxlcolor` |
| `ps` | PostScript printers | `ps2write` (PS input passed through) |
| `hl1250` | Brother HL-1050 / 1070 / 1250 / 1270N | `hl1250` (forced 1200×600) |
| `hl1240` | Brother HL-1030 / 1240 | `hl1240` (forced 600×600) |
| `legacy` | 19 engines: ESC/P, ESC/P 2, IBM ProPrinter, OKI MicroLine, 1990s DeskJet / BJC / Stylus, HL-720/730, Lexmark 3200 | the gs device named by `print.legacy_dev` (grid **forced** per device) |

Details that bite in practice:

- The `-zN` suffix is **a protocol dialect, not decoration**. The same encoder
  speaks a different dialect to each model series; the wrong one prints garbage
  or blank pages.
- `ljet3` / `ljet4` / `cljet5pr` only emit `ESC E`, so the daemon prepends the
  UEL itself; `pxlmono` / `pxlcolor` **already** emit their own UEL + PJL and
  must not get a second one.
- `legacy` grids are **forced**, not advisory: a wrong raster grid prints a
  sheared or half-height page rather than a slightly soft one. The model table
  is `/usr/share/martis-print/legacy/devices.tsv`, read by both the daemon and
  the LuCI dropdown.
- **Colour is a separate axis** (`print.color=auto|1|0`), because a type name
  cannot express dialect *and* colour (`qpdl` covers the colour CLP-300 and the
  mono CLX-3160 alike). `auto` follows the model the printer reports; colour jobs
  render with `bitcmyk` and the encoder also gets `-c` (the CMYK stream has no
  header) and `-g WxH` (it carries no page geometry).

## Packages (11)

| Package | Role | Needed |
|---|---|---|
| `martis-print` **1.0.0-6** | The daemon: IPP:631 + Raw:9100 + status / consumables + service orchestration + type detection + test print | yes |
| `printserver-gs` **10.05.1-8** | Ghostscript 10.05.1, built in-tree with built-in fonts and CMaps (36 devices); needed for PDF / PS / JPEG rendering and PCL/PS output | as needed |
| `luci-app-martis-print` **1.0.0-10** | LuCI app: toggles, status, consumables, printer type, test print, test scan | recommended |
| `luci-i18n-martis-print-zh-cn` **261224.47222** | Chinese language pack. Without it the UI is English | optional |
| `printserver-foo2` **20201003-3** | The foo2zjs family: 9 encoders covering 18 host-based dialects | as needed |
| `printserver-spl` **2.0.2-7** | SpliX (`rastertoqpdl`) + 4 PPDs, for Samsung SPL models | as needed |
| `printserver-brlaser` **20230221-2** | brlaser (`rastertobrlaser`), Brother HBP/GDI models | as needed |
| `airsane` **2026-01-01-3** | eSCL / AirScan scan server (SANE frontend) | optional |
| `printscan` **1.0.0-6** | One-shot scan → BMP CLI behind the LuCI test-scan button | optional |
| `sane-backend-hpljm1005` **1.4.0-2** | SANE backend for the **M1005 / M1120 scan head only** | optional |
| `sane-backend-hpm1136` **0.1.0-2** | SANE backend for the **M1136 / M1132 scan head** (Marvell platform; needs `libsane` + `libusb-1.0`) | optional |

> **Ghostscript is not required.** Both driverless raster paths (PWG Raster and
> Apple URF) decode and encode server-side, and `print.mode=raw` passes bytes
> through — none of them touches gs, so they remain advertised and printable on
> a box with no Ghostscript at all (see Known limitations #7). `printserver-gs`
> is only needed to render PDF / PostScript / JPEG into PCL / PS or raster;
> without it those jobs are refused explicitly (`0x040a` + log) rather than
> feeding the processor to the printer.
>
> **Scanning is optional, and the UI package does not depend on it.** Making the
> scan backends a dependency would put an HP-only SANE backend plus
> libsane / libjpeg / libpng on every box — pointless for users whose printer is
> a PCL laser or a Canon inkjet, and the printer at the far end is not
> necessarily an M1005. The UI package depends on `martis-print` alone and
> reports the scan stack as "not installed (optional)", naming the missing piece.
>
> **Why two naming schemes.** The product is `martis-print`, and every runtime
> path follows it: `/etc/config/martis-print`, `/etc/init.d/martis-print`,
> `/usr/bin/martis-print`, `/var/run/martis-print/`,
> `/usr/share/martis-print/`, `/etc/avahi/services/martis-print-ipp.service`,
> and the LuCI page `/admin/services/martis-print`. The four driver packages
> keep the `printserver-*` prefix: they wrap third-party projects
> (Ghostscript / foo2zjs / SpliX / brlaser), and what is named is the driver,
> not the product.

## Deployment

```sh
opkg update
opkg install martis-print luci-app-martis-print luci-i18n-martis-print-zh-cn

# Ghostscript for PDF / PS / JPEG rendering; skip it for PWG/URF-only use
opkg install printserver-gs

# scanning, only if you need it (pick the backend for your scanner)
opkg install airsane printscan sane-backend-hpljm1005

/etc/init.d/martis-print enable
/etc/init.d/martis-print start
```

Open **LuCI → Services → Martis**. Phones see the device in their print and
scan sheets with no IP address to enter.

For a fresh firmware, see **`全新OpenWrt部署包清单.md`**: **61 packages** in
total (10 from this feed + 51 dependencies), **17.31 MB** installed, of which
Ghostscript is 11.11 MB. `printserver-gs` is an as-needed item: deployments that
only use PWG Raster / URF driverless raster or raw passthrough can skip it and
save those 11.11 MB.

> Both `martis-print` and `airsane` depend on `avahi-daemon` (provided by
> `avahi-dbus-daemon` on Kwrt): the `_ipp._tcp` / `_uscan._tcp` records are
> published by avahi, not by the daemons themselves. Without it every port is
> open but nothing appears in the client's device list.

### Common settings (`/etc/config/martis-print`)

| Option | Default | Meaning |
|---|---|---|
| `print.type` | `auto` | What the printer understands — see the table above |
| `print.color` | `auto` | Colour axis: `auto` / `1` / `0` |
| `print.resolution` | `600x600` | Render resolution; `ljet3` / `cljet5pr` are clamped to 300 dpi |
| `print.paper` | `A4` | Paper in the tray |
| `print.margin` | `5` | Printable-area margin per edge, mm: `"5"`, `"5,8"` (x, y), `"0"` = full sheet |
| `print.mode` | `auto` | `auto` decides per job; `raw` passes through; `xqx` always renders first (labelled "host rendering" in the UI) |
| `print.workers` | `0` | Parallel encoders: `0` auto, `1` serial |
| `print.spl_ppd` | empty (i.e. `scx4521f.ppd`) | `spl` only — the model dialect |
| `print.legacy_dev` | `epson` | `legacy` only — gs device and raster grid |
| `ipp.name` | `Martis Print` | Name shown in the AirPrint / Mopria print dialog |
| `ipp.model` | `HP LaserJet M1005` | Model advertised to clients — change it when you swap printers |
| `ipp.uuid` | empty | Empty derives a stable UUID from the LAN MAC |
| `ipp.accept_unknown` | `0` | Accept IPP documents of an unrecognised format and pass them straight to the printer; special environments only (e.g. a legacy driver that can only use IPP and sends HP QXQ), and only for clients listed in `ipp.accept_unknown_ips`. No effect with `print.mode=xqx` |
| `ipp.accept_unknown_ips` | empty | Whitelist for the above: comma- or space-separated IPv4/IPv6 addresses or CIDR (e.g. `192.168.1.50, 192.168.1.0/24`); empty allows nobody; does not affect normal IPP printing |
| `main.usb_guard` | `1` | Re-binds usblp after a scan — **do not turn off** |

## Known limitations

1. **JPEG input is wrapped into a one-page PDF.** A photo from the album
   (`image/jpeg`) is wrapped in a one-page PDF (a `/DCTDecode` image with the
   EXIF orientation applied and the page fitted and centred) before Ghostscript
   sees it — the same route a photo embedded in a PDF takes, so colour and
   orientation come out right. Two exceptions: with `print.render` off a JPEG
   job is refused with a message, and the raw port 9100 still passes bytes
   through verbatim (that port is for printer-native streams and does not
   inspect the format).
2. **`orientation-requested` is ignored.** Content is never lost (`-dFitPage`
   scales and rotates as needed), but the requested orientation is not
   guaranteed.
3. **Only `document-format` and `job-name` are parsed.** `media`, `copies` and
   friends are ignored; paper comes from `print.paper` in UCI.
4. **Some IPP attributes are hard-coded** (`printer-device-id`, `usb_MFG`,
   `Color=F`, and `print-color-mode-supported` always monochrome). Read
   `printer-make-and-model` for the model and `color-supported` for colour.
5. **Failed jobs still report `job-state=9`.** At the IPP layer that only means
   the pipeline finished; the real outcome is `failed` / `last_error` in
   `status.json`. `printer-state` is likewise optimistic and returns idle with
   no printer attached.
6. **Scanning and printing share the USB bus**, so printing is more likely to
   fail while a scan runs. Physical margins also vary by ±2 mm from sheet
   feeding — which is why `print.margin` defaults to 5 mm rather than 3 mm.
7. **Driverless raster printing supports PWG Raster and Apple URF; XPS is not
   supported.** Microsoft's IPP class driver sends
   `image/pwg-raster` (the raster format Mopria / IPP Everywhere mandate);
   macOS and iOS over AirPrint send `image/urf` (Apple Raster). Both are decoded
   into multi-page PBM and handed to the same encoder stage:
   - **PWG Raster** (PWG 5102.4): `RaS2` appears once at the start of the file;
     each page is a fixed 1796-byte big-endian header (fixed offsets, no
     version/compression field) plus rows in the "modified PackBits" encoding —
     a repeat byte per row group, runs counted in bytes-per-pixel units, and
     `0x80` meaning "rest of the line is white" with no pixel after it.
     `black_1` (1bpp), `sgray_8` and `srgb_8` supported, multi-page.
   - **URF**: `UNIRAST` header plus a 32-byte page header that carries its own
     dpi; **inverted PackBits** (small control bytes repeat, large ones copy),
     runs counted in **pixels** rather than bytes, and a per-row repeat byte;
     `0x80` likewise ends the line white. Only `W8` (8bpp grey) and `SRGB24`
     (24bpp sRGB) are accepted, dithered to 1bpp with an 8x8 Bayer matrix.

   XPS packages (`application/vnd.ms-xpsdocument`) are not decoded: that needs
   MuPDF (38 MB stripped) or libgxps plus five extra packages, neither of which
   belongs on a small flash. Those are answered with `0x040a` and a sample is
   saved under `/tmp/martis-*.xps` instead of being pushed at the printer.
   **Neither raster path touches Ghostscript**, so with re-rendering switched off
   (`print.render=0`) or no gs installed at all they are the only formats that
   are both advertised and printable; only `print.mode=raw` drops them too,
   because that removes the encoder stage. Raster is 1bpp monochrome, so a
   `print.color=1` device prints black and white on this path.
   **That is also what lets a gs-less device serve Apple hardware**: once
   `image/urf` is advertised, a Mac sends raster instead of PDF.
   **On this path the paper size comes from the client**, not from
   `print.paper` or `print.margin`: the client rasterises whatever paper it has
   selected and the device prints it as-is. So the server advertises
   **only the configured sheet** (`print.paper`) through `media-supported`,
   `media-size-supported`, `media-col-database`, `media-col-default` and
   `media-col-ready`, plus `media-*-margin-supported = 0`. Listing A5/Letter/
   Legal as well invites a client to pick the "closest" sheet: measured, a
   221.9x285.4 mm PDF was sent as Letter (5100x6600), and without the
   margin-supported attributes the client fitted the page into its built-in
   1in/1.25in margin box (6.5x8.5in) -- 75% content with 25/32 mm white
   borders. `foo2xqx` now also gets `-p <DMPAPER>` so the QXQ page header no
   longer always says Letter.
   **After changing paper capabilities the printer must be removed and re-added**:
   macOS caches them in the PPD at add time and never renegotiates.

How a client should work around these is in **`客户端开发指南.md`** §9.

## Repository layout (this repo is an OpenWrt feed)

```
martis-print/                 # the daemon + consumables backends
  src/                         # ipp.c / printjob.c / pjpipe.c / devid.c ...
  files/                       # init script + UCI defaults
printserver-gs/                # Ghostscript packaging (built in-tree, no Resource/)
printserver-foo2/              # the foo2zjs family
printserver-spl/               # SpliX + a private libcups subset
printserver-brlaser/           # brlaser
airsane/                       # eSCL scan server (own OpenWrt Makefile)
printscan/                     # one-shot scan CLI
sane-backend-hpljm1005/        # SANE backend for the M1005/M1120 only
luci-app-martis-print/        # LuCI app (English) + po/zh_Hans/
deploy-x86_64/ deploy-mipsel/  # prebuilt ipk + SHA256SUMS
scripts/                       # check-i18n.sh / check-license.sh / client/
```

## Client development

The server speaks standard protocols; client apps should not reimplement them.
Two documents are the contract:

| Document | Contents |
|---|---|
| `客户端开发指南.md` | Wire-level contract: mDNS TXT records, IPP requests/responses (real captures), eSCL endpoints and semantics, status REST, per-platform guidance, workarounds for the limitations above, and how to split the work across four parallel developers |
| `客户端参考实现.md` | Runnable reference code (Python / Kotlin / Swift), captured fixtures, and a contract-test checklist |

A probe is included, no client app required:

```bash
python scripts/client/ipp_probe.py 192.168.1.50                  # dump all attributes
python scripts/client/ipp_probe.py 192.168.1.50 --print a4.pdf   # submit a job
```

## Building

```bash
# inside an OpenWrt buildroot / SDK
./scripts/feeds update -a
./scripts/feeds install -a
make menuconfig                    # select martis-print / printserver-gs / luci-app-martis-print
make package/martis-print/compile
make package/luci-app-martis-print/compile
```

> If `PKG_VERSION` has not changed, make skips the rebuild because of the stamp
> file — **always `clean` before `compile`**, or the ipk still carries the old
> files. Unpack and check the result with `tar xzf *.ipk ./data.tar.gz` (ipks
> from this SDK are a tar.gz wrapping `data.tar.gz`; `ar x` does not work).

## CI

`.github/workflows/build.yml` uses `openwrt/gh-action-sdk` to build the
architecture matrix (x86-64, ARMv8, ARMv7, MIPSle, PowerPC). 24.10+ SDKs emit
`.apk`, 23.05 SDKs emit `.ipk`; both are uploaded as artifacts and attached to
a GitHub release.

Before building, CI runs `scripts/check-i18n.sh`: it fails on a non-ASCII byte in
`luasrc/`, on a source msgid missing from the po file, or on an empty or
duplicated po entry.

## Verified on hardware

| Area | Result |
|---|---|
| Print path (real M1005) | IPP 631 and Raw 9100 both pass; landscape A4 and an A2 scaled onto A4 submit with `failed=0`; the printable-area bitmap is 4724×6780, matching theory (full sheet: 4958×7017) |
| Page-parallel rendering | 24 text pages 41.65 s → **25.19 s** (1.05 s/page), byte-identical output |
| PDL layer, 7 types (x86, no printer, output to files) | 8/8 pass: gs device, leading bytes (`1B 45` / PJL / `%!PS-Adobe` / `P4`) and trailing bytes as expected |
| Native devices, 3 types / 21 devices | **95/95** pass: each job deliberately sent at a wrong 300×300 and the daemon forced the device's own grid (240×72 … 1200×600) |
| brlaser round trip | **29/29 + 24/24** pass: decoded by **unmodified upstream `brdecode.cc`**, payloads byte-identical |
| eSCL scanning | `ScannerCapabilities` 200, `POST ScanJobs` 201, `NextDocument` 200; **NAPS2 discovers it over mDNS** and scans |
| MIPS16 | After `PKG_BUILD_FLAGS:=no-mips16` on `printserver-gs`: `-mips16` hits 1672 → 0, ELF `Flags 0x74001005 → 0x70001005` |
| M1136 print & scan (real device, by @伟大的博弈) | `print.type=xqx` (`foo2xqx` `MX=0`) prints normally; `sane-backend-hpm1136` scans normally |

> The PCL5 / PCL5c / PCL5e / PCL6 / PostScript and 19 legacy conclusions rest on
> **byte-level checks** (x86 VM, no printer, everything written to files).
> Toner-on-paper still needs one printer of each class on the bench — legacy
> most of all, because a wrong grid there prints a sheared or half-height page
> rather than something merely soft.

## Documentation

This repository ships this file, the Chinese `README.md`, the release notes
`RELEASE-NOTES.md`, and the licence files (`LICENSE`, `LICENSES/`,
`THIRD-PARTY-NOTICES.md`). The client contract,
implementation notes and verification logs mentioned above are internal
documents and are not published here.
| `扫描与配置项-第五轮实现说明.md` | Scan stack and the option inventory |

## Acknowledgements

- Thanks to **@伟大的博弈** for providing an HP LaserJet Professional M1136 MFP and verifying printing and scanning on it.

## Licence

First-party code in this repository is **GPL-2.0-or-later**. Bundled third-party
components keep their own upstream licences (Ghostscript **AGPL-3.0+**,
AirSane **GPL-3.0+**, foo2zjs **GPL-2.0+**, SpliX **GPL-2.0-only**,
brlaser **GPL-2.0+**, LuCI **Apache-2.0**). See `LICENSE`, `LICENSES/` and
`THIRD-PARTY-NOTICES.md`.

> **Note:** SpliX is GPL-2.0-**only** and must never be linked into the same
> executable as GPLv3+/AGPL code. Here it only talks to `gs` over a pipe, and
> `scripts/check-license.sh` guards that boundary.
