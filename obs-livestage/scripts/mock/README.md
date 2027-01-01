# 本机模拟弹幕姬

工具使用 Node.js 22 或更新版本的标准库。它只监听 `127.0.0.1`，无需 OBS 即可启动，所有房间和消息都保存在进程内。

## 用控制台测试

在项目根目录运行以下命令。

```powershell
node scripts/mock/server.mjs --port 18081
```

1. 打开终端打印的完整本机地址。地址里的临时控制令牌只供这次运行使用，请勿截图或分享。
2. 选择房间，点击「复制链接」。请只粘贴到**支持本机模拟链接的新版 Livestage**。旧桥可能把模拟参数发送到正式服务。请勿把控制台地址粘贴进插件。
3. 在插件独立面板的高级设置中添加两条模拟链接。在 OBS 源属性里分别勾选房间 101、202 或同时勾选两者。
4. 等控制台显示已连接，再发送消息。可以指定互动类型、每次发送 1–1000 条，或以每秒 0.1–50 条的频率连续发送。各个房间独立控制。
5. 对房间 202 模拟断线。房间 101 应持续更新，202 自动重连后应恢复消息。停止连续发送只对当前房间生效。关闭网页后服务仍然运行，在终端按 Ctrl+C 才会退出。

默认房间为 101 和 202，最多 32 个。新建房间不会写入磁盘。使用固定端口并重建同一个房间号可以复用模拟链接，端口冲突时可改用 `--port 0` 自动分配。

「已发送」统计成功写入至少一个本地连接的事件数。接收端的解析、房间路由和最终 HTML 显示需要另外检查。断线期间没有消息积压。模拟服务不验证外部平台的认证、网络稳定性或真实数据格式变化。

## 日志回放

「日志回放」支持 UTF-8 JSONL 的原始 `LIVE_OPEN_PLATFORM_*` 事件，以及 Livestage 的 `events.jsonl` 和 `simulated.jsonl` 扁平日志。每次最多 500 个非空行、512 KiB。点击「填入示例」即可试用。

- 服务端逐条重建消息，使用模拟昵称、头像、用户 ID 和新时间戳。删除醒目留言只匹配本批已重建的留言，跳过 `MARK`。
- 消息正文会保留最多 300 个字符，并替换常见链接和签名片段。**请只使用已检查过的测试数据**，正文中的个人信息无法保证完全移除。
- 所有消息按文件顺序一次发往选中的房间，不还原原始时间间隔。出现非法记录时整批取消。

## 从本机工具实时转入或按日志时间回放

`relay.mjs` 自带同一个模拟服务。与上面的 `server.mjs` 二选一运行，或使用不同端口。程序只读标准输入，不读取账号、密钥和浏览器信息，不会连接直播间。输入必须来自你已获授权的本机工具。请只在本地使用已检查的脱敏测试素材。

实时模式下，将本机工具的 UTF-8 JSONL 输出通过管道交给 `node scripts/mock/relay.mjs --mode live --room 101 --wait 60`。每行一个事件，输出后及时刷新。若本地工具提供插件事件回调，可在该工具内只选取事件类型和显示所需字段，序列化后逐行写入管道。这里没有依赖或验证特定 BLC 插件接口，也没有连接真实直播间。

以下示例可在 PowerShell 7 执行，等待连接时打开打印的控制台地址，将房间 101 的模拟链接绑定到支持该功能的新版插件。

```powershell
@'
{"cmd":"DANMU_MSG","info":[[],"本机测试",[]]}
{"cmd":"SEND_GIFT","data":{"giftName":"星星","num":2,"price":1000,"coin_type":"gold"}}
'@ | node scripts/mock/relay.mjs --mode live --wait 60
```

已检查过的日志可按原始间隔倍速播放。以下命令使用 2 倍速，结束时只保存最后 300 条匿名记录到当前目录的新文件。

```powershell
Get-Content -Encoding utf8 -LiteralPath .\demo.jsonl | node scripts/mock/relay.mjs --mode replay --speed 2 --record demo-tail.jsonl --limit 300
```

