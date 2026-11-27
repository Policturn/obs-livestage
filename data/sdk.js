/* Livestage SDK - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Event subscription helper for HTML templates.
 *
 * Usage:
 *   <script src="http://127.0.0.1:17321/sdk.js"></script>
 *   Livestage.on('danmaku', e => render(e.data));
 *   Livestage.on('caption', e => showSubtitle(e.data));
 *   Livestage.status();  // latest {type:'status'} data, if any
 *
 * A page opened with ?ch=<channel> (the Livestage source adds it to the address
 * of its own page) receives that source's danmaku plus the global events
 * (status, captions). Without it, a page receives everything from every source.
 */
(function () {
	'use strict';

	var handlers = {};
	var lastStatus = null;
	var ws = null;
	var reconnectTimer = null;

	function dispatch(event) {
		if (event.type === 'status') lastStatus = event.data;
		var list = handlers[event.type];
		if (list) {
			for (var i = 0; i < list.length; i++) {
				try { list[i](event); } catch (err) { console.error('[livestage]', err); }
			}
		}
		var all = handlers['*'];
		if (all) {
			for (var j = 0; j < all.length; j++) {
				try { all[j](event); } catch (err2) { console.error('[livestage]', err2); }
			}
		}
	}

	function connect() {
		var proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
		var ch = new URLSearchParams(location.search).get('ch');
		ws = new WebSocket(proto + location.host + '/events' +
			(ch ? '?ch=' + encodeURIComponent(ch) : ''));
		ws.onmessage = function (ev) {
			var e;
			try { e = JSON.parse(ev.data); } catch (_) { return; }
			dispatch(e);
		};
		ws.onclose = function () {
			if (reconnectTimer) clearTimeout(reconnectTimer);
			reconnectTimer = setTimeout(connect, 2000);
		};
		ws.onerror = function () { try { ws.close(); } catch (_) {} };
	}

	connect();

	window.Livestage = {
		version: 1,
		on: function (type, fn) {
			(handlers[type] = handlers[type] || []).push(fn);
			return function () {
				var list = handlers[type] || [];
				var i = list.indexOf(fn);
				if (i >= 0) list.splice(i, 1);
			};
		},
		status: function () { return lastStatus; }
	};
})();
