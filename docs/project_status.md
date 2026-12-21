# 项目状态

当前版本 V1.3，目标平台 Windows x86/x64。V1.3 已生成本地快照并准备提交。V1.2 已发布至 GitHub。

统一发布脚本 `build/release-all.ps1` 一次构建四种交付文件：x86 普通版、x64 普通版、x86 Crinkler 版、x64 UPX 版。现有单架构调试构建仍由 `build/jscript/build.js` 提供。Crinkler x86 版需要 SSE4.2。

V1.0 初始构建：x86 普通版 12,800 B；x64 普通版 14,336 B；x86 Crinkler 版 4,426 B；x64 UPX 版 8,192 B。

构建：`powershell -ExecutionPolicy Bypass -File build/release-all.ps1`。V1.0 的 Crinkler 4,426 B 文件大小保留为历史参考；`dist/` 不纳入源码仓库。

V1.1 验证通过：x86 普通版 12,800 B；x64 普通版 14,336 B；x86 Crinkler 版 5,113 B；x64 UPX 版 8,192 B。正式 x86 Crinkler 构建固定传入 `/HASHSIZE:1`（1 MiB），构建输出确认 `Hash size: 1 MB`。PE 架构检查正确，UPX 自检通过；Crinkler x86 后台启动后优先级为 High、工作集约 8.36 MiB，托盘窗口 PID 匹配并正常退出。构建有一条 `DefWindowProcW` forward RVA 警告，Crinkler 自动替换为 `NtdllDefWindowProc_W`，未影响构建和启动。

发布说明：`docs/releases/V1.1.md`。V1.1 快照位于 `dist/V1.1/`，map/obj 位于其中的 `build-support/`；`dist/` 根目录不放构建产物。构建命令：`powershell -ExecutionPolicy Bypass -File build/release-all.ps1`。发布资产包含四种架构/压缩组合。

2026-12-11 开发验证：历史波形增加电池端功率曲线，复用 CPU 时间轴并使用右侧瓦特刻度。通过 PowrProf 的 `CallNtPowerInformation(SystemBatteryState)` 读取，窗口隐藏时不查询电池状态；无有效数据时显示提示并保留 CPU 曲线。

以 `powershell -ExecutionPolicy Bypass -File build/release-all.ps1 -Version V1.2-dev` 构建四种变体通过：x86 14,336 B、x64 16,384 B、x86 Crinkler 6,084 B、x64 UPX 8,704 B。x86/x64 PE 架构正确，未压缩版本导入 PowrProf 的 `CallNtPowerInformation`，UPX 自检通过。隔离运行检查通过：进程为 High 优先级，历史窗口可见并能重绘，私有内存约 1.79 MiB。当前验证机报告无电池，因此真实电池功率曲线数值尚未在带电池设备上验证。该功能尚未作为正式版本发布。

2026-12-12 修复放电曲线和负刻度异常：图表计算混用有符号与无符号 64 位数值，负功率被转换成巨大的无符号值。改为全程显式使用有符号 64 位运算。正负刻度及曲线坐标样本验证通过；四种构建和隔离 GUI 检查通过。实机放电数据仍待带电池设备确认。

2026-12-12 开发中：托盘悬停提示在有有效电池读数时附加充/放电瓦数；日志开启时随 CPU 采样读取功率，日志关闭后只在历史图表显示或指针悬停托盘图标时读取。CSV 新版字段为 `battery_power_mw,battery_valid`，写入 `%LOCALAPPDATA%\miniTask\cpu-v3.csv`，旧 `cpu-v2.csv` 保留。新增 32×32、4-bit indexed PNG 并嵌入普通 x86、x64 和 x64 UPX 构建；Crinkler 不支持 PE 图标资源，故 x86 Crinkler 版本不含图标。V1.2-dev 初始构建大小：x86 16,384 B、x64 17,920 B、x86 Crinkler 6,742 B、x64 UPX 9,728 B，均小于 20 KB。悬停功率的真实读数尚未在带电池设备验证（本机 `BatteryPresent=0`）。

