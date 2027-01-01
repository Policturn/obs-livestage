// Build only the upstream fields used by the bridge. Never replay an input
// object verbatim, even when a JSONL line already has the wire format.
const commands = {
	DM: "DM", GIFT: "SEND_GIFT", LIKE: "LIKE", ENTER: "LIVE_ROOM_ENTER",
	GUARD: "GUARD", SUPER_CHAT: "SUPER_CHAT", SUPER_CHAT_DEL: "SUPER_CHAT_DEL",
	LIVE_START: "LIVE_START", LIVE_END: "LIVE_END",
};
export const types = [...Object.keys(commands), "random"];
const byCommand = new Map(Object.entries(commands).map(([key, cmd]) => ["LIVE_OPEN_PLATFORM_" + cmd, key]));
const bodies = ["今天也来打卡了", "这段好精彩！", "前排报道", "欢迎来到直播间", "收到，画面很清楚"];
// The template can render an avatar without making any network request.
const avatars = ["#4180e7", "#1b9a88", "#aa68bd", "#cb6b39"].map(color =>
	"data:image/svg+xml;base64," + Buffer.from(
		'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">' +
		'<circle cx="16" cy="16" r="16" fill="' + color + '"/>' +
		'<circle cx="16" cy="12" r="6" fill="white"/><path d="M6 27Q16 11 26 27Z" fill="white"/></svg>'
	).toString("base64"));

function clean(value, fallback = "") {
	if (typeof value !== "string") return fallback;
	return value.slice(0, 1024).replace(/(?:[a-z]{1,16}:)?\/\/\S+|www\.\S+/gi, "[链接]")
		.replace(/\b(?:CodeSign|token|authorization|api[_-]?key|sign)\s*[:=]\s*\S+/gi, "[已隐藏]")
		.replace(/[\u0000-\u001f]/g, " ").slice(0, 300).trim() || fallback;
}

function number(value, fallback, max = 1000000) {
	return Number.isFinite(value) && value > 0 && value <= max ? Math.ceil(value) : fallback;
}

export function makeEvent(room, type, text = "", detail = {}) {
	if (type === "random") type = types[Math.floor(Math.random() * 6)];
	const n = ++room.sequence;
	const user = {
		uname: "模拟观众" + (n % 19 + 1), open_id: "demo-" + room.id + "-" + (n % 19 + 1),
		uface: avatars[n % 19 % avatars.length],
	};
	const medal = { fans_medal_name: "星光", fans_medal_level: n % 30 + 1, fans_medal_wearing_status: 1 };
	const data = { room_id: Number(room.id), timestamp: Date.now() };
	switch (type) {
	case "DM":
		Object.assign(data, user, medal, { msg: text || bodies[n % bodies.length], is_admin: n % 7 === 0 });
		if (n % 5 === 0) data.reply_uname = "模拟观众1";
		break;
	case "GIFT":
		Object.assign(data, user, {
			gift_name: detail.gift || text || "星星", gift_num: number(detail.quantity, 2),
			price: number(detail.price, 1000), paid: detail.paid !== false,
		});
		break;
	case "LIKE":
		Object.assign(data, user, medal, { like_count: number(detail.quantity, 3) });
		break;
	case "ENTER":
		Object.assign(data, user);
		break;
	case "GUARD":
		Object.assign(data, { user_info: user, guard_level: number(detail.level, 3, 3), num: number(detail.quantity, 1) });
		break;
	case "SUPER_CHAT":
		room.lastSc = String(n);
		Object.assign(data, user, { rmb: number(detail.amount, 30), message: text || "感谢主播！", msg_id: room.lastSc });
		break;
	case "SUPER_CHAT_DEL":
		data.message_ids = detail.ids ?? [room.lastSc || "0"];
		break;
	case "LIVE_START":
		Object.assign(data, { title: text || "模拟开播", area_name: "测试区" });
		break;
	case "LIVE_END":
		break;
	default:
		throw new Error("未知事件类型");
	}
	return { cmd: "LIVE_OPEN_PLATFORM_" + commands[type], data };
}

export function parseReplay(room, jsonl) {
	if (typeof jsonl !== "string" || Buffer.byteLength(jsonl) > 512 * 1024)
		throw new Error("JSONL 须为不超过 512 KiB 的文本");
	const lines = jsonl.split(/\r?\n/);
	const result = [];
	const messages = new Map();
	// Validate the entire batch before changing the live room's message IDs.
	const scratch = { id: room.id, sequence: room.sequence, lastSc: room.lastSc };
	let count = 0;
	for (let i = 0; i < lines.length; i++) {
		const line = lines[i].trim();
		if (!line) continue;
		if (++count > 500) throw new Error("一次最多回放 500 行");
		let event;
		try { event = JSON.parse(line); }
		catch { throw new Error("第 " + (i + 1) + " 行 JSON 无效"); }
		const cmd = event?.cmd;
		if (cmd === "MARK") continue;
		const wire = byCommand.get(cmd);
		const type = wire || cmd;
		const fields = wire ? event.data : event;
		if (typeof type !== "string" || !Object.hasOwn(commands, type) ||
		    !fields || typeof fields !== "object" || Array.isArray(fields))
			throw new Error("第 " + (i + 1) + " 行不是支持的事件");
		const oldId = wire ? fields.msg_id : fields.scId;
		const ids = wire ? fields.message_ids : fields.scIds;
		const scope = wire ? fields.room_id : event.roomId || event.providerId;
		const source = String(scope ?? "").slice(0, 96);
		const messageKey = id => JSON.stringify([source, String(id)]);
		const text = wire ? fields.msg ?? fields.message ?? fields.title : fields.content;
		const item = makeEvent(scratch, type, clean(text), {
			gift: clean(wire ? fields.gift_name : fields.giftName, "星星"),
			quantity: wire ? fields.gift_num ?? fields.num ?? fields.like_count : fields.quantity,
			price: wire ? fields.price : fields.amountCny * 1000 / number(fields.quantity, 1),
			paid: wire ? Boolean(fields.paid) : fields.amountCny > 0,
			amount: wire ? fields.rmb : fields.amountCny,
			level: wire ? fields.guard_level : fields.guardLevel,
			ids: Array.isArray(ids) ? ids.slice(0, 500).map(id => messages.get(messageKey(id))).filter(Boolean) : [],
		});
		if (type === "SUPER_CHAT" && (typeof oldId === "string" || typeof oldId === "number"))
			messages.set(messageKey(oldId), item.data.msg_id);
		result.push(item);
	}
	if (!result.length) throw new Error("没有可回放的互动事件");
	room.sequence = scratch.sequence;
	room.lastSc = scratch.lastSc;
	return result;
}
