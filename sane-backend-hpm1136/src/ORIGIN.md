# hpm1136 — HP LaserJet M1136/M1132（Marvell 扫描协议）后端说明

> 状态：**已在 M1136 真机上验证可用**（2026-12-24 用户确认）。最初是在没有
> 实机的条件下通过交叉编译、静态检查和协议分析完成的，真机验收后已于当天
> 记录为可用；后续改动仍需重新做实机回归。

## 1. 背景与开源调研结论

| 项 | 结论 |
|---|---|
| 机型 | HP LaserJet Professional M1136 MFP（同族 M1132、M1212nf），USB `03f0:042a` |
| 打印 | 主机型（host-based），XQX 协议，`print.type=xqx`（foo2xqx） |
| 扫描 | Marvell（Tsunami）平台，USB 接口 `ff/ff/ff`，HP 私有 `ASP\x01` 消息协议 |
| HPLIP | 开源部分只有 `scan/sane/marvell.c` 前端；真正的扫描命令序列在闭源插件 `bb_marvell-<arch>.so` 里（随 `hplip-*-plugin.run` 分发） |
| MIPS 可用性 | HP 只提供 x86_32 / x86_64 / arm32 / arm64 插件，**没有 MIPS 版本**；OpenWrt packages #14830 已确认 M1132 在 MT7621 上因缺插件无法扫描 |
| 其它开源实现 | 未找到公开的 M1136/M1132 扫描驱动或协议文档。`ac1982/M1136-Mac-Driver` 只做打印（XQX），明确不含扫描 |

因此本后端走的是：**用 HPLIP 开源前端（MIT）的选项模型 + libusb，直接重写
Marvell 消息层**。没有复制或链接任何 HP 二进制；协议行为通过静态分析
`hplip-3.22.10-plugin.run` 内的 `bb_marvell-x86_64.so` 导出符号
（`bb_open` / `bb_start_scan` / `bb_get_image_data` 等）得到。

## 2. 已实现的协议（据 bb_marvell 反汇编）

USB 通道：接口 class/subclass/protocol = `ff/ff/ff`，claim 后直接 bulk OUT/IN，
**没有 1284.4/MLC 封装**（对应 HPLIP `models.dat` 的 `io-mfp-mode=1` 与
`musb_comp_channel_open` 的 `FD_ff_ff_ff`）。

消息帧：32 字节，全部大端字段：

```
offset 0x00  u32 magic = 0x41535001 ("ASP\x01")
offset 0x04  u32 type
offset 0x08  u32 f2
offset 0x0c  u32 f3
offset 0x10  u32 status (0 = ok; type 3 / 0x0f 的回复不检查)
offset 0x14  u32 len    (随后负载字节数)
offset 0x18  u32 f6
offset 0x1c  u32 f7
```

已实现的控制流（对应插件导出函数的调用顺序）：

1. `bb_open`：发 `type=8`（set_default）→ 读回复校验 type/status；失败发
   `type=0x15`（reset）并 sleep 1。然后发 `type=6`，循环收消息直到
   `type=6`；该消息后紧跟 100 字节 settings（大端 dword，字段偏移
   `0x50=y1, 0x54=x1, 0x58=y2, 0x5c=x2`，单位为 1/100 inch）。
2. `bb_start_scan`：发 `type=0` 等回复 0 → 发 `type=7` + 100 字节
   scan_job_settings（字段见 `proto_start()`，含 contrast/resolution/模式码/
   四边坐标/设备原始边界）等回复 7 → 发 `type=2` 等回复 2 → 等待
   `type=5` 数据头消息，得到 24 字节 data header 与后续负载长度。
3. 数据消息 `type=5`：负载开头 24 字节为 6 个大端 dword：
   `h0` 层/格式码（3/4/5 = R/G/B 层，6 = 灰，10/12 = 新式合并彩行）、
   `h3`、`h4` 每行像素数、`h5` 行 stride；其余为厂商字段。
   插件用 `h5*h3` 作为每行消耗字节数、复制 `h4` 像素，因此会丢弃行尾
   `0xFF` 填充（与 M1005 的 hpljm1005 行为一致）。
4. 状态消息：`0x4` 用户取消；`0x9` 重新下发 settings 并置 state=1；
   `0xb`/`0xe` 置 state2=3/4；`0xc` 置 state=2；`0xa`/`0xd` 置 state3=5/6。
   读取循环在 `state==2/7` 或 `state2==4` 时认为本页结束。