2026-12-12 曾尝试在 AC 状态切换后隐藏 3 秒电池读数，随后按用户要求撤销；有效 `Rate` 原样显示并写入 CSV，不做 ±200 W 截断。当前测试机没有电池，插拔瞬态仍待用户设备验证。

2026-12-13 将电池后端切换到 SetupAPI + `IOCTL_BATTERY_QUERY_STATUS`，按采样重新查询 tag，缓存设备句柄；无设备时每 5 秒重扫，已打开设备查询失败时下个采样立即重枚举。四种 V1.2-dev 构建通过：x86 17,408 B、x64 18,944 B、x86 Crinkler 7,132 B、x64 UPX 10,240 B，均小于 20 KB；导入检查确认不再依赖 PowrProf，UPX 自检和验证版托盘启动/正常退出检查通过。当前验证机没有电池，设备上的实际功率及 AC 插拔恢复速度待用户实测。

2026-12-13 修复 x86 实机电池数据始终缺失：`IOCTL_BATTERY_QUERY_TAG` 输入参数由错误的 `BATTERY_WAIT_STATUS` 改为 4 字节超时值。四变体重建通过：x86 17,408 B、x64 18,944 B、x86 Crinkler 7,214 B、x64 UPX 10,240 B；UPX 自检、独立 x86 验证版启动和退出检查通过。本机没有电池，实际电池读数、曲线和 AC 插拔恢复速度待用户实测。

2026-12-13 开发更新：对超过 ±200 W 的功率样本暂存过滤最多 2 秒，期间正常值立即显示；托盘 CPU 图标在负荷条上绘制最近采样的整数百分比，并随数字变化重绘。四种 V1.2-dev 构建：x86 18,432 B、x64 19,456 B、x86 Crinkler 7,758 B、x64 UPX 10,752 B；UPX 自检通过。用户设备验证待进行。

2026-12-13 历史波形更新：窗口顶端显示当前 CPU 百分比和带正负号的电池功率值，无效时标为“暂无读数”。四种版本重建通过：x86 18,944 B、x64 19,456 B、x86 Crinkler 7,579 B、x64 UPX 10,752 B；UPX 自检通过。

2026-12-13 窗口体验更新：历史波形窗口整窗 alpha 为 220/255，首次打开默认位于主显示器工作区右上角；拖动或缩放结束后将窗口矩形持久化到 `HKCU\Software\miniTask`，若保存位置已离开所有显示器则恢复默认位置。四种版本重建通过：x86 19,456 B、x64 19,456 B、x86 Crinkler 8,239 B、x64 UPX 10,752 B；UPX 自检通过。

2026-12-13 电池瞬态逻辑修正：AC 状态在电池采样前后都检查；超过 ±200 W 的读数最多过滤 2 秒，并用最近正常读数替代显示、绘图和记录；读数恢复正常时立即显示新值，持续高读数 2 秒后放行。最新构建：x86 19,456 B、x64 19,456 B、x86 Crinkler 8,164 B、x64 UPX 10,752 B。

2026-12-13 发布 V1.2：提交 `05b594f`，标签 `V1.2`；GitHub Release https://github.com/stonechs/miniTask/releases/tag/V1.2。发布包含 x86、x64、x86 Crinkler、x64 UPX 四个 EXE 和 SHA-256 清单；远端资产大小及 GitHub SHA-256 digest 与本地 `dist/V1.2/` 匹配。

V1.3 使用程序绘制实时托盘提示，按鼠标屏幕坐标定位，允许覆盖任务栏。四种构建和 UPX 自检通过，大小分别为 x86 20,992 B、x64 21,504 B、x86 Crinkler 8,578 B、x64 UPX 11,776 B。悬停效果待桌面实测。
