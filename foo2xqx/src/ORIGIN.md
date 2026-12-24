# 源码来源与改动说明（provenance）

本目录是 foo2zjs 的一个最小子集，只够编译出 `foo2xqx` 一个工具。

## 上游

| 项 | 值 |
|---|---|
| 项目 | foo2zjs（Rick Richardson，最初来自 Robert Szalai 的 `pbmtozjs`） |
| 版本 | **20201003** |
| 上游地址 | https://foo2zjs.rkkda.com/ （镜像：https://github.com/koenkooi/foo2zjs） |
| 许可证 | GPL-2.0-or-later（作者另提供商业授权，见文件头 "contact the author"） |

## 文件来源

| 本目录下的路径 | 上游对应位置 | 是否改动 |
|---|---|---|
| `foo2xqx.c` | `foo2xqx.c` | **是**，见下 |
| `xqx.h` | `xqx.h` | 否 |
| `jbig.c` / `jbig.h` / `jbig_ar.c` / `jbig_ar.h` | 同名 | 否（Markus Kuhn 的 JBIG-KIT 2.1，GPL-2.0-or-later，原样引入） |

没有复制进来的部分：其余 `foo2*` 工具（foo2zjs / foo2hp / foo2lava / foo2oak /
foo2qpdl / foo2slx / foo2hiperc）、`*.drv` PPD、`foo2zjs-pstops.sh` 等
CUPS 过滤器、`getweb` 固件下载脚本、以及**打印机固件 blob**。
最后一项很重要：foo2zjs 里有些机型需要从厂商固件文件里提取数据，那些固件
不属于 GPL 覆盖范围，我们一个都没有带。

## 我们做的改动（GPLv2 §2(a) 要求在文件内显著标注）

只有 `foo2xqx.c` 有改动：三处功能新增，另有一处从上游 v1.28 回移的参数修正。

| 改动 | 作用 | 默认 |
|---|---|---|
| `-F` | 只输出单页片段，跳过 PJL 作业头/尾 | 关 |
| `-K begin` | 只输出作业头的 begin 半段（364 字节） | 关 |
| `-K end` | 只输出作业头的 end 半段（35 字节） | 关 |
| JBIG `MX` 16 → 0 | 对齐上游 `foo2xqx.c` v1.28，兼容 M1132s / M1136 / M1212nf | 固定 |

动机：`martis-print` 的并行页流水线（`martis-print/src/pjpipe.c`）要让 N 个
`foo2xqx` 进程同时编码 N 页，而一个 XQX 作业只能有一份作业头，所以编码进程
必须能"只出页体"，由装配线程统一写作业头。

改动位置在文件内已用 `MODIFICATION NOTICE` 注释块标出（`*/` 之后、
`static char Version[]` 之前）。不带这三个开关时，行为与上游逐字节一致
（已在 8 页/24 页文档上比对过输出，唯一差异是作业头里内嵌的
`YYYYmmddHHMMSS` 时间戳）。

### 与上游的完整比对方法

上游 tarball 没有 vendoring 进本仓库（只需 6 个文件，带整棵树没意义），
审计时需要先取回再比：

```sh
curl -fLo foo2zjs.tar.gz https://foo2zjs.rkkda.com/foo2zjs.tar.gz
tar -xzf foo2zjs.tar.gz && cd foo2zjs
for f in foo2xqx.c xqx.h jbig.c jbig.h jbig_ar.c jbig_ar.h; do
    diff -u "$f" "<本仓库>/src/$f"
done
```

预期：`foo2xqx.c` 只多出 `-F`/`-K` 相关的新增行与那个注释块，其余 5 个文件无差异。
