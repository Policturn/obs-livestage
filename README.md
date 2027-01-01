# Livestage for OBS · 0.5.0

**Windows x64**　[交给 Agent 安装](https://raw.githubusercontent.com/Policturn/obs-livestage/distribution/INSTALL.md) · [手动安装与回滚](https://github.com/Policturn/obs-livestage/blob/v0.5.0/obs-livestage/scripts/distribution/INSTALL.md)

把上方「交给 Agent 安装」的链接发给能操作本机的 Agent，请它帮你安装。无需 GitHub 账号、API Key 或直播间身份码。安装前请正常退出 OBS 和独立播报器。

## 装好后能做什么

- 独立直播助手跟随 OBS 运行。用「直播概览」测试弹幕和字幕、记录弹幕、给录像打时间点。
- 一个 HTML 来源可混合多个直播间。内置三套模板，可以导出副本给 Agent 改版，离线预览后再导入。
- 语音识别与海星播报可以共用 DeepSeek 密钥。选定的 OBS 音源静音时暂停识别，解除静音后只识别新声音。
- 可用系统中文语音播报，或自行配置在线音色。助手统计播报次数、字数和估算费用，不含语音识别费用。上传给在线服务的语音或文字可能产生费用。

## 安装与验证

需要 64 位 OBS、Node.js 22 或更新版本、.NET 8 桌面运行时 x64。在 OBS 33.1.0 验证。仅使用下面的 Windows 安装包和同名校验文件。安装脚本会预检、备份并提供回滚命令，不会启动 OBS。升级会沿用已有设置，已启用的在线服务可能随 OBS 恢复。

[下载 Windows x64 安装包](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-windows-x64.zip) · [SHA-256 文件](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-windows-x64.zip.sha256)

```text
040fbbdb683167124a7ffd22cc6adee7bd27cb61a7a0177fd26185171037e789  obs-livestage-0.5.0-windows-x64.zip
```

不附带 Melo 模型、独立语音推理程序或第三方皮肤、表情资源。已有的这些文件会保留。首次使用建议先在非直播场景创建「Livestage 模板」来源，选择「直播信息栏」，短暂开启测试弹幕和测试字幕，确认后关闭。

[对应源码](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-source.zip) · [源码 SHA-256](https://github.com/Policturn/obs-livestage/releases/download/v0.5.0/obs-livestage-0.5.0-source.zip.sha256) · [许可声明](https://github.com/Policturn/obs-livestage/blob/v0.5.0/obs-livestage/THIRD-PARTY-NOTICES.txt)

项目使用 GNU GPL 第 2 版。源码包包含 OBS 插件、配套助手、模板和构建安装脚本。

## 源码布局

此分支用于分发，版本标签为 v0.5.0。[插件与模板开发说明](obs-livestage/README.md) · [助手开发说明](livestage-reader/README.md) · [安装与回滚](obs-livestage/scripts/distribution/INSTALL.md)。两个子目录需保持同级。普通用户无需编译。
