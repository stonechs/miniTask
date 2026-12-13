# miniTask

V1.2

Windows x86/x64 托盘 CPU 负荷指示器。托盘图标同时显示 CPU 负荷条和当前整数百分比，默认每 500 ms 采样一次。负荷持续低于 3% 达 10 秒后改为每 2 秒采样一次；采样值达到 8% 时恢复半秒。进程以 Windows 高优先级运行。

运行 `dist/V1.2/miniTask-x64.exe`。右键单击托盘图标，可勾选打开「历史波形」、切换「记录日志」和「登录时启动」，还可选择「打开日志目录」或「退出」。菜单在鼠标附近弹出。历史波形显示最近 60 秒 CPU 使用率和电池端功率，顶部同时显示当前采样值。历史窗口半透明，首次打开位于右上角；拖动或缩放后会记住窗口位置和大小。

电池功率通过 Windows 电池类接口 `IOCTL_BATTERY_QUERY_STATUS` 读取，不依赖 HWiNFO。插拔电源时，超过 ±200 W 的瞬时读数最多过滤 2 秒，并用最近一次正常值代替；恢复正常后立即显示新读数。日志写入 `%LOCALAPPDATA%\miniTask\cpu-v3.csv`，记录 CPU、电池功率和最高占用进程等信息。首次运行默认启用登录启动和日志记录。

V1.2 正式构建：

| 文件 | 架构/压缩 | 大小 |
|---|---|---:|
| `miniTask-x86.exe` | x86，Clang `-Oz` | 19,456 B |
| `miniTask-x64.exe` | x64，GCC `-Os` | 19,456 B |
| `miniTask-x86-crinkler.exe` | x86，Crinkler 3.0b，1 MiB hash | 8,164 B |
| `miniTask-x64-upx.exe` | x64，UPX 5.3.0 | 10,752 B |

所有普通版均小于 20 KB。x86 Crinkler 版需要支持 SSE4.2 的处理器；所有版本适用于 Windows 10 或更新版本。构建正式快照：

```powershell
powershell -ExecutionPolicy Bypass -File build/release-all.ps1 -Version V1.2
```

普通版和 UPX 版嵌入 32×32 图标；Crinkler 不支持 PE 图标资源，因此 Crinkler 版不含图标。脚本需能找到 x64 GCC、Clang/clang-cl、Crinkler、UPX、Windows SDK 和 MSVC x86 库；工具路径可按脚本参数覆盖。单独构建 x64 调试版仍可运行 `cscript //nologo build\jscript\build.js debug`。

本版本在 Windows 10 x64 19045 实测。CPU 总体统计在单处理器组机器上适用，最多 64 个逻辑处理器。技术方案和验证数据见根目录的《设计方案说明》和《实施计划》。
