# 第三方组件清单与许可证义务（THIRD-PARTY NOTICES）

> 本文件是随二进制分发的合规声明，安装后落在 `/usr/share/martis-print/THIRD-PARTY-NOTICES.md`。
> 任何新增/升级依赖都必须同步更新本表，这是发布检查清单的第一项。

## 1. 随二进制一同分发的组件

| 组件 | 版本 / 固定点 | 上游 | SPDX | 引入方式 | 我们是否修改 | 主要义务 |
|---|---|---|---|---|---|---|
| **Ghostscript** | 10.05.1 | github.com/ArtifexSoftware/ghostpdl-downloads | `AGPL-3.0-or-later` | 构建时按下表 URL + SHA256 下载 | 否（仅 configure 参数不同，未打补丁） | 提供**完整对应源码**；AGPL §13 网络条款；整机分发时可能需 Installation Information；随包附许可证全文 |
| **AirSane** | commit `f420e2c26961329382cd68d359d565a24ecb25c6` | github.com/SimulPiscator/AirSane | `GPL-3.0-or-later` | 构建时按 commit tarball + SHA256 下载 | 否 | 提供对应源码；附许可证全文；修改（若有）需同样以 GPLv3+ 发布 |
| **foo2xqx**（含 JBIG-KIT 2.1） | foo2zjs 20201003 | foo2zjs.rkkda.com | `GPL-2.0-or-later` | **vendored 进本仓库** `printserver-foo2/src/` | 是：新增 `-F` / `-K begin\|end` 三个开关（见 §3） | 修改后的源码必须以 GPL-2.0+ 提供，且注明改动与日期 |
| **foo2zjs / foo2hp / foo2qpdl / foo2slx / foo2lava / foo2hbpl2 / foo2hiperc / foo2oak**（同一上游树，共用 JBIG-KIT） | foo2zjs 20201003 | foo2zjs.rkkda.com | `GPL-2.0-or-later` | **vendored 进本仓库** `printserver-foo2/src/`，打成同一个包 `printserver-foo2` | 否：逐文件 `diff` 与上游一致（审计方法见 `printserver-foo2/src/ORIGIN.md`） | 提供对应源码（本仓库 `printserver-foo2/src/`）+ 附许可证全文；未修改故无改动声明义务 |
| **SpliX**（含 JBIG-KIT 2.1 子集 `jbig85`） | commit `7a802180c7b50802aaa16bbd2b3e326237286730` | github.com/OpenPrinting/splix | **`GPL-2.0-only`**（45 个源文件都写"version 2 of the License"，无 "or any later version"） | **vendored 进本仓库** `printserver-spl/src/` | **是：0x0E 编码器 1 处一行修复**，构建期由 `files/patches/` 打入（仓库副本保持上游原样，见 §3.1） | 修改后的源码必须以 GPL-2.0 提供，且注明改动与日期；附许可证全文；**不得与 GPLv3+/AGPL 代码链接**（本包只经管道与 gs 相邻） |
| **brlaser** | commit `2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa`（2023-02-21） | github.com/pdewacht/brlaser | `GPL-2.0-or-later` | **vendored 进本仓库** `printserver-brlaser/src/` | 否：6 个文件逐字 `diff` 与上游一致；`main.cc` 由我们新写的 `brlaser-pbm.cc` 取代（见 §3.2） | 提供对应源码（本仓库 `printserver-brlaser/src/`）+ 附许可证全文 `COPYING`；未修改上游故无改动声明义务 |
| **sane-backend-hpljm1005** | sane-backends 1.4.0 | sane-project.org（作者 Philippe Rétornaz） | `GPL-2.0-or-later` **+ SANE linking exception** | **vendored 进本仓库** `sane-backend-hpljm1005/src/` | 未改逻辑，仅裁剪头文件与构建方式 | 同上；保留 SANE 例外声明原文 |
| **LuCI 框架** | 随目标固件 | openwrt.org | `Apache-2.0` | 运行期依赖，**不随本 feed 分发** | 否 | 仅需保留 NOTICE；Apache-2.0 与 GPLv3 兼容、与 GPLv2-only 不兼容（见 §4） |

### 1.1 vendored 源码的上游许可原文位置

