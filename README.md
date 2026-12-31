# Martis Print

**简体中文** ｜ [English](README.en.md)

把一台只会插 USB 的老打印机，变成手机和电脑都能直接用的无线打印 / 扫描服务器。
跑在 OpenWrt 上，界面在 LuCI 里，对外只说标准协议：**IPP / AirPrint** 与 **eSCL**，
客户端不需要安装任何专用软件、驱动或 App。

> 项目介绍视频（B 站）：<https://www.bilibili.com/video/BV1Wx2xz5E5n>

实测硬件：
|测试平台|型号|配置|
|----|----|---|
|MIPSLE|Xiaomi R3G|Mediatek MT7621AT 880MHz Dual Core,256MB RAM,128MB Flash，USB 3.0|
|X86-64|HP t420 thin Client|AMD GX-209JA 1GHz Dual Core,2GB RAM,8GB USB Flash,USB2.0|
|打印机|HP LaserJet M1005|Laser,Monochrome,MFP,USB,Host-Rendered|
|打印机|HP LaserJet Professional M1136 MFP|Laser,Monochrome,MFP,USB,Host-Rendered（网友 @伟大的博弈 提供实机）|

## 能力一览

| 能力 | 协议 / 端口 | 客户端 |
|---|---|---|
| 无线打印 | IPP / AirPrint · TCP **631** | iOS、macOS、Windows、Android 原生打印面板 |
| 免驱栅格打印 | IPP · PWG Raster (`image/pwg-raster`) / Apple URF (`image/urf`) | Windows IPP 类驱动、macOS / iOS AirPrint |
| 原始打印 | Raw (JetDirect) · TCP **9100** | 老式驱动、`nc`、脚本 |
| 无线扫描 | eSCL / AirScan · TCP **8090** | NAPS2、Mopria Scan、iOS「文件 / 备忘录」 |
| 状态与耗材 | HTTP REST + LuCI | 浏览器 |
| 设备发现 | mDNS / DNS-SD（`_ipp._tcp`、`_uscan._tcp`） | 自动出现在列表里，无需填 IP |

## 特性

### 打印

- **输入格式**：PDF、PostScript、JPEG，以及免驱栅格 **PWG Raster**（`image/pwg-raster`，
  PWG 5102.4，Windows IPP 类驱动 / Mopria）与 **Apple URF**（`image/urf`，macOS / iOS
  AirPrint）；`application/octet-stream` 按魔数自动识别。认不出的字节默认回
  `0x040a` 并保存 `/tmp/martis-unknown.bin`；只有 `print.mode=raw`，或
  `ipp.accept_unknown=1` 且客户端在 `ipp.accept_unknown_ips` 白名单内（默认关，特殊环境用），
  才原样直通打印机。PWG / URF
  由服务端解码成 PBM 直接交给编码器，**完全不经过 Ghostscript**（细则见「已知限制」第 7 条）。
- **29 种打印机类型**。`print.type` 描述的是“**这台打印机听得懂什么**”，而不是客户端发什么；
  客户端始终发 PDF / PS，转换由服务器完成。
  - **主机型 20 种**：打印机本身没有页面语言，主机负责光栅化再封进厂商私有流 ——
    9 个 foo2 编码器共 18 个方言档，加 SpliX（SPL）与 brlaser（Brother HBP/GDI）。
  - **标准语言 6 种**：PCL5 / PCL5c / PCL5e / PCL XL / PCL XL 彩色 / PostScript，
    全部由 `printserver-gs` 里的 Ghostscript 直接输出，**不需要任何编码器包**。
  - **原生驱动 3 种**：Brother HL-1250、HL-1240，以及覆盖 19 台老机器的 `legacy` 档
    （针式打印机、90 年代喷墨、老式激光）。
- **`print.type=auto`（默认）**：读取 USB 打印机的 IEEE 1284 设备 ID，从 `CMD` 字段判断语言。
  主机型机型（M1005 一族）**先按型号白名单短路**成 `xqx`——它们固件里宣称支持 PCL，
  实际只会打印空白页；三星单色 SCX 同理，但结论是 `spl`。其余按
  PCL XL > PCL5e > PCL5 > PostScript 的优先级挑选；读不到有效信息时保留 `xqx`，
  所以老装机器的行为不会因为升级而变。
