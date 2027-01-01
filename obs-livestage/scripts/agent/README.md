# Livestage 本机控制工具

使用 Node.js 22 或更新版本，无需安装 npm 依赖。入口 `scripts/agent/index.mjs` 支持 MCP 标准输入输出、单次命令和按行批处理。以下命令在项目根目录运行。

## 先确认目标

在目标 OBS 的 Livestage 面板启用智能体接口，按需开启相应权限。下面是便携开发版的示例，端口和插件配置目录以目标实例为准。

```powershell
$env:LIVESTAGE_PORT = '17331'
$env:LIVESTAGE_TOKEN_FILE = 'D:\OBS-Portable\config\obs-studio\plugin_config\obs-livestage\agent.token'
$OutputEncoding = [System.Text.UTF8Encoding]::new($false)
node scripts/agent/index.mjs status
node scripts/agent/index.mjs sources.list
node scripts/agent/index.mjs templates.list
```

先检查 `status` 的进程号、端口、权限与直播锁。客户端只向本机回环地址发送请求，**不默认连接 17321**，也不负责启动、停止或更新 OBS。令牌文件须是插件配置目录下的 `obs-livestage/agent.token`，每次调用重新读取，轮换后无需重启客户端。修改插件端口时返回的是排队结果。确认新端口生效后同步修改客户端的目标端口，占用或保存失败时检查旧端口。

命令行和 MCP 共用 `POST /api/v1/<操作名>`。例如 `/api/v1/sources.list`。只接受目标实例的本机回环地址和 `Authorization: Bearer <令牌>`，请求体为 UTF-8 JSON 对象，最大 2 MiB。浏览器页面不能调用此管理入口。读取权限覆盖模板文本、截图和最近记录。配置、模板、来源、测试拥有各自的写入开关，只有面板可以更改权限。模板更新可触发所有引用该模板的来源重载。

**请在 Livestage 面板填写真实语音密钥和弹幕姬链接。** 工具支持经标准输入提交设置，但 MCP 宿主可能记录调用参数。不要把真实凭据粘贴到对话、命令行、示例配置或版本库。截图、模板内容、日志与诊断数据可能包含私人内容，发送给 MCP 客户端前应确认范围。

## MCP 接入

将下面的命令与两项环境变量配置到本机 MCP 客户端。工作目录可任意，脚本和令牌文件使用绝对路径。只把**令牌文件路径**放入配置。

```json
{
  "command": "node",
  "args": ["D:/Tools/obs-livestage/scripts/agent/index.mjs", "--stdio"],
  "env": {
    "LIVESTAGE_PORT": "17331",
    "LIVESTAGE_TOKEN_FILE": "D:/OBS-Portable/config/obs-studio/plugin_config/obs-livestage/agent.token"
  }
}
```

MCP 客户端通过 `initialize`、`tools/list`、`tools/call` 调用。插件工具名加 `livestage_` 前缀并把点换为下划线，例如 `sources.list` 对应 `livestage_sources_list`。模拟器工具直接用 `mock_start` 等名称。截图返回一块布局文本与一块 PNG 图像，其余工具返回 JSON 文本。调用失败时检查 `isError`。

## 命令行

`--list` 可离线查看所有操作名、MCP 名和参数约束。单次调用仅在命令行写操作名，参数通过标准输入提交一个 UTF-8 JSON 对象。成功返回 `{"ok":true,"result":…}`，失败返回 `{"ok":false,"error":…}` 并以非零代码退出。超时后先读状态，避免重复创建或发送。

```powershell
node scripts/agent/index.mjs --list
'{"limit":10}' | node scripts/agent/index.mjs journal.recent
$target = @{ uuid = '替换为 sources.list 返回的来源 UUID' }
$target | ConvertTo-Json -Compress | node scripts/agent/index.mjs pages.stats
$target | ConvertTo-Json -Compress | node scripts/agent/index.mjs sources.capture
```

命令行截图的 `result.data` 是 Base64 编码的 PNG。发送测试事件会改变 OBS 画面，先确认是开发实例。工具要求明确填写 `uuid` 或 `all=true`，两者只能选一个。

