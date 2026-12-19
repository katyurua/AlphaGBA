# AlphaGBA

基于 **Flutter + Android NDK (C/C++)** 的高性能 GBA / GBC / GB 模拟器，单屏默认使用静态链接的 **mGBA 0.10.3** 核心，双屏联机模式使用两套完全隔离的 **VBA-M v2.2.3 (libretro)** 原生实例（`libvbam_libretro.so` 与 `libvbam_libretro_slot1.so`），并通过 `SurfaceTexture` 零拷贝渲染与 OpenSL ES 低延迟音频输出。

> **当前版本**：`0.1.0+1`（Alpha 开发阶段）  
> **包名**：`com.alphagba.emu`  
> **最低 Android 版本**：Android 8.0（API 26）  
> **支持架构**：`arm64-v8a`、`armeabi-v7a`

---

## 核心特性

### 模拟核心与双屏联机
- **单屏模式**：默认由 **mGBA 0.10.3**（静态链接）驱动，支持 GBA / GBC / GB / SGB，可选切换至 VBA-M。
- **双屏联机模式（独立隔离双 VBA-M 实例）**：
  - 加载两份独立的 VBA-M v2.2.3 libretro `.so`（`libvbam_libretro.so` 与 `libvbam_libretro_slot1.so`），进程内符号与内存完全隔离，**不会自动回退到 mGBA**。
  - **当前默认聚焦 `broker (0258)` 联机模式**：双线程 FIFO 锁步中继 + 1 帧严格同步屏障（`f=[N,N]`）+ 4096-tick 从端中断握手等待 + 原子缓存无锁快路径。
  - **双屏原生精确时序锁定**：双开模式下**自动禁用倍速/加速与跳帧（强制 `1.00x` / `frameskip=0`）**，顶部仅显示静态 `1.0x` 标识，保证两台虚拟 GBA 以原生 `59.7275 Hz` 帧率运行。
  - 设置中保留 `cableIpc (0304)` 作为实验性备选项（基于上游 VBA-M `StartCableIPC` / `UpdateCableIPC` 移植）。
- **实时双屏音频切换**：随时切换活跃屏幕（P1 / P2），OpenSL ES 音频自动跟随活跃实例。

### 游戏与系统功能
- **ROM 库管理**：支持导入 `.gba` / `.gbc` / `.gb`（以及 `.zip` / `.7z` 等压缩包，依赖 `libarchive` 与 `xz`）。
- **存档与即时存档**：自动读写 `.sav` 电池存档（128KB Flash 等），双屏与单屏均支持快速存档 / 读档。
- **金手指**：支持常见作弊码管理与持久化存储。
- **虚拟手柄与皮肤**：可自定义布局的虚拟按键与主题皮肤。
- **多语言**：内置简体中文与英文（`flutter gen-l10n`）。

### 调试日志持久化导出（SAF）
- 内置原生层与 Dart 层合并日志查看器（含联机 `qXfer`、`SIOCNT`/`RCNT`、帧率与心跳 JSON）。
- 支持通过 Android **Storage Access Framework（`ACTION_OPEN_DOCUMENT_TREE`）** 选择一次保存目录后长期记住该目录；后续每次导出直接写入该目录，文件名自动附带精确到秒的时间戳：`alphagba_log_YYYYMMDD_HHMMSS.txt`（可随时手动更改目录）。

---

## 目录结构

```text
AlphaGBA-main/
├── .github/workflows/build_alpha.yml   # GitHub Actions 自动编译与发布工作流
├── android/
│   ├── app/build.gradle                # Android 构建配置（minSdk 26, NDK 28.2.13676358）
│   └── app/src/main/
│       ├── cpp/
│       │   ├── CMakeLists.txt          # 原生库 CMake 构建脚本
│       │   ├── alphagba_core.cpp       # 双核心调度、VBA-M Broker、OpenSL ES、JNI
│       │   └── third_party/            # 由脚本自动拉取：mgba / xz / libarchive / vbam-libretro
│       ├── jniLibs/                    # 由 build_vbam_android.sh 生成的 .so 输出目录
│       └── kotlin/com/alphagba/emu/    # MainActivity（SAF 目录持久化、Texture、MethodChannel）
├── lib/
│   ├── core/
│   │   ├── emulator/                   # 模拟器抽象层、控制器、音频、存档、作弊码
│   │   ├── models/                     # 设置（含 VbamLinkMode）、ROM 条目
│   │   └── services/                   # 调试日志、ROM 库、设置、局域网发现
│   ├── l10n/                           # 中英文 ARB 与生成的本地化代码
│   ├── platform/android/               # NativeBridge（MethodChannel + FFI）
│   └── ui/
│       ├── screens/                    # 游戏库、单屏、双屏、设置、调试日志、关于
│       ├── theme/                      # 控制器皮肤
│       └── widgets/                    # 虚拟手柄、Toast、联机调试浮层
├── scripts/
│   ├── fetch_mgba.sh                   # 拉取 mGBA 0.10.3、xz v5.4.7、libarchive v3.7.7
│   ├── fetch_vbam.sh                   # 拉取 VBA-M v2.2.3
│   ├── build_vbam_android.sh           # 使用 NDK ndk-build 编译双份 VBA-M .so
│   └── vbam_patches/                   # VBA-M Android libretro 联机桥补丁与导出脚本
│       ├── Android.mk
│       ├── Makefile.common
│       ├── link.T
│       └── vbam_link_bridge.cpp
├── test/                               # Dart 单元测试
└── pubspec.yaml                        # Flutter 依赖声明
```