- **可打印区渲染**（`print.margin`，默认四边各 **5 mm**）。激光引擎会抓住纸拉过转印点，
  每张纸最外侧几毫米沾不到墨。实测 M1005：铺满纸边的页面**底部被吃掉 5 mm、顶部多出
  5 mm 白边**（整幅画面比纸面低约 5 mm）。现在 gs 只往可打印区里画，再由 `-dFitPage`
  把页面缩进去，因此 A2、手机横版 PDF 这类“大于纸张 / 朝向不同”的内容都能**完整落纸**；
  代价是整页比原件小约 5%（A4 的 210×297 mm 变为 200×287 mm，与 CUPS 驱动同一量级）。
  `"0"` 恢复满纸 1:1（A4 打 A4 不缩放、不重采样），适合真正无边距的机器。
- **页并行预处理**：gs 渲染第 N 页的同时，多个编码进程在其它核心上处理前面的页，
  最后按序拼成一个作业。MT7621 实测 24 页文本 **41.65 s → 25.19 s**，输出**逐字节一致**。
  worker 数按物理核心数（不重复计超线程）与可用内存 / `/tmp` 余量自动决定，
  `-T` 或 `print.workers` 可覆盖，`1` 回到单进程流水线。
- **零编码器包也能用**：`martis-print` 不依赖 `printserver-foo2`。只有接主机型打印机才需要
  对应编码器包；PCL / PostScript 机器只需 `martis-print` + `printserver-gs`。
  界面下拉**只列已装驱动的类型**（全装 30 项 / 零驱动 7 项），已保存但缺驱动的类型
  保留为灰项而不是删掉——否则下次保存会静默改写用户配置。

### 扫描（可选）

- 标准 **eSCL / AirScan**，mDNS 广播，NAPS2 与 Mopria 无需输入 IP 即可发现。
- SANE 后端按机型自选；**界面包不绑定任何扫描后端**，也没装 `libsane` 的机器照样能打印。
- 扫描会占用 USB 并重置设备，`usb_guard` 会自动把打印驱动重新绑回去，否则一次扫描后打印就“死”了。

### 界面与耗材

- 界面以**英文为基底**，中文由独立语言包提供（`luci-i18n-martis-print-zh-cn`）；
  `scripts/check-i18n.sh` 在 CI 里禁止 `luasrc/` 出现非 ASCII 字节。
- 耗材余量走**可插拔后端**（`consumables.h`：`probe()` + `collect()`）。
  “没有计数芯片”是**统一默认**：M1005、绝大多数 2008 年前的小型激光机、墨仓式喷墨、
  针式与标签机都显示“本打印机不支持耗材余量查询”，而不是编一个假数值。

## 支持的打印机类型（29 种）

