# brlaser 源码来源与差异说明

本目录下的代码有两个来源，必须分开看：**上游逐字保留的部分**和**我们新写的部分**。

## 1. 上游

| 项 | 值 |
|---|---|
| 项目 | brlaser — open-source CUPS driver for monochrome Brother laser printers |
| 仓库 | <https://github.com/pdewacht/brlaser> |
| 固定点 | commit `2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa`（2023-02-21；2026-10-29 核对时仍是 master 的 HEAD） |
| 获取方式 | `https://github.com/pdewacht/brlaser/archive/2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa.tar.gz` |
| 许可 | **GPL-2.0-or-later**（`COPYING` 为 GPL-2 全文；9 个源文件的头部均写明 "either version 2 of the License, or (at your option) any later version"） |

逐字保留、**一个字节都没有改**：

| 文件 | 行数 | 作用 |
|---|---|---|
| `src/line.cc` / `src/line.h` | 193 / 31 | 行编码器：把一行 1bpp 位图编码成 Brother 的 Substitute/Repeat 命令流 |
| `src/block.h` | 65 | 分块装配：把若干行打包成 `ESC*b<n>w` 数据块，上限 16350 字节 |
| `src/job.cc` / `src/job.h` | 134 / 73 | PJL 作业外层（`@PJL JOB` / `EOJ`、`RAS1200MODE`、`ESC*b1030m`、每 64 行一带、`\f` 出页） |
| `src/brdecode.cc` | 225 | **只用于测试，不装进 ipk**：把编码结果解回 PBM，供 `bench/brlaser_roundtrip.sh` 做逐像素回环比对。留在 `src/` 是为了只有一份副本、一个来源说明 |

核对方法（任何人可复现）：

```sh
curl -sL https://github.com/pdewacht/brlaser/archive/2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa.tar.gz | tar xz
for f in line.cc line.h block.h job.cc job.h brdecode.cc; do
    diff -q brlaser-2a49e328.../src/$f printserver-brlaser/src/$f
done
```

六个文件全部 `diff` 为空（2026-10-29 实测）。

`src/COPYING` 是同一份 tarball 里的 GPL-2 全文，原样保留。

## 2. 未纳入的上游文件

| 文件 | 为什么不要 |
|---|---|
| `src/main.cc` | CUPS 滤镜主程序：解析 `argv[1..6]`、`cupsRasterOpen`、读 `cups_page_header2_t`。我们的管线没有 CUPS，这部分由 `brlaser-pbm.cc` 取代 |
| `src/debug.cc` / `src/debug.h` | `main.cc` 的调试输出辅助，随着 `main.cc` 一起去掉 |
| `brlaser.drv.in` | PPD 模板，CUPS 专用 |
| `test/` | 上游单元测试（lest 框架），输入是 CUPS 光栅样本，跑不起来；等价覆盖由 `bench/brlaser_roundtrip.sh` 的回环比对提供 |

## 3. 我们新写的

| 文件 | 作用 |
|---|---|
| `src/brlaser-pbm.cc` | 上游 `main.cc` 的替代品：从 stdin 读 **PBM P4**（Ghostscript `pbmraw` 的输出），逐页喂给 `job::encode_page()`。多了 `-r` 解析与 `PJ_*` 环境变量（纸张、纸盒、介质、份数、省墨），少了全部 CUPS 依赖 |

为什么换掉的是输入侧而不是编码器：`job::encode_page(params, lines, linesize, nextline_fn)` 的最后一个参数是个回调，上游用 `cupsRasterReadPixels()` 填一行，我们用自己的 PBM 读行填同样的缓冲。**编码器与协议层因此一行都不用动**——这也是"回环测试能证明编码正确"的前提。

### 3.1 极性约定（不改字节的原因）

brlaser 的运行前提是"0 = 白、1 = 黑"：

- `line.cc` 把整行为 0 视为空白页，直接输出单字节 `0xFF`；
- CUPS 1bpp 光栅与 PBM P4 都是 MSB-first 打包、`0` 为白。

两者一致，所以 `brlaser-pbm.cc` 原样传递字节，不做反相。若将来给这里加反相，**必须先看 `all_zeros()`**：反相会让空白页被编成一整页黑。

## 4. 验证方式

上游 `test/` 里的单元测试依赖 CUPS 光栅样本，直接跑不了；但 `brdecode.cc` 是自足的，编译机上可以：

```sh
# 编码
rastertobrlaser -r600 < page.pbm > page.prn
# 解码（上游未改动的代码）
g++ -std=c++14 -o brdecode brdecode.cc line.cc
./brdecode < page.prn > back.pbm
# 比对：两边 P4 头里的宽度会差（brdecode 按整字节输出），比负载
cmp <(tail -c +$((hdr+1)) page.pbm) <(tail -c +$((hdr+1)) back.pbm)
```

`bench/brlaser_roundtrip.sh` 就是这条链路的自动化版本：逐像素回环比对 + 协议结构断言（PJL 头、`ESC*b1030m`、每带行数、`\f` 收尾）。

## 5. 许可与分发

- 上游与本包均为 `GPL-2.0-or-later`，与 gs（AGPL-3.0+）、martis-print（GPL-2.0+）兼容；
- 与 `printserver-spl`（SpliX，**GPL-2.0-only**）**不构成同一作品**：两者是各自独立的可执行文件，只经管道相邻。这一点与 `三模块分包与GPL合规方案.md` 的红线一致；
- `COPYING` 随源码保留（`src/COPYING`，GPL-2 全文），任何裁剪都不得删除；
- 修改记录：我们**没有修改**上游任何一行；新增文件 `brlaser-pbm.cc` 自带 SPDX 标识，按 GPL-2.0-or-later 分发。
