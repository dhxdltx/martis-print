# Release Notes

## 2026-12-24

本次更新修复了 HP LaserJet Professional M1136 MFP 打印无输出的问题，新增
M1136 / M1132 扫描后端与服务端测试打印，并修复 Android 打印服务提交 300 dpi
Apple URF 光栅被拒的问题。

> **M1136 实机验证**：感谢网友 **@伟大的博弈** 提供 HP LaserJet Professional
> M1136 MFP 实机测试，确认打印（XQX）与扫描（`sane-backend-hpm1136`）均可正常使用。

### 修复

- **M1136 打印有任务但不出纸 / 空白页**（`printserver-foo2`、`foo2xqx`）
  - `foo2xqx` 的 JBIG 参数 `MX` 由 `16` 改为 `0`，与上游 foo2zjs v1.28 对齐。
    `MX=16` 是旧版仅针对 M1005 的值，M1132 / M1136 / M1212nf 同族机型上会导致
    打印无输出或异常；`MX=0` 已在 M1136 实机验证。
  - `devid` 型号表补充 `M1132` / `M1136` / `M1213` / `M1216` → `xqx`，避免把设备
    ID 里的通用 `ZJS` token 误判为 `foo2zjs`，`type=auto` 与 LuCI 状态页不再给出
    错误的 `zjs` 建议。
  - 文档与 LuCI 机型说明补充 M1132 / M1136。

- **Android 打印 300 dpi 光栅被拒**（`martis-print`）
  - Android 打印服务按 `urf-supported` 的 `RS300-600` 选择 300 dpi 的 `image/urf`
    （日志：`urf: page is 300 dpi but this device encodes 600 dpi -- refused`）。
  - `urf.c` / `pwg.c` 对小于编码器分辨率且能整除的页面（如 300 → 600 dpi）按整数倍
    最近邻放大，保持物理纸张尺寸不变，放大后再做 Bayer 抖动；不能整除或高于目标
    分辨率仍按原逻辑拒绝。
  - `ipp.c` 的 PWG `printer-resolution` 检查同步放宽为允许可放大的分辨率。
  - 主机端测试新增 300 → 600 dpi 放大与拒绝用例，23 项全部通过。

### 新增

- **M1136 / M1132 扫描后端 `sane-backend-hpm1136`**（`0.1.0-2`）
  - 针对 HP LaserJet Professional M1136 MFP（USB `03f0:042a`）的 Marvell 平台
    私有扫描协议，用 libusb 重写消息层，不依赖 HP 闭源插件（HP 未提供 MIPS 版）。
  - 支持 `Lineart / Gray / Color`、75–1200 dpi、`Flatbed`、对比度与扫描区域；
    已在 M1136 实机验证可用（彩色路径仍建议按需回归）。
  - 安装后在 `/etc/sane.d/dll.d/hpm1136` 注册，可用 `scanimage -L` 发现。

- **服务端测试打印**（`martis-print`、`luci-app-martis-print`）
  - LuCI 状态页新增「测试打印 / Test print」区块与「打印测试页」按钮。
  - 守护进程轮询 `/var/run/martis-print/test-print` 触发文件，通过同一作业队列
    提交内置 PostScript 测试页（含打印机名、类型、分辨率、纸张、时间、边框与
    5 级灰阶），与客户端作业共用完整管线，9100 / IPP 监听关闭时同样可用。
  - 页面轮询 `job.total / failed / active / last_error` 反馈打印结果；
    `status_json` 透传 `job` 字段，补齐中文文案。

### 升级包

| 包 | 版本 | 说明 |
|---|---|---|
| `martis-print` | `1.0.0-6` | 300→600 dpi 光栅放大、服务端测试打印 |
| `luci-app-martis-print` | `1.0.0-10` | 测试打印页面 |
| `luci-i18n-martis-print-zh-cn` | `261224.47222` | 新增中文文案 |
| `printserver-foo2` | `20201003-3` | `foo2xqx` `MX=0` |
| `foo2xqx` | `20201003-3` | 旧单工具包同步 `MX=0` |
| `sane-backend-hpm1136` | `0.1.0-2` | M1136 / M1132 扫描后端（新包） |

升级示例（OpenWrt 23.05 / ipk）：

```sh
opkg install martis-print_1.0.0-6_mipsel_24kc.ipk \
             luci-app-martis-print_1.0.0-10_all.ipk \
             luci-i18n-martis-print-zh-cn_261224.47222_all.ipk \
             printserver-foo2_20201003-3_mipsel_24kc.ipk \
             sane-backend-hpm1136_0.1.0-2_mipsel_24kc.ipk
/etc/init.d/martis-print restart
```

`/etc/config/martis-print` 保持 `option type 'xqx'`（或 `auto`，已能正确识别
M1136）、`option paper 'A4'`、`option resolution '600x600'` 即可。

### 已知问题

- **iPhone（iOS）AirPrint 提交 300 dpi URF 被拒（未复现、未确认修复）**
  - 反馈：iPhone 16E 通过 iOS 隔空打印（AirPrint）发送的 `image/urf` 为 300 dpi，
    而打印机编码为 600 dpi，服务端以
    `urf: page is 300 dpi but this device encodes 600 dpi -- refused` 拒绝，
    无法打印输出；重新添加打印机、重启服务端、重启手机均无法解决。
  - 对比：同一网络下 Mac 通过 AirPrint 输出的 URF 为 600 dpi，打印正常。
  - 状态：本地没有 iPhone / iPad，无法复现和定位这个差异，**暂未修复**。本次
    `1.0.0-6` 已为 Android 300 dpi URF 增加 300→600 dpi 整数倍放大，理论上同样
    适用于 iOS 的 300 dpi 页面，但**尚未在 iOS 设备上验证**；若升级后仍复现，
    请提供 `logread` 中 `martis-print` 的 `urf:` / `IPP:` 日志以及服务端保存的
    `/tmp/martis-bad.urf`，以便进一步分析 iOS 的实际页面参数。

### 致谢

- 感谢网友 **@伟大的博弈** 提供 HP LaserJet Professional M1136 MFP 实机，协助
  验证打印与扫描功能。