| `print.type` | 适用机型 | 管线 |
|---|---|---|
| `xqx` | HP LaserJet M1005 / M1120 / M1132 / M1136、P1005~P2014、M1212nf | `pbmraw` → `foo2xqx` |
| `zjs` / `zjs-z1` / `zjs-z2` | LJ 1000/1005 + magicolor 2200~2430 · LJ 1018~1022 · LJ Pro P1102~P1606 | `pbmraw` → `foo2zjs -z0/-z1/-z2` |
| `zjs-z3` | LJ Pro CP1025nw（彩色） | `bitcmyk` → `foo2zjs -z3` |
| `hp` | Color LaserJet 1600 / 2600n / CP1215 | `bitcmyk` → `foo2hp` |
| `qpdl` / `-z1` / `-z2` / `-z3` | Samsung CLP-300 / 600 / 310~610 / 365~620、CLX-2160~3175、Phaser 6110 | `bitcmyk` → `foo2qpdl -zN` |
| `lava` / `-z1` / `-z2` | KM magicolor 2490~2530 / 2480 / 1600~4690、Oki C110、Phaser 6115~6121 | `bitcmyk` → `foo2lava -zN` |
| `slx` | Lexmark C500 | `bitcmyk` → `foo2slx` |
| `hbpl2` | Dell 1355 / C1765、Epson AcuLaser、Fuji Xerox DocuPrint、Xerox 3045/6015 | `bitcmyk` → `foo2hbpl2` |
| `hiperc` | Oki C301~C5800、Olivetti d-Color P160W | `bitcmyk` → `foo2hiperc` |
| `oak` / `oak-z1` | HP Color LaserJet 1500 / Kyocera KM-1635、KM-2035（旋转 90°） | `bitcmyk` → `foo2oak` |
| `spl` | Samsung SCX-4321 / 4321NS / 4521 / 4521HS、SCX-4200 / 4216F / 4500 | `pbmraw` → `pbm2raster` → `rastertoqpdl` |
| `brlaser` | Brother HL-2130 / 2140 / 2220 / 2230 / 2240 / 2260 | `pbmraw` → `rastertobrlaser` |
| `pcl5` | LaserJet III 时代机型（上限 300 dpi） | `ljet3`（自带补 UEL） |
| `pcl5e` | LaserJet 4 及以后 | `ljet4` |
| `pcl5c` | 彩色 PCL5（Color LaserJet 5） | `cljet5pr` |
| `pcl6` | PCL XL 单色（如 P4515x） | `pxlmono`（自带 UEL + PJL） |
| `pcl6c` | PCL XL 彩色 | `pxlcolor` |
| `ps` | PostScript 机型 | `ps2write`（PS 输入原样直通） |
| `hl1250` | Brother HL-1050 / 1070 / 1250 / 1270N | `hl1250`（强制 1200×600） |
| `hl1240` | Brother HL-1030 / 1240 | `hl1240`（强制 600×600） |
| `legacy` | 19 台：ESC/P、ESC/P 2、IBM ProPrinter、OKI MicroLine、90 年代 DeskJet / BJC / Stylus、HL-720/730、Lexmark 3200 | `print.legacy_dev` 指定的 gs 驱动（**强制**该机型的栅格） |

几点容易踩的细节：

- `-zN` 不是可选装饰，**是协议方言**。同一个编码器对不同机型说不同方言，传错就是乱码或空白页。
- `ljet3` / `ljet4` / `cljet5pr` 只吐 `ESC E`，所以由守护进程补 UEL；
  `pxlmono` / `pxlcolor` **自带** UEL + PJL，不能重复补。
- `legacy` 的栅格是**强制**而非“建议”：喂错分辨率出来的不是虚一点，而是歪页或半高页。
  机型表在 `/usr/share/martis-print/legacy/devices.tsv`，守护进程与 LuCI 读同一份。
- **彩色是独立轴**（`print.color=auto|1|0`）：类型名表达不了“方言 + 彩色”两件事
  （`qpdl` 同时覆盖彩色 CLP-300 和单色 CLX-3160）。`auto` 跟随打印机自报的型号；
  彩色作业走 `bitcmyk`，编码器同时拿到 `-c`（CMYK 流没有文件头）与 `-g WxH`（没有几何信息）。

## 安装包（11 个）

| 包 | 作用 | 必需 |
|---|---|---|
| `martis-print` **1.0.0-6** | 本体：IPP:631 + Raw:9100 + 状态 / 耗材 + 服务编排 + 类型判定 + 测试打印 | 是 |
| `printserver-gs` **10.05.1-8** | Ghostscript 10.05.1（自编，内建字体与 CMap，36 个驱动）；PDF / PS / JPEG 渲染与 PCL/PS 输出需要 | 按需 |
| `luci-app-martis-print` **1.0.0-10** | LuCI 界面：开关、状态、耗材、类型、测试打印、测试扫描 | 建议 |
| `luci-i18n-martis-print-zh-cn` **261224.47222** | 中文语言包。不装则界面为英文 | 可选 |
| `printserver-foo2` **20201003-3** | foo2zjs 全家桶：9 个编码器，覆盖 18 个主机型方言档 | 按需 |
| `printserver-spl` **2.0.2-7** | SpliX（`rastertoqpdl`）+ 4 个 PPD，三星 SPL 机型 | 按需 |
| `printserver-brlaser` **20230221-2** | brlaser（`rastertobrlaser`），Brother HBP/GDI 机型 | 按需 |
| `airsane` **2026-01-01-3** | eSCL / AirScan 扫描服务（SANE 前端） | 可选 |
| `printscan` **1.0.0-6** | 一次性扫描 → BMP 命令行工具，供 LuCI「测试扫描」使用 | 可选 |
| `sane-backend-hpljm1005` **1.4.0-2** | **仅** M1005 / M1120 扫描头的 SANE 后端 | 可选 |
| `sane-backend-hpm1136` **0.1.0-2** | M1136 / M1132 扫描头的 SANE 后端（Marvell 平台，需 `libsane` + `libusb-1.0`） | 可选 |

