/* Livestage CSS 兼容房间 - Copyright (C) 2026 Mishiki
 * 复刻 blc.huixinghao.cn 房间页（blivechat 开放平台定制版，前端包戳 1792565307461）
 * 的 DOM 与行为，让为该弹幕姬写的皮肤 CSS 直接在插件里运行。
 * 皮肤 CSS 只认这里的标签名 / id / class / 属性，改结构前先对照真实页面。
 * 入参见 index.html 头部注释。
 */
(function () {
	'use strict';

	const SITE = 'https://blc.huixinghao.cn';
	const FALLBACK_AVATAR = '//static.hdslb.com/images/member/noface.gif';

	/* -------------------------------------------------------------- 配置 */
	/* 键名与弹幕姬链接的 query 一致，默认值也一致 */
	const DEFAULTS = {
		minGiftPrice: 0, minTickerPrice: 0.1,
		showDanmaku: true, showTranslateDanmakuOnly: false, showSuperchat: true,
		showNewMember: true, showGift: true, showGiftInfo: true, showLike: false,
		mergeSimilarDanmaku: false, mergeGift: true,
		danmakuAtBottom: true, tickerAtButtom: false,
		maxNumber: 30, fadeOutNum: 3, pinTime: 0, userBlur: false,
		blockGiftDanmaku: true, blockLevel: 0, blockNewbie: false,
		blockNotMobileVerified: false, blockKeywords: '', blockUsers: '',
		blockMedalLevel: 0, minDanmakuInterval: 400, maxDanmakuInterval: 1200,
		imageShowType: 2, maxImage: 2,
	};
	const BOOL_KEYS = ['showDanmaku', 'showTranslateDanmakuOnly', 'showSuperchat',
		'showNewMember', 'showGift', 'showGiftInfo', 'showLike', 'mergeSimilarDanmaku',
		'mergeGift', 'danmakuAtBottom', 'tickerAtButtom', 'userBlur',
		'blockGiftDanmaku', 'blockNewbie', 'blockNotMobileVerified'];
	const INT_KEYS = ['maxNumber', 'fadeOutNum', 'pinTime', 'blockLevel',
		'blockMedalLevel', 'minDanmakuInterval', 'maxDanmakuInterval',
		'imageShowType', 'maxImage'];

	const query = new URLSearchParams(location.search);
	const rawStr = {}; /* 以字符串形式到达的配置值：根节点属性原样使用，与真实页面一致 */

	function toBool(v) {
		return typeof v === 'string'
			? ['', 'false', 'no', 'off', '0'].indexOf(v.toLowerCase()) === -1
			: !!v;
	}
	function toInt(v, d) { const n = parseInt(v); return isNaN(n) ? d : n; }
	function toFloat(v, d) { const n = parseFloat(v); return isNaN(n) ? d : n; }

	const cfg = Object.assign({}, DEFAULTS);
	function absorb(params) {
		for (const [k, v] of params) {
			if (v === '' || !(k in DEFAULTS)) continue;
			cfg[k] = v;
			rawStr[k] = v;
		}
	}
	try { if (query.get('blc')) absorb(new URL(query.get('blc')).searchParams); } catch (_) {}
	absorb(query); /* 直接写在页面地址上的参数优先 */
	for (const k of BOOL_KEYS) cfg[k] = toBool(cfg[k]);
	for (const k of INT_KEYS) cfg[k] = toInt(cfg[k], DEFAULTS[k]);
	cfg.minGiftPrice = toFloat(cfg.minGiftPrice, DEFAULTS.minGiftPrice);
	cfg.minTickerPrice = toFloat(cfg.minTickerPrice, DEFAULTS.minTickerPrice);
	cfg.emoticonSize = query.get('emoticonSize') || '80';

	/* ------------------------------------------------------------ 常量表 */
	const T_TEXT = 0, T_GIFT = 1, T_MEMBER = 2, T_SC = 3, T_DEL = 4;
	const CONTENT_TEXT = 0, CONTENT_IMAGE = 1;
	const AUTHOR_TYPE_TEXT = ['', 'member', 'moderator', 'owner'];
	const GUARD_NAMES = ['', '总督', '提督', '舰长'];

	/* 价格档位：配色（SC / 付费礼物）与置顶时长（分钟） */
	const PRICE_TIERS = [
		{ price: 1000, pinTime: 15, colors: { headerBg: 'rgba(208,0,0,1)', contentBg: 'rgba(230,33,23,1)', dividerColor: 'rgba(150,33,23,1)', header: 'rgba(255,255,255,1)', authorName: 'rgba(255,255,255,0.701961)', time: 'rgba(255,255,255,0.501961)', content: 'rgba(255,255,255,1)' } },
		{ price: 100, pinTime: 8, colors: { headerBg: 'rgba(230,81,0,1)', contentBg: 'rgba(245,124,0,1)', dividerColor: 'rgba(180,100,0,1)', header: 'rgba(255,255,255,0.87451)', authorName: 'rgba(255,255,255,0.701961)', time: 'rgba(255,255,255,0.501961)', content: 'rgba(255,255,255,0.87451)' } },
		{ price: 50, pinTime: 5, colors: { headerBg: 'rgba(255,179,0,1)', contentBg: 'rgba(255,202,40,1)', dividerColor: 'rgba(200,140,10,1)', header: 'rgba(0,0,0,0.87451)', authorName: 'rgba(0,0,0,0.541176)', time: 'rgba(0,0,0,0.501961)', content: 'rgba(0,0,0,0.87451)' } },
		{ price: 30, pinTime: 3, colors: { headerBg: 'rgba(0,191,165,1)', contentBg: 'rgba(29,233,182,1)', dividerColor: 'rgba(0,150,120,1)', header: 'rgba(0,0,0,1)', authorName: 'rgba(0,0,0,0.541176)', time: 'rgba(0,0,0,0.501961)', content: 'rgba(0,0,0,1)' } },
		{ price: 1, pinTime: 0.4, colors: { headerBg: 'rgba(21,101,192,1)', contentBg: 'rgba(30,136,229,1)', dividerColor: 'rgba(10,70,160,1)', header: 'rgba(255,255,255,1)', authorName: 'rgba(255,255,255,0.701961)', time: 'rgba(255,255,255,0.501961)', content: 'rgba(255,255,255,1)' } },
		{ price: 0.1, pinTime: 0.2, colors: { headerBg: 'rgba(119, 255, 246, 1)', contentBg: 'rgba(69, 230, 227, 1)', dividerColor: 'rgba(10,70,160,1)', header: 'rgba(255,255,255,1)', authorName: 'rgba(255,255,255,0.701961)', time: 'rgba(255,255,255,0.501961)', content: 'rgba(255,255,255,1)' } },
		{ price: 0, pinTime: 0.08, colors: { headerBg: 'rgba(153, 236, 255, 1)', contentBg: 'rgba(153, 236, 255, 1)', dividerColor: 'rgba(100,170,233,1)', header: 'rgba(255,255,255,1)', authorName: 'rgba(255,255,255,0.701961)', time: 'rgba(255,255,255,0.501961)', content: 'rgba(255,255,255,1)' } },
	];
	/* 粉丝牌档位配色 */
	const MEDAL_TIERS = [
		{ level: 37, colors: { bgColor: 'linear-gradient(to right, #ff6e1a, #fdb870)', borderColor: '#ff6e1a', textColor: '#fdb870' } },
		{ level: 33, colors: { bgColor: 'linear-gradient(to right, #881537, #c15b85)', borderColor: '#881537', textColor: '#c15b85' } },
		{ level: 29, colors: { bgColor: 'linear-gradient(to right, #361b69, #7668c3)', borderColor: '#361b69', textColor: '#7668c3' } },
		{ level: 25, colors: { bgColor: 'linear-gradient(to right, #10205b, #6382e9)', borderColor: '#10205b', textColor: '#111111' } },
		{ level: 21, colors: { bgColor: 'linear-gradient(to right, #1e5950, #4e988d)', borderColor: '#1e5950', textColor: '#111111' } },
		{ level: 17, colors: { bgColor: '#c79d24', borderColor: '#c79d24', textColor: '#c79d24' } },
		{ level: 13, colors: { bgColor: '#be6686', borderColor: '#be6686', textColor: '#be6686' } },
		{ level: 9, colors: { bgColor: '#8d7ca6', borderColor: '#8d7ca6', textColor: '#8d7ca6' } },
		{ level: 5, colors: { bgColor: '#5d7b9e', borderColor: '#5d7b9e', textColor: '#5d7b9e' } },
		{ level: 1, colors: { bgColor: '#5c968e', borderColor: '#5c968e', textColor: '#5c968e' } },
	];

	function priceTier(price) {
		for (const tier of PRICE_TIERS) if (price >= tier.price) return tier;
		return PRICE_TIERS[PRICE_TIERS.length - 1];
	}
	function medalTier(level) {
		for (const tier of MEDAL_TIERS) if (level >= tier.level) return tier;
		return MEDAL_TIERS[MEDAL_TIERS.length - 1];
	}
	function formatPrice(price) {
		return new Intl.NumberFormat('zh-CN', { minimumFractionDigits: price < 100 ? 1 : 0 }).format(price);
	}
	function timeText(date) {
		return date.getHours() + ':' + ('00' + date.getMinutes()).slice(-2);
	}
	function randomHex(n) {
		let s = '';
		while (s.length < n) s += Math.floor(16 * Math.random()).toString(16);
		return s;
	}
	/* 重复弹幕标记的颜色 */
	function repeatedMarkColor(repeated) {
		const low = [210, 100, 62.5], high = [360, 87.3, 69.2];
		let c;
		if (repeated <= 2) c = low;
		else if (repeated >= 10) c = high;
		else {
			const t = (repeated - 2) / 8;
			c = low.map((v, i) => v + (high[i] - v) * t);
		}
		return `hsl(${c[0]}, ${c[1]}%, ${c[2]}%)`;
	}
	/* 每条文字弹幕随机分配的 --repeated-text-color */
	function randomColor() {
		const t = Math.random();
		const from = [0, 100, 55], to = [360, 60, 75], base = [210, 100, 62.5];
		const c = from.map((v, i) => v + (to[i] - base[i]) * t);
		return `hsl(${c[0]}, ${c[1]}%, ${c[2]}%)`;
	}

	/* ------------------------------------------------------------ DOM 工具 */
	function h(tag, cls, attrs) {
		const el = document.createElement(tag);
		if (cls) el.className = cls;
		if (attrs) {
			for (const k in attrs) {
				const v = attrs[k];
				if (v === null || v === undefined || v === false) continue;
				el.setAttribute(k, v === true ? 'true' : v);
			}
		}
		return el;
	}
	/* 昵称 / 弹幕内容一律走 textContent，绝不拼 HTML */
	function textNode(tag, cls, attrs, value) {
		const el = h(tag, cls, attrs);
		el.textContent = value;
		return el;
	}
	function setFlag(el, name, on) {
		if (on) el.setAttribute(name, 'true');
		else el.removeAttribute(name);
	}
	function imgShadow(scope, size, url) {
		const wrap = h('yt-img-shadow', 'no-transition style-scope ' + scope, {
			height: size, width: size, loaded: '', id: 'author-photo',
			style: 'background-color: transparent;',
		});
		const img = h('img', 'style-scope yt-img-shadow', {
			id: 'img', alt: '', height: size, width: size, src: url || FALLBACK_AVATAR,
		});
		img.addEventListener('error', () => {
			if (img.getAttribute('src') !== FALLBACK_AVATAR) img.setAttribute('src', FALLBACK_AVATAR);
		});
		wrap.appendChild(img);
		return wrap;
	}
	function buildBadge(scope, isAdmin, privilegeType) {
		if (!isAdmin && !(privilegeType > 0)) return null;
		const el = h('yt-live-chat-author-badge-renderer', 'style-scope ' + scope, {
			type: privilegeType > 0 ? 'member' : (isAdmin ? 'moderator' : ''),
		});
		const image = h('div', 'el-tooltip style-scope yt-live-chat-author-badge-renderer', {
			id: 'image', tabindex: '0',
		});
		if (privilegeType > 0) {
			image.appendChild(h('img', 'style-scope yt-live-chat-author-badge-renderer', {
				src: `${SITE}/static/img/icons/guard-level-${privilegeType}.png`,
				alt: isAdmin ? '管理员' : (GUARD_NAMES[privilegeType] || ''),
			}));
		}
		if (isAdmin) {
			/* 房管扳手图标（开放平台事件里不会出现房管，仅为结构与真实页面一致） */
			const icon = h('yt-icon', 'style-scope yt-live-chat-author-badge-renderer');
			icon.innerHTML = '<svg class="style-scope yt-icon" style="pointer-events:none;display:block;width:100%;height:100%"'
				+ ' viewBox="0 0 16 16" preserveAspectRatio="xMidYMid meet" focusable="false">'
				+ '<g class="style-scope yt-icon"><path class="style-scope yt-icon" d="M9.64589146,7.05569719 C9.83346524,6.562372 9.93617022,6.02722257 9.93617022,5.46808511 C9.93617022,3.00042984 7.93574038,1 5.46808511,1 C4.90894765,1 4.37379823,1.10270499 3.88047304,1.29027875 L6.95744681,4.36725249 L4.36725255,6.95744681 L1.29027875,3.88047305 C1.10270498,4.37379824 1,4.90894766 1,5.46808511 C1,7.93574038 3.00042984,9.93617022 5.46808511,9.93617022 C6.02722256,9.93617022 6.56237198,9.83346524 7.05569716,9.64589147 L12.4098057,15 L15,12.4098057 L9.64589146,7.05569719 Z"/></g></svg>';
			image.appendChild(icon);
		}
		el.appendChild(image);
		return el;
	}
	function buildMedal(medalName, medalLevel, isFanGroup) {
		if (medalName === null || medalName === undefined) return null;
		const c = medalTier(medalLevel).colors;
		const scope = 'yt-live-chat-author-medal-renderer';
		const el = h('yt-live-chat-author-medal-renderer', 'style-scope yt-live-chat-author-chip', {
			style: `--yt-live-chat-medal-background-color: ${c.bgColor}; --yt-live-chat-medal-border-color: ${c.borderColor}; --yt-live-chat-medal-text-color: ${c.textColor};`,
			'medal-name': medalName, 'medal-nevel': medalLevel,
			'is-fan-group': isFanGroup ? 'true' : null,
		});
		const card = h('div', 'style-scope ' + scope, { id: 'medal-card' });
		card.appendChild(textNode('div', 'style-scope ' + scope, { id: 'medal-name' }, medalName));
		card.appendChild(textNode('div', 'style-scope ' + scope, { id: 'medal-level' }, String(medalLevel)));
		el.appendChild(card);
		return el;
	}
	function emojiImg(part, suffix) {
		return h('img', 'emoji yt-formatted-string style-scope yt-live-chat-text-message-renderer', {
			src: part.url, alt: part.text, 'shared-tooltip-text': part.text,
			id: 'emoji-' + part.text + (suffix || ''),
		});
	}

	/* ---------------------------------------------------------- 文字表情 */
	const emoticonTrie = { children: {}, value: null };
	for (const item of window.BLC_EMOTICONS || []) {
		let node = emoticonTrie;
		for (const ch of item.keyword) {
			if (!node.children[ch]) node.children[ch] = { children: {}, value: null };
			node = node.children[ch];
		}
		node.value = item;
	}
	/* 从字符串开头匹配一个 [表情]，匹配不到返回 null */
	function lazyMatch(str) {
		let node = emoticonTrie;
		for (let i = 0; i < str.length; i++) {
			node = node.children[str[i]];
			if (node === undefined) return null;
			if (node.value !== null) return node.value;
		}
		return null;
	}
	/* 弹幕内容 → 文字段 / 表情图片段（原文与翻译共用） */
	function splitRich(content, emoticon) {
		if (emoticon !== null && emoticon !== undefined) {
			return [{ type: CONTENT_IMAGE, text: content, url: emoticon }];
		}
		if (!/\[.*?]/.test(content)) return [{ type: CONTENT_TEXT, text: content }];
		const result = [];
		let startPos = 0, endPos = 0;
		while (endPos < content.length) {
			const match = lazyMatch(content.substring(endPos));
			if (match !== null) {
				if (endPos !== startPos) result.push({ type: CONTENT_TEXT, text: content.slice(startPos, endPos) });
				result.push({ type: CONTENT_IMAGE, text: match.keyword, url: match.url });
				endPos += match.keyword.length;
				startPos = endPos;
			} else {
				endPos++;
			}
		}
		if (endPos !== startPos) result.push({ type: CONTENT_TEXT, text: content.slice(startPos, endPos) });
		return result;
	}

	/* ------------------------------------------------------------ 根节点属性 */
	const $renderer = document.querySelector('yt-live-chat-renderer');
	const $ticker = document.querySelector('yt-live-chat-ticker-renderer');
	const $tickerItems = $ticker.querySelector('#items');
	const $scroller = document.getElementById('item-scroller');
	const $itemOffset = document.getElementById('item-offset');
	const $items = document.getElementById('items');
	const $chatItems = document.getElementById('chat-items');

	/* query 里带字符串就原样输出（"true"/"false"），否则 true 输出 "true"、false 不输出 */
	function flagAttr(el, name, value) {
		const raw = rawStr[name];
		if (raw) el.setAttribute(name, raw);
		else if (value) el.setAttribute(name, 'true');
		else el.removeAttribute(name);
	}
	flagAttr($renderer, 'danmaku-at-bottom', cfg.danmakuAtBottom);
	flagAttr($renderer, 'ticker-at-buttom', cfg.tickerAtButtom);
	flagAttr($ticker, 'showgiftinfo', cfg.showGiftInfo);

	/* ------------------------------------------------------------ 房间状态 */
	const S = {
		messages: [], paidMessages: [], smoothedMessageQueue: [], messagesBuffer: [],
		estimatedEnqueueInterval: null, enqueueIntervals: [], lastEnqueueTime: null,
		emitTimer: null, preinsertHeight: 0, isSmoothed: true, chatRateMs: 1000,
		scrollPixelsRemaining: 0, scrollTimeRemainingMs: 0, lastSmoothChatMessageAddMs: null,
		smoothScrollRaf: null, lastSmoothScrollUpdate: null, onLeave: false,
		atBottom: true, cantScrollStartTime: null,
	};

	function nextTick() { return new Promise((resolve) => Promise.resolve().then(resolve)); }

	/* ---------------------------------------------------------- 消息元素 */
	function syncRepeated(m) {
		if (!m.$badge) return;
		m.$badgeSup.textContent = String(m.repeated);
		m.$badge.style.display = m.repeated > 1 ? '' : 'none';
	}

	/* 点赞被合并时会重写 richContent：只重建原文段（翻译段与徽章不动） */
	function syncRich(m) {
		const body = m.el.querySelector('#image-and-message');
		let node = m.$translateEnd ? m.$translateEnd.nextSibling : body.firstChild;
		while (node && node !== m.$badge) {
			const next = node.nextSibling;
			body.removeChild(node);
			node = next;
		}
		if (cfg.translateActive) {
			body.insertBefore(textNode('span', null, null, '('), m.$badge);
		}
		m.richContent.forEach((part) => {
			body.insertBefore(part.type === CONTENT_TEXT
				? textNode('span', null, { id: 'message' }, part.text)
				: emojiImg(part), m.$badge);
		});
		if (cfg.translateActive) {
			body.insertBefore(textNode('span', null, null, ')'), m.$badge);
		}
	}

	function buildText(m) {
		const scope = 'yt-live-chat-text-message-renderer';
		const typeText = m.privilegeType > 0 ? 'member' : (AUTHOR_TYPE_TEXT[m.authorType] || '');
		const el = h('yt-live-chat-text-message-renderer', 'style-scope yt-live-chat-item-list-renderer', {
			style: `--repeated-text-color: ${randomColor()};`,
			'medal-level': m.medalLevel,
			'author-type': typeText,
			privilegeType: m.privilegeType,
		});
		setFlag(el, 'is-fan-group', m.isFanGroup);
		setFlag(el, 'is-owner', m.authorType === 3);
		setFlag(el, 'is-admin', m.authorType === 2);

		const card = h('div', 'style-scope ' + scope, { id: 'card' });
		card.appendChild(imgShadow(scope, 24, m.avatarUrl));

		const content = h('div', 'style-scope ' + scope, { id: 'content' });
		const chip = h('yt-live-chat-author-chip', 'style-scope ' + scope);
		chip.appendChild(textNode('span', 'style-scope ' + scope, { id: 'timestamp' }, timeText(m.time)));
		const name = h('span', 'style-scope yt-live-chat-author-chip', {
			id: 'author-name', dir: 'auto', type: typeText,
		});
		name.appendChild(document.createTextNode(m.authorName));
		name.appendChild(h('span', 'style-scope yt-live-chat-author-chip', { id: 'chip-badges' }));
		chip.appendChild(name);
		const medalWrap = h('span', 'style-scope yt-live-chat-author-chip', { id: 'chat-medal' });
		const medal = buildMedal(m.medalName, m.medalLevel, m.isFanGroup);
		if (medal) medalWrap.appendChild(medal);
		chip.appendChild(medalWrap);
		const badges = h('span', 'style-scope yt-live-chat-author-chip', { id: 'chat-badges' });
		const badge = buildBadge('yt-live-chat-author-chip', m.authorType === 2, m.privilegeType);
		if (badge) badges.appendChild(badge);
		chip.appendChild(badges);
		content.appendChild(chip);

		const body = h('div', 'style-scope ' + scope, { id: 'image-and-message' });
		if (m.emoticon) {
			body.appendChild(h('img', null, { src: m.emoticon, id: 'emoticon', width: cfg.emoticonSize }));
		} else {
			/* 与真实页面的渲染顺序一致：先翻译段（未开翻译时也会留一个空的 span#message），再原文段 */
			for (const [n, part] of (m.richTranslate || []).entries()) {
				body.appendChild(part.type === CONTENT_TEXT
					? textNode('span', null, { id: 'message' }, part.text)
					: emojiImg(part, n + '+translate'));
			}
			m.$translateEnd = body.lastChild;
			m.richContent.forEach((part, n) => {
				if (n === 0 && cfg.translateActive) body.appendChild(textNode('span', null, null, '('));
				body.appendChild(part.type === CONTENT_TEXT
					? textNode('span', null, { id: 'message' }, part.text)
					: emojiImg(part));
				if (n === m.richContent.length - 1 && cfg.translateActive) {
					body.appendChild(textNode('span', null, null, ')'));
				}
			});
			m.$badge = h('div', 'el-badge style-scope ' + scope, {
				style: `--repeated-mark-color: ${repeatedMarkColor(m.repeated)};`,
			});
			m.$badgeSup = h('sup', 'el-badge__content');
			m.$badge.appendChild(m.$badgeSup);
			body.appendChild(m.$badge);
			syncRepeated(m);
		}
		content.appendChild(body);
		card.appendChild(content);
		el.appendChild(card);
		setFlag(el, 'is-deleted', m.isDelete);
		return el;
	}

	function priceText(m) {
		return m.price > 0 ? 'CN¥' + formatPrice(m.price) : '银瓜子礼物';
	}

	function syncPaid(m) {
		const tier = priceTier(m.price);
		const c = tier.colors;
		/* 礼物：内容区与免费礼物的金额位显示“投喂 xx x N”；醒目留言直接显示留言 */
		if (m.type === T_GIFT) m.content = cfg.showGiftInfo ? `投喂 ${m.giftName}x${m.num}` : '';
		const label = priceText(m);
		const free = label === '银瓜子礼物';
		if (free) m.el.setAttribute('show-only-header', 'true');
		else m.el.removeAttribute('show-only-header');
		m.el.setAttribute('giftName', m.giftName);
		m.el.setAttribute('price', m.price);
		m.el.setAttribute('price-level', tier.price);
		m.el.setAttribute('style', `--yt-live-chat-paid-message-secondary-color: ${c.headerBg}; --yt-live-chat-paid-message-primary-color: ${c.contentBg}; --yt-live-chat-paid-message-divider-color: ${c.dividerColor}; --yt-live-chat-paid-message-header-color: ${c.header}; --yt-live-chat-paid-message-author-name-color: ${c.authorName}; --yt-live-chat-paid-message-timestamp-color: ${c.time}; --yt-live-chat-paid-message-color: ${c.content};`);
		m.$purchase.textContent = free ? m.content : label;
		m.$message.textContent = m.translation && !m.severTranslation
			? `${m.content}（${m.translation}）`
			: m.content;
		setFlag(m.el, 'is-deleted', m.isDelete);
	}

	/* 礼物与醒目留言共用 */
	function buildPaid(m) {
		const scope = 'yt-live-chat-paid-message-renderer';
		const el = h('yt-live-chat-paid-message-renderer',
			'style-scope yt-live-chat-item-list-renderer style-scope yt-live-chat-item-list-renderer', {
				'allow-animations': '',
			});
		const card = h('div', 'style-scope ' + scope, { id: 'card' });
		const header = h('div', 'style-scope ' + scope, { id: 'header' });
		header.appendChild(imgShadow(scope, 40, m.avatarUrl));
		const headerContent = h('div', 'style-scope ' + scope, { id: 'header-content' });
		const column = h('div', 'style-scope ' + scope, { id: 'header-content-primary-column' });
		column.appendChild(textNode('div', 'style-scope ' + scope, { id: 'author-name' }, m.authorName));
		m.$purchase = h('div', 'style-scope ' + scope, { id: 'purchase-amount' });
		column.appendChild(m.$purchase);
		headerContent.appendChild(column);
		headerContent.appendChild(textNode('span', 'style-scope ' + scope, { id: 'timestamp' }, timeText(m.time)));
		header.appendChild(headerContent);
		card.appendChild(header);
		const content = h('div', 'style-scope ' + scope, { id: 'content' });
		m.$message = h('div', 'style-scope ' + scope, { id: 'message', dir: 'auto' });
		content.appendChild(m.$message);
		card.appendChild(content);
		el.appendChild(card);
		m.el = el;
		syncPaid(m);
		return el;
	}

	function buildMember(m) {
		const scope = 'yt-live-chat-membership-item-renderer';
		const el = h('yt-live-chat-membership-item-renderer',
			'style-scope yt-live-chat-item-list-renderer style-scope yt-live-chat-item-list-renderer', {
				'show-only-header': '',
				privilegeType: m.privilegeType,
			});
		const card = h('div', 'style-scope ' + scope, { id: 'card' });
		const header = h('div', 'style-scope ' + scope, { id: 'header' });
		header.appendChild(imgShadow(scope, 40, m.avatarUrl));
		const headerContent = h('div', 'style-scope ' + scope, { id: 'header-content' });
		const column = h('div', 'style-scope ' + scope, { id: 'header-content-primary-column' });
		const inner = h('div', 'style-scope ' + scope, { id: 'header-content-inner-column' });
		const chip = h('yt-live-chat-author-chip', 'style-scope ' + scope);
		const name = h('span', 'member style-scope yt-live-chat-author-chip', { id: 'author-name', dir: 'auto' });
		name.appendChild(document.createTextNode(m.authorName));
		name.appendChild(h('span', 'style-scope yt-live-chat-author-chip', { id: 'chip-badges' }));
		chip.appendChild(name);
		const badges = h('span', 'style-scope yt-live-chat-author-chip', { id: 'chat-badges' });
		const badge = buildBadge('yt-live-chat-author-chip', false, m.privilegeType);
		if (badge) badges.appendChild(badge);
		chip.appendChild(badges);
		inner.appendChild(chip);
		column.appendChild(inner);
		column.appendChild(textNode('div', 'style-scope ' + scope, { id: 'header-subtext' }, m.title));
		headerContent.appendChild(column);
		headerContent.appendChild(textNode('div', 'style-scope ' + scope, { id: 'timestamp' }, timeText(m.time)));
		header.appendChild(headerContent);
		card.appendChild(header);
		el.appendChild(card);
		setFlag(el, 'is-deleted', m.isDelete);
		return el;
	}

	function mountMessage(m) {
		if (m.type === T_TEXT) m.el = buildText(m);
		else if (m.type === T_GIFT || m.type === T_SC) m.el = buildPaid(m);
		else m.el = buildMember(m);
		$chatItems.appendChild(m.el);
	}

	/* ---------------------------------------------------------- 跑马灯 */
	const tickerNodes = new Map(); /* 消息 id → 元素 */
	function tickerPinMinutes(raw) {
		if (raw.type === T_MEMBER) {
			if (raw.privilegeType === 3) return 5;
			if (raw.privilegeType === 2) return 15;
			if (raw.privilegeType === 1) return 30;
		}
		return priceTier(raw.price).pinTime;
	}
	/* 跑马灯项的类型：上舰 / 礼物 / 其它（醒目留言） */
	function tickerKind(raw) {
		if (raw.type === T_MEMBER) return 'member';
		return raw.type === T_GIFT ? 'gift' : 'sc';
	}
	function tickerView(raw) {
		const kind = tickerKind(raw);
		const tier = priceTier(raw.price).colors;
		const bg1 = kind === 'member' ? 'rgba(15,157,88,1)' : tier.contentBg;
		const bg2 = kind === 'member' ? 'rgba(11,128,67,1)' : tier.headerBg;
		let pct = 100 * (1 - (Date.now() - raw.addTime.getTime()) / 60000 / tickerPinMinutes(raw));
		pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
		return {
			raw,
			bg: `linear-gradient(90deg, ${bg1}, ${bg1} ${pct}%, ${bg2} ${pct}%, ${bg2})`,
			color: kind === 'member' ? 'rgb(255,255,255)' : tier.header,
			text: kind === 'member' ? '' : (kind === 'gift'
				? `${raw.giftName}x${raw.num}`
				: 'CN¥' + formatPrice(raw.price)),
		};
	}
	function buildTickerItem(v) {
		const scope = 'yt-live-chat-ticker-paid-message-item-renderer';
		const raw = v.raw;
		const kind = tickerKind(raw);
		const member = kind === 'member';
		const el = h('yt-live-chat-ticker-paid-message-item-renderer', 'style-scope yt-live-chat-ticker-renderer', {
			tabindex: '0', privilegeType: member ? raw.privilegeType : '',
			type: raw.type, price: raw.price, style: 'overflow: hidden;',
		});
		if (kind === 'gift') el.setAttribute('giftName', raw.giftName);
		const box = h('div', 'style-scope ' + scope, { id: 'container', dir: 'ltr' });
		const content = h('div', 'style-scope ' + scope, { id: 'content', type: member ? T_MEMBER : T_SC });
		content.appendChild(imgShadow(scope, 24, raw.avatarUrl));
		content.appendChild(textNode('span', 'style-scope ' + scope, { id: 'text', dir: 'ltr' }, v.text));
		box.appendChild(content);
		el.appendChild(box);
		updateTickerItem(el, v);
		return el;
	}
	/* 颜色走 CSSOM 赋值，序列化形式与真实页面一致 */
	function updateTickerItem(el, v) {
		el.firstChild.style.background = v.bg;
		const content = el.querySelector('#content');
		content.style.color = v.color;
		const text = content.querySelector('#text');
		if (text.textContent !== v.text) text.textContent = v.text; /* 礼物被合并后数量会变 */
	}
	function renderTicker() {
		const views = [];
		for (const raw of S.paidMessages) {
			if ((Date.now() - raw.addTime.getTime()) / 60000 < tickerPinMinutes(raw)) views.push(tickerView(raw));
		}
		if (views.length === 0) $ticker.setAttribute('hidden', 'true');
		else $ticker.removeAttribute('hidden');

		const live = new Set(views.map((v) => v.raw.id));
		for (const [id, el] of tickerNodes) {
			if (live.has(id)) continue;
			tickerNodes.delete(id);
			el.classList.add('sliding-down');
			setTimeout(() => {
				el.classList.add('collapsing');
				el.style.width = '0px';
				setTimeout(() => el.remove(), 200);
			}, 200);
		}
		/* 新的在前 */
		let prev = null;
		for (const v of views) {
			let el = tickerNodes.get(v.raw.id);
			const entering = !el;
			if (entering) {
				el = buildTickerItem(v);
				tickerNodes.set(v.raw.id, el);
			} else {
				updateTickerItem(el, v);
			}
			const wanted = prev ? prev.nextSibling : $tickerItems.firstChild;
			if (el !== wanted) $tickerItems.insertBefore(el, wanted);
			if (entering) {
				/* 入场：宽度从 0 展开 */
				const width = el.clientWidth;
				if (width) {
					el.style.width = '0px';
					void el.offsetWidth;
					el.style.width = width + 'px';
				}
			}
			prev = el;
		}
	}

	/* ---------------------------------------------------- 渲染器（节流/上限/滚动） */
	function setAtBottom(value) {
		if (S.atBottom === value) return;
		S.atBottom = value;
		S.cantScrollStartTime = value ? null : new Date();
	}
	function scrollToBottom() {
		$scroller.scrollTop = Math.pow(2, 24);
		setAtBottom(true);
	}
	function canScrollToBottomOrTimedOut() {
		return S.atBottom || Date.now() - S.cantScrollStartTime >= 5000;
	}
	function applyItemsShift() {
		$items.style.transform = `translateY(${Math.floor(S.scrollPixelsRemaining)}px)`;
	}
	function resetSmoothScroll() {
		S.scrollTimeRemainingMs = S.scrollPixelsRemaining = 0;
		S.lastSmoothScrollUpdate = null;
		if (S.smoothScrollRaf) {
			cancelAnimationFrame(S.smoothScrollRaf);
			S.smoothScrollRaf = null;
		}
		applyItemsShift();
	}
	function smoothScroll(now) {
		if (!S.lastSmoothScrollUpdate) {
			S.lastSmoothScrollUpdate = now;
			S.smoothScrollRaf = requestAnimationFrame(smoothScroll);
			return;
		}
		const dt = now - S.lastSmoothScrollUpdate;
		if (S.scrollPixelsRemaining <= 0 || S.scrollPixelsRemaining >= 400 || dt >= 1000 ||
		    S.scrollTimeRemainingMs <= 0) {
			resetSmoothScroll();
			return;
		}
		const step = dt / S.scrollTimeRemainingMs * S.scrollPixelsRemaining;
		S.scrollPixelsRemaining -= step;
		if (S.scrollPixelsRemaining < 0) S.scrollPixelsRemaining = 0;
		S.scrollTimeRemainingMs -= dt;
		if (S.scrollTimeRemainingMs < 0) S.scrollTimeRemainingMs = 0;
		S.lastSmoothScrollUpdate = now;
		applyItemsShift();
		S.smoothScrollRaf = requestAnimationFrame(smoothScroll);
	}
	function showNewMessages() {
		const overflows = $items.clientHeight > $scroller.clientHeight;
		$itemOffset.style.height = $items.clientHeight + 'px';
		if (canScrollToBottomOrTimedOut() && overflows) {
			S.scrollPixelsRemaining += $items.clientHeight - S.preinsertHeight;
			applyItemsShift();
			scrollToBottom();
			if (!S.lastSmoothChatMessageAddMs) S.lastSmoothChatMessageAddMs = performance.now();
			const since = performance.now() - S.lastSmoothChatMessageAddMs;
			S.chatRateMs = 0.9 * S.chatRateMs + 0.1 * since;
			if (S.isSmoothed) {
				if (S.chatRateMs < 400) S.isSmoothed = false;
			} else if (S.chatRateMs > 450) {
				S.isSmoothed = true;
			}
			S.scrollTimeRemainingMs += S.isSmoothed ? 86 : 0;
			if (!S.smoothScrollRaf) S.smoothScrollRaf = requestAnimationFrame(smoothScroll);
			S.lastSmoothChatMessageAddMs = performance.now();
		}
	}
	/* 被移出列表的消息离场：淡出 100ms 后摘掉节点，占位高度再用 200ms 收拢。
	 * 离场期间到达的消息会留在缓冲区，所以离场结束后补一次刷新，不让它们等到下一条消息才出现 */
	function leaveEl(el) {
		const interval = S.estimatedEnqueueInterval;
		const now = Date.now();
		el.classList.add('leaving');
		if (!(interval < 1650 && now - S.lastEnqueueTime < 2000)) {
			S.onLeave = true;
			setTimeout(() => {
				el.classList.add('collapsing');
				el.remove();
				$itemOffset.classList.add('collapsing');
				$itemOffset.style.height = $items.clientHeight + 'px';
				setTimeout(() => {
					$itemOffset.classList.remove('collapsing');
					el.classList.remove('leaving');
					el.classList.remove('collapsing');
					S.onLeave = false;
					flushMessagesBuffer();
				}, 200);
			}, 100);
		} else {
			el.remove();
			nextTick().then(() => {
				$itemOffset.style.height = $items.clientHeight + 'px';
				flushMessagesBuffer();
			});
		}
	}
	async function flushMessagesBuffer() {
		if (S.messagesBuffer.length <= 0) return;
		if (S.onLeave) return;
		if (!canScrollToBottomOrTimedOut()) {
			if (S.messagesBuffer.length > cfg.maxNumber) {
				S.messagesBuffer.splice(0, S.messagesBuffer.length - cfg.maxNumber);
			}
			return;
		}
		/* 超出上限的先标记为已删除（渐隐），再多出 fadeOutNum 条的直接移除 */
		const toFade = Math.max(S.messages.length + S.messagesBuffer.length - cfg.maxNumber, 0);
		if (toFade > 0 && cfg.fadeOutNum > 0) {
			for (let i = 0; i < S.messages.length; i++) {
				if (i < toFade) {
					S.messages[i].isDelete = true;
					if (S.messages[i].el) setFlag(S.messages[i].el, 'is-deleted', true);
				}
			}
			await nextTick();
		}
		const toDrop = Math.max(S.messages.length + S.messagesBuffer.length - cfg.maxNumber - cfg.fadeOutNum, 0);
		if (toDrop > 0) {
			const dropped = S.messages.splice(0, toDrop);
			for (const m of dropped) if (m.el) leaveEl(m.el);
			await nextTick();
		}
		S.preinsertHeight = $items.clientHeight;
		for (const m of S.messagesBuffer) {
			/* 一条消息画不出来不能卡住后面的队列 */
			try {
				mountMessage(m);
			} catch (err) {
				console.error("[livestage] compat: cannot render message", err);
				continue;
			}
			S.messages.push(m);
		}
		S.messagesBuffer = [];
		await nextTick();
		showNewMessages();
	}
	function maybeResizeScrollContainer() {
		$itemOffset.style.height = $items.clientHeight + 'px';
		if (canScrollToBottomOrTimedOut()) scrollToBottom();
	}

	function enqueueMessages(list) {
		const now = Date.now();
		if (S.lastEnqueueTime) {
			const interval = now - S.lastEnqueueTime;
			if (interval > 1000) {
				S.enqueueIntervals.push(interval);
				if (S.enqueueIntervals.length > 5) S.enqueueIntervals.splice(0, S.enqueueIntervals.length - 5);
				S.estimatedEnqueueInterval = Math.max.apply(Math, S.enqueueIntervals);
				S.lastEnqueueTime = now;
			}
		} else {
			S.lastEnqueueTime = now;
		}
		let group = [];
		for (const item of list) {
			group.push(item);
			if (messageNeedSmooth(item)) {
				S.smoothedMessageQueue.push(group);
				group = [];
			}
		}
		if (group.length > 0) {
			if (S.smoothedMessageQueue.length > 0) {
				const last = S.smoothedMessageQueue[S.smoothedMessageQueue.length - 1];
				for (const item of group) last.push(item);
			} else {
				S.smoothedMessageQueue.push(group);
			}
		}
		if (!S.emitTimer) S.emitTimer = setTimeout(emitSmoothedMessages);
	}
	function messageNeedSmooth(item) {
		return [T_TEXT, T_GIFT, T_MEMBER, T_SC].indexOf(item.type) !== -1;
	}
	/* 突发时按约 80ms 一条匀速出队，避免一次刷出一整屏 */
	function emitSmoothedMessages() {
		S.emitTimer = null;
		if (S.smoothedMessageQueue.length <= 0) return;
		let interval = 10000;
		if (S.estimatedEnqueueInterval) {
			interval = Math.max(S.lastEnqueueTime - Date.now() + S.estimatedEnqueueInterval, 1);
		}
		const perGroup = interval / 80;
		const take = S.smoothedMessageQueue.length < perGroup ? 1 : Math.ceil(S.smoothedMessageQueue.length / perGroup);
		const groups = S.smoothedMessageQueue.splice(0, take);
		const flat = [];
		for (const group of groups) for (const item of group) flat.push(item);
		handleMessageGroup(flat);
		if (S.smoothedMessageQueue.length > 0) {
			let delay;
			if (take === 1) {
				delay = interval / S.smoothedMessageQueue.length;
				delay *= 0.5 + Math.random();
				delay = delay > 1000 ? 1000 : (delay < 80 ? 80 : delay);
			} else {
				delay = 80;
			}
			S.emitTimer = setTimeout(emitSmoothedMessages, delay);
		}
	}
	function handleMessageGroup(items) {
		for (const item of items) {
			if (item.type === T_DEL) handleDelMessage(item);
			else handleAddMessage(item);
		}
		maybeResizeScrollContainer();
		flushMessagesBuffer();
		nextTick().then(() => { if (canScrollToBottomOrTimedOut()) scrollToBottom(); });
	}
	function handleAddMessage(m) {
		m.addTime = new Date();
		if (m.price === undefined || m.price >= cfg.minGiftPrice) S.messagesBuffer.push(m);
		if (m.price !== undefined && m.price >= cfg.minTickerPrice) {
			S.paidMessages.unshift(m);
			if (S.paidMessages.length > 100) S.paidMessages.splice(100, S.paidMessages.length - 100);
			renderTicker();
		}
	}
	function handleDelMessage(item) {
		const drop = (list) => {
			const i = list.findIndex((m) => m.id === item.id);
			if (i < 0) return false;
			const [m] = list.splice(i, 1);
			if (m.el && list === S.messages) leaveEl(m.el);
			return true;
		};
		drop(S.messages);
		drop(S.paidMessages);
		drop(S.messagesBuffer);
		resetSmoothScroll();
		renderTicker();
	}

	const renderer = {
		addMessage(m) { enqueueMessages([m]); },
		delMessage(id) { enqueueMessages([{ type: T_DEL, id }]); },
	};

	/* ------------------------------------------------------ 房间（合并/过滤） */
	function forEachRecentMessage(count, fn) {
		for (let g = S.smoothedMessageQueue.length - 1; g >= 0 && count > 0; g--) {
			const group = S.smoothedMessageQueue[g];
			for (let i = group.length - 1; i >= 0 && count-- > 0; i--) {
				if (!fn(group[i])) return;
			}
		}
		for (const list of [S.messagesBuffer, S.messages]) {
			for (let i = list.length - 1; i >= 0 && count-- > 0; i--) {
				if (!fn(list[i])) return;
			}
		}
	}
	function mergeSimilarText(content) {
		if (!cfg.mergeSimilarDanmaku) return false;
		content = content.trim().toLowerCase();
		let merged = false;
		forEachRecentMessage(5, (m) => {
			if (m.type !== T_TEXT) return true;
			let longer = m.content.trim().toLowerCase(), shorter = content;
			if (longer.length < shorter.length) [longer, shorter] = [shorter, longer];
			if (longer.indexOf(shorter) === -1 || longer.length - shorter.length >= shorter.length) return true;
			m.repeated++;
			merged = true;
			syncRepeated(m);
			return false;
		});
		return merged;
	}
	function mergeSimilarGift(authorName, price, giftName, num) {
		if (!cfg.mergeGift) return false;
		let merged = false;
		forEachRecentMessage(5, (m) => {
			if (m.type !== T_GIFT || m.authorName !== authorName || m.giftName !== giftName) return true;
			m.price += price;
			m.num += num;
			merged = true;
			if (m.el) syncPaid(m);
			return false;
		});
		return merged;
	}
	function mergeSimilarLike(authorName, likeCount) {
		let merged = false;
		forEachRecentMessage(5, (m) => {
			if (m.type !== T_TEXT || m.authorName !== authorName ||
			    m.content.substring(0, 6) !== '点赞了直播间') return true;
			m.likeCount += likeCount;
			m.richContent = [{ type: CONTENT_TEXT, text: `点赞了直播间${m.likeCount}次` }];
			merged = true;
			if (m.el) syncRich(m);
			return false;
		});
		return merged;
	}
	function splitLines(value) {
		return String(value || '').split('\n').filter((line) => line);
	}
	function filterNewMemberMessage(d) {
		return !splitLines(cfg.blockUsers).some((user) => d.authorName === user);
	}
	function filterSuperChatMessage(d) {
		return !splitLines(cfg.blockKeywords).some((keyword) => d.content.indexOf(keyword) !== -1) &&
		       filterNewMemberMessage(d);
	}
	function filterTextMessage(d) {
		return (!cfg.blockGiftDanmaku || !d.isGiftDanmaku) &&
		       !(cfg.blockMedalLevel > 0 && d.medalLevel < cfg.blockMedalLevel) &&
		       filterSuperChatMessage(d);
	}
	function shownName(name) {
		return cfg.userBlur ? `${name.charAt(0)}***` : name;
	}

	const room = {
		onAddText(d) {
			if (!cfg.showDanmaku || !filterTextMessage(d) || mergeSimilarText(d.content)) return;
			renderer.addMessage({
				id: d.id, uid: d.uid, type: T_TEXT, avatarUrl: d.avatarUrl, time: d.time,
				authorName: shownName(d.authorName), authorType: d.authorType, content: d.content,
				richContent: splitRich(d.content, d.emoticon), richTranslate: splitRich(d.translation || '', null),
				emoticon: d.emoticon,
				privilegeType: d.privilegeType, medalName: d.medalName, medalLevel: d.medalLevel,
				isFanGroup: d.isFanGroup, repeated: 1, translation: d.translation || '',
			});
		},
		onAddLike(d) {
			if (!cfg.showLike || mergeSimilarLike(d.authorName, d.likeCount)) return;
			renderer.addMessage({
				id: d.id, type: T_TEXT, avatarUrl: d.avatarUrl, time: d.time,
				authorName: shownName(d.authorName), authorType: d.authorType, content: d.content,
				richContent: splitRich(d.content, d.emoticon), emoticon: d.emoticon,
				privilegeType: d.privilegeType, medalName: d.medalName, medalLevel: d.medalLevel,
				isFanGroup: d.isFanGroup, repeated: 1, likeCount: d.likeCount, translation: '',
			});
		},
		onAddGift(d) {
			if (!cfg.showGift || cfg.showTranslateDanmakuOnly) return;
			/* totalCoin 是金瓜子，1000 金瓜子 = 1 元 */
			const price = d.totalCoin / 1000;
			if (mergeSimilarGift(d.authorName, price, d.giftName, d.num)) return;
			renderer.addMessage({
				id: d.id, type: T_GIFT, avatarUrl: d.avatarUrl, time: d.time,
				authorName: shownName(d.authorName), price, giftName: d.giftName, num: d.num,
			});
		},
		onAddMember(d) {
			if (!cfg.showNewMember || cfg.showTranslateDanmakuOnly || !filterNewMemberMessage(d)) return;
			const price = d.privilegeType === 3 ? 198 : (d.privilegeType === 2 ? 1998 : 19998);
			renderer.addMessage({
				id: d.id, type: T_MEMBER, avatarUrl: d.avatarUrl, time: d.time,
				authorName: shownName(d.authorName), privilegeType: d.privilegeType,
				title: d.authorName, price,
			});
		},
		onAddSuperChat(d) {
			if (!cfg.showSuperchat || !filterSuperChatMessage(d) || d.price < cfg.minGiftPrice ||
			    cfg.showTranslateDanmakuOnly) return;
			renderer.addMessage({
				id: d.id, type: T_SC, avatarUrl: d.avatarUrl, authorName: shownName(d.authorName),
				price: d.price, time: d.time, giftName: 'superchat', content: d.content.trim(),
				translation: d.translation || '', severTranslation: d.severTranslation,
			});
		},
		onDelSuperChat(ids) {
			for (const id of ids) renderer.delMessage(id);
		},
	};

	/* ------------------------------------------------- 事件总线 → 房间消息 */
	/* 总线事件 data 是弹幕桥规范化后的契约格式；映射方式与弹幕姬前端一致 */
	function feed(d, tsMs) {
		try {
			feedOne(d, tsMs);
		} catch (err) {
			console.error("[livestage] compat: cannot handle event", err);
		}
	}
	function feedOne(d, tsMs) {
		if (!d || typeof d.cmd !== 'string') return;
		const time = new Date(tsMs || Date.now());
		const medal = d.fans_medal || {};
		const wearing = !!(medal.wearing && medal.name);
		const common = {
			avatarUrl: d.uface || '', time, authorName: d.uname || '',
			medalName: wearing ? medal.name : null, medalLevel: wearing ? (medal.level || 0) : 0,
			isFanGroup: wearing,
		};
		switch (d.cmd) {
		case 'DM':
			room.onAddText(Object.assign({
				id: randomHex(32), uid: d.open_id, authorType: d.isAnchor ? 3 : 0,
				content: d.msg || '', privilegeType: d.guard_level || 0,
				emoticon: d.emoji_img_url || null, translation: '',
			}, common));
			break;
		case 'GIFT': {
			const g = d.gift || {};
			room.onAddGift({
				id: randomHex(32), avatarUrl: d.uface || '', time, authorName: d.uname || '',
				totalCoin: g.paid ? (g.price || 0) * (g.num || 1) : 0,
				giftName: g.name || '', num: g.num || 1,
			});
			break;
		}
		case 'SUPER_CHAT': {
			const sc = d.sc || {};
			room.onAddSuperChat({
				id: String(sc.msg_id), avatarUrl: d.uface || '', authorName: d.uname || '',
				price: sc.rmb || 0, time, content: sc.message || '', translation: '',
				severTranslation: undefined,
			});
			break;
		}
		case 'SUPER_CHAT_DEL':
			room.onDelSuperChat(((d.sc && d.sc.msg_ids) || []).map(String));
			break;
		case 'GUARD':
			room.onAddMember({
				id: randomHex(32), avatarUrl: d.uface || '', time, authorName: d.uname || '',
				privilegeType: d.guard_level || 0,
			});
			break;
		case 'LIKE': {
			const count = d.like_count || 1;
			room.onAddLike(Object.assign({
				id: randomHex(32), authorType: 0, privilegeType: 0, emoticon: null, translation: '',
				content: count > 1 ? `点赞了直播间${count}次` : '点赞了直播间', likeCount: count,
			}, common));
			break;
		}
		default:
			break; /* ENTER / LIVE_START / LIVE_END 不进弹幕列表 */
		}
	}

	if (window.Livestage) {
		window.Livestage.on('danmaku', (e) => {
			if (!e || !e.data) return;
			stopDemo(); /* 真实弹幕一到就停掉演示 */
			feed(e.data, e.ts);
		});
	}

	/* ------------------------------------------------------------ 演示模式 */
	const DEMO_NAMES = ['玲玲', '黑炎', 'Rick Astley', '空條承太郎', '海带塔_Hopeful',
		'麻瓜Muggle_exe', '椅子_Official', '深海少女', '小电视', '阿伟', '拓海', 'Lumine'];
	const DEMO_MEDALS = ['門电路', '玲喵', '非門', '深海', '小电视'];
	const DEMO_TEXTS = ['主播好！', '哈哈哈哈哈', '这个操作可以啊', '666666', '来了来了', '前排',
		'今天状态不错', '这首歌好听', 'awsl', '下把玩什么', '刚来，请问播多久了', '有一说一确实',
		'关注了关注了', '大家好 [花]', '确实', '这就是大佬吗', '什么情况[妙]', '泪目', '打卡',
		'[dog] 你辖的', '666', '好耶', '蹲一个'];
	const DEMO_SC_TEXTS = ['主播加油！', '求个好友位', '这首歌再来一遍', '路上小心，播得开心'];
	/* [礼物名, 单价(金瓜子), 数量, 是否付费] */
	const DEMO_GIFTS = [['辣条', 100, 10, false], ['小心心', 0, 24, false], ['吃瓜', 100, 1, true],
		['吃瓜', 100, 5, true], ['比心', 500, 1, true], ['冰阔落', 1000, 1, true],
		['给大佬递茶', 2000, 5, true], ['喵娘', 5200, 1, true], ['B坷垃', 9900, 1, true],
		['礼花', 28000, 1, true], ['花式夸夸', 39000, 1, true], ['天空之翼', 100000, 1, true],
		['小电视飞船', 1245000, 1, true]];
	const DEMO_SC = [30, 50, 100, 200, 500, 1000, 2000];

	function rnd(a, b) { return Math.floor(a + (b - a + 1) * Math.random()); }
	function pick(list) { return list[Math.floor(Math.random() * list.length)]; }
	function demoMessage() {
		const roll = rnd(1, 20);
		const who = {
			uname: pick(DEMO_NAMES), uface: '', isAnchor: Math.random() < 0.08,
			guard_level: Math.random() < 0.25 ? rnd(1, 3) : 0,
			fans_medal: { name: pick(DEMO_MEDALS), level: rnd(1, 38), wearing: Math.random() < 0.6 },
		};
		if (roll <= 9) return Object.assign({ cmd: 'DM', msg: pick(DEMO_TEXTS) }, who);
		if (roll <= 13) {
			const big = pick(window.BLC_EMOTICONS || []);
			return Object.assign({ cmd: 'DM', msg: big.keyword, emoji_img_url: big.url }, who);
		}
		if (roll <= 16) {
			const g = pick(DEMO_GIFTS);
			return { cmd: 'GIFT', uname: who.uname, uface: '', gift: { name: g[0], num: g[2], price: g[1], paid: g[3] } };
		}
		if (roll <= 18) {
			return { cmd: 'SUPER_CHAT', uname: who.uname, uface: '',
				sc: { rmb: pick(DEMO_SC), message: pick(DEMO_SC_TEXTS), msg_id: randomHex(16) } };
		}
		if (roll === 19) return { cmd: 'GUARD', uname: who.uname, uface: '', guard_level: rnd(1, 3), num: 1 };
		return Object.assign({ cmd: 'LIKE', like_count: rnd(1, 8) }, who);
	}

	let demoOn = false;
	const demoTimers = new Set();
	function demoLater(fn, ms) {
		const t = setTimeout(() => { demoTimers.delete(t); if (demoOn) fn(); }, ms);
		demoTimers.add(t);
	}
	function startDemo() {
		if (demoOn) return;
		demoOn = true;
		let burst = 16; /* 开场先铺一屏，省得空等 */
		const seed = () => { feed(demoMessage()); if (--burst > 0) demoLater(seed, 90); };
		seed();
		const tick = () => { feed(demoMessage()); demoLater(tick, rnd(cfg.minDanmakuInterval, cfg.maxDanmakuInterval)); };
		demoLater(tick, 1800);
	}
	function stopDemo() {
		if (!demoOn) return;
		demoOn = false;
		for (const t of demoTimers) clearTimeout(t);
		demoTimers.clear();
	}

	/* ------------------------------------------------------------ 启动 */
	scrollToBottom();
	renderTicker();
	setInterval(() => {
		const now = Date.now();
		if (cfg.pinTime !== 0) {
			for (let i = 0; i < S.messages.length;) {
				if ((now - S.messages[i].addTime.getTime()) / 1000 >= cfg.pinTime) {
					const [m] = S.messages.splice(i, 1);
					if (m.el) leaveEl(m.el);
				} else {
					i++;
				}
			}
		}
		for (let i = 0; i < S.paidMessages.length;) {
			if ((now - S.paidMessages[i].addTime.getTime()) / 60000 >= tickerPinMinutes(S.paidMessages[i])) {
				S.paidMessages.splice(i, 1);
			} else {
				i++;
			}
		}
		renderTicker();
	}, 1000);

	/* 皮肤之后追加的自定义 CSS（OBS 浏览器源的“自定义 CSS”在插件里走同一机制；
	 * 这里再留一个 css 参数，方便不开 OBS 直接在浏览器里预览变量覆盖） */
	if (query.get('css')) {
		const style = document.createElement('style');
		style.id = 'obsBrowserCSS';
		style.textContent = query.get('css');
		document.head.appendChild(style);
	}
	if (['1', 'true', 'yes', 'on'].indexOf(String(query.get('demo')).toLowerCase()) !== -1) startDemo();

	/* 调试 / 测试入口：可直接注入契约格式的事件 */
	window.LivestageCompat = { config: cfg, state: S, room, feed, startDemo, stopDemo };
})();
