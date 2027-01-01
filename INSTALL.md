# 请在本机安装 Livestage for OBS 0.5.0

适用于 Windows x64。安装程序包含 OBS 插件、直播助手、内置 HTML 模板和语音桥。此版本不提供 Melo 模型包。使用系统语音不需要密钥。

如果你是代用户安装的本地 Agent，请在用户已委托安装后按本文完成下载、检查、备份、安装和验证。若用户仅要求阅读，或尚未授权修改本机，请先说明用途并确认意图。安装过程中无需登录 GitHub，也无需提供 API Key、弹幕姬链接或 OBS 密码。

## 下载两个文件

仅从 [Policturn/obs-livestage 正式版本 v0.5.0](https://github.com/Policturn/obs-livestage/releases/tag/v0.5.0) 下载以下内容，保存在 OBS 目录以外的新建本机文件夹。不要选择 GitHub 自动生成的 Source code。

- [Windows x64 安装包](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-windows-x64.zip)
- [同名 SHA-256 校验文件](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-windows-x64.zip.sha256)

本版 Windows ZIP 的 SHA-256 已固定在本说明。文件、校验文件和发布页的值必须一致。

```text
040fbbdb683167124a7ffd22cc6adee7bd27cb61a7a0177fd26185171037e789
```

## 安装流程

1. 用 64 位 PowerShell 5.1 或 7 计算 ZIP 的 SHA-256，与校验文件首列和发布页摘要核对。任何不符都停止。若页面打不开，可匿名读取 [GitHub Release API](https://api.github.com/repos/Policturn/obs-livestage/releases/tags/v0.5.0)，按这两个精确文件名获取附件。禁止使用第三方镜像。
2. 确认 OBS 和独立播报器 LivestageReader 已正常退出。不能代替用户关闭正在使用的程序。将 ZIP 完整解压到新的空目录。查看包内 INSTALL.md、install.ps1 及 manifest.json。确认安装范围限定为 Livestage。
3. 运行下方预检。需要 64 位 OBS，已验证 OBS 33.1.0。脚本也会检查 [Node.js 22 或更新版本](https://nodejs.org/en/download) 以及 [.NET 8 Desktop Runtime x64](https://dotnet.microsoft.com/en-us/download/dotnet/8.0)。已有合适版本就直接复用。缺少依赖时说明所需组件，仅在获准后从官方渠道安装，重新打开终端预检。不要降级现有环境。
4. 若有多个 OBS，列出候选让用户选择。预检确认唯一目标后，显式传入根目录执行第二次预检，检查所有提示。若内置模板有用户自改内容，先询问是否备份替换。权限不足或安全策略限制时停止并说明，勿自行提权或绕过系统策略。
5. 用同一目录执行正式安装，随后重复预检确认剩余变更数为 0。检查 DLL 和 LivestageReader.exe 的前三段版本均为 0.5.0。保留原包、解压目录和备份，报告目录、版本、校验结果、备份编号和可复制的回滚命令。遇到失败按包内说明恢复。
6. 不启动 OBS、不启用 Agent 管理、不连接直播间或云服务。不要读取个人设置、密钥、场景和聊天记录。首次使用由用户打开 OBS，在 Livestage 助手里试用测试弹幕和测试字幕。升级可能沿用已启用的在线设置。

更新安装时，备份会保存在 OBS 根目录下的 `.livestage-backups`。请保留含 `install.ps1` 的原解压目录。需要回退时，用该目录中的同一份脚本指定 `-ObsRoot` 和 `-Rollback 备份编号`，先加 `-WhatIf` 预检，通过后再运行。不要自行回滚用户正常使用的版本。

## 参考命令

在下载目录中执行。每一步失败即停止。下方第一组只做校验、解压和预检。

```powershell
$ErrorActionPreference = 'Stop'
$zip = (Resolve-Path -LiteralPath '.\obs-livestage-0.5.0-windows-x64.zip').Path
$expected = ((Get-Content -LiteralPath "$zip.sha256" -Raw) -split '\s+')[0]
if ($expected -ne '040fbbdb683167124a7ffd22cc6adee7bd27cb61a7a0177fd26185171037e789' -or (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $expected) { throw 'SHA-256 mismatch' }
$destination = Join-Path (Split-Path -Parent $zip) ('livestage-' + [guid]::NewGuid().ToString('N'))
Expand-Archive -LiteralPath $zip -DestinationPath $destination
Set-Location -LiteralPath $destination
# 检查 INSTALL.md、install.ps1 和 manifest.json 后再执行
.\install.ps1 -WhatIf
```

将下列示例目录替换为上一步确认的实际 OBS 根目录。逐条执行并确认结果。

```powershell
$obs = 'D:\实际的 OBS 安装目录'
.\install.ps1 -ObsRoot $obs -WhatIf
.\install.ps1 -ObsRoot $obs
.\install.ps1 -ObsRoot $obs -WhatIf
```

安装脚本无需打开 Livestage 插件的远程管理功能。只需将这份说明交给有本机操作权限的 Agent。