> **Ghostscript 不是必需的。** PWG Raster / Apple URF 两条免驱栅格路径在服务端解码、编码，
> 以及 `print.mode=raw` 直通，都不经过 gs；整机没装 gs 时它们仍照常通告并出纸（见
> 「已知限制」第 7 条）。只有 PDF / PostScript / JPEG 渲染成 PCL / PS 或栅格时才需要
> `printserver-gs`，缺它时这些作业会被明确拒绝（`0x040a` + 日志），不会把处理器灌给打印机。
>
> **扫描是可选的，界面包不依赖它。** 把扫描后端写进依赖，等于给每台机器都装一套
> HP 专用后端加 libsane / libjpeg / libpng——对“打印机是 PCL 激光机或佳能喷墨”的
> 用户毫无意义，而且最终用户的打印机不一定是 M1005。界面包只依赖 `martis-print`，
> 扫描项显示为“未安装（可选）”并提示缺哪一件。
>
> **包名为什么分两套。** 产品名是 `martis-print`，运行时路径随之统一：
> `/etc/config/martis-print`、`/etc/init.d/martis-print`、`/usr/bin/martis-print`、
> `/var/run/martis-print/`、`/usr/share/martis-print/`、
> `/etc/avahi/services/martis-print-ipp.service`，LuCI 页面
> `/admin/services/martis-print`。四个驱动包仍叫 `printserver-*`：它们包的是第三方
> 项目（Ghostscript / foo2zjs / SpliX / brlaser），被命名的是驱动不是产品。

## 部署

```sh
opkg update
opkg install martis-print luci-app-martis-print luci-i18n-martis-print-zh-cn

# PDF / PS / JPEG 渲染需要 Ghostscript；只用 PWG/URF 免驱栅格可跳过
opkg install printserver-gs

# 需要扫描时再装（按扫描仪型号选后端）
opkg install airsane printscan sane-backend-hpljm1005

/etc/init.d/martis-print enable
/etc/init.d/martis-print start
```

打开 **LuCI → 服务 → Martis**。手机在打印 / 扫描面板里就能看到设备，无需填 IP。

首次部署请对照 **`全新OpenWrt部署包清单.md`**：新固件上共 **61 个包**
（10 个自有 + 51 个依赖），装完占 **17.31 MB**，其中 Ghostscript 11.11 MB。
`printserver-gs` 为按需项：只用 PWG Raster / URF 免驱栅格或 raw 直通的场景可以不装，
可省下这 11.11 MB。

> `martis-print` 与 `airsane` 都依赖 `avahi-daemon`（Kwrt 上由 `avahi-dbus-daemon` 提供）。
> mDNS 记录由 avahi 发布，不是守护进程自己发的——没有它，端口全开但客户端列表里什么都看不到。

### 常用配置（`/etc/config/martis-print`）

