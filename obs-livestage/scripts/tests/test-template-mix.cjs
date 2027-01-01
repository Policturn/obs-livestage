// node scripts/tests/test-template-mix.cjs [--without-base]
// Optional dev dependency: Playwright + Chromium. No running OBS, server or network.
const assert = require('node:assert/strict');
const path = require('node:path');
const fs = require('node:fs');
const { chromium } = require('playwright');

const origin = 'https://templates.invalid';
const templates = path.join(__dirname, '../../data/templates');
const sdk = fs.readFileSync(path.join(templates, '../sdk.js'));
const basePath = path.join(templates, 'blc-compat/blc-base.css');
const baseCss = !process.argv.includes('--without-base') && fs.existsSync(basePath) ? fs.readFileSync(basePath) : null;
const skinCss = fs.readFileSync(path.join(__dirname, 'fixtures/blc-skin.css'));
const sampleImage = '<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48"><circle cx="24" cy="24" r="20" fill="#68a"/></svg>';
const avatarUrl = origin + '/fixtures/avatar.svg';
const emojiUrl = origin + '/fixtures/large.svg';
const dm = { cmd: 'DM', uname: '小春', open_id: 'viewer', msg: '你好' };
const gift = { ...dm, cmd: 'GIFT', gift: { name: '花', paid: true, num: 1, price: 1000 } };
const like = { ...dm, cmd: 'LIKE', like_count: 1 };
const sc = { ...dm, cmd: 'SUPER_CHAT', sc: { msg_id: '123', message: '留言', rmb: 30 } };
const del = { cmd: 'SUPER_CHAT_DEL', sc: { msg_ids: [123] } };
const guard = { ...dm, cmd: 'GUARD', guard_level: 1 };
const message = (id, data, test = false) => ({
  type: 'danmaku', provider: { id, name: id + '台' }, data, test,
});
const clear = kind => ({ type: 'test_clear', data: { kind } });