| 文件 | 说明 |
|---|---|
| `foo2xqx/src/foo2xqx.c` 第 22–40 行 | Rick Richardson 的 GPL-2.0-or-later 声明 + "如欲以其他条款使用请联系作者" |
| `foo2xqx/src/jbig.c` / `jbig.h` 第 1–28 行（`printserver-foo2/src/` 下同名文件内容相同） | Markus Kuhn, JBIG-KIT 2.1, GPL-2.0-or-later |
| `printserver-spl/src/COPYING` | SpliX 的 GPL-2.0 全文（上游原样） |
| `printserver-spl/src/libjbig/jbig85.c` / `jbig85.h` 第 1–30 行 | Markus Kuhn, JBIG-KIT 2.1, GPL-2.0-or-later（SpliX 只用 0x0E 算法需要的 85 变体） |
| `printserver-spl/src/ORIGIN.md` 第 1/6/7 节 | 上游 commit、审计命令、**唯一一处修改**的事实记录（满足 GPL-2 §2(a)） |
| `sane-backend-hpljm1005/src/backend/hpljm1005.c` 第 1–30 行 | Philippe Rétornaz, GPL-2.0-or-later + SANE linking exception 全文 |
| `printserver-brlaser/src/COPYING` | brlaser 的 GPL-2 全文（上游原样） |
| `printserver-brlaser/src/line.cc` / `job.cc` 第 1–18 行 | Peter De Wachter 等，GPL-2.0-or-later（"either version 2 … or (at your option) any later version"） |
| `printserver-brlaser/src/ORIGIN.md` 第 1、5 节 | 上游 commit、审计命令、**未修改上游**的事实记录 |

这些声明是**必须随源码保留**的，任何重构/裁剪都不得删除。

### 1.2 链接进 Ghostscript 二进制的 `contrib/` 子系统

Ghostscript 10.05.1 的 `devices/dcontrib.mak` 由 `devices/devs.mak` 无条件 include，
而 `contrib/contrib.mak` 一直受 `--disable-contrib` 开关控制。早期版本为控制体积关掉了
`contrib/`；本轮为支持 Brother HL-1250/1240 与 Lexmark 3200 重新打开（见
`喷墨与主机型驱动-适配方案.md` §8）。**打开后编译进 `printserver-gs` 的不再只有 AGPL 主体，
还有下面三个上游文件——它们的条款与 gs 主体不同，必须单独登记。**

| 源文件（gs 源码树内） | 提供的设备 | SPDX | 版权 / 条款要点 |
|---|---|---|---|
| `contrib/gdevhl12.c` | `hl1250`、`hl1240` | **`LicenseRef-Public-Domain`** | 文件头第 5–6 行明写 "THIS SOFTWARE IS NOT COPYRIGHTED / offered for use in the public domain"，作者 Marek Michalkiewicz。无任何署名或回馈义务 |
| `contrib/gdevcd8.c` | `cdj850`、`cdj880`、`cdj1600`、`chp2200` | `GPL-2.0-or-later` | HP Company / Uli Wortmann / Aladdin Enterprises，"either version 2 … or (at your option) any later version" |
| `contrib/gdevlx32.c` | `lxm3200` | `GPL-2.0-or-later` | Daniel Gordini，"either version 2 … or any later version" |

其余 15 个设备（`epson`/`eps9mid`/`eps9high`/`ibmpro`/`epsonc`/`lq850`/`oki182`/`okiibm`/
`cdj550`/`bjc600`/`bjc800`/`st800`/`stcolor`/`photoex`/`hl7x0`）由 `devices/dcontrib.mak`
定义，源文件都在 `devices/` 下，随 gs 主体一并按 `AGPL-3.0-or-later` 分发，无需单列。

兼容性：`GPL-2.0-or-later` 可按选项 v3 使用，与 `AGPL-3.0-or-later` 一起构成单一作品是允许的；
公共领域代码不产生任何附加条件。**这与 `printserver-spl` 的 `GPL-2.0-only` 情形完全不同**
（后者只能靠管道相邻，绝不能链接）。

`scripts/check-license.sh` 第 6 节校验本表与 `PRINT_GS_DEVICES` 是否对得上：新增任何
`contrib/` 设备而未在上表登记，脚本直接 fail。

## 2. 运行期依赖（不随本 feed 分发，由 opkg 从发行版仓库安装）

| 组件 | SPDX | 说明 |
|---|---|---|
| avahi / avahi-dbus-daemon | `LGPL-2.1-or-later` | mDNS 发布。动态链接满足 LGPL §6；若做整机静态固件需提供可重链接的目标文件 |
| dbus | `AFL-2.1 OR GPL-2.0-or-later` | avahi 的依赖 |
| libusb-1.0 | `LGPL-2.1-or-later` | martis-print 直接链接 |
| libsane (= sane-backends 加载器) | `GPL-2.0-or-later` + SANE exception | printscan / airsane 链接；hpljm1005 由它 dlopen |
| libjpeg-turbo / libpng / zlib | `IJG AND BSD-3-Clause AND Zlib` / `libpng-2.0` / `Zlib` | airsane 图像编码 |
| libstdcpp6 / libatomic1 | `GPL-3.0-or-later WITH GCC-exception-3.1` | airsane 与 **printserver-brlaser** 的 C++ 运行时（brlaser 上游是 C++）；GCC 运行库例外条款使"非 GPL 程序链接 libstdc++"成立，对 GPL 程序亦无障碍 |
| kmod-usb-printer | `GPL-2.0-only`（内核模块） | 提供 `/dev/usb/lp0`；内核模块与用户态程序不构成同一作品，无需额外动作 |
| LuCI（luci-base 等） | `Apache-2.0` | GUI 运行期 |