5. `bb_end_scan`：正常结束时发 `type=3`，循环收消息直到 type 3/4（途中遇到
   type 5 继续读完数据）；否则发 `type=1`（unlock）等回复 1。

像素输出：Gray/Lineart 从 plane0 取每行 `h4` 字节 8-bit 灰度；Color 走
R/G/B 三平面缓冲交错（`h0=10/12` 时走单缓冲三行打包交错，字节序按插件
`0x1341` 例程）。Lineart 由本后端按阈值 128 转 1bpp（MSB 在前，1=黑）。

## 3. 与上游/许可

| 文件 | 来源 | 许可 |
|---|---|---|
| `src/backend/hpm1136.c` | 本项目新写（参考 HPLIP `scan/sane/marvell.c` 的选项模型与 `marvell.h` / `marvelli.h` 结构语义） | GPL-2.0-or-later（本项目） |
| `src/backend/sane_strstatus.c`、`src/sanei/*`、`src/include/sane/*` | sane-backends 1.4.0 最小可编译子集，与本仓库 `sane-backend-hpljm1005/src` 相同 | GPL-2.0-or-later + SANE linking exception |
| `src/include/sane/config.h` | 本项目手写最小构建配置 | — |

参考但不随包分发的资料：

- HPLIP 3.22.10 `scan/sane/marvell.c` / `marvell.h` / `marvelli.h`（MIT）
- HPLIP 3.22.10 `io/hpmud/musb.c` / `hpmud.h`（MIT）：确认 `HP-MARVELL-SCAN`
  通道在 USB 上就是 `ff/ff/ff` 原始 bulk
- `data/models/models.dat`：`hp_laserjet_professional_m1136_mfp`，
  `scan-type=8`（MARVELL2）、`scan-src=1`（仅平板）、`io-mfp-mode=1`
- `hplip-3.22.10-plugin.run` 中的 `bb_marvell-x86_64.so`：仅作互操作静态分析，
  **未分发、未链接**

## 4. 已知风险 / 真机验证要点

没有真机，以下都属于**待验证假设**，上机时建议先开
`SANE_DEBUG_HPM1136=255` 并配 `usbmon` 抓包对照：

1. 设置块 100 字节里未用到的字段（`0x24`、`0x2c..0x38`）在插件里不参与字节
   序转换；本实现按 0 下发，若设备校验这些字段需补默认值。
2. `h3` 在插件中与 `h5` 相乘作为行 stride；本实现假设 `h3=1` 或 `h5*h3`
   等于实际行字节数。若真机 stride 计算不同，需按抓包修正 `data_chunk()`。
3. 彩色路径的字节序（`h0=10/12` 的 `(row1,row2,row0)` 顺序）直接照搬插件
   反汇编，可能因通道排列需调整。
4. 行尾填充：灰度/单色行按插件逻辑丢弃 `stride - width` 字节；若真机不发
   填充或填充值不是行尾，需要调整。
5. 打开设备时若 `libusb_claim_interface` 报 `BUSY`，先确认 usblp 只绑了打印机
   接口，本后端会自动 detach `ff/ff/ff` 接口上的内核驱动（若有）。
6. 首次扫描若出现 `EPROTO (-71)`，按社区记录断电重插一次通常可恢复。

## 5. 构建与安装

OpenWrt SDK（23.05.5，ramips/mt7621）中把本目录放入
`package/printserver-feed/sane-backend-hpm1136`，然后：

```sh
make package/printserver-feed/sane-backend-hpm1136/compile V=s
```

产物：`sane-backend-hpm1136_0.1.0-1_mipsel_24kc.ipk`，安装内容：

```
/usr/lib/sane/libsane-hpm1136.so.1.0.0
/usr/lib/sane/libsane-hpm1136.so.1
/etc/sane.d/dll.d/hpm1136
/usr/share/doc/sane-backend-hpm1136/PROTOCOL.md
```

依赖：`libsane`、`libusb-1.0`（与 `sane-backend-hpljm1005` 相同）。装好后可用：

```sh
scanimage -L
scanimage -d hpm1136:001:00X --mode Gray --resolution 300 --format=png > out.png
```