---

## 环境与依赖要求

无论是 GitHub Actions 还是本地编译，构建 Android APK 均需要以下版本一致的工具链：

| 依赖项 | 要求版本 | 说明 |
| :--- | :--- | :--- |
| **Flutter SDK** | `stable`（Dart `>=3.4.0 <4.0.0`） | 构建 UI、生成 `l10n`、打包 APK |
| **JDK** | **17**（推荐 Eclipse Temurin 17） | Gradle / Android 构建必需 |
| **Android SDK Platforms** | `android-36` | 与 CI 保持一致 |
| **Android Build-Tools** | `36.0.0` | APK 打包与签名 |
| **Android Platform-Tools** | 最新版 | `adb` 等调试工具 |
| **Android NDK** | **`28.2.13676358`** | `android/app/build.gradle` 固定版本 |
| **CMake** | **`3.22.1`** | 编译 `alphagba_core.cpp` 与 mGBA |
| **Git** | 任意现代版本 | 拉取 `mgba` / `xz` / `libarchive` / `vbam-libretro` |
| **Bash & 基础 CLI** | `bash`, `unzip`, `find`, `cp` | 执行 `scripts/*.sh`（Windows 推荐使用 WSL2） |

---

## 方法一：使用 GitHub Actions 自动编译（推荐）

仓库已内置完整的 CI/CD 工作流：`.github/workflows/build_alpha.yml`。

### 触发方式
1. **自动触发**：向 `main` 或 `master` 分支推送代码（`git push`）。
2. **手动触发**：打开 GitHub 仓库 → **Actions** → **Build and Release AlphaGBA** → **Run workflow**。

### CI 自动执行步骤
1. 检出仓库代码（`actions/checkout@v4`）。
2. 安装 **Temurin JDK 17** 与 **Flutter `stable`**（并缓存 Gradle 依赖）。
3. 通过 `sdkmanager` 安装：
   - `platform-tools`
   - `ndk;28.2.13676358`
   - `cmake;3.22.1`
   - `platforms;android-36`
   - `build-tools;36.0.0`
4. 执行 `bash scripts/fetch_mgba.sh` 拉取 `mGBA 0.10.3`、`xz v5.4.7`、`libarchive v3.7.7`。
5. 执行 `bash scripts/build_vbam_android.sh` 应用 `scripts/vbam_patches/` 并编译 `arm64-v8a` 与 `armeabi-v7a` 的 `libvbam_libretro.so` 和 `libvbam_libretro_slot1.so`。
6. 执行 `flutter pub get` 与 `flutter gen-l10n`。
7. 执行 `flutter analyze --no-fatal-infos` 与 `flutter test`。
8. 执行 `flutter build apk --release --split-per-abi`。
9. 校验 APK 内是否包含 `.so` 库，按东八区时间戳重命名为：
   - `AlphaGBA-alpha-YYYYMMDD_HHMM-arm64-v8a.apk`
   - `AlphaGBA-alpha-YYYYMMDD_HHMM-armeabi-v7a.apk`
10. 自动发布为 GitHub **Pre-release**（Tag：`alpha-YYYYMMDD_HHMM`）。

---

## 方法二：本地编译（分操作系统 Step-by-Step）

### 1. Linux（Ubuntu / Debian）

#### Step 1：安装系统依赖
```bash
sudo apt update
sudo apt install -y \
  git curl unzip zip xz-utils \
  build-essential make pkg-config \
  openjdk-17-jdk
```

#### Step 2：安装 Flutter SDK（stable）
```bash
git clone https://github.com/flutter/flutter.git -b stable "$HOME/flutter"
echo 'export PATH="$HOME/flutter/bin:$PATH"' >> ~/.bashrc
source ~/.bashrc
flutter --version
```

