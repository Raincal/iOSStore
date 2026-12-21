<p align="center">
  <img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/ic_launcher.png" alt="iOS Store" width="120" height="120">
</p>

<h1 align="center">iOS Store</h1>

<p align="center">
  在 Android 上搜索、下载 App Store 的 iOS 应用，<br>
  离线解密后一键安装到 iDroid。
</p>

<p align="center">
  <a href="https://github.com/WindySha/iOSStore/releases/latest">下载 APK</a> ·
  <a href="#截图">截图</a> ·
  <a href="#关于解密重要">解密准备</a> ·
  <a href="README.md">English</a>
</p>

---

在 Android 上搜索、浏览、下载所有的 App Store 的 iOS 应用，下载后自动用 FairPlay 授权离线解密，并一键交给 [iDroid](https://github.com/tiann/iDroid) app安装到 Android 中 iOS 主屏幕。

1. App 用 Kotlin + Jetpack Compose 编写；
2. App Store 协议、请求签名（SAP / ADI）、Apple 框架提取和 FairPlay 解密用 C++20 原生引擎实现，编译为so，通过 JNI 调用。
3. `:fpauth-cli` 模块内置了一个独立的 Apple Silicon macOS 命令行工具（Rust），用于从 Mac 导出 `.fpauth` 离线授权。

致谢：[@everettjf](https://github.com/everettjf)（[ipatool-rs](https://github.com/everettjf/ipatool-rs)）

## 截图

<table>
  <tr>
    <th width="33%">发现</th>
    <th width="33%">下载</th>
    <th width="33%">我的</th>
  </tr>
  <tr>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_discover.png" alt="发现：App Store 排行榜" width="240"></td>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_downloads.png" alt="下载：并行下载与离线解密" width="240"></td>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_me.png" alt="我的：偏好设置、FairPlay 授权与 iDroid" width="240"></td>
  </tr>
  <tr>
    <td valign="top">按地区、iPhone / iPad 和分类浏览 App Store 排行榜，点「Get」即可下载。</td>
    <td valign="top">多个任务并行下载，完成后自动离线解密，再一键安装到 iDroid；也可以导入本地 IPA。</td>
    <td valign="top">偏好设置、FairPlay 解密授权和 iDroid 连接。</td>
  </tr>
</table>

## 功能

| 模块         | 内容                                                                                                                                                                                                            |
| ---------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 启动准备环境     | 加载原生引擎与 Unicorn ARM64 模拟器 → 生成设备 GUID → 从 Apple 官方 macOS 恢复镜像按需提取并 SHA-256 校验 CoreFP / commerce / AppleMediaServices（首次约 170 MB 流量，之后走缓存）→ 建立 Apple SAP 签名会话 → 检查账号 / FairPlay 授权 / iDroid。在前台服务中运行，切到后台不会中断。 |
| 登录         | Apple ID + 密码，支持双重认证验证码；凭据由引擎以 AES-256-GCM 加密文件保存，密钥由 Android Keystore 保护。                                                                                                                                    |
| 搜索         | 关键词 / 开发者搜索（iTunes Search API），自动识别 App ID、包名（Bundle ID）、apps.apple.com 链接；iPhone / iPad；134 个商店地区；搜索历史。                                                                                                      |
| 排行榜        | 免费榜、付费榜、畅销榜、新上架、新上架免费、新上架付费（iPhone），免费 / 付费 / 畅销（iPad）× 全部分类 + 27 个应用分类 + 18 个游戏子分类 × 地区，每榜 100 名，批量 Lookup 补全版本、大小、评分。                                                                                       |
| 应用详情       | 图标、名称、包名、版本、大小、价格、评分、更新/首发日期、兼容性、年龄分级、语言、类别、销售商、新内容、截图、简介；开发者的其他 App；分享链接。                                                                                                                                    |
| 获取许可       | 为免费 App 获取许可（等同 App Store「获取」）；下载时可自动获取。                                                                                                                                                                      |
| 下载         | 后台队列、进度通知、取消 / 重试 / 断点续传，自动写入 SINF 与 iTunesMetadata；完成后检查主程序 `cryptid`。                                                                                                                                       |
| 自动解密       | 导入 FairPlay 授权（`.fpauth`）后，下载完成自动离线解密所有加密的可执行文件 / 扩展 / 框架，并校验明文页哈希；也可手动解密。                                                                                                                                    |
| 导入本地 IPA   | 从文件管理器 / 网盘选择已有 IPA，检查加密状态并自动解密，同样可一键安装到 iDroid。                                                                                                                                                              |
| 安装到 iDroid | 把解密后的 IPA 通过 FileProvider 交给 iDroid 的 `InstallActivity`，安装到 iOS 主屏幕；也支持分享、另存。                                                                                                                                 |

## 关于解密（重要）

> **重点提示：下载的 App Store IPA 经过 FairPlay 加密，必须先从一台 Apple 芯片 Mac（M1–M4）提取** `.fpauth` **离线授权文件并导入手机，才能在手机上离线解密并安装到 iDroid 运行。**

App Store 下载的 IPA 由 FairPlay 加密，iDroid 无法运行加密的应用。解密需要**购买账号的设备授权密钥**，这只能从登录了该 Apple ID 的 Apple 设备上取得，Android 本机无法凭空生成。

### 第一步：准备 Mac

在一台 **Apple 芯片 Mac**（M1–M4）上用同一个 Apple ID 登录 Mac App Store，并至少在 Mac 上安装过一个 iPhone/iPad App，使其生成本地 FairPlay 授权。

### 第二步：提取并导入 `authorization.fpauth`

#### 方式一：通过 ADB 一键提取并回传（推荐）

手机开启 USB 调试并连接 Mac，在手机上打开本 App **我的 → FairPlay 解密授权 → 授权向导**（会自动释放内置工具并监听回传），然后在 **Mac 终端**执行：

```sh
adb pull /sdcard/Android/data/com.wind.iosstore/files/fpauth/ipadownload-fpauth ./ipadownload-fpauth && chmod +x ./ipadownload-fpauth && sudo ./ipadownload-fpauth -f --adb-push
```

如果 Mac 同时连接了多台 Android 设备，可通过 `adb devices` 查看设备序列号并指定目标设备（替换 `<设备序列号>`）：

```sh
adb -s <设备序列号> pull /sdcard/Android/data/com.wind.iosstore/files/fpauth/ipadownload-fpauth ./ipadownload-fpauth && chmod +x ./ipadownload-fpauth && sudo ./ipadownload-fpauth -f --adb-push -s <设备序列号>
```

> **提示**：上述命令使用 `sudo` 读取 macOS 系统 FairPlay 授权库，执行时会提示**输入 Mac 开机登录密码**。

#### 方式二：应用内置向导（Wi-Fi / 文件分享）

在 App 的 **我的 → FairPlay 解密授权 → 授权向导** 中，也支持通过**局域网 Wi-Fi 互传**或**文件分享**把内置的 `ipadownload-fpauth` 传到 Mac 运行并回传导入。

#### 方式三：手动导出

使用 [ipatool-rs](https://github.com/everettjf/ipatool-rs) 导出授权（桌面版 **Decrypt IPA → Export authorization**，或命令行 `ipatool-rs fairplay-export-auth`），再把导出的 `authorization.fpauth` 传到手机，在本 App **我的 → FairPlay 解密授权 → 导入授权文件**。

导入一次即可，之后同一账号下载的 IPA 都会自动解密。

### 没有 Mac？用越狱 iPhone 代替

如果你有一台越狱、并登录了同一 Apple ID 的 iPhone，本 App 可以从它为该账号生成一次密钥。iPhone 需要安装 OpenSSH（Sileo 中可装），并至少装有一个该 Apple ID 的 App Store 应用。

1. 在本 App 中登录同一 Apple ID。
2. 保持 iPhone 解锁并连接同一 Wi-Fi，打开 **我的 → FairPlay 解密授权 → 从越狱 iPhone 生成密钥**。
3. 输入 iPhone 的 IP 地址、SSH 用户（通常是 `mobile`）和 SSH 密码，点 **生成密钥**。大约需要一两分钟，过程中会显示每一步，本机可以锁屏。

之后「我的」页面会显示 **iPhone 密钥**，下载的 IPA 也会同样自动解密。这一功能使用 [ipadecrypt](https://github.com/londek/ipadecrypt) 的密钥生成。如果你已经在电脑上运行过 `ipadecrypt bootstrap`，也可以在 **导入授权文件** 导入 `~/.ipadecrypt/credentials/` 里那个 16 字节的文件。

请妥善保管这个密钥，拿到它的人可以解密你账号购买的 App。

## 构建

依赖：JDK 17、Android SDK（compileSdk 35）、Android NDK r29（`29.0.14206865`）、SDK CMake 3.22.1、Ninja；iPhone 密钥生成工具需要 [Go](https://go.dev/dl/) 1.26 及以上（`scripts/build-minter.sh`，在安装 Go 时由 Gradle 自动执行；未安装 Go 时仍可构建，仅隐藏该入口）；构建完整 APK 还需在 **macOS** 主机上安装 **Rust** 工具链（用于编译 `:fpauth-cli` 内置的 Apple Silicon `aarch64-apple-darwin` 命令行工具）。

```sh
# 1. 编译 Unicorn 2.1.4 (NDK)，输出到 app/src/main/jniLibs/arm64-v8a/libunicorn.so
scripts/build-native.sh

# 2. 编译 APK：Gradle 通过 externalNativeBuild (CMake) 编译 libipaengine.so，
#    并通过 :fpauth-cli 编译内置 macOS 授权工具（缺少 Unicorn 时会自动先执行第 1 步）
./gradlew assembleDebug        # 或 assembleRelease（见下文「发布与签名」）
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

只支持 `arm64-v8a` 设备，`minSdk 26`。

### 发布与签名

[`.github/workflows/apk.yml`](.github/workflows/apk.yml) 在 CI 中自动构建并签名 release APK：

- 推送 `v*` tag（如 `git tag v1.0.0 && git push origin v1.0.0`）会发布 GitHub Release 并标记为 Latest。
- `main` 的每次构建都会发布带版本号的 `beta-*` 预发布版，保留所有历史发布记录。
- 版本号来自 git（`versionName` 取最近的 `v*` tag，`versionCode` 为提交数），可用 `VERSION_NAME` / `VERSION_CODE` 环境变量覆盖。

## 结构

```
app/                              Kotlin / Compose 应用
  core/       NativeBridge (JNI)、Engine（协程封装）、EnvironmentManager、DeviceSecrets（Keystore）
  data/       AppStoreApi（Search / Lookup / RSS 榜单 / 评论）、分类、地区、设置
  download/   DownloadManager（队列 → 下载 → 检查 → 解密）、DownloadService（前台服务）
  idroid/     iDroid 检测与安装 Intent
  ui/         setup、login、search、charts、detail（详情/版本/评论/开发者）、library、downloads、me
app/src/main/cpp/                 C++20 原生引擎（libipaengine.so）
  core/       错误链、取消/进度、文件、HTTP 抽象、JSON、plist、URL、ZIP、压缩、密码学、DER
  emu/        Unicorn 封装（ARM64 / x86-64，超时与取消）
  assets/     从 Apple macOS 恢复镜像（AEA → APFS → dyld 缓存）与 Apple Music APK 提取框架
  sap/        CoreFP / commerce ARM64 访客与 SAP 请求签名、StoreAgent kbsync
  adi/        CoreADI x86-64 访客（Store ADI 设备证明与 X-Apple-AMD）
  store/      登录、账号/凭据/Cookie、获取许可、已购、版本、下载与 IPA 修补
  fairplay/   .fpauth 授权与离线 FairPlay 解密
  engine/     JSON 方法分发、错误归类、IPA 检查
  platform/   android（JNI 桥、OkHttp 传输）/ host（libcurl、探针）
  tests/      主机单元测试
fpauth-cli/                       内置 FairPlay 授权导出工具模块（Android 局域网/ADB 分发 + macOS Rust CLI）
scripts/build-unicorn-android.sh  用 NDK 编译 Unicorn 2.1.4
scripts/build-unicorn-host.sh     编译主机版 Unicorn 2.1.4（用于 C++ 单元测试）
scripts/build-native.sh           编译 Unicorn 并放入 jniLibs
LICENSE                           MIT 许可证
THIRD_PARTY_NOTICES.md            上游项目与第三方依赖许可声明
```

### Android 适配要点

- Android 无法读取网卡 MAC：设备标识由宿主 App 每次安装随机生成并持久化，经 `init` 传入引擎。
- Android 的 SELinux 策略禁止应用创建硬链接（`link(2)`）：所有不覆盖的原子发布都用 `renameat2(RENAME_NOREPLACE)`。
- HTTP 经 JNI 调用 App 内的 OkHttp（`NativeHttp`），Cookie、重定向策略与重试由引擎自己管理。
- 引擎状态都在 App 私有目录：`files/engine`（加密的账号与 kbsync 缓存、Cookie、ADI 状态、`.fpauth`）和 `no_backup/engine-cache`（框架缓存）。不读取旧版 Rust 引擎写下的凭据与 Cookie，从旧版本升级后需要重新登录一次。

## 公共接口一览

| 接口 | 用途 |
| --- | --- |
| `itunes.apple.com/search` | 关键词 / 开发者搜索（`entity=software\|iPadSoftware`） |
| `itunes.apple.com/lookup` | 按 App ID（批量）、Bundle ID、开发者 ID 查询 |
| `itunes.apple.com/{cc}/rss/{feed}/limit=100/genre={id}/json` | 9 种榜单 × 分类 |
| `itunes.apple.com/{cc}/rss/customerreviews/page={n}/id={id}/sortby={sort}/json` | 用户评论 |
| Apple Store 私有接口（原生引擎，SAP / ADI 签名） | 登录、获取许可、已购、版本列表、版本元数据、下载 |

## 免责声明

- 本项目仅供个人学习、技术研究与备份自己合法拥有的应用使用。
- 只能下载你的 Apple ID 有权获取的应用（免费应用或已购买的应用）；付费应用需先在 Apple 官方设备上购买，本项目不绕过任何付费机制。
- 本项目为独立开源项目，与 Apple Inc. 没有任何隶属、赞助或背书关系。

## 许可证与致谢

- 本仓库自有源代码采用 [MIT License](LICENSE) 开源。
- 部分代码参考 [ipatool-rs](https://github.com/everettjf/ipatool-rs)（MIT）、[ipatool](https://github.com/majd/ipatool)（MIT）与 [UnfairPlay](https://github.com/DrWhax/unfairplay)（MIT），iPhone 密钥支持参考 [ipadecrypt](https://github.com/londek/ipadecrypt)（MIT）与 [fairplay-decrypt](https://github.com/EthanArbuckle/fairplay-decrypt)（GPL-3.0），完整上游署名及第三方依赖清单见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- 密钥生成工具复制到 iPhone 上运行的辅助程序构建自 [fairplay-decrypt](https://github.com/EthanArbuckle/fairplay-decrypt)，采用 **GPL-3.0** 协议（均不随本仓库提交，由 `scripts/build-minter.sh` 在构建时随 `ipadecrypt` 拉取）；如果你对外分发包含 `libiosstore_mint.so` 的已编译 APK，请遵循 GPL-3.0 的相关开源义务。
- 构建时动态链接的 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 为 **GPLv2** 协议（源码与二进制均不随本仓库提交）；如果你对外分发包含 `libunicorn.so` 的已编译 APK，请遵循 GPLv2 的相关开源义务。
