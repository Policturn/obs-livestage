# Livestage for OBS（obs-livestage）

自用 OBS 插件，固定结构：**插件获取内容 → 插件提供内容 → HTML 负责可视化**。

- 内容生产者：星幻弹幕（B 站开放平台 WSS）、实时字幕（DeepSeek 语音识别）
- 本地服务 `127.0.0.1:17321`：托管 SDK 与模板，并用 WebSocket `/events` 推送统一事件
- 入口是一个源：**Livestage 模板**。插件自身不做任何画面

## 源属性

属性对话框分四块，每项都是说明文字在上、输入框横跨整行在下：

| 区块 | 内容 |
|---|---|
| 画面尺寸 | 宽、高 |
| 弹幕 | 星幻弹幕链接 + 「获取链接」。**每个源各用各的链接**：各起各的桥，弹幕只发给这个源自己的页面 |
| 实时字幕 | DeepSeek API Key（+「获取 API Key」）、音频源、静音阈值。整条字幕链路只有一条：这三项作为一个整体，取第一个填了密钥的源。阈值默认 300，填 0 = 全程识别（一直上传音频） |
| 页面 | 二选一：勾选「CSS 兼容模式」时显示皮肤 CSS、自定义 CSS、演示模式；不勾选时只显示 HTML 模板目录 |

链接和密钥只存在各个源自己的设置里；插件的 `settings.json` 只有端口和模板目录。

## 字幕是怎么出的

DeepSeek 的语音识别只做整段转写，不支持流式，所以字幕是**一句话停下之后才出来**的，
没有边说边出的中间结果：

- 插件把音频按“段”切开：连续静音 500 毫秒算一段结束；一直不停地说，满 10 秒也硬截一段
- 每段包成 WAV 上传给 DeepSeek，结果回来才发字幕。正常情况下在停顿后一两秒出现
- 上传前会做一次音量归一，小声说话不至于丢掉句首句尾
- 一段里有好几句时，按句拆开、大致按说话的速度逐句发出
- 出错时 Dock 的「字幕」一行写原因（密钥无效、余额不足、服务繁忙……），过一会儿自动再试

