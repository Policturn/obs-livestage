/* Livestage SDK - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Event subscription helper for HTML templates.
 *
 * Usage:
 *   <script src="/sdk.js"></script>
 *   Livestage.on('danmaku', e => render(e.data, e.provider));
 *   Livestage.on('caption', e => showSubtitle(e.data));
 *   const stop = Livestage.on('clock', e => showTime(e.data));
 *   Livestage.clock();   // current local time, no subscription needed
 *   Livestage.status();  // latest status data, or null before the first one
 *   stop();              // unsubscribe from clock
 *
 * A page opened with ?ch=<channel> (the Livestage source adds it to the address
 * of its own page) receives that source's danmaku plus the global events
 * (status, captions). Without it, a page receives everything from every source.
 * The page channel is distinct from e.provider = {id, name}, the room that
 * produced a danmaku or interaction. Optional provider.roomId is the upstream
 * room number as a string; prefer it for retractions across a link failover.
 * Legacy events may omit provider.
 * Test traffic has e.test === true. On test_clear, discard only simulated
 * items matching e.data.kind ('danmaku' or 'caption').
 */
(function () {
	'use strict';

	var handlers = Object.create(null);
	var lastStatus = null;
	var ws = null;
	var reconnectTimer = null;
	var clockTimer = null;

	// Counters belong to the page and survive reconnects. Only the current
	// socket can request reports, and neither idle nor disabled pages poll.
	var stats = {
		danmaku: 0, caption: 0, tests: 0, errors: 0, latest_error: '', line: 0,
		width: 0, height: 0, scroll_width: 0, scroll_height: 0
	};
	var monitoring = false, statsTimer = null, sizeObserver = null;
	var lastReport = '', nextReportAt = 0;

	function nonnegative(n) {
		return typeof n === 'number' && isFinite(n) && n > 0 ? Math.floor(n) : 0;
	}

	function reportStats() {
		statsTimer = null;
		if (!monitoring || !ws || ws.readyState !== 1) return;
		if (Date.now() < nextReportAt) return queueStats();
		var doc = window.document || {};
		var root = doc.documentElement || {}, body = doc.body || {};
		stats.width = nonnegative(window.innerWidth) || nonnegative(root.clientWidth);
		stats.height = nonnegative(window.innerHeight) || nonnegative(root.clientHeight);
		stats.scroll_width = Math.max(nonnegative(root.scrollWidth), nonnegative(body.scrollWidth));
		stats.scroll_height = Math.max(nonnegative(root.scrollHeight), nonnegative(body.scrollHeight));
		var message = JSON.stringify({ type: 'page_stats', data: stats });
		if (message === lastReport) return;
		try {
			ws.send(message);
			lastReport = message;
			nextReportAt = Date.now() + 1000;
		} catch (_) { /* The socket may have closed during the update. */ }
	}

	function queueStats() {
		if (monitoring && statsTimer === null)
			statsTimer = setTimeout(reportStats, Math.max(0, nextReportAt - Date.now()));
	}

	function setMonitoring(enabled) {
		if (monitoring === enabled) return;
		monitoring = enabled;
		lastReport = '';
		if (!enabled) {
			if (statsTimer !== null) clearTimeout(statsTimer);
			statsTimer = null;
			if (sizeObserver) sizeObserver.disconnect();
			sizeObserver = null;
			return;
		}
		var doc = window.document;
		if (typeof window.ResizeObserver === 'function' && doc && doc.documentElement) {
			sizeObserver = new window.ResizeObserver(queueStats);
			sizeObserver.observe(doc.documentElement);
			if (doc.body) sizeObserver.observe(doc.body);
		}
		reportStats();
	}

	function recordError(category, line) {
		stats.errors++;
		stats.latest_error = category;
		stats.line = nonnegative(line);
		queueStats();
	}

	if (typeof window.addEventListener === 'function') {
		window.addEventListener('error', function (event) {
			if (event.target && event.target !== window) recordError('resource');
			else recordError('script', event.lineno);
		}, true);
		window.addEventListener('unhandledrejection', function () { recordError('promise'); });
		window.addEventListener('resize', queueStats);
		window.addEventListener('load', queueStats);
	}

	function invoke(entry, event) {
		if (!entry.active) return;
		var fn = entry.fn;
		try { fn(event); } catch (err) {
			recordError('handler');
			console.error('[livestage]', err);
		}
	}

	function dispatch(event) {
		if (!event || typeof event.type !== 'string' || event.type === '*') return;
		// Preserve the received snapshot even if a template edits its own data.
		if (event.type === 'status') lastStatus = JSON.stringify(event.data);
		// New subscriptions take effect next time. A removed entry is skipped
		// immediately, even when its turn in this dispatch hasn't arrived yet.
		var targets = (handlers[event.type] || []).concat(handlers['*'] || []);
		for (var i = 0; i < targets.length; i++) invoke(targets[i], event);
	}

	function clock() {
		var now = new Date();
		return {
			unixMs: now.getTime(), iso: now.toISOString(),
			year: now.getFullYear(), month: now.getMonth() + 1, day: now.getDate(),
			hour: now.getHours(), minute: now.getMinutes(), second: now.getSeconds(),
			weekday: now.getDay() // Sunday = 0. Only iso is formatted as UTC.
		};
	}

	function clockEvent() {
		var data = clock();
		return { v: 1, type: 'clock', ts: data.unixMs, data: data };
	}

	function scheduleClock() {
		if (clockTimer !== null || !handlers.clock) return;
		// Align each tick to the wall clock. A suspended page resumes with the
		// current time rather than replaying missed seconds.
		clockTimer = setTimeout(function () {
			clockTimer = null;
			dispatch(clockEvent());
			scheduleClock();
		}, 1000 - Date.now() % 1000);
	}

	function on(type, fn) {
		if (typeof type !== 'string' || typeof fn !== 'function')
			throw new TypeError('Livestage.on expects an event name and a function');
		var list = handlers[type] || (handlers[type] = []);
		var entry = { fn: fn, active: true };
		list.push(entry);
		if (type === 'clock') {
			// Initial snapshot goes only to the new subscriber. Wildcards can
			// observe subsequent ticks but never keep a timer alive by themselves.
			invoke(entry, clockEvent());
			scheduleClock();
		}
		return function () {
			if (!entry.active) return;
			entry.active = false;
			list.splice(list.indexOf(entry), 1);
			if (list.length) return;
			delete handlers[type];
			if (type === 'clock' && clockTimer !== null) {
				clearTimeout(clockTimer);
				clockTimer = null;
			}
		};
	}

	function reconnect() {
		if (reconnectTimer === null) reconnectTimer = setTimeout(connect, 2000);
	}

	function connect() {
		reconnectTimer = null;
		var proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
		var ch = new URLSearchParams(location.search).get('ch');
		var socket;
		try {
			socket = new WebSocket(proto + location.host + '/events' +
				(ch ? '?ch=' + encodeURIComponent(ch) : ''));
		} catch (_) {
			reconnect();
			return;
		}
		ws = socket;
		var greeted = false;
		socket.onmessage = function (ev) {
			if (socket !== ws) return;
			var e;
			try { e = JSON.parse(ev.data); } catch (_) { return; }
			if (!e) return;
			if (e.type === 'hello') greeted = true;
			if (e.type === 'monitor') {
				if (greeted && e.data && typeof e.data.enabled === 'boolean') setMonitoring(e.data.enabled);
				return;
			}
			if (e.type === 'danmaku' || e.type === 'caption') {
				stats[e.type]++;
				if (e.test === true) stats.tests++;
				queueStats();
			}
			dispatch(e);
		};
		socket.onclose = function () {
			if (socket !== ws) return;
			setMonitoring(false);
			ws = null;
			reconnect();
		};
		socket.onerror = function () {
			if (socket !== ws) return;
			try { socket.close(); } catch (_) { socket.onclose(); }
		};
	}

	window.Livestage = {
		version: 1,
		on: on,
		status: function () { return lastStatus ? JSON.parse(lastStatus) : null; },
		clock: clock
	};
	connect();
})();
