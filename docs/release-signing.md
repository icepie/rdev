# 发布产物签名

macOS 发布产物必须带操作系统级签名（Developer ID + 公证）后才允许发布；
Windows Authenticode 签名**默认跳过**，如需启用可在 GitHub 仓库 Variables 中设置
`ENABLE_WINDOWS_SIGNING=true`。两套签名均复用 `nicecode-tools` 项目已经在用的签名服务与凭据，不另外申请证书。

## 凭据与开关

在 GitHub 仓库 Secrets / Variables 中配置与 `nicecode-tools` 同名的条目：

| 名称 | 类型 | 用途 |
| --- | --- | --- |
| `ENABLE_WINDOWS_SIGNING` | Variable | 设为 `true` 时在发布流程启用 Windows Authenticode 签名（未设置则跳过） |
| `EVSIGN_LICENSE_KEY` | Secret | Windows Authenticode 签名服务（evsign）授权 key（仅启用 Windows 签名时需要） |
| `EVSIGN_PASSWORD` | Secret | evsign 账户签名密码（仅启用 Windows 签名且授权要求密码时需要） |
| `MACOS_CERT_P12_BASE64` | Secret | Developer ID Application 证书 `.p12` 的 base64 |
| `MACOS_CERT_PASSWORD` | Secret | 上面 `.p12` 的密码 |
| `APPLE_API_KEY_ID` | Secret | App Store Connect API key id |
| `APPLE_API_ISSUER` | Secret | App Store Connect issuer uuid |
| `APPLE_API_KEY_P8` | Secret | `AuthKey_<id>.p8` 文件内容 |

`RDEV_UPDATE_SIGNING_KEY` 是 rdev 自己的升级包签名（`scripts/sign`），与这里
的 OS 签名是两套机制，不能互相替代；即使跳过 Windows Authenticode 签名，所有平台发布产物仍会生成 `.sig` 升级校验签名。

## 流程

- `sign-darwin` 在标签构建（`refs/tags/v*`）和 `workflow_dispatch` 时执行；PR 与普通 `main` 推送不签名（fork 拿不到 secrets）。发布 job 强依赖 `sign-darwin`，**macOS 签名缺失或失败时不会发布任何产物**。
- `sign-windows` 默认跳过（`release` 与 `windows-smoke` 会直接使用未签名的 Windows 构建产物）；仅当仓库变量 `ENABLE_WINDOWS_SIGNING=true` 时才在标签构建和 `workflow_dispatch` 中执行，启用后若签名失败同样会阻断发布。

| 工作流 | job | 产物 | 触发条件 |
| --- | --- | --- | --- |
| `build.yml` | `sign-windows` | `rdev-server/rdev-client`（amd64/386/arm64）Authenticode | 默认跳过；需 `ENABLE_WINDOWS_SIGNING=true` |
| `build.yml` | `sign-darwin` | `rdev-server/rdev-client`（amd64/arm64）Developer ID + 公证 | 标签构建 / 手动触发（必需） |
| `rust-client-rs.yml` | `sign-windows` | Rust 客户端 Windows 包（exe + 附带 DLL） | 默认跳过；需 `ENABLE_WINDOWS_SIGNING=true` |
| `rust-client-rs.yml` | `sign-darwin` | Rust 客户端 macOS 包（主程序 + `Frameworks/*.dylib`） | 标签构建 / 手动触发（必需） |

签名后的产物以同名 artifact 覆盖上传（`overwrite: true`），发布 job 只处理
签名后的字节，升级包 `.sig` 在签名之后生成。

脚本：

- `scripts/ci/sign-windows.ps1`：递归找出 PE 文件，用 `EVSIGN_CLIENT … -sha256 -t digicert -cdn`
  签名，并要求 `Get-AuthenticodeSignature` 返回 `Valid` + 有时间戳。
- `scripts/ci/apple-signing-setup.sh`：把证书导入一次性 keychain，写入
  `notarytool` 凭据 profile，导出 `APPLE_SIGNING_IDENTITY` 等变量。
- `scripts/ci/sign-darwin.sh`：对目录内所有 Mach-O（含 dylib）用
  `--options runtime --timestamp` 签名并校验，再提交公证；`.app/.dmg/.pkg`
  会额外 `stapler staple`。

## 约束

- **全平台产物均不使用 UPX 压缩**：改由 Go/Rust 编译与链接参数及归档压缩减小体积，既保留 Developer ID 签名/公证与 Android `PT_INTERP`，也避免 Windows 误报与外部 UPX 下载抖动。
- 裸 Mach-O（rdev 发布的 `rdev-server` / `rdev-client`）无法 staple 票据，公证
  记录由 Apple 在线校验；只有 `.app`、`.dmg`、`.pkg` 支持 stapling。
- 公证需要 Apple 服务可访问；`notarytool --wait` 失败即视为签名失败。
- Windows 产物直接对未加壳的最终 PE 文件进行签名。

## 本地校验

Windows：

```powershell
Get-AuthenticodeSignature .\rdev-client-windows-amd64.exe |
  Format-List Status, StatusMessage, SignerCertificate, TimeStamperCertificate
```

macOS：

```bash
codesign --verify --strict --verbose=2 ./rdev-client-darwin-arm64
codesign -dv --verbose=4 ./rdev-client-darwin-arm64     # Authority=Developer ID Application: …
spctl --assess --type execute --verbose=2 ./rdev-client-darwin-arm64
```