- `--room` 选择 101 或 202，默认 101。所有输入都送往该房间。`--port` 默认 18081，0 表示自动分配。
- `--wait` 表示开始读入前等待接收端的秒数，实时模式默认 0，回放模式默认 60。接收端离线时不补发。标准输入结束会关闭服务，转入数量以终端汇总为准，网页统计仅覆盖网页和控制 API 发送的消息。
- `--speed` 支持 0.1–100 倍速，回放优先使用相邻记录的 `elapsedMs`，其次使用毫秒 `ts`。第一条立即发送，时间倒退按零间隔处理。
- 仅指定 `--record` 时保留有限缓存，`--limit` 可设为 1–5000，默认 500。结束或按 Ctrl+C 时写入当前目录中指定的新 JSONL 文件，拒绝覆盖。强制结束进程可能导致缓存丢失。
- 支持上文的日志与开放平台事件，以及 `DANMU_MSG`、`SEND_GIFT`、`SUPER_CHAT_MESSAGE`、`SUPER_CHAT_MESSAGE_DELETE`、`GUARD_BUY` 等常见导出格式。未知命令、无效 JSON 和超过 64 KiB 的行会跳过。原始昵称、头像、用户标识不会转发，醒目留言编号会重新映射。正文和礼物名称仍需先检查。

## 脚本与 MCP

进程内可直接导入启动函数。脚本通过本机控制 API 发送的消息与网页使用相同路径。

```js
import { startMock } from "./scripts/mock/server.mjs";

const mock = await startMock({ port: 0 });
async function control(action, body = {}) {
    const response = await fetch("http://127.0.0.1:" + mock.port + "/api/" + action, {
        method: "POST", redirect: "error",
        headers: { "Content-Type": "application/json", Authorization: "Bearer " + mock.token },
        body: JSON.stringify(body),
    });
    const data = await response.json();
    if (!response.ok || !data.ok) throw new Error(data.error || "控制请求失败");
    return data;
}
try {
    const { rooms } = await control("state");
    // 通过插件配置接口绑定 rooms[0].link 并等待连接，再执行发送。
    if (rooms[0].online) await control("send", { id: "101", type: "DM", text: "测试" });
} finally {
    await mock.close();
}
```

独立子进程可运行 `node scripts/mock/server.mjs --port 0 --json`，读取标准输出第一行的 `port`、`token`、`url`、`links`。请勿把完整输出写进日志或发送给模型。控制请求必须使用同机 IP 地址、POST、JSON 和 Bearer 令牌。

| 操作路径 | 请求字段 |
| --- | --- |
| `/api/state` | 空对象 |
| `/api/add` | 字符串 `id` 为 1–12 位正整数，`name` 为 1–32 个字符 |
| `/api/remove` | `id`，删除房间并断开所有该房间的连接 |
| `/api/send` | `id`，可选 `type`、`text`、`format`、`count` |
| `/api/run` | `id`，可选 `type`、`text`、`format`、`hz` |
| `/api/stop` | `id`，停止连续发送 |
| `/api/drop` | `id`，断开该房间所有连接并保留房间 |
| `/api/replay` | `id`、`jsonl` 文本，可选 `format` |

`type` 支持 `DM`（默认）、`GIFT`、`LIKE`、`ENTER`、`GUARD`、`SUPER_CHAT`、`SUPER_CHAT_DEL`、`LIVE_START`、`LIVE_END`、`random`。手动删除醒目留言会指向该房间最近生成的留言。`format` 支持 `plain`（默认）、`zlib`、`brotli`、`zlib-packets`、`brotli-packets`。

成功响应包含 `ok: true` 与 `rooms` 数组，每个房间包含 `id`、`name`、`link`、`online`、`starts`、`auth`、`beats`、`sent`、`running`、`type` 和 `hz`。发送和回放会额外返回本次 `sent` 和 `clients`。无接收端时两者均为 0。MCP 返回给用户时应去掉 `link`。

## 自测

```powershell
node --test scripts/mock/test.mjs scripts/mock/relay-test.mjs scripts/tests/portable/test-service.mjs
```

测试使用临时回环端口及合成数据，不启动 OBS。控制面板和便携回归共用 `upstream.mjs`。模拟桥入口通过 `/livestage-mock/start` 获取一次会话参数，接着连接同端口的 `/ws/<session>`，发送认证和心跳，最后通过 `/livestage-mock/close` 关闭。
