# 源码来源与改动说明（provenance）

本目录不是独立编写的代码，而是从上游裁出来的一份"最小可编译子集"。
GPL-2.0-or-later 要求随二进制提供对应源码，并**显著标注改动**；这份文件就是
那个标注。改动之前请先读一遍。

## 上游

| 项 | 值 |
|---|---|
| 项目 | sane-backends（SANE - Scanner Access Now Easy） |
| 版本 | **1.4.0** |
| 上游地址 | http://gitlab.com/sane-project/backends （镜像 git://git.debian.org/sane/sane-backends.git） |
| 采用的 backend | `backend/hpljm1005.c`，作者 Philippe Rétornaz（2007–2008） |
| 许可证 | GPL-2.0-or-later **+ SANE linking exception** |

## 文件来源

| 本目录下的路径 | 上游对应位置 | 是否改动 |
|---|---|---|
| `backend/hpljm1005.c` | `backend/hpljm1005.c` | **否**，与上游 1.4.0 逐字节一致 |
| `backend/sane_strstatus.c` | `backend/sane_strstatus.c` | **否**，逐字节一致 |
| `include/sane/*.h`（29 个） | `include/sane/*.h` | **否**，逐个 `cmp` 全部一致 |
| `include/sane/config.h` | 上游由 `./configure` + `autoheader` 生成 | **是**，本目录手写的最小替代 |

没有复制进来的部分：其余 60+ 个 backend、`frontend/`（scanimage 等）、
`doc/`、`po/`、autotools 构建系统。裁剪目的是让它在 MT7621 这种 mipsel
设备上以 ~60KB 的体积独立编译，而不是替换发行版的 sane-backends。

### 唯一新增的文件：`include/sane/config.h`

上游的 `config.h` 是构建产物，git archive 里没有，只有 `config.h.in`。
本目录里的 `config.h` 是手写的，只定义 `sanei_usb` / `sanei_config` /
`sanei_debug` 需要的宏（`PACKAGE_VERSION`、`SANE_CURRENT_MAJOR` 等），
内容见文件头注释。它不改变任何后端行为。

### 比对方法（每次升级上游后请重跑）

```sh
curl -fLo sb.tgz https://gitlab.com/sane-project/backends/-/archive/1.4.0/backends-1.4.0.tar.gz
tar -xzf sb.tgz && cd backends-1.4.0
diff -u backend/hpljm1005.c   <本仓库>/src/backend/hpljm1005.c      # 应为空
diff -u backend/sane_strstatus.c <本仓库>/src/backend/sane_strstatus.c  # 应为空
for f in include/sane/*.h; do cmp "$f" "<本仓库>/src/$f" || echo "DIFF $f"; done
```

2026-10-26 实测结果：`hpljm1005.c` 差异 0 行，`sane_strstatus.c` 一致，
29/30 头文件一致，仅 `config.h` 为本项目新增。**GPL-2.0 §2(a) 的"显著标注
改动"义务因此只涉及这一个手写文件，已在上面注明。**

构建方式见上级目录的 `Makefile`：直接 `$(TARGET_CC) -fPIC` 编成
`libsane-hpljm1005.so.1.0.0`，由 `libsane-dll` 通过
`/etc/sane.d/dll.d/hpljm1005` 这个单行文件 dlopen。

## 为什么不用 feeds 里的 sane-backends 包

1. feeds 里是 1.0.32，hpljm1005 的行缓冲 bug 会直接体现在扫描结果上；
2. 依赖 `sane-backends` 会连带拉进"全部 backend"的元包，在这类设备上体积不可接受；
3. 我们只需要**一个** backend，vendoring 反而是最省事、最可复现的做法。

## 许可

`backend/hpljm1005.c` 与 `backend/sane_strstatus.c` 头部保留了完整的
GPL-2.0-or-later 声明与 SANE linking exception 原文，**不得删除**。
仓库根的 `LICENSES/GPL-2.0.txt` 是许可证全文，随二进制一起分发。
