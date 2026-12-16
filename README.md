# ShutDown

轻量级 Windows 定时关机工具，支持指定日期和时间关机，也可以设置倒计时。解压后直接运行 `ShutDown.exe`，无需安装。

**下载便携版**　[Windows x64](https://github.com/jwwsjlm/ShutDown/releases/latest/download/ShutDown-win-x64-Portable.zip) · [Windows x86](https://github.com/jwwsjlm/ShutDown/releases/latest/download/ShutDown-win-x86-Portable.zip) · [查看更新说明](https://github.com/jwwsjlm/ShutDown/releases/latest)

| 浅色模式下的倒计时 | 深色模式下的暂停状态 |
| :---: | :---: |
| ![关机计划已设置，剩余 1 小时 30 分钟](docs/images/schedule.png) | ![任务已暂停，可点击“继续”恢复倒计时](docs/images/dark-paused.png) |

## 使用方法

界面跟随 Windows 切换浅色和深色模式。在 **关机计划** 页选择一种关机方式即可。

- **指定时间**　选择日期和时间，点击 **设置定时关机**。
- **倒计时**　输入小时、分钟和秒数，点击 **开始倒计时**。上方会同步显示预计关机的日期和时间。

任务开始后，可以暂停、继续或取消。最小化窗口后，右键单击系统托盘图标即可查看剩余时间或取消任务。点击 **立即关机** 后，程序会弹出确认框。

<details>
<summary>查看设置页和选项说明</summary>

<img src="docs/images/dark-settings.png" width="528" alt="深色模式下的设置页，包含强制关闭应用、Windows 计划任务和检查更新">

- **强制关闭应用** 可能导致未保存的数据丢失，请先保存工作。
- **同时创建 Windows 计划任务** 会在设置关机计划时创建一次性系统任务。即使程序意外退出，Windows 仍可按计划关机。
- **检查更新** 会手动查询新版本。发现更新后，确认即可打开 GitHub 下载页。

</details>

## 快速构建

项目使用 `C++17` 和 `Win32++`，无需额外的 GUI 框架 DLL 或 OpenSSL DLL。以下命令使用 Visual Studio 2022 和 CMake 3.21 及以上版本构建并测试 x64 程序。

```powershell
git clone --recursive https://github.com/jwwsjlm/ShutDown.git
Set-Location ShutDown
cmake --preset windows-x64
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release
```

如果克隆时没有加 `--recursive`，请在配置前初始化子模块。

```powershell
git submodule update --init --recursive
```

更多构建方式见 [构建说明](docs/BUILD.md)。发布新版本请参阅 [发布流程](docs/RELEASE.md)。

## 实现与许可

程序通过 `ExitWindowsEx` 和 `InitiateSystemShutdownEx` 执行关机，可选用 `schtasks.exe` 创建一次性计划任务。

主程序代码按仓库现有许可发布。[Win32++](third_party/win32xx) 以 Git 子模块引入，其 MIT 许可文本随便携包一同提供，文件名为 `Win32xx-MIT.txt`。