## 3. 我们对上游源码做的修改（GPL §2(a) 要求显著标注）

`foo2xqx/src/foo2xqx.c`：

| 修改 | 目的 | 位置 |
|---|---|---|
| 新增 `-F`（`NoJobFrame`） | 只输出单页片段、不写作业头尾，供并行编码使用 | getopt `FK:`、`case 'F'`、`start_doc`/`end_doc` 的 `if(!NoJobFrame)` |
| 新增 `-K begin` / `-K end`（`FrameOnly`） | 只输出作业头的 begin / end 半段，由装配线程写一次 | `case 'K'`、`start_doc` 提前返回 |

修改日期：2026-10-26。原始行为（无 `-F`/`-K`）与上游完全一致，上述开关默认关闭。

### 3.1 `printserver-spl/src/src/algo0x0e.cpp`（SpliX）

| 修改 | 目的 | 位置 |
|---|---|---|
| `addLiteralSequence()` 尾部补空白时的写目标由 `data[...]` 改为 `output[...]` | 上游把 0xFF 填充写进了**输入位图**而不是输出流：输出流里那 `blanks` 个字节保持未初始化（内容取决于堆里的旧数据），同时输入位图后续行被抹上 0xFF。表现为同一份 raster 在两次构建下出 7 字节差异、图像偶发横向杂点 | `algo0x0e.cpp` 第 76–81 行 |

修改日期：2026-10-28。补丁文件 `printserver-spl/files/patches/0001-algo0x0E-pad-blanks-into-output.patch`
在 `Build/Prepare` 阶段自动应用，**不改动仓库里的上游源码副本**，因此
`diff -r` 上游仍能直接复现（审计方法见 `printserver-spl/src/ORIGIN.md` 第 1、7 节）。
上游这份代码的 GPL-2.0 声明未变，修改版同样以 `GPL-2.0` 发布。

> **为什么这个包的 `PKG_LICENSE` 是 `GPL-2.0-only` 而不是 `-or-later`**：
> 上游 45 个源文件写的是"version 2 of the License"，**没有** "or any later version"，
> 按 GPLv2 §9 就没有升级选项。本包的自有部分（`pbm2raster.c`、`src/compat/`）仍然是
> `GPL-2.0-or-later`，但整包只能按 v2 分发。实践上的唯一约束是：
> **不许把 `printserver-spl` 的可执行文件与 GPLv3+/AGPL 代码链接**。它与
> `martis-print`、`gs` 的关系是"不同进程 + 管道"，属于聚合，不受影响。

### 3.2 `printserver-brlaser`（未改上游，仅替换输入侧）

本包**没有修改上游任何一行**，因此不产生 GPL-2 §2(a) 的改动声明义务。
但"用了哪些上游文件、哪些换成了自写代码"这件事必须留在产物里，记录在
`src/ORIGIN.md`（装成 `/usr/share/martis-print/doc/brlaser-ORIGIN.md`）：

| 类别 | 文件 | 说明 |
|---|---|---|
| 上游逐字保留 | `line.cc/.h`、`block.h`、`job.cc/.h`、`brdecode.cc` | 编码器、分块装配、PJL 外层；`diff -q` 六个文件全为空 |
| **我们新写**（取代上游 `main.cc`） | `brlaser-pbm.cc` | CUPS 滤镜入口换成 PBM P4 读入器；自带 `SPDX-License-Identifier: GPL-2.0-or-later` |
| 未纳入 | `main.cc`、`debug.cc/.h`、`brlaser.drv.in`、`test/` | 全部是 CUPS 绑定部分，我们的管线里没有 cupsRaster |

替换的只是**输入侧**：`job::encode_page()` 的最后参数是一个"取下一行"的回调，
上游用 `cupsRasterReadPixels()`，我们用 PBM 读行。编码器与协议层一行没动——
这也正是 `bench/brlaser_roundtrip.sh` 能用**未改动的上游解码器** `brdecode.cc`
做逐字节回环验证的前提。

## 4. 许可证兼容性矩阵（本项目内部）