| 选项 | 默认 | 说明 |
|---|---|---|
| `print.type` | `auto` | 打印机听得懂的语言，见上表 |
| `print.color` | `auto` | 彩色轴，`auto` / `1` / `0` |
| `print.resolution` | `600x600` | 渲染分辨率；`ljet3` / `cljet5pr` 会被夹到 300 dpi |
| `print.paper` | `A4` | 送进纸盒的纸型 |
| `print.margin` | `5` | 每侧可打印区留白（mm）：`"5"` / `"5,8"`（左右, 上下）/ `"0"` 满纸 |
| `print.mode` | `auto` | `auto` 按内容决定；`raw` 原样直通；`xqx` 一律先渲染再发（界面叫「主机渲染」） |
| `print.workers` | `0` | 并行编码进程数，`0` 自动、`1` 串行 |
| `print.spl_ppd` | 空（即 `scx4521f.ppd`） | 仅 `spl` 使用，决定机型方言 |
| `print.legacy_dev` | `epson` | 仅 `legacy` 使用，决定 gs 驱动与栅格 |
| `ipp.name` | `Martis Print` | AirPrint / Mopria 打印对话框里显示的名字 |
| `ipp.model` | `HP LaserJet M1005` | 广播给客户端的机型，换机器时请改 |
| `ipp.uuid` | 空 | 留空则按 LAN MAC 派生固定 UUID |
| `ipp.accept_unknown` | `0` | 接受无法识别格式的 IPP 文档并原样直通打印机；仅特殊环境开启（如只能走 IPP 的老驱动发 HP QXQ），且客户端必须在 `ipp.accept_unknown_ips` 白名单内；`print.mode=xqx` 时无效 |
| `ipp.accept_unknown_ips` | 空 | 上述功能的白名单：逗号或空格分隔的 IPv4/IPv6 地址或 CIDR（如 `192.168.1.50, 192.168.1.0/24`）；留空=谁都不放行；不影响正常 IPP 打印 |
| `main.usb_guard` | `1` | 扫描后自动把 usblp 重新绑回去，**别关** |

## 已知限制

1. **JPEG 输入会被包成单页 PDF**：相册里的照片（`image/jpeg`）先包一层单页 PDF
   （`/DCTDecode` 图像 + EXIF 朝向 + 居中缩放）再交给 Ghostscript，出图路线和
   PDF 里内嵌的照片完全一样，颜色与方向都正确。两个例外：关闭 `print.render`
   时 JPEG 会被拒绝（给出提示），裸 9100 端口仍按原样直通（那条路是给打印机
   原生流用的，不做格式识别）。
2. **`orientation-requested` 被忽略**：内容不会丢（`-dFitPage` 会缩放 / 必要时旋转），
   但不保证按客户端要求的朝向出纸。
3. **IPP 只解析 `document-format` 与 `job-name`**：`media`、`copies` 等属性被忽略，
   纸张来自 UCI 的 `print.paper`。
4. **部分 IPP 属性是写死的**（`printer-device-id`、`usb_MFG`、`Color=F`、
   `print-color-mode-supported` 恒 monochrome）。客户端判断机型请读
   `printer-make-and-model`，判断彩色请读 `color-supported`。
5. **作业失败仍报 `job-state=9`**：IPP 层只能说明“流水线结束”，真实结果看
   `status.json` 的 `failed` / `last_error`。`printer-state` 同理，没接打印机也返回 idle。
6. **扫描与打印共用 USB**：扫描期间打印更容易失败。另外真实出纸的边距会随走纸有 ±2 mm 抖动，
   这正是 `print.margin` 默认取 5 mm 而不是 3 mm 的原因。
