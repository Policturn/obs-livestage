// Run with the same optional Playwright installation as test-template-mix.cjs.
const { chromium } = require("playwright");
const assert = require("node:assert/strict");
async function run() {
	const { startMock } = await import("../mock/server.mjs");
	const mock = await startMock();
	const errors = [];
	let browser;
	try {
		browser = await chromium.launch({ headless: true, args: ["--disable-background-networking"] });
		const page = await browser.newPage({ serviceWorkers: "block" });
		page.setDefaultTimeout(5000);
		page.on("pageerror", e => errors.push(e.message));
		page.on("console", e => { if (e.type() === "error") errors.push(e.text()); });
		const origin = new URL(mock.url).origin;
		await page.route("**/*", route => new URL(route.request().url()).origin === origin ?
			route.continue() : route.abort());
		await page.goto(mock.url);
		await page.waitForSelector("#health.ok");
		assert.equal(await page.locator("#link").inputValue(), mock.links.A);
		assert.ok(!page.url().includes(mock.token));
		for (const width of [1280, 768, 375]) {
			await page.setViewportSize({ width, height: 830 });
			assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth),
				"horizontal overflow " + width);
			if (process.argv.includes("--preview") && width === 1280)
				await page.screenshot({ path: "build_livestage_020/mock-ui.png", fullPage: true });
		}
		await page.locator("#newRoom").click();
		await page.locator("#number").fill("303");
		await page.locator("#name").fill("三号测试间");
		await page.locator("#add button.primary").click();
		await page.waitForFunction(() => document.querySelector("#link").value.includes("/room/303?"));
		await page.locator("#replayTab").click();
		assert.ok(await page.locator("#replay").isVisible());
		await page.locator("#eventTab").click();
		await page.locator("#type").selectOption("SUPER_CHAT");
		await page.locator("#send button").click();
		assert.deepEqual(errors, []);
		console.log("PASS mock controller layouts and room selection");
	} finally {
		await browser?.close();
		await mock.close();
	}
}
run().catch(err => { console.error(err); process.exitCode = 1; });
