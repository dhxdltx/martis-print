# 源码来源与改动说明（printserver-spl）

## 1. 上游

| 项目 | 值 |
|---|---|
| 仓库 | https://github.com/OpenPrinting/splix |
| 提交 | `7a802180c7b50802aaa16bbd2b3e326237286730` |
| 日期 | 2026-08-19 |
| 版本号（`include/version.h`） | `VERSION "2.0.0"` / `PPDVERSION "2.0.0"` |
| 许可证 | GPL-2.0-or-later |

`src/src/*.cpp`、`src/include/*.h` 与上游一致，**只有一处一行改动**（见第 7 节，
`algo0x0e.cpp` 里一个把 `0xff` 写错目标的打字错误）。除此之外零 diff，升级只需
换上新的 `src/` 目录并重新确认那一行还在。

审计方法（在任意有上游仓库的机器上）：

```sh
git clone https://github.com/OpenPrinting/splix /tmp/splix
git -C /tmp/splix checkout 7a802180c7b50802aaa16bbd2b3e326237286730
diff -r /tmp/splix/src      printserver-spl/src/src
diff -r /tmp/splix/include  printserver-spl/src/include
```

第一条 `diff` 只应输出 `algo0x0e.cpp` 的 76–81 行那一处（`data[` → `output[`），
第二条必须为空。`src/src/pstoqpdl.cpp` 在构建时被 `Build/Prepare` 删除（它是
SpliX 的另一个 CUPS 滤镜，我们从 Ghostscript 来，用不到），源文件本身仍在仓库
里以保持上游完整。

## 2. 为什么不链 libcups

SpliX 只用到 13 个 libcups 入口点：PPD 读取（`ppdOpenFile` / `ppdFindAttr` /
`ppdFindMarkedChoice` / `ppdPageSize` / `ppdMarkDefaults` / `ppdClose` /
`cupsParseOptions` / `cupsMarkOptions` / `cupsFreeOptions`）与 CUPS raster
读取（`cupsRasterOpen` / `cupsRasterReadHeader` / `cupsRasterReadPixels` /
`cupsRasterClose`）。

OpenWrt 的 `libcups` 是 2.2.12，依赖 `zlib libpthread libpng libjpeg
libusb-1.0`，安装后约 700 KB。为了这 13 个函数把一整套 IPP/HTTP/打印目的
地管理搬上路由器并不划算，所以 `src/compat/` 自己实现它们：

```
src/compat/cups/cups.h      cups_option_t 与选项串解析
src/compat/cups/ppd.h       PPD 类型与 9 个读取函数
src/compat/cups/raster.h    420 字节 v1 页头 + 4 个 raster 函数
src/compat/cups_compat.c    实现
```

**语义照抄真 CUPS**，两个反直觉的点都有实测依据（`bench/ppdprobe.c`、
`bench/ppdprobe2.c`）：

1. 对 `*QPDL BandSize: "128"` 这种行，CUPS 存的是
   `name="QPDL"`、`spec="BandSize"` —— **第一个词是 name**，正好对应 SpliX
   的 `ppdFindAttr(ppd, "QPDL", "BandSize")` 调用顺序。
2. `*PageSize A4/A4: "<</PageSize[595 842]>>"` 这种 **choice 行不进属性表**，
   所以 `ppdFindAttr(ppd, "PageSize", NULL)` 返回 NULL，SpliX 才会退到
   `ppdFindMarkedChoice("PageSize")` 拿到 `"Letter"` 这种名字而不是一段
   PostScript。

验证口径（`bench/spl_verify.sh`）：同一份源码分别链真 libcups 与本实现，
对上游 **全部 234 个 PPD** 逐字段比对（BandSize / QPDLVersion /
DocHeaderValues / PJL 前后缀 / ModelName / Manufacturer / ColorDevice /
默认纸张与四个边距），输出必须完全一致；再对同一份 raster 比对 QPDL 字节流，
必须逐字节相同。

## 3. src/pbm2raster.c（本项目新写）

Ghostscript 输出的是 P4 原始位图，SpliX 要的是 CUPS raster。这个桥负责转换，
约 250 行。CUPS raster 的线格式（实测自 `bench/mkrast2.c` 用真 libcups 写出的
参考流）：

```
4 字节    sync 0x52615333，小端（磁盘上是 33 53 61 52，不是 "RaS3" 字符串）
1796 字节 v2 页头，整数全部小端
N 字节    像素，cupsBytesPerLine × cupsHeight，不压缩 —— 没有长度字段
```

两个坑都踩过：写 420 字节 v1 头会让真 libcups 少读 1376 字节并把像素吃掉；
把 sync 写成 ASCII 字符串会被真 libcups 直接判定为非 raster 流。

字段语义上有一处是 SpliX 的私有约定：`cupsCompression` **不是** CUPS 的压缩
方式，而是 QPDL 的分带压缩算法号（13=0x0D、17=0x11、19=0x13、21=0x15）。
CUPS 平时是从 PPD 的 `*ColorModel` 的 `setpagedevice` 字典里把它抄进页头的；
在我们的管线里没有这一步，所以由桥直接按 PPD 的值写入（默认 13）。
写错的值会让编码器在输出几百字节头部后报
`Compression algorithm 0x.. does not exist`。

