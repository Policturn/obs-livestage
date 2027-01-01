# 安装 Livestage for OBS

适用于 Windows x64、64 位 OBS 和 64 位 PowerShell 5.1 或 7。发布页为 [Policturn/obs-livestage](https://github.com/Policturn/obs-livestage/releases)。请保留原始安装包和安装时显示的备份编号。

## 交给本机 Agent

把这条安装说明链接交给有本机权限的 Agent，告诉它「请帮我把 Livestage 安装到我的 OBS」。[Livestage 安装说明](https://raw.githubusercontent.com/Policturn/obs-livestage/distribution/INSTALL.md)。已经下载了本版本的 ZIP 时，可以直接交给它这份文件、原始 ZIP 和同名校验文件。

## 手动安装

1. 从同一个正式 Release 下载文件名以 `-windows-x64.zip` 结尾的包和同名的 `.zip.sha256` 文件。确认来源后再运行脚本。计算压缩包的 SHA-256，与发布页和校验文件首列核对。哈希可检查文件完整性，不能独立证明发布人身份。以下示例按实际版本改文件名。

   ```powershell
   $zip = '.\obs-livestage-0.5.0-windows-x64.zip'
   $expected = ((Get-Content -LiteralPath "$zip.sha256" -Raw) -split '\s+')[0]
   if ($expected -notmatch '^[0-9a-f]{64}$' -or (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $expected) { throw 'SHA-256 mismatch' }
   ```

2. 将 ZIP 完整解压到 OBS 目录之外的新建空目录，不要把目录内容直接拖入 OBS。先退出 OBS 及独立版 LivestageReader。弹幕和语音桥需要 Node.js 22 或更新版本，直播助手需要 .NET 8 Desktop Runtime x64。脚本会检查依赖，不会下载或执行它们。

3. 在解压目录打开 64 位 PowerShell，运行只读预检。脚本查找常见安装位置、注册表及 Steam 库。遇到多个候选目录时会停止。便携版、定制路径或多套安装可直接指定包含 `bin\64bit\obs64.exe` 的根目录。

   ```powershell
   .\install.ps1 -WhatIf
   # 下例中的路径换成自己的 OBS 根目录
   $obs = 'D:\SteamLibrary\steamapps\common\OBS Studio'
   .\install.ps1 -ObsRoot $obs -WhatIf
   ```

4. 核对目标目录后安装。若 PowerShell 阻止执行、目录不可写或提示重解析点，请先排查原因。预检不写文件，无法保证目录可写。

   ```powershell
   .\install.ps1 -ObsRoot $obs
   ```

升级前请将自己改过的内置模板另存到插件目录外。脚本先备份再更新 `obs-plugins\64bit\obs-livestage.dll` 和 `data\obs-plugins\obs-livestage` 中列入清单的文件。若已存在 `plugins\obs-livestage\obs-livestage.dll`，会同步更新这一套。其他目录布局需单独确认。重复运行且文件一致时不会再写入。安装脚本不启动 OBS，也不需要打开插件的 Agent 管理功能。

## 回滚与卸载

每次有改动时，旧文件及校验记录会先保存到该 OBS 目录下的 `.livestage-backups\<编号>`。写入失败时脚本会尝试恢复已更改的文件。若中断，保持 OBS 关闭，用原安装包和安装时输出的命令恢复。请按从新到旧的顺序逐次回滚。

```powershell
# 替换为安装时显示的实际 32 位编号
$id = '粘贴备份编号'
.\install.ps1 -ObsRoot $obs -Rollback $id -WhatIf
.\install.ps1 -ObsRoot $obs -Rollback $id
```

新装后回滚即卸载本次新增的文件。升级后回滚会恢复安装前的版本。文件被手动修改或备份校验失败时，先排查差异。空目录、备份、配置和用量记录会保留。备份仅供本机恢复，请勿上传。

## 本地声音与授权

0.5.0 公开版本可使用系统中文语音或自行配置的海星在线播报。Melo 模型和独立推理程序未随包发布。升级会保留已有的本地语音文件。

本包中的插件、配套 LivestageReader、内置模板和安装脚本沿用 Livestage 项目的 GNU GPL 第 2 版。第三方组件保留原授权，详见同目录的 `LICENSE` 和 `THIRD-PARTY-NOTICES.txt`。[对应源码](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-source.zip)与程序在同一发布页提供。

## 第一次检查画面

在没有直播、录制和真实数据接入时，由本人打开 OBS，添加「Livestage 模板」来源，选择「直播信息栏」。在 Livestage 停靠窗口短暂打开「测试弹幕」「测试字幕」，检查后关闭。测试消息可能出现在所有相关来源。升级会沿用原设置，已启用的在线识别或房间连接可能在打开 OBS 后恢复。

此包不含 Node.js、.NET、自选 Melo 本地语音包和第三方的 `blc-base.css`、`blc-emoticons.js`。新装时部分 CSS 兼容样式和表情可能不完整。开源许可见同目录 `LICENSE`。
