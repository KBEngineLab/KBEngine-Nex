# 安装与构建

这些脚本统一使用 `kbe/src/CMakePresets.json`，不会再调用旧的 Visual Studio 工程作为构建入口。vcpkg 默认安装到仓库内的 `kbe/vcpkg`，包括动态 Python 在内的全部依赖均由主 manifest 管理，统一位于 `kbe/src/vcpkg_installed`。

## GitCode 镜像安装

从项目根目录执行下表中对应的命令。`install/proxy/` 与外层脚本使用相同的构建预设、依赖目录和构建目标。`Release` 可换成 `Debug`。

| 平台 | 安装并构建 | 仅准备 vcpkg 和下载缓存 |
| --- | --- | --- |
| Windows x64 | `.\install\proxy\install_windows.bat Release` | `.\install\proxy\install_windows.bat -PrepareOnly` |
| Linux x64 / ARM64（glibc） | `sh install/proxy/install_linux.sh Release` | `sh install/proxy/install_linux.sh --prepare-only` |
| macOS Intel / Apple Silicon | `sh install/proxy/install_macos.sh Release` | `sh install/proxy/install_macos.sh --prepare-only` |

Windows 也可直接运行同名 `.ps1`。只生成 Ninja 工程用 `.\install\proxy\install_windows.ps1 -SkipBuild`，生成 Visual Studio 工程用 `.\install\proxy\generate_vs_project.bat -VisualStudioVersion 2022`（也可选 `2026`）。

仅准备模式需要 Git 和 CMake，Windows 还需要 Git LFS。该模式不安装系统依赖、不解压依赖包、不编译。首次运行从 GitCode 获取固定版本的 vcpkg 和对应平台的镜像，把已校验的启动程序复制到 `kbe/vcpkg/`，其余下载文件复制到 `kbe/vcpkg/downloads/`（可通过绝对路径 `VCPKG_DOWNLOADS` 指定缓存目录）。下载中断后可重新执行同一命令。

- vcpkg 工具仓库固定在 `d7d5eee2611cd25a114e65ac4d148738f206be81`，三个平台的镜像各自固定提交。依赖版本仍由 `kbe/src/vcpkg.json` 的 `builtin-baseline` 和 `overrides` 决定。
- 已有 `kbe/vcpkg` 必须是对应提交的完整仓库。版本不同、历史不完整或有已跟踪文件改动时，脚本会停止。请先备份或移走旧目录，再重试；脚本不会自动切换版本。
- 镜像构建禁止 vcpkg 回源下载缺失的资源。系统包管理器、Homebrew 和编译器不在镜像内，首次安装仍需网络。Linux 的 Ubuntu、Debian、Rocky Linux 和 CentOS 等 glibc 发行版共用一个镜像，不适用于 Alpine 的 musl 环境。

## Windows

推荐在 **Developer PowerShell for VS 2022** 中运行：

```powershell
.\install\install_windows.ps1 -Configuration Release
```

也可以使用 BAT 入口：

```bat
install\install_windows.bat Release
```

只生成 Ninja 工程但不编译：

```powershell
.\install\install_windows.ps1 -SkipBuild
```

生成可在 Visual Studio 中打开的 VS2022 工程：

```powershell
.\install\generate_vs_project.ps1
```

工程目录：`kbe/src/out/build/windows-vs2022`。

如果当前脚本选择 VS 2026，就会导出到：

```text
kbe/src/out/build/windows-vs2026
```

也可以直接显式指定：

```powershell
.\install\generate_vs_project.ps1 -VisualStudioVersion 2026
```

## Linux / WSL2

```bash
./install/install_linux.sh Release
```

也可以显式使用 POSIX shell：`sh install/install_linux.sh Release`。

脚本会在配置 CMake 前识别 `apt-get`、`dnf`、`yum`、`zypper`、`pacman` 或 `apk`，交给 `install/linux/` 下对应的脚本安装该包管理器所用的依赖。非 root 用户需要可用的 `sudo`。已预配依赖的环境可以设置 `KBE_SKIP_SYSTEM_DEPS=1`，安装入口仍会检查必需工具。

Arch Linux 为避免部分升级，更新软件包索引时会执行 `pacman -Syu`。由外部流程统一维护系统版本时，请设置 `KBE_SKIP_PACKAGE_UPDATE=1`。

Linux 构建要求 CMake 3.25 或更高版本。如果系统软件源提供的版本过旧，脚本会通过仓库内 vcpkg 获取受管的 CMake，不会替换系统 CMake。

Linux 构建需要宿主机提供 Python 3.7 或更新版本，供 vcpkg 的 Meson 构建工具编译 `libpq` 时使用。`install_linux.sh` 会在安装其他依赖前检查 `python3` 及其版本；缺失或版本过低时会提示，不会自动安装。引擎运行时使用的 Python 仍由 vcpkg 构建和部署，与这个宿主构建工具相互独立。Python 开发头文件不作为系统依赖安装。CPython 的 vcpkg 移植需要 Autoconf 2.71 或更新版本，系统版本不足时构建脚本会在临时目录准备该版本。

## Linux 发布包

GitHub Release 提供 `.deb`、`.rpm` 和原有 `tar.gz`。DEB/RPM 包将程序安装到 `/opt/kbengine-nex`，保留 `kbe/`、`docs/` 和项目脚本的目录结构。

Ubuntu 22.04 或更新版本、Debian 12 或更新版本：

```bash
sudo apt install ./KBEngine-Nex-<版本>-linux-x86_64.deb
```

EL 9 及更新版本（包括 RHEL、CentOS Stream、Rocky Linux 和 AlmaLinux）：

```bash
sudo dnf install ./KBEngine-Nex-<版本>-linux-x86_64.rpm
```

从自己的工作目录运行项目生成脚本，生成的文件保存在当前目录下的 `server_assets/`：

```bash
sh /opt/kbengine-nex/new_assets.sh
```



## macOS

```bash
./install/install_macos.sh Release
```

也可以显式使用 POSIX shell：`sh install/install_macos.sh Release`。

macOS 需要先安装 Xcode Command Line Tools 和 Homebrew。脚本会先检查各 Homebrew formula，仅安装缺失的 CMake、Ninja、Autotools、`pkg-config`、`libtirpc` 等宿主依赖，并自动配置 keg-only 工具的搜索路径。Xcode Command Line Tools 需要 Apple 的交互式安装流程，缺失时脚本会给出 `xcode-select --install` 提示。

## 可选环境变量

- `KBE_VCPKG_REPOSITORY`：仅外层官方源脚本使用，自定义 vcpkg Git 仓库地址。
- `KBE_VCPKG_REF`：仅外层官方源脚本使用，首次克隆后检出的 vcpkg 分支、标签或提交；不设置时默认跟随最新分支。
- `KBE_SKIP_SYSTEM_DEPS=1`：跳过 Linux 包管理器或 Homebrew 安装，仅验证现有环境。
- `KBE_SKIP_PACKAGE_UPDATE=1`：Linux 下跳过软件包索引更新；仅建议已提前更新的软件源或 CI 镜像使用。

脚本不会对已有 vcpkg 工作区执行 `reset --hard` 或自动拉取，避免覆盖本地修改；需要升级时请显式操作 `kbe/vcpkg`。

