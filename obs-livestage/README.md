# Livestage for OBS

**0.5.0 · Windows x64**　[让 Agent 安装](https://raw.githubusercontent.com/Policturn/obs-livestage/distribution/INSTALL.md) · [下载安装包](https://github.com/Policturn/obs-livestage/releases/tag/v0.5.0) · [手动安装与回滚](scripts/distribution/INSTALL.md)

Livestage 插件、配套助手与内置模板沿用 [GNU GPL 第 2 版](LICENSE)，各文件的原有声明保留。第三方组件见 [许可声明](THIRD-PARTY-NOTICES.txt)。本版不分发 Melo、第三方表情库或外部皮肤。

Livestage 为 HTML 页面收集并分发数据。每个「Livestage 模板」来源选择一个页面和需要接入的直播间。**HTML 自己决定订阅哪些事件、怎样组合数据、画面长什么样。** 插件不会按模板名称或用途限制可用数据。

例如，同一个页面可以同时显示主直播间和嘉宾直播间的弹幕，单独统计主直播间的礼物，在底部放语音字幕，在角落显示时间。也可以只取时间。可直接参考内置的 [live-desk](data/templates/live-desk/index.html)。

## 第一次使用

OBS 完成加载后会打开独立的 **Livestage 直播助手**，默认保持停播。日常操作在「直播概览」，详细设置分为「弹幕播报」「HTML 模板」「数据接入」。OBS 内原有停靠窗口保留，可重新打开助手，也能管理本机服务、Agent 权限和链路自检。

窗口关闭时隐藏，播报与记录按当前设置继续。按 Esc 或「立即停播」可停止朗读。取消「跟随 OBS 显示」后下次启动时窗口隐藏。退出 OBS 会退出助手。独立播报软件与助手共用同一实例锁，单独使用前先退出 OBS。

弹幕和语音识别的桥接脚本需要 **Node.js 22 或更新版本**。时钟在页面本地运行。直播助手另需 .NET 8 桌面运行时 x64。

1. 在独立助手的「HTML 模板」里选择「导入模板」，指定包含 `index.html` 的文件夹。使用内置模板可以跳过导入。助手隐藏时，打开 OBS 的「停靠窗口 → Livestage」即可唤回。
2. 在 OBS「来源」点「+」，添加「Livestage 模板」。在「页面」选择 HTML 模板，设好画面尺寸。首次体验推荐「直播信息栏」（`live-desk`）。
3. 在「直播概览」打开「测试弹幕」和「测试字幕」。测试会向当前 OBS 实例的所有模板发送模拟事件，不需要真实直播间和语音密钥。测试结束请关掉两个开关。
4. 接入真实数据时，进入「数据接入」添加直播间，填写备注和弹幕姬完整链接。回到来源属性，在「弹幕来源（可多选）」勾选所需的直播间。
5. 需要真实语音识别时，按下文单独启用。**开播前请关闭测试和 CSS 演示模式**，留意每个来源实际显示的页面。

**测试也可能上直播画面。** 已经启用的语音或已绑定的直播间会独立工作，测试开关不会暂停它们。

## 面板与来源分别管什么

| 位置 | 操作 |
|---|---|
| 助手 → 直播概览 | 测试弹幕、测试字幕、导入模板、记录弹幕、打点、打开记录目录 |
| 助手 → 弹幕播报 | 切换音色、试听、开停、跳过、清空待播、播报设置和费用明细 |
| 助手 → HTML 模板 | 导入、导出给 Agent、核对目录和引用数量、移除闲置模板 |
| 助手 → 数据接入 | 管理弹幕姬链接、共享密钥、音频源和语音识别 |
| OBS 停靠窗口 → 高级设置 | 管理自动记录、Agent 权限和本地端口，也可维护链接与识别设置 |
| OBS 停靠窗口 → 链路自检 | 查看本地服务、Node.js、来源页面、各直播间和语音识别状态，重新检查或复制结果 |
| 来源属性 | 选择 HTML 或 CSS 兼容模式，勾选直播间，设置房间名显示偏好和画面尺寸 |

模板库登记原目录，导入后请保留该目录。规范化路径决定自定义模板 ID，同名文件夹可同时存在。移动或重命名目录后，请重新导入并在来源里重新选择。

模板和房间的使用计数只反映当前加载的来源。仍在使用的项目不能直接移除。移除前请确认其他场景集合也不再需要它。移除模板不会删除原文件。

### 弹幕播报与费用

助手需要 .NET 8 桌面运行时 x64。先退出独立版，在「弹幕播报」选择音色和输出设备，试听后开启。OBS 与独立版共用 Windows 当前用户的偏好、加密语音密钥和用量记录。助手显示时可以先看新收到的真实互动，开启播报前的消息不会补读。

- 安装本机语音包后可选「Melo · 本地高清中文」。[MeloTTS 中文模型](https://huggingface.co/myshell-ai/MeloTTS-Chinese) 在本地使用两条 CPU 推理线程，启动时预热，闲置 90 秒释放。首次使用可能需要几秒。英文受词典覆盖限制。没有本地包时仍可使用 Windows 语音或海星。切换前先停播。

- 一条共享弹幕输入只订阅一次。所有已接入的真实房间一起播，忽略面板测试、模拟直播间和语音识别。支持醒目留言优先与撤回。可选读昵称、礼物、上舰和屏蔽词。停止会打断当前播报并清空待播。
- 直接播放到 Windows 设备，不创建 OBS 混音器通道。想只让自己听到，请选择未被 OBS 采集的耳机输出。**试听也会发声。**
- 本机音色离线免费，依 Windows 安装情况提供慧慧、瑶瑶和康康。海星女声将朗读文字（含选读的昵称）提交给 DeepSeek，试听也计费。单价变动时在「明细」调整，详见 [官方计费](https://api-docs.deepseek.com/zh-cn/guides/tts/)。
- OBS 确认开播后自动分场，当前句播完再切分。未使用播报时不会为此启动进程。停播、断线和重新连接不会清空合计。也可在「明细」手动开新场。播报条数和字数只包含完整播出的普通弹幕及醒目留言。合成成功后即使跳过也计费，无法确认的请求单列。合计费用含礼物、上舰和试听，以账单为准。
- 用量单独保存在 `%LOCALAPPDATA%\LivestageReader\usage-v1.json`，仅保存计数、金额、单价和时间，最多保留 500 个历史场次。面板的弹幕记录功能另行控制，开启后会保存互动内容。

构建播报器需 .NET 8 SDK，源码默认位于 `../livestage-reader`，也可用 CMake 变量 `LIVESTAGE_READER_PROJECT` 指定。插件数据目录应包含 `reader/LivestageReader.exe`。打包前请核对本机兼容资源授权。

### 扩展助手

OBS 负责来源、数据连接、页面分发、记录与生命周期。窗口和语音队列由同一个 WPF 助手处理，本地合成进程按需启动。主界面不需要启用 Agent，也不新增监听端口。将独立页面加到 `../livestage-reader/StudioShell.xaml`，使用 `Assistant.cs` 的请求和状态同步机制。新增 OBS 操作需在 [panel-actions.cpp](src/core/panel-actions.cpp) 显式列出并补充测试。快照只返回展示所需的字段，密钥和完整链接只用于用户提交，不回传到快照或转发给网页。OBS 源的设置仍用来源属性管理。

### 直播间与多路混合

每条星幻链接可提供弹幕、礼物、醒目留言及撤回、上舰、点赞、进房、开播和下播事件。这些都是同一路数据。备注名会传给 HTML，适合用「主直播间」「嘉宾」等短名称。

- 同一链接只需添加一次。多个来源勾选它时共用一条连接。编辑时链接留空可仅修改备注，既有绑定仍有效。
- 一个来源可以不勾选直播间，仍能收到全局字幕、状态和测试事件，也能使用本地时钟。勾选多间后，各路消息进入这个来源的同一条事件流，保留各自的提供者标识。
- 若多条链接上报了相同的直播间号，且同一页面同时勾选它们，插件在已连接的输入中优先转发一路。未取得房间号时无法据此去重。不同用户发送相同文字不会因此被插件丢弃。
- 「在弹幕旁显示直播间名称」会给页面地址加上 `showRoom=1`。模板决定是否显示以及显示在哪，未勾选时仍有来源信息可供 HTML 使用。
- `e.provider.id` 对应链接库条目，`e.provider.name` 是备注。上游提供房间号时还有字符串 `e.provider.roomId`。合并、统计或撤回可用 `e.provider.roomId || e.provider.id` 区分房间，避免同房切换链接后找不到先前的消息。

### 用弹幕时间码剪视频

推荐在高级设置中勾选「随 OBS 录制自动记录弹幕」。开始录制后，遇到精彩片段点一次「打点」。停止录制后在面板打开记录目录，用 Excel 打开 `events.csv`，筛选「醒目标记」或搜索弹幕正文。用「录制文件」定位素材，用「分段时间码」跳到该文件里的对应位置。没有分段时，可直接用「剪辑时间码」。

- 手动点「记录弹幕」也可以单独使用，不会启停 OBS 录制。自动启动的记录跟随录制结束，已手动开启的记录继续保留。只有被插件接入的房间会产生记录。多个来源共用输入时只写一份。
- 录制期间按 OBS 的开始、暂停、恢复、切换文件通知计时。暂停时保留互动并标注「录制暂停」，时间码冻结，此时没有对应的新视频帧。未录制时使用本次记录开始后的经过时间。中途打开记录也可对齐已经开始的录制。
- 时间码以插件收到事件的时刻为准，精度显示到毫秒。网络、页面队列、编码和模板动画可能引入延迟，不能保证与画面逐帧重合。日志也保留本地时间、UTC、接收时间戳及上游提供的发送时间戳，便于复核。
- 文件位于该 OBS 实例的 `plugin_config/obs-livestage/journal/日期/会话/`。每次开启分别写入 `events.csv` 和 `events.jsonl`，手动打点记为 `MARK`。模拟链接单独写入 `simulated.csv` 和 `simulated.jsonl`。面板快捷测试不记入文件。文件保存在本机，包含昵称与互动正文，分享前请检查。记录目录不会自动清理。

### 本机模拟直播间

在仓库根目录运行 `node scripts/mock/server.mjs`，打开终端给出的控制台地址，点房间的「复制链接」。把房间链接加入面板的弹幕姬链接库，再在来源里勾选对应房间。**不要复制控制台地址，也不要把模拟链接交给旧版桥。** 服务关闭后请取消测试绑定，避免重复重连。

模拟数据从正常的弹幕桥进入，带有 `e.provider.simulated === true`。模板若同时使用真实和模拟数据，建议给模拟房间号加 `sim:` 前缀再合并或匹配撤回。支持手动事件、批量、模拟断线、JSONL 回放和从已授权工具转入数据，详见[模拟工具说明](scripts/mock/README.md)。

### Agent 管理

在「高级设置 → Agent 管理」启用本机访问，点击「复制鉴权文件路径」。配置本机客户端的目标端口和令牌文件路径，先用 `status` 核对 OBS 进程与权限。详见 [MCP 和命令行接入](scripts/agent/README.md)。插件启动、重新启用访问时生成新令牌，关闭时撤销。不要把令牌内容发到聊天或放入模板。

- 访问默认关闭。开启后可读取配置摘要、模板源码、来源画面、记录及页面诊断。要写入请分别勾选配置与记录、模板、来源、测试权限。直播写入锁默认开启，无法阻止已经在运行的测试或已经接入的模拟消息。开播前请检查所有绑定。
- 仅管理 Livestage 来源。截图按来源渲染，隐藏来源可能透明。页面统计来自 SDK，含接收计数、错误类别和页面尺寸，页面自身的上报不能代替画面核验。接口不回显已保存的房间链接与语音密钥。
- 为保护原稿，内置和外部导入的模板只读。可复制纯文本模板为托管副本，再用版本号更新和回滚。导入带图片、字体的目录时保留原资源，当前不支持通过 Agent 复制带资源的目录。编辑正在使用的模板会立即影响对应页面。模板可执行脚本，只使用可信内容。

### 全局语音识别

在助手「数据接入 → DeepSeek 语音」保存一次 [DeepSeek API Key](https://platform.deepseek.com/api_keys)，用于海星播报和新配置的语音识别。保存密钥不会自动启用这些服务。已有独立识别密钥的安装保留原设置。取消「单独设置识别密钥」并保存即可切换到共享模式。原来的独立密钥会保留，直到另行清除。请先暂停使用共享密钥的语音识别与海星播报，再更换或清除共享密钥。

在「语音识别」选 OBS 音频源和静音阈值。暂停时点「保存设置」只保存，点「保存并启用」才开启。识别期间可「保存并继续」或「暂停识别」。OBS 混音器将选定音源静音时，识别会丢弃未完成的发言和待处理音频，尝试中止在途请求并忽略迟到的字幕。已经传给服务端的数据无法撤回。解除静音后只接收新音频。将推子拖到底、按硬件静音键或关闭某条音轨未必会切换 OBS 的音源静音状态。

**语音识别会向 DeepSeek 上传音频，可能产生费用。** 启用状态会保存。启用后，只要 OBS 中加载了至少一个 Livestage 来源且音频输入有效，就可能采集和上传。隐藏来源、切换到其他场景或下播都不能代替「暂停识别」。即使 HTML 没有订阅字幕，识别也可以继续。

插件按音频分段发送，真实字幕在整段转写完成后才出现。默认阈值 300，通常在连续静音 500 毫秒后结束本段，最长约 10 秒。段首可带最多 300 毫秒的预留音频。若一段中音量达标的时间累计不足 400 毫秒，该段会被丢弃。阈值设为 0 时会全程识别未静音的输入，安静时也会上传。模板按事件接收分句后的定稿。

## 升级与隐私

- **旧模板**。原来的模板目录可继续使用。旧浏览器源可继续用目录名作为别名，前提是未与内置模板或其他模板 ID 冲突。遇到重名或缺失请在模板库核对路径，并通过「Livestage 模板」重新选择。
- **旧链接**。有旧链接的来源保留「旧场景链接（仅此源）」选项，默认沿用。需要多源共用时，请先在高级设置添加对应链接，然后在各来源勾选新条目并取消旧条目。
- **旧语音配置**。首次使用且尚无全局设置时，一套一致的旧配置可以预填，密钥不回显。多套旧配置有冲突时，在「链路自检」查看提示并手动选择。**不会仅凭旧语音设置自动上传。**
- **保存位置**。新配置在 OBS 的 `plugin_config/obs-livestage/settings.json`。全局弹幕链接与 API Key 用 Windows 当前用户的 DPAPI 加密。房间备注、模板路径等普通设置可读。换电脑或 Windows 用户后不能依赖复制配置来恢复凭据。读取或解密失败时会暂停写入，先核对用户和备份。
- **旧场景文件**可能仍含明文链接或密钥。上面的兼容读取、取消勾选和清除全局密钥都不会清理原场景文件。分享场景、配置和自检结果前请先检查个人信息。

## CSS 兼容模式

使用已有星幻皮肤时，勾选来源属性的「CSS 兼容模式」。插件加载内置 `blc-compat` 页面，弹幕来源的勾选仍然有效。

- 「皮肤 CSS」接受网络地址或本地 CSS 路径。插件也会托管本地皮肤的同目录资源，建议把皮肤、字体、图片放在独立目录中。
- 「自定义 CSS」在皮肤之后生效，可用于调整 `:root` 变量。
- 混合直播间共用同一套页面样式和过滤规则，取链接库顺序中第一条已选链接的兼容参数。仅使用旧链接时沿用旧参数。
- 「演示模式」在页面内生成示例消息，用于预览皮肤。收到真实弹幕后停止演示并清掉演示数据。面板的测试流有单独的开关。

开发时可用 `node scripts/preview-server.js data` 预览静态页面，例如 `http://127.0.0.1:17399/templates/blc-compat/index.html?demo=1`。这个服务器没有 OBS 事件流。外部皮肤及资源仍可能联网。

公开包使用项目自带的基础样式与内嵌徽章，不含第三方前端资源 `blc-base.css` 和 `blc-emoticons.js`。第三方皮肤及文字表情可能与原页面有差异。升级保留用户已经安装的相关文件。

## 给 HTML 模板作者

在直播助手「HTML 模板」中点对应模板的「导出给 Agent」，保存本地 ZIP。分享前检查模板源码、图片和字体，确认可以提供给对方。导出不上传文件。把 ZIP、包内的 `给 Agent.txt` 和想要的改动一起发给 Agent。解压后可用 `preview.html` 查看导出时的快照，离线样例包含两个房间和字幕。只导出可识别的本地引用，动态加载的资源需手工核对。兼容页依赖的第三方样式和脚本请另行核对授权。

收到成品后，把包含 `index.html` 的文件夹放在长期保存的位置，点「导入模板」选该文件夹，再到 OBS 来源中切换模板。保留原模板便于回退。先用测试弹幕和测试字幕验收，检查完关闭测试。

从插件提供的页面引用 [SDK](data/sdk.js)。下面是一个完整的 `index.html`，同时显示本地时间、最新一条普通弹幕和最新一条定稿字幕，忽略测试内容。

```html
<!doctype html>
<meta charset="utf-8">
<time id="clock"></time>
<div id="chat"></div>
<div id="caption"></div>
<script src="/sdk.js"></script>
<script>
  const showRoom = new URLSearchParams(location.search).get('showRoom') === '1';
  const pad = n => String(n).padStart(2, '0');

  Livestage.on('clock', ({ data: t }) => {
    document.getElementById('clock').textContent = [t.hour, t.minute, t.second].map(pad).join(':');
  });
  Livestage.on('danmaku', e => {
    if (e.test || e.data.cmd !== 'DM') return;
    const room = showRoom && e.provider?.name ? '[' + e.provider.name + '] ' : '';
    document.getElementById('chat').textContent = room + e.data.uname + '　' + e.data.msg;
  });
  Livestage.on('caption', e => {
    if (e.test || e.data.phase !== 'final') return;
    document.getElementById('caption').textContent = e.data.text;
  });
</script>
```

`Livestage.on(type, handler)` 返回取消订阅函数。`Livestage.on('*', handler)` 可观察所有已分发的事件。事件包含 `v`、`type`、`ts` 和 `data`，另外按需提供 `ch`、`provider`、`test`。将昵称、消息等外部文本写到 DOM 时使用 `textContent`。

### 频道和数据提供者

- **页面频道**。OBS 来源为页面带上 `?ch=<频道>`，SDK 自动按此连接 `/events`。同一页面可收到多个直播间的消息。不要把频道号写死在模板里。
- **直播间标识**。`e.provider.id` 是插件的提供者 ID，`e.provider.name` 是备注名。用 ID 归类消息，用备注名显示标签。旧事件可能缺少 `provider`。处理醒目留言撤回时同时匹配提供者、测试标志和消息 ID，避免误删其他房间的留言。
- **无频道页面**。不带 `ch` 的页面会收到所有活跃输入的事件，同一条上游事件被多个来源使用时只发一份。此时真实弹幕的 `ch` 为提供者 ID。要隔离房间，请使用「Livestage 模板」来源。
- **全局数据**。真实字幕和连接状态会发给所有页面。`Livestage.status()` 在首次收到状态前返回 `null`，之后返回最近一次状态的副本。

| `type` | `data` 中值得关注的字段 |
|---|---|
| `danmaku` | `cmd` 区分 `DM`、`GIFT`、`SUPER_CHAT`、`SUPER_CHAT_DEL`、`GUARD`、`LIKE`、`ENTER`、`LIVE_START` 和 `LIVE_END`。按事件取 `msg`、`fans_medal`、`gift`、`sc` 等，详见 [弹幕桥](data/bridge/danmaku-bridge.mjs) 的 `normalize` |
| `caption` | `phase`、`text`、`seq`。真实识别提供 `final`，模拟字幕还有 `partial`。同句中间结果与定稿用相同序号 |
| `status` | `danmaku`、`caption` 和 `danmaku_feeds`。每路活跃弹幕输入一项，包含 `ch`（提供者 ID）、`name`、`state`，可能还有 `anchor`、`error`。单路失败时请看逐项状态 |
| `clock` | `unixMs`、`iso`、`year`、`month`、`day`、`hour`、`minute`、`second`、`weekday`。日历字段按本地时间，周日为 0，`iso` 为 UTC |
| `test_clear` | `kind` 为 `danmaku` 或 `caption`，仅清除对应类型的模拟数据 |

**按需时钟**由页面 SDK 提供。`Livestage.clock()` 立即读取时间。订阅 `clock` 时立即回调一次，随后按秒更新，最后一个订阅取消后停止。只订阅 `*` 不启动时钟。直接监听 WebSocket 不会收到这个本地事件。

**面板和测试接口发出的事件**带顶层 `test: true`，测试弹幕交替使用两路模拟提供者。需要预览测试效果时，分别维护真实与模拟数据，收到 `test_clear` 时仅释放对应模拟内容。重连时可用 `hello` 清理断线期间错过停止通知的测试内容。内置的 [弹幕列表](data/templates/danmaku-list/index.html)、[底部字幕](data/templates/subtitle-bar/index.html) 和 [直播信息栏](data/templates/live-desk/index.html) 提供了示例。

## 本地服务和排障

服务默认监听 `127.0.0.1:17321`。带 `Origin` 的请求限制为本地来源，桥在 `/bridge` 注册时使用本次运行的令牌，桥的配置通过标准输入传入。只导入可信任的模板，页面脚本能够接收直播数据和全局字幕。

| 路径 | 用途 |
|---|---|
| `GET /sdk.js`、`GET /templates/<id>/index.html` | SDK 和模板入口 |
| `GET /api/templates`、`GET /api/status`、`GET /api/diag` | 模板清单、最近状态、自检文字 |
| `/events?ch=<频道>` | WebSocket 事件流 |
| `POST /api/test?kind=danmaku` | 一次模拟事件，`kind` 也可为 `caption` |
| `POST /api/test/feed?kind=caption&on=1` | 连续测试，`on=0` 停止，`kind` 也可为 `danmaku` |

旧测试接口仅供非直播时的本机脚本使用，拒绝浏览器请求，启用 Agent 后禁用。可加 `&ch=<频道>` 指定页面频道，省略会发到所有页面。新工具请用带鉴权的 `POST /api/v1/<操作名>` 和 JSON 参数，在 `tests.send`、`tests.set`、`tests.clear` 中明确传入来源 UUID 或 `all=true`。

- 没有页面时，先看来源是否显示、所选目录中的 `index.html` 是否存在、OBS 浏览器源是否可用。引导页只显示设置提示，详细报告在面板的「链路自检」里。
- 页面正常但没弹幕时，确认来源勾选了正确的房间，模板也处理所需的 `cmd`。链接过期后在「高级设置」编辑对应条目，更换链接即可。
- 字幕不出时，核对语音是否启用、音频源是否正确、输入是否静音、阈值是否过高。模拟字幕成功只能说明显示路径工作。
- 同机运行多个 OBS 时，给各自的本地服务设置不同端口。修改后检查来源页面能否重新连接，手工创建的普通浏览器源需要自行更新端口。

## 开发与验证

使用 Windows x64、VS 2022、CMake 和 Qt 6。首次配置可能下载 libobs、构建依赖和 nlohmann/json。构建预设为 `windows-x64`。发布包必须配套同版本 DLL 和 `data`。

开发时请将源码包内的 `obs-livestage` 和 `livestage-reader` 放在同级目录。构建直播助手还需 .NET 8 SDK。构建完成后在插件根目录运行以下命令，输出到 `dist`，遇到同名包会停止。仅将经过授权核对的安装包、校验文件、对应源码和说明作为发布附件。不要将工作目录或个人备份直接压缩发布。

```powershell
.\scripts\distribution\make-package.ps1 -BuildDir .\build_livestage_020
.\scripts\distribution\test-package.ps1 -Archive .\dist\obs-livestage-0.5.0-windows-x64.zip
.\scripts\distribution\make-source.ps1
```

以下回归说明针对完整开发工作区。精简源码包不包含特定机器使用的部署和便携 OBS 脚本。工作区内的 `scripts/deploy-dev.sh` 会直接写入正式 OBS，分发和升级请使用上面的安装包。

回归代码在 [scripts/tests](scripts/tests/)。按测试所需环境分组，避免意外调用真实服务。

| 环境 | 测试及用途 |
|---|---|
| 离线 | `test-danmaku-offline.cjs` 用虚拟时钟与模拟传输验证弹幕、互动、掉线重试。`test-sdk.cjs` 验证 SDK、时钟与订阅。`test-template-mix.cjs` 用 Playwright 和 Chromium 验证页面合流与清理 |
| 离线 | `test-dock.cpp` 验证面板交互，`test-feed.cpp` 验证测试启停及清场，`test-providers.cpp` 验证房间绑定与共用，`test-bus.cpp` 验证分发和回调生命周期，`test-segmenter.cpp` 验证音频分段，`test-config.cpp` 用隔离配置验证 Windows 加密存储 |
| 本机替身 | `test-asr-bridge.mjs` 使用本机服务模拟插件和识别接口，`guard-check.js` 验证缺少 WebSocket 时桥的启动提示 |
| 全新便携 OBS | [portable/run.mjs](scripts/tests/portable/run.mjs) 从弹幕桥的外部输入开始，用两个本机模拟直播间验证四个 OBS 浏览器页面。准备步骤见下文 |
| 已运行的便携开发实例 | `test-access.js`、`test-channels.js`、`monitor-events.js` 和 `brief.js`。显式设置 `LIVESTAGE_PORT`，频道测试会注入模拟事件 |
| **真实联网** | `test-danmaku-backoff.mjs` 会访问星幻服务，即使它无需 OBS、使用无效链接 |
| **上传音频并计费** | `test-asr-real.mjs` 向 DeepSeek 上传原音频及降低音量后的副本。确认允许上传和计费后再运行 |

### 隔离验证

在已有 Windows SDK、libobs 和 Qt 依赖的开发环境中可复用本地文件。以下 PowerShell 示例假定之前已用默认预设构建过，且 nlohmann/json 源码仍在 `build_x64/_deps`。依赖路径随 `buildspec.json` 更新。

```powershell
$root = (Get-Location).Path.Replace('\', '/')
$sdk = "$root/.deps"
cmake --preset windows-x64 -B build_livestage_020 `
  -DLIVESTAGE_USE_LOCAL_DEPS=ON -DLIVESTAGE_BUILD_TESTS=ON `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON `
  "-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=$root/build_x64/_deps/nlohmann_json-src" `
  "-DCMAKE_PREFIX_PATH=$sdk/obs-deps-2025-07-11-x64;$sdk/obs-deps-qt6-2025-07-11-x64;$sdk" `
  "-Dlibobs_DIR=$sdk/cmake" "-Dobs-frontend-api_DIR=$sdk/cmake"
cmake --build build_livestage_020 --config RelWithDebInfo
ctest --test-dir build_livestage_020 -C RelWithDebInfo --output-on-failure
node --test scripts/tests/test-sdk.cjs scripts/tests/test-danmaku-offline.cjs scripts/tests/portable/test-service.mjs
node --test scripts/agent/test.mjs scripts/mock/test.mjs scripts/mock/relay-test.mjs
node scripts/tests/test-asr-bridge.mjs data/bridge/asr-bridge.mjs
# 需本机已有 Playwright 和 Chromium
node scripts/tests/test-template-mix.cjs
node scripts/tests/test-mock-ui.cjs
```

上面的测试使用隔离配置、模拟房间与合成音频，不启动 OBS。开发构建在 `build_livestage_020/rundir/RelWithDebInfo`，其中 `obs-livestage.dll` 和相邻的 `obs-livestage` 数据目录需配套使用。打包和部署脚本默认仍读取 `build_x64`，可用 `LIVESTAGE_BUILD_DIR` 指定其他构建目录。请勿把旧 DLL 与新版桥脚本混用。

### 从弹幕姬输入到 OBS 页面

预览页面样式用面板的「测试弹幕」。检查链接解析、弹幕协议或多房间分发时，在仓库根目录运行以下命令，约需一分钟。

```powershell
node scripts/tests/portable/run.mjs --compare
node scripts/tests/portable/run.mjs --steam-copy --reader --css --record --compare --mute
```

- 使用本机的 PowerShell 7、Node.js 22+、`../obs33-test/OBS-Studio-33.0.1-Windows-x64.zip`（校验 SHA-256）、`build_livestage_020/RelWithDebInfo/obs-livestage.dll` 和当前源码里的桥、SDK、弹幕列表。构建目录可用 `LIVESTAGE_BUILD_DIR` 指定。
- 在专用的便携测试根目录下新建随机目录，生成本机模拟链接和四个来源，关闭语音。直接使用仓库里的 [弹幕桥](data/bridge/danmaku-bridge.mjs) 与 [独立模拟服务](scripts/mock/server.mjs)，走正常的解析、认证、心跳、分发和自动重连流程。
- 同时验证模拟消息落盘和手动打点，调用本机管理接口创建独立模板和来源，检查编辑、回滚、截图像素、定向测试和 SDK 统计。追加 `--record` 会用临时 Lua 脚本在隔离实例内录制几秒测试场景，验证暂停、恢复、自动记录和时间码。追加 `--css` 会用本机已有的基础 CSS 与样例皮肤，经过 MCP 获取来源截图。
- [模拟服务](scripts/tests/portable/fake-service.mjs) 发送原始二进制消息。覆盖明文、zlib、Brotli 和压缩多包。[测试场景](scripts/tests/portable/scenario.mjs) 检查九类事件、分房间撤回同编号醒目留言、单路掉线与恢复、两路并发及房间内顺序。四个页面各自上报 SDK 事件和模板写入 DOM 的文字，预期 A 收 40 条、B 收 39 条、混合收 79 条、不绑定收 0 条。开播和下播事件送达页面，弹幕列表自行忽略。
- `--compare` 会先运行一份无 Livestage 的同版 OBS，打开四个普通浏览器源，对照退出日志的内存泄漏计数。省略该参数仅运行插件测试。报告写到构建目录的 `portable-*.json`。脚本正常关闭自己启动的 OBS 并清理本次临时目录，需要排障时追加 `--keep` 保留目录。

`--steam-copy` 只复制校验过的 Steam OBS 33.1.0 程序文件到隔离目录。版本更新后要重新核对摘要。`--reader` 使用模拟弹幕和静音替身，验证进程通信及计费，不使用账户密钥、真实播放设备和个人统计文件。`--mute` 在隔离实例中创建全零 WAV 媒体源，切换 OBS 静音，使用本机模拟识别桥检查音频和过期字幕。

这条链路能验证已覆盖的协议样本和浏览器页面内容。真实服务的签名校验、TLS、线上协议变化、长期高负载和 OBS 最终合成画面仍需单独验证。