#### Step 3：安装 Android SDK Command-line Tools 与 NDK / CMake
```bash
export ANDROID_HOME="$HOME/Android/Sdk"
mkdir -p "$ANDROID_HOME/cmdline-tools"

# 从 Google 官方下载 commandlinetools-linux-*_latest.zip 并解压到 cmdline-tools/latest
# （或直接通过 Android Studio 的 SDK Manager 安装以下组件）
# 解压示例：
# unzip commandlinetools-linux-*_latest.zip -d "$ANDROID_HOME/cmdline-tools"
# mv "$ANDROID_HOME/cmdline-tools/cmdline-tools" "$ANDROID_HOME/cmdline-tools/latest"

echo 'export ANDROID_HOME="$HOME/Android/Sdk"' >> ~/.bashrc
echo 'export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/28.2.13676358"' >> ~/.bashrc
echo 'export PATH="$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$PATH"' >> ~/.bashrc
source ~/.bashrc

yes | sdkmanager --licenses
sdkmanager \
  "platform-tools" \
  "platforms;android-36" \
  "build-tools;36.0.0" \
  "ndk;28.2.13676358" \
  "cmake;3.22.1"
```

#### Step 4：检查 Flutter 环境
```bash
flutter doctor -v
```
确保 Flutter、Android toolchain 和 JDK 17 均为绿色通过。

#### Step 5：拉取原生依赖并编译 VBA-M 核心
在项目根目录（`AlphaGBA-main/`）执行：
```bash
bash scripts/fetch_mgba.sh
bash scripts/build_vbam_android.sh
```
成功后检查产物：
```bash
ls -lh android/app/src/main/jniLibs/arm64-v8a/*.so
ls -lh android/app/src/main/jniLibs/armeabi-v7a/*.so
```
两个目录下都应存在 `libvbam_libretro.so` 与 `libvbam_libretro_slot1.so`。

#### Step 6：拉取 Dart 依赖、生成本地化、校验并打包 APK
```bash
flutter pub get
flutter gen-l10n
flutter analyze --no-fatal-infos
flutter test
flutter build apk --release --split-per-abi
```

产物位于：
- `build/app/outputs/flutter-apk/app-arm64-v8a-release.apk`
- `build/app/outputs/flutter-apk/app-armeabi-v7a-release.apk`

---

### 2. macOS（Apple Silicon M 系列 / Intel）

#### Step 1：安装 Homebrew 与基础依赖
```bash
# 如未安装 Homebrew，请先从 https://brew.sh 安装
brew install git unzip make cmake ninja
brew install --cask temurin@17
```

配置 JDK 17：
```bash
echo 'export JAVA_HOME=$(/usr/libexec/java_home -v 17)' >> ~/.zshrc
echo 'export PATH="$JAVA_HOME/bin:$PATH"' >> ~/.zshrc
source ~/.zshrc
java -version
```

#### Step 2：安装 Flutter SDK（stable）
```bash
git clone https://github.com/flutter/flutter.git -b stable "$HOME/flutter"
echo 'export PATH="$HOME/flutter/bin:$PATH"' >> ~/.zshrc
source ~/.zshrc
flutter --version
```

#### Step 3：安装 Android SDK、NDK 与 CMake
推荐通过 **Android Studio** → **Settings → Languages & Frameworks → Android SDK** 安装：
- **SDK Platforms**：勾选 **Android 16（API 36）**
- **SDK Tools**：勾选
  - `Android SDK Command-line Tools (latest)`
  - `Android SDK Platform-Tools`
  - `Android SDK Build-Tools 36.0.0`
  - `NDK (Side by side)` → **28.2.13676358**
  - `CMake` → **3.22.1**

配置环境变量（macOS 默认 SDK 路径为 `~/Library/Android/sdk`）：
```bash
echo 'export ANDROID_HOME="$HOME/Library/Android/sdk"' >> ~/.zshrc
echo 'export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/28.2.13676358"' >> ~/.zshrc
echo 'export PATH="$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$PATH"' >> ~/.zshrc
source ~/.zshrc
```

也可以直接用命令行安装指定组件：
```bash
yes | sdkmanager --licenses
sdkmanager \
  "platform-tools" \
  "platforms;android-36" \
  "build-tools;36.0.0" \
  "ndk;28.2.13676358" \
  "cmake;3.22.1"
```

#### Step 4：检查并执行构建
```bash
flutter doctor -v
bash scripts/fetch_mgba.sh
bash scripts/build_vbam_android.sh
flutter pub get
flutter gen-l10n
flutter analyze --no-fatal-infos
flutter test
flutter build apk --release --split-per-abi
```

> **macOS 提示**：`scripts/build_vbam_android.sh` 会自动检测 `NDK/ndk-build` 并优先使用它进行交叉编译；`nproc` 不可用时会自动回退到 `4` 线程。

---

### 3. Windows 10 / 11

由于 `scripts/fetch_mgba.sh` 与 `scripts/build_vbam_android.sh` 为 Bash 脚本且依赖 `ndk-build`，在 Windows 上**强烈推荐使用 WSL2（Ubuntu）**完成完整编译，步骤最稳定且与 GitHub Actions 完全一致。