密钥在 [platform.deepseek.com](https://platform.deepseek.com/api_keys) 创建，和对话模型用同一个。
按音频时长计费，刊例价 0.78 元/小时，限时五折 0.39 元/小时。

## Dock 面板（Livestage）

- **连接状态**：弹幕、字幕两路现在的情况。弹幕按源分行显示（源名、状态、连上的主播），
  没连上的单独一行写明是哪个源、为什么
  （例如“弹幕源2：弹幕链接无效或已过期，请重新生成链接”）
- **链路测试**：两个开关。打开后持续发随机内容，所有模板都能收到
  - 测试弹幕：每 2 秒一条，弹幕 / 礼物 / 醒目留言 / 上舰 / 点赞混发，醒目留言过一会儿自动撤下
  - 测试字幕：先逐字给出中间结果，再给出定稿，句间停顿两秒左右。
    真实字幕现在只有定稿（见「字幕是怎么出的」），测试流保留中间结果是为了让模板两种都能调
  - 开关状态不保存，重启 OBS 后是关的

同样的功能有 HTTP 接口，方便脚本调用（`POST`）：
`/api/test?kind=danmaku|caption` 发一条；`/api/test/feed?kind=..&on=1|0` 开关持续发送。
加 `&ch=<频道号>` 就只发给那一个源的页面（频道号在页面地址上，见下），不加则所有页面都收到。

## CSS 兼容模式

开启后，源不再用模板目录，而是显示内置的 `blc-compat` 页面：它复刻了
`blc.huixinghao.cn` 房间页的 DOM 与行为，为该弹幕姬写的皮肤 CSS 可以原样使用。

- **皮肤 CSS**：本地 `.css` 文件的路径或网络链接，直接填在输入框里。本地文件（及同目录的字体、图片）由插件托管
- **自定义 CSS**：接在皮肤之后生效，对应 OBS 浏览器源的“自定义 CSS”，通常放 `:root` 变量
- **演示模式**：没有开播时刷假弹幕预览皮肤；真实弹幕一到自动停止

房间配置（显示哪些消息、数量上限、合并、屏蔽……）直接读星幻链接上的参数，键名与弹幕姬一致。

不开 OBS 也能预览：`node scripts/preview-server.js data`，然后打开
`http://127.0.0.1:17399/templates/blc-compat/index.html?demo=1&skin=<皮肤地址>&css=<自定义CSS>`。
完整参数见 `data/templates/blc-compat/index.html` 头部注释。

仓库里**不带** `blc-base.css`（弹幕姬自己的样式表快照）和 `blc-emoticons.js`（它的文字表情表）：
这两个文件是弹幕姬前端的产物，不是本项目写的，所以不公开。
**第一次用兼容模式之前先生成它们**，弹幕姬前端更新后也这样重新生成：

1. 打开 <https://blc.huixinghao.cn/room/test>，从页面源码里读出带构建戳的文件名
   （例如 `/css/app.1792565307461.css`）
2. 下载 `/css/app.<戳>.css`、`/css/chunk.chunk-vendors.<戳>.css`、`/js/jsapp.<戳>.js`
3. 运行 `node scripts/build-compat-assets.js <app.css> <chunk-vendors.css> <jsapp.js> data/templates/blc-compat`，
   然后对照新的前端包检查一遍 `blc-compat.js`（用法见脚本头）

## 模板开发

```html
<script src="/sdk.js"></script>
<script>
  Livestage.on('danmaku', e => …);   // e = {v:1, type, ts, data}
  Livestage.on('caption', e => …);
  Livestage.on('status', e => …);
</script>
```

事件格式见 `data/templates/` 里的内置模板；`data/bridge/` 是由插件拉起的 Node 桥
（弹幕与字幕各自一个）。

- 字幕事件是 `{phase, text, seq}`。真实字幕只有 `phase:"final"`；测试流还会发 `partial`。
  `seq` 在总线上全局单调递增，模板据此丢弃过期的中间结果
- `status` 的 `data` 是 `{danmaku, caption, danmaku_feeds}`，没连上时另带 `danmaku_error` / `caption_error`。
  `danmaku` 是所有源里最好的那个状态；`danmaku_feeds` 一个源一项：`{ch, name, state, error?, anchor?}`
- **频道**：每个 Livestage 源有自己的频道号，加在它页面地址的 `?ch=` 上，SDK 照着订阅。
  这个源的弹幕只发给带同一个频道号的页面；字幕和 `status` 是全局的，所有页面都收。
  不带 `ch` 打开的页面（比如直接用浏览器源加载模板）收到所有源的全部事件。
  弹幕事件因此多一个顶层字段 `ch`

## 本地服务放行谁

只监听回环地址，但浏览器里的任意网页都能访问回环地址，所以有两条规则：

- 带 `Origin` 的请求（网页发起的）只放行本机来源：`127.0.0.1`、`localhost`、从磁盘打开的 `file://`
- 桥进程在 `/bridge` 上注册时必须出示插件每次启动随机生成的令牌。令牌、密钥、弹幕链接
  这些配置由插件写在桥的**标准输入**上，命令行里只有脚本路径，别的进程看不到

不带 `Origin` 的本机程序（curl、脚本、OBS 自己）不受影响。

## 开发

```bash
cmake --build --preset windows-x64          # 或 cmake --build build_x64 --config RelWithDebInfo
bash scripts/deploy-dev.sh                  # 部署到 Steam OBS（新旧两种目录布局）
```

只能在 Windows 上编译（用的是 Winsock 和 Windows 的进程接口）。仓库里没有自动构建，
按上面的命令在本地编译；首次配置时 CMake 会下载 libobs 源码和依赖，需要一些时间。

需要 Node.js 18+ 在 PATH 里：弹幕和字幕的桥是 Node 脚本。

截图：`scripts/capture-obs.ps1 <pid> <out.png>` 截 OBS 主窗口，
`scripts/capture-dock.ps1 <pid> <out.png>` 截浮动的 Livestage 面板，窗口被遮挡时也能用。
`scripts/obs-dev.sh launch | close <pid> | wait-server` 启停便携开发版（路径见脚本）。

回归测试在 `scripts/tests/`：

| 脚本 | 验证什么 | 需要 |
|---|---|---|
| `test-access.js` | 来源校验、桥令牌、带频道的订阅（13 项） | OBS 里插件在运行 |
| `test-channels.js` | 频道路由：发给某个频道的事件只到那个频道的页面，全局事件所有页面都到，信封是合法 JSON（9 项） | 插件在运行 |
| `test-asr-bridge.mjs <桥路径>` | 识别桥：上传的 WAV 格式、时长、音量归一、分句节奏、密钥无效时的报错与退避。用本地替身冒充 DeepSeek 接口，不需要密钥，不计费（16 项） | 不需要 OBS |
| `test-danmaku-backoff.mjs <桥路径>` | 弹幕桥：失败原因上报、重连退避 | 不需要 OBS |
| `monitor-events.js <秒> \| brief.js` | 事件流的节奏、种类、字幕分句是否正确。先启动它再开测试流，否则窗口末尾那句没有定稿，`allOk` 会是 false | 插件在运行 |

动了总线、服务端或源之后，一定先部署到便携开发版，把这几项跑一遍再部署到正式的 OBS。
