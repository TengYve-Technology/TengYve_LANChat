# LAN Chat

一个基于 C++ 与 WebView2 的 Windows 局域网即时通讯工具。通过 UDP 广播发现局域网内设备，建立加密的点对点会话，支持私聊、群聊、文件传输、桌面通知以及可选的应用锁。

## 功能特性

- **局域网自动发现** — 通过 UDP 端口 `11454` 广播，设备上线与离线在数秒内可见。
- **加密会话** — 使用 X25519 密钥交换（`crypto_kx`）与 ChaCha20-Poly1305 AEAD 加密每一帧数据。
- **私聊与群聊** — 一对一消息，以及由群主管理的群组（邀请、改名、移除成员、退出、解散）。
- **消息撤回** — 发送后 60 秒内可撤回自己的消息。
- **文件传输** — 分块传输，单文件最大 1 GB；20 MB 以下自动接收，超过则弹窗确认。文件保存至 `%USERPROFILE%\Downloads\LANChat`。
- **桌面通知** — 自定义 WebView2 悬浮通知，支持六种屏幕位置、主题与动画速度调节。
- **本地加密记录** — 聊天记录使用 Windows DPAPI 加密保存；群组与偏好设置保存在可执行文件同目录。
- **应用锁** — 可选的 Argon2id 密码锁（`crypto_pwhash_str`）。解锁前不启动网络与通知。
- **主题定制** — 浅色/深色/跟随系统，四套强调色，可调聊天字号与动画速度。

## 环境要求

- Windows 10 或更高版本
- 目标机器已安装 WebView2 Runtime（Evergreen）
- libsodium 1.0.22（MinGW 构建）头文件与导入库
- WebView2 SDK 头文件（`WebView2.h`）
- 可执行文件同目录下的 `WebView2Loader.dll`

## 构建方法

参见 `build.bat`。

## 运行时数据

在可执行文件同目录创建以下文件：

| 文件 | 用途 |
|------|------|
| `groups.dat` | 持久化的群组成员与元数据 |
| `notifications.dat` | 桌面通知开关与弹出位置 |
| `app-lock.dat` | Argon2id 密码哈希（关闭应用锁时删除） |
| `chat-history.dat` | DPAPI 加密的聊天记录 |
| `webview_data/` | WebView2 用户数据目录 |
| `webview_toasts/` | 通知窗口的 WebView2 用户数据 |

接收的文件保存至 `%USERPROFILE%\Downloads\LANChat`。

## 网络端口

| 端口 | 协议 | 用途 |
|------|------|------|
| `11454` | UDP | 局域网发现信标 |
| `45679` | TCP | 聊天会话 |

## 安全说明

- 每条连接的会话密钥通过 `crypto_kx` 派生，收发方向各用一把独立密钥。
- 所有应用帧均使用 ChaCha20-Poly1305（IETF）加密，每条消息使用随机 12 字节 nonce。
- 聊天记录通过 Windows DPAPI 以当前用户身份加密。
- 应用锁使用 Argon2id（`crypto_pwhash_OPSLIMIT_INTERACTIVE` / `crypto_pwhash_MEMLIMIT_INTERACTIVE`）。
- 发现信标不加密，仅在局域网广播，内容只有显示名、TCP 端口与随机实例 ID。

## 许可协议

本项目采用 GNU 宽通用公共许可证（LGPL）。详见 `LICENSE`。

第三方组件及其许可列于 `THIRD_PARTY_NOTICES.txt`。libsodium 以未修改形式使用，遵循 ISC 许可证。