#### 方案 A：WSL2（Ubuntu，推荐）

1. **安装 WSL2**（以管理员身份打开 PowerShell）：
   ```powershell
   wsl --install -d Ubuntu
   ```
   重启电脑后打开 **Ubuntu** 终端。

2. **将项目放到 WSL2 文件系统内**（避免 `/mnt/c` 下 I/O 过慢导致编译极慢）：
   ```bash
   mkdir -p ~/projects
   # 将 AlphaGBA-main 复制到 ~/projects/AlphaGBA-main
   cd ~/projects/AlphaGBA-main
   ```

3. **后续步骤与上面的「1. Linux（Ubuntu / Debian）」Step 1 ~ Step 6 完全一致**。

4. **将编译好的 APK 复制回 Windows 桌面**：
   ```bash
   cp build/app/outputs/flutter-apk/app-arm64-v8a-release.apk /mnt/c/Users/<你的Windows用户名>/Desktop/
   ```

#### 方案 B：原生 Windows + Git Bash（备选）

1. 安装以下工具：
   - [Git for Windows](https://git-scm.com/download/win)（包含 **Git Bash**）
   - **Eclipse Temurin JDK 17**（设置 `JAVA_HOME`）
   - **Flutter SDK (`stable`)**（将 `flutter\bin` 加入 `Path`）
   - **Android Studio**，并在 SDK Manager 中安装：
     - `Android SDK Platform 36`
     - `Android SDK Build-Tools 36.0.0`
     - `Android SDK Platform-Tools`
     - `Android SDK Command-line Tools (latest)`
     - `NDK (Side by side)` → **`28.2.13676358`**
     - `CMake` → **`3.22.1`**
2. 在环境变量中添加：
   - `ANDROID_HOME` = `C:\Users\<用户名>\AppData\Local\Android\Sdk`
   - `ANDROID_NDK_HOME` = `%ANDROID_HOME%\ndk\28.2.13676358`
3. 打开 **Git Bash**（而非 cmd / PowerShell），进入项目根目录依次执行：
   ```bash
   bash scripts/fetch_mgba.sh
   bash scripts/build_vbam_android.sh
   flutter pub get
   flutter gen-l10n
   flutter analyze --no-fatal-infos
   flutter test
   flutter build apk --release --split-per-abi
   ```
   > **提示**：如遇 `ndk-build` 在 Git Bash 下路径或权限异常，请改用 `ndk-build.cmd` 或直接切换到方案 A（WSL2）。

---

## 常见问题排查

### 1. `ERROR: Android NDK not found. Set ANDROID_NDK_HOME.`
确认已安装 **`28.2.13676358`** 且环境变量指向该目录：
```bash
echo "$ANDROID_NDK_HOME"
ls "$ANDROID_NDK_HOME/ndk-build"
```

### 2. 找不到 `libvbam_libretro.so` 或 `libvbam_libretro_slot1.so`
- 确保先运行了 `bash scripts/build_vbam_android.sh` 再运行 `flutter build apk`。
- 可用 `unzip -l` 校验最终 APK 内包含全部原生库：
  ```bash
  unzip -l build/app/outputs/flutter-apk/app-arm64-v8a-release.apk | grep '\.so'
  ```

### 3. `flutter analyze` 报本地化文件缺失或过时
先执行：
```bash
flutter pub get
flutter gen-l10n
```

### 4. 拉取 GitHub 依赖失败（网络超时）
`fetch_mgba.sh` 和 `fetch_vbam.sh` 会分别克隆 `mgba`、`xz`、`libarchive` 和 `visualboyadvance-m`。若在国内网络环境下超时，请先为 `git` 配置代理，或手动克隆对应版本到 `android/app/src/main/cpp/third_party/` 下：
- `mgba`（tag `0.10.3`）
- `xz`（tag `v5.4.7`）
- `libarchive`（tag `v3.7.7`）
- `vbam-libretro`（tag `v2.2.3`）

---

## 当前联机调试说明与已知问题

- **当前开发重点**：集中排查 **`broker (0258)`** 双开联机流程（`0304` `cableIpc` 暂不作为主线调试对象）。
- **已验证表现**：双端以原生 `1.00x`（禁用加速与跳帧）锁帧运行，无崩溃，可完整交换 `0x8FFF`/`0xB9A0`、`GameFreak inc.`、`0xBBBB`、`0x3610`、`0x1110`。
- **待解决问题**：在《宝可梦 绿宝石》联机测试中，特定阶段仍会出现通信错误（`0x2FFE` / `0xCAFE`），欢迎在 **调试日志** 页面通过 SAF 目录导出完整 `alphagba_log_YYYYMMDD_HHMMSS.txt` 提交排查。