7. **免驱栅格支持 PWG Raster 与 Apple URF 两种格式；XPS 不做**。
   Microsoft IPP 类驱动发 `image/pwg-raster`（Mopria / IPP Everywhere 的强制栅格格式），
   macOS / iOS 的 AirPrint 发 `image/urf`（Apple Raster）。两者都由服务端就地解码成多页
   PBM，再交给打印机编码器：
   - **PWG Raster**（PWG 5102.4）：`RaS2` 只在文件头出现一次，每页是 1796 B 大端页头
     （固定偏移，没有 version/压缩方式字段）+ 行数据；行永远是"修正 PackBits"—— 每组行
     一个 repeat 字节，游程按每像素字节数计，`0x80` 表示本行剩余全白（后面不带像素）。
     支持 `black_1`(1bpp) / `sgray_8` / `srgb_8`，多页；
   - **URF**：`UNIRAST` 头 + 32 B 页头（自带 dpi）、**反转 PackBits**（小值重复、大值拷贝）、
     游程按**像素**计数、每行一个 repeat 字节，`0x80` 同样表示本行剩余全白；只收
     `W8`(8bpp 灰度) 与 `SRGB24`(24bpp sRGB)，8×8 Bayer 抖动降到 1bpp。

   XPS 包（`application/vnd.ms-xpsdocument`）不做解码 —— 要 MuPDF（strip 后 38 MB）或
   libgxps + 5 个额外依赖，都不适合小 flash；收到会回 `0x040a` 并保存样本，不会把二进制
   灌给打印机。
   **这两条栅格路径都不经过 Ghostscript**，所以关掉重渲染（`print.render=0`）或整机没装
   gs 时，它们是仅有的、仍然通告且能打的格式（`print.mode=raw` 会把它们一起拒，那时没有
   编码器阶段）。栅格是 1bpp 单色，`print.color=1` 的机器经这条路只出黑白。
   **因此无 gs 的设备也能给 Apple 设备用**：声明了 `image/urf` 后，Mac 会按它发栅格而不是 PDF。
   **栅格路径的纸张尺寸由客户端决定**，`print.paper` 与 `print.margin` 都不参与——客户端
   按它选定的纸型栅格化，服务端照原样印。服务端只通告 **`print.paper` 这一种纸**
   （`media-supported` + `media-size-supported` + `media-col-database` + `media-col-default`
   + `media-col-ready`，另带 `media-*-margin-supported = 0`）：多列 A5/Letter/Legal 时客户端会
   挑"尺寸最接近"的纸——实测一份 221.9×285.4 mm 的 PDF 被选了 Letter（5100×6600），且缺
   `media-*-margin-supported` 时客户端按内置 1 in/1.25 in 边距把整页缩进 6.5×8.5 in，内容只剩
   75%、四周 25/32 mm 白边。`foo2xqx` 现在也拿 `-p <DMPAPER>`，QXQ 页头不再恒为 Letter。
   **改动纸张能力后必须删掉打印机重加**：macOS 把能力写进 PPD，不重加不会重新协商。

客户端如何绕过这些坑，见 **`客户端开发指南.md`** §9。

## 目录结构（本仓库是一个 OpenWrt feed）

```
martis-print/                 # 本体：C 守护进程 + 耗材后端
  src/                         # ipp.c / printjob.c / pjpipe.c / devid.c ...
  files/                       # init 脚本 + UCI 默认配置
printserver-gs/                # Ghostscript 打包（源码内建，不装 Resource/）
printserver-foo2/              # foo2zjs 全家桶
printserver-spl/               # SpliX + 私有 libcups 子集
printserver-brlaser/           # brlaser
airsane/                       # eSCL 扫描服务（自带 OpenWrt Makefile）
printscan/                     # 一次性扫描 CLI
sane-backend-hpljm1005/        # M1005/M1120 专用 SANE 后端
luci-app-martis-print/        # LuCI 界面（英文基底）+ po/zh_Hans/
deploy-x86_64/ deploy-mipsel/  # 预编译 ipk + SHA256SUMS
scripts/                       # check-i18n.sh / check-license.sh / client/
```

## 客户端开发

服务器只说标准协议，客户端不要重新实现它们。两份文档是契约：

| 文档 | 内容 |
|---|---|
| `客户端开发指南.md` | 线路级契约：mDNS TXT、IPP 请求 / 响应（真实抓包）、eSCL 端点与语义、状态 REST、平台选型、已知限制绕法、四角色并行切分 |
| `客户端参考实现.md` | 可运行示例（Python / Kotlin / Swift）、抓包 fixtures、契约测试清单 |

不写 App 也能验证：

```bash
python scripts/client/ipp_probe.py 192.168.1.50                  # 打印全部属性
python scripts/client/ipp_probe.py 192.168.1.50 --print a4.pdf   # 提交一个作业
```

## 编译

```bash
# 在 OpenWrt buildroot / SDK 中
./scripts/feeds update -a
./scripts/feeds install -a
make menuconfig                    # 选 martis-print / printserver-gs / luci-app-martis-print
make package/martis-print/compile
make package/luci-app-martis-print/compile
```