```
martis-print      GPL-2.0-or-later  ──┐
printscan        GPL-2.0-or-later  ──┤
foo2xqx          GPL-2.0-or-later  ──┼──► 统一可提升至 GPL-3.0，与下列全部兼容
hpljm1005        GPL-2.0-or-later  ──┤
brlaser          GPL-2.0-or-later  ──┤
luci-app         GPL-2.0-or-later  ──┘
splix            GPL-2.0-only     ────► 上游锁死 v2（无 "or later"）；**只能 v2 分发**，
                                        不可与 GPLv3+/AGPL 链接；与它们的聚合不受影响
AirSane          GPL-3.0-or-later ───► 与 GPL-2.0-*only* 不兼容，与 -or-later 兼容
Ghostscript      AGPL-3.0-or-later ───► 与 GPL-2.0-*only* 不兼容，与 -or-later 兼容
LuCI 框架        Apache-2.0        ───► 与 GPLv3 兼容，与 GPLv2-only 不兼容
```

**结论**：本项目所有**自有**代码必须写成 `GPL-2.0-or-later`，不能写 `GPL-2.0-only`。
一旦某个自有文件退化为 `-only`，它与 AirSane / Ghostscript 的任何"单一作品"认定都会变成不可修复的冲突。
当前状态：所有 Makefile 的 `PKG_LICENSE` 已统一为 `-or-later`（`scripts/check-license.sh` 会校验），
**唯一例外是 `printserver-spl`**——它的 `-only` 来自上游 SpliX，我们不能也不该改写别人的许可证。
脚本对该例外单列白名单并检查其"不许链接"约束说明是否在位。

## 5. 分发形态与义务对应

| 分发形态 | 触发义务 | 应对 |
|---|---|---|
| GitHub Release 发 `.ipk` | GPL §3 / AGPL §6：随二进制提供对应源码 | CI 同时上传 `martis-print-<ver>-source.tar.gz` + `SHA256SUMS` + `SOURCE-OFFER.txt` |
| 出厂的整机 / 固件 | 同上 + AGPL §6 "Installation Information"（User Product） | 提供能刷入自编译固件的方法（OpenWrt sysupgrade 即满足）；若设备锁死则**无法合规** → 见方案文档 §4.3 |
| kiosk 现场远程打印 | AGPL §13（仅当 Ghostscript 被修改） | 我们不修改 gs；若将来打补丁，必须向网络用户提供源码 |
| 只卖硬件不含软件 | 无 | — |

## 6. 商标

产品描述中出现 "HP"、"LaserJet"、"M1005" 等字样，仅用于说明**兼容性**。
建议在所有对外文案（README、LuCI 页面、包装）加一句：

> HP and LaserJet are trademarks of HP Inc. This project is not affiliated with,
> endorsed by, or sponsored by HP Inc.

同理，`printserver-spl` 的机型名（Samsung、SCX-4321/4521 等）也只用于说明兼容性：

> Samsung and SCX are trademarks of Samsung Electronics Co., Ltd. This project is
> not affiliated with, endorsed by, or sponsored by Samsung Electronics.

`printserver-brlaser` 的机型名（Brother、HL-2140/2240/2260 等）同理：

> Brother and HL are trademarks of Brother Industries, Ltd. This project is
> not affiliated with, endorsed by, or sponsored by Brother Industries.

`martis-print` 在识别到 Canon CAPT 机型（LBP2900、LBP6018 等）时会给出"不支持"提示，
这里出现的 Canon、LBP、CAPT 字样同样只用于说明兼容范围：

> Canon, LBP and CAPT are trademarks of Canon Inc. This project is not affiliated
> with, endorsed by, or sponsored by Canon Inc.

## 7. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-10-26 | 初版：随三模块重组建立，覆盖 4 个自有包 + 2 个 vendored 上游 + 1 个下载型上游 + 8 类运行期依赖 |
| 2026-10-28 | 新增 `printserver-foo2`（8 支 foo2 编码器，与 `foo2xqx` 同一上游树）；矩阵补 9 支编码器口径 |
| 2026-10-28 | 新增 **SpliX**（GPL-2.0-or-later，vendored，含 JBIG-KIT 2.1 的 `jbig85` 子集）；新增 §3.1 记录 0x0E 编码器的一行修复；矩阵补 `splix`；商标节补 Samsung 声明 |
| 2026-10-29 | 重新启用 gs 的 `contrib/` 子系统，新增 §1.2 登记 `gdevhl12.c`（公共领域）、`gdevcd8.c` / `gdevlx32.c`（GPL-2.0-or-later）三个文件；`printserver-gs` 设备白名单由 14 支扩至 36 支 |
| 2026-10-29 | 新增 **brlaser**（`GPL-2.0-or-later`，vendored，commit `2a49e32`）：§1 表、§1.1 原文位置、新增 §3.2 记录"上游零修改 + 自写 `brlaser-pbm.cc` 取代 `main.cc`"；矩阵补 `brlaser`；§2 的 libstdcpp 说明补上 brlaser |
