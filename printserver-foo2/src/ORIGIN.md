# 源码来源与改动说明（provenance）

本目录是 foo2zjs 的一个子集：只包含打印服务器会用到的 9 个编码器，以及它们
共用的 JBIG 算术编码器。

## 上游

| 项 | 值 |
|---|---|
| 项目 | foo2zjs（Rick Richardson，最初来自 Robert Szalai 的 `pbmtozjs`） |
| 版本 | **20201003**（`foo2zjs.tar.gz`） |
| 上游地址 | https://foo2zjs.rkkda.com/ （镜像：https://github.com/koenkooi/foo2zjs） |
| 许可证 | GPL-2.0-or-later（作者另提供商业授权，见各文件头 "contact the author"） |

源码树取自 GitHub 镜像的 master 分支（与 20201003 tarball 同源；各文件的
`$Id` 版本号与 tarball 一致）。

## 文件来源

| 本目录下的路径 | 上游对应位置 | 是否改动 |
|---|---|---|
| `foo2xqx.c` | `foo2xqx.c` | **是**，见下 |
| `foo2zjs.c` `foo2hp.c` `foo2qpdl.c` `foo2slx.c` `foo2lava.c` `foo2hbpl2.c` `foo2hiperc.c` `foo2oak.c` | 同名 | 否 |
| `xqx.h` `zjs.h` `qpdl.h` `slx.h` `hbpl.h` `hiperc.h` `oak.h` `cups.h` | 同名 | 否 |
| `jbig.c` / `jbig.h` / `jbig_ar.c` / `jbig_ar.h` | 同名 | 否（Markus Kuhn 的 JBIG-KIT 2.1，GPL-2.0-or-later，原样引入） |

没有复制进来的部分：`*.drv` / `*.1in` man page、`foo2zjs-pstops.sh` 等 CUPS
过滤器、`getweb` 固件下载脚本、`*.icm` 色彩配置文件、`foomatic-db/`、
以及**打印机固件 blob**。最后一项很重要：foo2zjs 里有些机型需要从厂商固件
文件里提取数据（`arm2hpdl` 之类），那些固件不属于 GPL 覆盖范围，我们一个都
没有带，也不调用需要它们的代码路径。

色彩管理：上游 wrapper 可以挂 `.icm` 做 ICC 校色，我们没有带这些文件，因此
彩色机型走驱动内置的默认转换（`-A` / `-B` / `-S` 都保持默认关）。

## 我们做的改动（GPLv2 §2(a) 要求在文件内显著标注）

只有 `foo2xqx.c` 有改动：三处功能新增，另有一处从上游 v1.28 回移的参数修正。

| 改动 | 作用 | 默认 |
|---|---|---|
| `-F` | 只输出单页片段，跳过 PJL 作业头/尾 | 关 |
| `-K begin` | 只输出作业头的 begin 半段（364 字节） | 关 |
| `-K end` | 只输出作业头的 end 半段（35 字节） | 关 |
| JBIG `MX` 16 → 0 | 对齐上游 `foo2xqx.c` v1.28（OpenPrinting/foo2zjs master） | 固定 |

`MX=16` 是旧版 foo2xqx 只针对 M1005 写的值。上游 v1.28 把 `MX` 改成 0 并加入
HP LaserJet Pro M1132s / M1212nf 支持；M1136 与 M1132 同平台，实机上 `MX=16`
会导致打印无输出/异常，`MX=0` 是已知兼容参数（参见 `ac1982/M1136-Mac-Driver`
的 PROTOCOL.md）。该值改后 M1005 仍按上游行为工作。

动机：`martis-print` 的并行页流水线（`martis-print/src/pjpipe.c`）要让 N 个
`foo2xqx` 进程同时编码 N 页，而一个 XQX 作业只能有一份作业头，所以编码进程
必须能"只出页体"，由装配线程统一写作业头。

**为什么只有 foo2xqx 有这三个开关**：并行流水线目前只对 XQX 生效。其余 8 个
编码器的压缩算法（ZjStream/QPDL/HBPL2 用 RLE 或轻量 LZ，不做 JBIG 算术编码）
在 MT7621 上单页耗时不到 0.2 s，比 Ghostscript 渲染一页（约 1 s）小一个数量级，
并行它们没有收益，反而要为每个驱动各维护一份作业帧切分补丁。详见
`../打印机类型支持-实现与验证.md`。

不带这三个开关时，`foo2xqx` 行为与上游逐字节一致（已在 8 页/24 页文档上比对，
唯一差异是作业头里内嵌的 `YYYYmmddHHMMSS` 时间戳）。

### 与上游的完整比对方法

上游 tarball 没有 vendoring 进本仓库，审计时需要先取回再比：

```sh
curl -fLo foo2zjs.tar.gz https://foo2zjs.rkkda.com/foo2zjs.tar.gz
tar -xzf foo2zjs.tar.gz && cd foo2zjs
for f in foo2zjs.c foo2hp.c foo2qpdl.c foo2slx.c foo2lava.c foo2hbpl2.c \
         foo2hiperc.c foo2oak.c xqx.h zjs.h qpdl.h slx.h hbpl.h hiperc.h \
         oak.h cups.h jbig.c jbig.h jbig_ar.c jbig_ar.h; do
    diff -u "$f" "<本仓库>/src/$f"
done
diff -u foo2xqx.c <本仓库>/src/foo2xqx.c
```

预期：只有 `foo2xqx.c` 多出 `-F`/`-K` 相关的新增行与一个 `MODIFICATION
NOTICE` 注释块，其余 19 个文件无差异。