> `PKG_VERSION` 没变时 make 会因 stamp 跳过重编，**必须先 `clean` 再 `compile`**，
> 否则 ipk 里还是旧文件。出包后建议解包核对：
> `tar xzf *.ipk ./data.tar.gz`（本 SDK 的 ipk 是 tar.gz 套 `data.tar.gz`，`ar x` 不认）。

## CI

`.github/workflows/build.yml` 用 `openwrt/gh-action-sdk` 构建多架构矩阵
（x86-64、ARMv8、ARMv7、MIPSle、PowerPC）。24.10+ SDK 产出 `.apk`，23.05 产出 `.ipk`，
两者都作为构建产物上传，并在发版时挂到 release 上。

构建前会跑 `scripts/check-i18n.sh`：`luasrc/` 出现非 ASCII 字节、源码里的 msgid 在 po 里缺失、
或 po 存在空译文 / 重复条目，都会让 CI 失败。

## 实测记录

| 项目 | 结果 |
|---|---|
| 打印通路（M1005 真机） | IPP 631 与 Raw 9100 均通过；横向 A4、A2 缩放到 A4 提交后 `failed=0`，可打印区位图 4724×6780 与理论值一致（满纸 4958×7017） |
| 页并行渲染 | 24 页文本 41.65 s → **25.19 s**（1.05 s/页），输出逐字节一致 |
| PDL 层 7 种类型（x86 无打印机，输出到文件） | 8/8 通过：gs 设备、首字节（`1B 45` / PJL / `%!PS-Adobe` / `P4`）与尾部字节均符合预期 |
| 原生驱动 3 类型 / 21 设备 | **95/95** 通过：故意喂错 300×300，守护进程仍强制设备自身栅格（240×72 … 1200×600） |
| brlaser 编解码往返 | **29/29 + 24/24** 通过：用**未改动的上游 `brdecode.cc`** 解码，载荷逐字节一致 |
| eSCL 扫描 | `ScannerCapabilities` 200、`POST ScanJobs` 201、`NextDocument` 200；**NAPS2 通过 mDNS 自动发现**并正常扫描 |
| M1136 打印与扫描（真机，网友 @伟大的博弈） | `print.type=xqx`（`foo2xqx` `MX=0`）正常出纸；`sane-backend-hpm1136` 扫描出图正常 |
| MIPS16 | `printserver-gs` 加 `PKG_BUILD_FLAGS:=no-mips16` 后，编译日志 `-mips16` 命中 1672 → 0，ELF `Flags 0x74001005 → 0x70001005` |

> 说明：PCL5 / PCL5c / PCL5e / PCL6 / PostScript 与 19 台 legacy 设备的结论建立在
> **字节级校验**上（x86 虚拟机、无打印机、全部写文件）。真机出纸仍需各类打印机到位后确认；
> legacy 尤其需要——栅格错了在针式机上是**歪页 / 半高页**，不是“有点虚”。

## 文档

文档方面，仓库只随附本文件、英文版 `README.en.md`、更新说明 `RELEASE-NOTES.md` 与许可文件（`LICENSE`、`LICENSES/`、
`THIRD-PARTY-NOTICES.md`）。正文里提到的 `客户端开发指南.md`、`客户端参考实现.md`、
`打印通路-实现与验证.md`、`部署安装与验证记录.md` 等，是实现阶段留下的内部文档，
**不随仓库发布**。

## 致谢

- 感谢网友 **@伟大的博弈** 提供 HP LaserJet Professional M1136 MFP 实机，验证了打印与扫描功能。

## 许可

本仓库自有代码为 GPL-2.0-or-later。打包的第三方组件各自沿用自己的许可
（Ghostscript **AGPL-3.0+**、AirSane **GPL-3.0+**、foo2zjs **GPL-2.0+**、
SpliX **GPL-2.0-only**、brlaser **GPL-2.0+**、LuCI **Apache-2.0**），
详见 `LICENSE`、`LICENSES/` 与 `THIRD-PARTY-NOTICES.md`。

> **注意**：SpliX 是 GPL-2.0-**only**，不得与 GPLv3+/AGPL 代码链接进同一个可执行文件。
> 本项目里它只通过管道与 `gs` 相邻，这条边界由 `scripts/check-license.sh` 守护。