async function run() {
  const browser = await chromium.launch({ headless: true, args: ['--disable-background-networking'] });
  try {
    const page = await browser.newPage({ offline: true, serviceWorkers: 'block' });
    const errors = [], requests = [];
    page.on('pageerror', e => errors.push(e.message));
    page.on('console', e => {
      if (e.type() === 'error' && e.text().startsWith('[livestage]')) errors.push(e.text());
    });
    // Keep the production SDK in the path. Only the transport is synthetic.
    await page.addInitScript(() => {
      window.WebSocket = class {
        constructor(url) {
          window.subscription = url;
          window.emit = message => this.onmessage({
            data: JSON.stringify({ v: 1, ts: Date.now(), ...message }),
          });
        }
      };
    });
    await page.route('**/*', route => {
      const url = new URL(route.request().url());
      requests.push(url.pathname);
      const name = url.pathname.slice(1);
      if (url.origin === origin && name === 'sdk.js')
        return route.fulfill({ contentType: 'text/javascript', body: sdk });
      if (url.origin === origin && /^(?:(?:blc-compat|danmaku-list|subtitle-bar|start)\/index\.html|blc-compat\/blc-compat\.js)$/.test(name)) {
        const contentType = name.endsWith('.js') ? 'text/javascript' : 'text/html';
        return route.fulfill({ contentType: contentType + '; charset=utf-8', body: fs.readFileSync(path.join(templates, name)) });
      }
      // The ignored base stylesheet is optional for public checkouts. All
      // images and the emoji table are synthetic. No requests pass through.
      if (url.origin === origin && name === 'blc-compat/blc-base.css' && baseCss)
        return route.fulfill({ contentType: 'text/css; charset=utf-8', body: baseCss });
      if (url.origin === origin && name === 'fixtures/skin.css')
        return route.fulfill({ contentType: 'text/css; charset=utf-8', body: skinCss });
      if (url.origin === origin && name === 'blc-compat/blc-emoticons.js')
        return route.fulfill({ contentType: 'text/javascript; charset=utf-8',
          body: 'window.BLC_EMOTICONS=[{keyword:"[星星]",url:"/fixtures/inline.svg"}]' });
      if (route.request().resourceType() === 'image')
        return route.fulfill({ contentType: 'image/svg+xml', body: sampleImage });
      return route.fulfill({ status: 204 });
    });
    const initial = Date.UTC(2026, 1, 1);
    await page.clock.install({ time: initial });
    await page.clock.pauseAt(initial + 60000);
    const visit = (folder, query = '') => page.goto(origin + '/' + folder + '/index.html?' + query);
    const emit = (...events) => page.evaluate(batch => batch.forEach(window.emit), events);
    const flush = () => page.clock.runFor(2400);
    const count = css => page.locator(css).count();
    const text = css => page.locator(css).textContent();
    const chat = '#chat-items', ticker = 'yt-live-chat-ticker-renderer #items';
    const style = (item, key) => item.evaluate((node, name) => getComputedStyle(node)[name], key);
    const skinQuery = {
      skin: origin + '/fixtures/skin.css', css: ':root { --name-size: 19px; }', showRoom: '1',
      blc: origin + '/room?emoticonSize=56&mergeSimilarDanmaku=1&showLike=1',
    };
    await visit('blc-compat', new URLSearchParams(skinQuery));
    const moderator = {
      ...dm, is_admin: 1, uface: avatarUrl, reply_uname: '阿蓝', msg: '收到[星星]',
      fans_medal: { name: '小星球', level: 25, wearing: true },
    };
    await emit(message('A', moderator));
    await flush();
    const texts = page.locator(chat + ' yt-live-chat-text-message-renderer');
    const first = texts.first();
    assert.equal(await first.getAttribute('author-type'), 'moderator');
    assert.equal(await first.getAttribute('is-admin'), 'true');
    assert.equal(await first.locator('#author-name').textContent(), '【A台】小春');
    assert.equal(await first.locator('#author-name').getAttribute('type'), 'moderator');
    assert.equal(await first.locator('yt-live-chat-author-badge-renderer[type=moderator] yt-icon svg').count(), 1);
    assert.equal(await first.locator('#reply-name').textContent(), '回复 @阿蓝：');
    assert.match(await first.locator('#image-and-message').textContent(), /^回复 @阿蓝：收到/);
    assert.equal(await first.locator('#medal-name').textContent(), '小星球');
    assert.equal(await first.locator('#medal-level').textContent(), '25');
    assert.equal(await first.getAttribute('is-fan-group'), 'true');
    assert.equal(await first.locator('#author-photo #img').getAttribute('src'), avatarUrl);
    assert.equal(await first.locator('img.emoji').getAttribute('alt'), '[星星]');
    const decoded = image => image.evaluate(async img => { await img.decode(); return img.naturalWidth; });
    assert.equal(await decoded(first.locator('#author-photo #img')), 48);
    assert.equal(await decoded(first.locator('img.emoji')), 48);
    assert.equal(await style(first.locator('#author-photo #img'), 'borderRadius'), '9px');
    assert.equal(await style(first.locator('#author-name'), 'fontSize'), '19px', 'custom CSS overrides imported skin');
    assert.equal(await style(first.locator('#author-name'), 'color'), 'rgb(35, 106, 53)');
    assert.equal(await style(first.locator('#reply-name'), 'color'), 'rgb(136, 68, 23)');
    assert.equal(await style(first.locator('#medal-level'), 'color'), 'rgb(104, 49, 172)');
    if (baseCss) {
      const rules = await page.evaluate(() => Array.from(document.styleSheets)
        .find(sheet => sheet.href?.endsWith('/blc-base.css'))?.cssRules.length);
      assert(rules > 0, 'the locally generated base stylesheet must load');
      assert.equal(await style(first.locator('#card'), 'display'), 'flex');
      assert.equal(await style(first.locator('#medal-card'), 'display'), 'flex');
      assert.equal(await style(first.locator('yt-icon'), 'width'), '20px');
      console.log('PASS  Local blc-base.css and fixture skin loaded together');
    } else {
      console.log('SKIP  Optional blc-base.css unavailable or disabled. Fixture skin checks still ran.');
    }
    await emit(message('A', moderator), message('A', { ...moderator, reply_uname: '小鱼' }),
               message('A', { ...dm, isAnchor: true, is_admin: true, msg: moderator.msg }));
    await flush();
    assert.equal(await texts.count(), 3, 'different reply targets and ordinary messages must stay separate');
    assert.equal(await first.locator('.el-badge__content').textContent(), '2');
    assert.equal(await texts.nth(1).locator('#reply-name').textContent(), '回复 @小鱼：');
    assert.equal(await texts.nth(2).getAttribute('is-owner'), 'true');
    assert.equal(await texts.nth(2).getAttribute('is-admin'), null);
    const fallback = texts.nth(2).locator('#author-photo #img');
    assert.match(await fallback.getAttribute('src'), /^data:image\/svg\+xml,/);
    assert.equal(await decoded(fallback), 48);
    await emit(message('B', { ...moderator, is_admin: true, guard_level: 3, msg: '大表情', emoji_img_url: emojiUrl }));
    await flush();
    const large = texts.last();
    assert.equal(await large.getAttribute('is-admin'), 'true');
    assert.equal(await large.getAttribute('privilegeType'), '3');
    assert.equal(await large.locator('#chat-badges img').getAttribute('alt'), '舰长');
    assert.equal(await large.locator('#chat-badges yt-icon').count(), 1);
    assert.equal(await large.locator('#reply-name').textContent(), '回复 @阿蓝：');
    const image = large.locator('img#emoticon');
    assert.equal(await image.getAttribute('src'), emojiUrl);
    assert.equal(await decoded(image), 48);
    assert.equal(await style(image, 'width'), '56px');
    await emit(message('B', { ...moderator, msg: '大表情' }),
               message('B', { ...moderator, msg: '大表情', reply_uname: '<em>阿蓝</em>' }));
    await flush();
    assert.equal(await texts.count(), 6, 'plain text, large emoji and replies must stay distinct');
    assert.equal(await texts.last().locator('#reply-name').textContent(), '回复 @<em>阿蓝</em>：');
    assert.equal(await texts.last().locator('#reply-name em').count(), 0);
    console.log('PASS  Avatar, medal, moderator, owner, guard, replies, inline and large emoji, CSS cascade');

    await emit(message('A', gift), message('A', like));
    await flush();
    await emit(message('A', gift), message('A', like), message('A', sc), message('A', guard));
    await flush();
    const paid = page.locator(chat + ' yt-live-chat-paid-message-renderer[giftname="花"]');
    assert.equal(await paid.count(), 1);
    assert.equal(await paid.locator('#message').textContent(), '投喂 花x2');
    assert.equal(await paid.getAttribute('price'), '2');
    assert.equal(await style(paid.locator('#message'), 'color'), 'rgb(129, 42, 81)');
    assert.equal(await page.locator(ticker + ' [giftname="花"]').getAttribute('price'), '2');
    assert.match(await text(ticker), /【A台】花x2/);
    const support = page.locator(chat + ' yt-live-chat-paid-message-renderer[giftname="superchat"]');
    assert.equal(await support.locator('#message').textContent(), '留言');
    assert.equal(await support.getAttribute('price-level'), '30');
    assert.equal(await style(support.locator('#message'), 'color'), 'rgb(84, 32, 132)');
    assert.equal(await style(page.locator(chat + ' yt-live-chat-membership-item-renderer #author-name'), 'color'), 'rgb(25, 100, 82)');
    assert.equal(await texts.filter({ hasText: '点赞了直播间2次' }).count(), 1);
    await emit(message('A', del));
    assert.equal(await support.count(), 0);
    assert.equal(await paid.count(), 1);
    console.log('PASS  Gift merge, ticker price, like count, highlighted messages and membership styles');

    await visit('blc-compat', 'ch=page_A&showRoom=1&showLike=1&mergeSimilarDanmaku=1&userBlur=1');
    assert.equal(await page.evaluate(() => window.subscription), 'wss://templates.invalid/events?ch=page_A');
    for (const data of [dm, gift, like]) {
      await emit(message('A', data), message('B', data), message('A', data));
      await flush();
    }
    const merged = await page.evaluate(() => LivestageCompat.state.messages.map(m =>
      [m.origin.id, m.likeCount ?? m.num ?? m.repeated]));
    assert.deepEqual(merged, [['A', 2], ['B', 1], ['A', 2], ['B', 1], ['A', 2], ['B', 1]]);
    await emit(message('A', guard));
    await flush();
    assert.match(await text(chat), /【A台】小\*\*\*/);
    assert.doesNotMatch(await text(chat), /小春/);
    await emit(message('A', { ...moderator, reply_uname: '小蓝<em>昵称</em>' }));
    await flush();
    assert.equal(await texts.last().locator('#reply-name').textContent(), '回复 @小***：');
    assert.doesNotMatch(await text(chat), /昵称|小蓝|小春/);
    const heights = await texts.last().locator('img.emoji').evaluate(async image => {
      await image.decode();
      const offset = document.getElementById('item-offset');
      const items = offset.querySelector('#items');
      // A newly decoded emoji or delayed skin can change a row's height after
      // the last message arrives. No additional event should be needed.
      image.style.setProperty('height', '92px', 'important');
      await new Promise(resolve => {
        const observer = new ResizeObserver(() => { observer.disconnect(); resolve(); });
        observer.observe(items);
      });
      return [parseInt(offset.style.height), items.clientHeight];
    });
    assert(heights[0] > 0 && heights[0] === heights[1], 'list height must follow chat, not ticker: ' + heights);
    console.log('PASS  Independent room merges, nickname masking, list geometry');

    await visit('blc-compat');
    await emit(message('A', sc), message('B', sc), message('A', sc, true));
    await flush();
    assert.equal(await count(ticker + ' > *'), 3);
    assert.doesNotMatch(await text(chat), /【A台】/);
    await emit(message('A', del));
    assert.equal(await count(ticker + ' > *'), 2);
    await emit(message('B', guard, true), message('A', gift, true), clear('danmaku'));
    await flush();
    assert.equal(await count(ticker + ' > *'), 1);
    assert.deepEqual(await page.evaluate(() => LivestageCompat.state.messages.map(m => m.origin.id)), ['B']);
    await emit(message('C', guard, true), { type: 'hello' });
    await flush();
    assert.equal(await count(ticker + ' > *'), 1);
    await emit(message('B', del), message('C', sc), message('C', del));
    await flush();
    assert.equal(await count(chat + ' > *'), 0);
    assert.equal(await count(ticker + ' > *'), 0);
    console.log('PASS  Scoped SC removal, test purge, queued retraction');

    const byRoom = (id, data, simulated = false) => ({
      ...message(id, data), provider: { id, roomId: '1001', simulated },
    });
    await emit(byRoom('A', sc), byRoom('mock', sc, true));
    await flush();
    await emit(byRoom('B', del));
    assert.deepEqual(await page.evaluate(() => LivestageCompat.state.messages.map(m => m.origin.id)), ['sim:1001']);
    await emit(byRoom('mock', del, true));
    assert.equal(await count(ticker + ' > *'), 0);
    assert.equal(await count(chat + ' > *'), 0);
    console.log('PASS  Aliases withdraw within one room, simulated and live ids stay separate');

    await visit('blc-compat', 'demo=1&showLike=1');
    await page.clock.runFor(1300);
    assert((await count(chat + ' > *')) > 0);
    await emit(message('A', dm));
    await flush();
    assert.equal(await count(chat + ' > *'), 1);
    assert.equal(await count(ticker + ' > *'), 0);
    assert.match(await text(chat), /小春/);
    console.log('PASS  Live traffic replaces local demo, including pending and pinned items');

    await visit('danmaku-list', 'showRoom=1');
    await emit({ ...message('A', sc), provider: { id: 'A', roomId: '1001' } },
               { ...message('B', del), provider: { id: 'B', roomId: '1001' } });
    assert.equal(await page.locator('.sc').count(), 0);
    await emit(message('A', sc), message('B', sc), message('B', sc, true), message('B', del));
    assert.equal(await count('.sc'), 2);
    await emit(clear('danmaku'));
    assert.equal(await count('.sc'), 1);
    assert.equal(await text('.sc .room'), 'A台');
    await emit({ type: 'danmaku', data: dm });
    assert.equal(await count('.row'), 2);
    await emit(message('B', sc, true), { type: 'hello' });
    assert.equal(await count('.row'), 2);
    console.log('PASS  Inline chat handles room labels, withdrawals, tests and legacy events');

    await visit('subtitle-bar');
    const caption = (seq, test) => ({ type: 'caption', test, data: {
      seq, phase: test ? 'partial' : 'final', text: test ? '模拟字幕' : '真实字幕',
    } });
    await emit(caption(1, true), clear('caption'));
    await page.clock.runFor(500);
    assert.equal(await text('#bar'), '');
    await emit(caption(2, true), caption(3, false), clear('caption'));
    await page.clock.runFor(500);
    assert.equal(await text('#bar'), '真实字幕');
    await emit(caption(4, true), clear('caption'));
    assert.equal(await text('#bar'), '真实字幕');
    await page.clock.runFor(3550);
    assert.equal(await page.locator('#wrap').evaluate(el => el.style.opacity), '0');
    await emit(caption(5, true), { type: 'hello' });
    assert.equal(await text('#bar'), '');
    console.log('PASS  Caption test cancellation leaves live captions intact');

    await visit('start');
    await flush();
    assert.match(await text('body'), /高级设置/);
    assert(!requests.includes('/api/diag'));
    assert.deepEqual(errors, []);
    console.log('PASS  On-air setup prompt contains no diagnostics');
  } finally {
    await browser.close();
  }
}

run().catch(err => { console.error(err); process.exitCode = 1; });
