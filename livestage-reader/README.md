# Livestage 弹幕播报

Windows x64 直播助手与独立播报器 0.5.0。安装 .NET 8 桌面运行时 x64 后，双击构建产物 `LivestageReader.exe` 可独立播报。独立直连无需 Node.js。使用系统声音需安装对应的中文 SAPI 语音。

OBS 完成启动时自动打开直播助手。窗口关闭后隐藏，OBS 的 Livestage 停靠面板可以重新打开。助手内可管理真实房间、语音识别和模板，开关画面测试、控制记录和打点。自动启动不启播。取消「跟随 OBS 显示」后，下次打开 OBS 时助手在后台待命。面板与独立版共用同一播报器、偏好和统计，每次只运行一个。声音输出到选定的 Windows 设备，请核对 OBS 是否采集该设备。

## 本地中文声音

可从概览点「切换到 Melo」，或在「弹幕播报」选择「Melo · 本地高清中文」。停播后可以试听。原有的慧慧、瑶瑶、康康继续可选。Melo 在本机以两条 CPU 推理线程运行，不联网、不计费。首次合成要加载模型。启播时预热，闲置 90 秒后释放。遇到不能朗读的内容会跳过，合成异常会停播，不自动转为在线付费声音。常见数字、缩写会转成口语读法，生僻字、多音字和英文名可能读错。

公开版本不含独立 Melo 语音程序、模型及其词库。已有本地安装保存在 `%LOCALAPPDATA%\LivestageReader\voices\melo-v1`，升级时会保留。仅从可信来源安装本地程序。

## 许可范围

本次公开发布的 LivestageReader 是 Livestage 配套助手，沿用项目的 [GNU GPL 第 2 版](LICENSE)。第三方组件按[原许可](../obs-livestage/THIRD-PARTY-NOTICES.txt)提供。此范围不包括另行安装的模型、语音处理程序或第三方语音服务。

## 本场费用

独立版在「明细」选择「开始新场次」，OBS 模式成功开播时自动分场。仅启停播报、断线重连或关闭软件不会自动清零。历史场次、当前合计和单价保存在 `%LOCALAPPDATA%\LivestageReader\usage-v1.json`，保留最近 500 个历史场次，不含原文与昵称。

- 「已播弹幕」和字数只统计完整播放的普通弹幕和醒目留言，包括实际朗读的昵称和提示词。礼物与上舰、试听分开统计。本地播报计条数和字数，云端费用为零。
- 海星合成成功即计费，合成后跳过也算。超时等不确定结果单列。默认每万计费字符 1.50 元，汉字按 2 个字符、其他按 1 个字符估算。总费用含互动和试听。单价可在「明细」修改，只影响之后的合成，实际以账单为准。

## 海星女声

在「音色」选「海星 · DeepSeek 女声」。独立版通过「密钥」管理，OBS 助手统一在「数据接入 → DeepSeek 语音」管理。API Key 由 Windows 当前账户加密保存到 `%LOCALAPPDATA%\LivestageReader\stella.key`。新配置的语音识别可共用此密钥，已有独立识别密钥会保留，取消「单独设置识别密钥」并保存即可切换。换密钥前先暂停相关服务。本机音色和在线音色互相切换时会停播，需要重新开启。

OBS 对选定音频源静音时，识别暂停，未发出的片段会被丢弃，恢复后仅接收新音频。已上传的音频无法撤回。此联动只作用于语音识别，弹幕播报独立控制。