```powershell
@{ uuid=$target.uuid; kind='danmaku'; data=@{ cmd='DM'; msg='测试弹幕' } } |
  ConvertTo-Json -Compress | node scripts/agent/index.mjs tests.send
@{ uuid=$target.uuid; kind='danmaku' } |
  ConvertTo-Json -Compress | node scripts/agent/index.mjs tests.clear
@{ uuid=$target.uuid; kind='caption'; on=$true } |
  ConvertTo-Json -Compress | node scripts/agent/index.mjs tests.set
@{ uuid=$target.uuid; kind='caption'; on=$false } |
  ConvertTo-Json -Compress | node scripts/agent/index.mjs tests.set
```

| 操作 | 使用要点 |
|---|---|
| `status`、`diagnostics`、`settings.update` | 查看当前状态、排查链路、修改端口 |
| `reader.status` | 只读，不启动播报进程。助手随 OBS 启动，`panelSynced` 表示收到了面板状态。就绪后返回启播状态、本场已播弹幕条数和字数、云端计费字符、预估费用与未确认次数。 |
| `reader.control` | `op` 支持 `status`（加载播报器）、`start`、`stop`、`skip`、`clear`。受配置写入权限和直播锁约束，启播还需测试权限。海星会上传朗读文本并计费。异步操作后再查 `reader.status` 确认。 |
| `rooms.list/save/remove/reconnect` | 房间 ID 来自插件。编辑备注可省略链接，移除前先解除来源绑定 |
| `speech.get/update` | 省略密钥保留原值，`clear_key=true` 明确清除。启用后可能上传音频并产生费用，阈值 0 表示连续识别 |
| `sources.list/create/update/refresh/capture`、`pages.stats` | 来源使用 UUID。修改 `room_ids` 时传完整列表，空数组取消全部房间绑定。截图上限 1920×1080 |
| `templates.list/import/read/create/copy/update/rollback/remove` | 导入使用绝对目录。修改已有模板时先读 `revision`，仅向托管模板提交需要修改的 `files`，例如 `{"index.html":"…"}`。回滚只保留上一版 |
| `tests.send/set/clear` | 单次事件、持续测试开关、清理测试内容。字幕可传 `data.text`，弹幕可传 `data.cmd` 及对应内容 |
| `journal.status/set/recent/mark` | 查看记录状态、设置 `enabled` 或 `auto`、读取最近至多 200 条、用 `note` 添加标记 |

## 本地模拟弹幕姬

使用同一个 MCP 会话，或用 `--batch` 每行提交一个 `{"action":"…","args":{…}}`。批处理逐行执行，某行失败后会继续执行后续行，任一失败时最终退出码非零。模拟服务在 `mock_close` 或输入结束时关闭。

以下示例不访问插件，也不需要令牌文件。没有客户端连接时 `clients` 和 `sent` 都为 0。

```powershell
@'
{"action":"mock_start"}
{"action":"mock_state"}
{"action":"mock_send","args":{"id":"101","type":"DM","text":"测试","count":2}}
{"action":"mock_close"}
'@ | node scripts/agent/index.mjs --batch
```

要验证桥接和多房间合流，在已授权的便携实例内按以下顺序操作。模拟房间号、插件房间 ID、OBS 来源 UUID 是三种不同标识。

1. `mock_start` 启动独立回环服务，默认模拟房间为字符串 `"101"`、`"202"`。可用 `mock_add` 增加房间。
2. 分别调用 `mock_attach`，如 `{"id":"101","name":"联调甲"}`。它会把本机模拟链接直接交给插件的 `rooms.save`，不返回链接或令牌。此步会写入目标插件房间库。
3. 用 `rooms.list` 获取插件房间 ID，再用 `sources.create` 创建专用测试来源，设置 `template_id` 与 `room_ids`。已有来源可用 `sources.update`，请先记录原绑定。
4. `mock_state` 确认房间 `online` 后，使用 `mock_send`、`mock_run`、`mock_stop`、`mock_drop` 或 `mock_replay`。回放参数 `jsonl` 为内联文本。通过 `sources.capture` 查看画面。
5. 测试完先恢复原绑定或解除测试来源的绑定，再通过 `rooms.remove` 移除插件中的模拟房间。最后 `mock_close`。单独调用 `mock_remove` 只影响模拟器。

## 离线自测

```powershell
node --test scripts/agent/test.mjs
```

自测使用临时令牌、独立回环 HTTP 替身、进程内模拟器及子进程标准输入输出。覆盖目标校验、令牌轮换、命令范围、MCP 工具发现、模板读取、PNG 返回和模拟房间绑定。无需启动 OBS 或接入真实直播间。