## 4. src/libjbig/（JBIG-KIT 2.1）

QPDL 的 0x13（整页）与 0x15（分带）两种算法是 JBIG 压缩，SpliX 调用
`jbg85_enc_*`。这里 vendoring 了 JBIG-KIT 2.1 的 `jbig85.c` 与 `jbig_ar.c`
（Markus Kuhn，GPL-2.0-or-later，与 `printserver-foo2` 里的 `jbig.c` 同一上游、
同一版本）。`pbm2raster` 不用它；只有 `rastertoqpdl` 在用。

## 5. files/ppd/

四个 PPD 直接取自上游 `ppd/`，未修改：

| 文件 | 机型 | QPDL 版本 | 分带 | 头字节 | 压缩 |
|---|---|---|---|---|---|
| `scx4521f.ppd` | Samsung SCX-4521F / **4x21S 系列（4321、4521HS/NS）** | 1 | 128 | `<0><2><1>` | 0x0D |
| `scx4216f.ppd` | Samsung SCX-4216F | 1 | 128 | `<0><2><1>` | 0x0D |
| `scx4200.ppd` | Samsung SCX-4200 | 1 | 128 | `<0><2><1>` | 0x0D |
| `scx4500.ppd` | Samsung SCX-4500 | 1 | 128 | `<0><2><1>` | 0x0D |

上游 `ppd/` 一共 234 个 PPD，覆盖 Samsung、Xerox、Dell、Lexmark、Konica
Minolta 等。加机型不需要改代码：把对应 PPD 拷到
`/usr/share/martis-print/spl/` 并在设置里选它即可 —— 方言参数全在 PPD 里。

## 6. 许可与合规

- SpliX：**`GPL-2.0-only`**。45 个源文件的头都是 `GNU General Public License as
  published by the Free Software Foundation; version 2 of the License`，
  **没有 "or any later version" 那句**——按 GPLv2 §9，指定了版本号又没给"或更高"
  选项时就没有升级余地，所以是 v2-only，不是 `-or-later`。本包因此声明
  `PKG_LICENSE:=GPL-2.0-only`。
- 推论（必须遵守）：`printserver-spl` 里的可执行文件**不得与 GPLv3+/AGPL 代码链接**。
  它与 `martis-print`、`gs` 的关系始终是"不同进程 + 管道"（聚合），所以不受影响；
  详见根目录 `三模块分包与GPL合规方案.md` §4.2。
- 有 1 处一行修改（第 7 节），已在此记录并在 `files/patches/` 保留补丁原文，
  符合 GPL-2 §2(a) 的"显著修改说明"要求。
- JBIG-KIT 2.1：GPL-2.0-or-later，未修改（`src/libjbig/jbig85.c` 与 `jbig85.h`
  的版权头原文保留；上游未附独立 COPYING 文件，条款以文件头为准）。
- `src/compat/`、`src/pbm2raster.c`、`Makefile`、`files/patches/`：本项目自有，
  `GPL-2.0-or-later`（可以比包整体更宽松，但不能更严）。
- 本包不与 Ghostscript 链接、不共享头文件、不编进同一可执行文件；两者通过
  管道通信，因此 AGPL 的 §13 不适用（详见根目录
  `三模块分包与GPL合规方案.md`）。

## 7. 唯一的上游改动：0x0E 编码器的空像素写错目标

补丁：`files/patches/0001-algo0x0E-pad-blanks-into-output.patch`

`algo0x0e.cpp` 的 `addLiteralSequence()` 负责输出一个 literal 段：2 字节控制字
（其中包含"literal 长度 + 空像素数"）、literal 数据、然后是若干个 0xFF 空像素。
最后那个循环写错了目标：

```c
    /* Pad with required blanks. */
    for(w=0;w<blanks;w++){
        data[outputSize++] = 0xff;      /* 写进了输入位图 */
    }
```

后果有两个，都在 300dpi A4 噪声页上实测到：

1. `blanks` 个字节在输出流里保持**未初始化**，被原样发给打印机。同一份源码的
   两个构建（一个链真 libcups、一个链替身层）对同一张图输出的 1 MiB 流里有
   **7 个字节不同**，全部落在 band 0（唯一一次拿到"新"输出缓冲的带）。
2. 这些写操作把 0xFF 抹到输入位图的 `outputSize` 偏移处，即同一带里稍后才编码
   的那些行。

结构上流仍然合法（长度字段自洽），纯色页也完全看不出来（每段都走复制运行的分支，
根本到不了这个循环）。但真实内容页会多出几个错点，而且让"同一份源码两次构建"的
输出不一致——所以按注释的原意改成写 `output`。

改完之后 `bench/spl_verify.sh` 在噪声页上得到 `cups` 与 `compat` 两个构建的
1 004 446 字节 QPDL **逐字节相同**；改之前是 7 字节不同。这个补丁不影响 PPD 解析
（234/234 逐字段一致）与 raster 读取（1 087 480 字节像素完全相同）。