海星只把实际进入合成的朗读文字发给 DeepSeek。勾选「读昵称」时会包含昵称。试听和播报按字符收费，取消已经提交的合成仍可能产生费用。海星使用固定语速，音量可以调整。密钥错误、余额不足或网络异常会停止播报，单条内容被拒绝则跳过。可切换回本机「慧慧」离线播报。详见 [DeepSeek 语音合成与计费说明](https://api-docs.deepseek.com/zh-cn/guides/tts/)。

## 使用

1. 先在「输出」里选耳机或其他设备。默认使用系统播放设备。**试听会发声，如果直播正在采集该设备的声音，观众也可能听到。**
2. 选择一种输入，点「连接」。只连接时可以先查看最近互动。
   - **星幻弹幕姬**适合独立使用。粘贴星幻弹幕姬的完整 `blc.huixinghao.cn/room/open-live` 链接。也支持 Livestage 模拟工具生成的本机房间链接。每次直连一个房间。
   - **本机 Livestage**适合已有插件接入直播间的情况。填写插件本机端口，默认 17321。只读订阅该实例的 `/events`，合并已接入的房间，忽略面板测试、模拟房间和字幕。需要运行的插件支持该接口。避免同一直播间同时建立两次直连。
3. 按需勾选礼物、上舰、读昵称，设置屏蔽词，点「开启播报」。开启前的消息不会补读。断线后自动重连，恢复时保留启播状态。
4. 「跳过」结束当前一条，「清空待播」仅丢弃等待项。**「立即停播」或窗口有焦点时按 Esc 会停止当前声音并清空队列。** 切换输出设备或把音量调到零也会停播。音色、语速和非零音量从下一条起生效。

## 规则与隐私

- 普通双击启动时不联网、不播报。仅明确通过 `--resume-stella` 接续已保存的连接时自动选择海星并启播。每个 Windows 登录会话只允许一个播报窗口。本机音色使用 SAPI，无在线语音回退。正式直连会将必要的授权参数发往星幻弹幕姬服务，再连接 B 站弹幕服务器。
- 同一时刻只读一条。醒目留言优先，其次是上舰，普通弹幕和礼物按到达顺序。撤回会移除对应待播留言，或中止正在读的留言。队满时先丢弃最低优先级中最早的一条。普通弹幕和礼物等待 20 秒过期，醒目留言和上舰等待 60 秒过期。有可靠编号时按房间、消息类型和编号短时去重，保留同文复读。
- 默认读普通弹幕和醒目留言，不读昵称，跳过可识别的主播。屏蔽词对正文和昵称做不区分大小写的包含匹配，用逗号分隔。常见网址、无文字数字的消息和过长消息会跳过。过滤无法保证拦下所有不当内容。最近互动仍会显示原文，**请避免采集这个窗口**。
- 最近 80 条互动只存内存。偏好和屏蔽词保存在 `%LOCALAPPDATA%\LivestageReader\preferences.json`。仅勾选「记住链接」并连接成功后，才使用 Windows 当前用户加密保存链接。断开后取消勾选即可清除。独立软件不读写 OBS 配置。

## 开发验证

在此目录使用 .NET SDK 8 或更新版本，需安装 .NET 8 Windows Desktop 目标包。测试借用相邻工程的本机模拟服务，需要 Node.js 22 或更新版本。无需启动 OBS。

```powershell
dotnet build tests/ReaderChecks.csproj -c Release
node tests/mock.mjs
dotnet tests/bin/Release/net8.0-windows/ReaderChecks.dll --pcm
dotnet tests/bin/Release/net8.0-windows/ReaderChecks.dll --voices
dotnet tests/bin/Release/net8.0-windows/ReaderChecks.dll --melo --shared
dotnet publish LivestageReader.csproj -c Release -r win-x64 --self-contained false -p:PublishSingleFile=true -p:EnableSingleFileAnalyzer=false -p:DebugType=None -o out
```

上述测试只连临时回环端口，用模拟数据验证弹幕服务与本机订阅。SAPI 测试输出到临时 WAV 文件，界面测试用无声替身。单独的部署参数 `--install-stella` 会读取交互输入、加密保存新密钥并请求一次付费的海星短句，仅限明确授权时使用。


## 模板制作包自检

在工程根目录运行以下命令。第二条将三个内置模板分别导出为离线 ZIP，并逐个核对包内文件和入口内容。请使用全新的普通输出目录。导出不接受含点号开头的目录名、符号链接或重定向目录。

```powershell
dotnet run --project tests/ReaderChecks.csproj -c Release -- --export
dotnet run --project tests/ReaderChecks.csproj -c Release -- --export-builtins ../obs-livestage/data/templates ../obs-livestage/dist/template-samples
```
