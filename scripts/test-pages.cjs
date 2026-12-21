// Optional headless checks for the built static site. See docs/PAGES.md.
const assert = require("node:assert/strict");
const path = require("node:path");
const deps = { paths: [path.resolve(__dirname, "../build/site-tools")] };
const playwright = require(require.resolve("playwright", deps));
const axe = require.resolve("axe-core/axe.min.js", deps);
const url = process.argv[2] || "http://127.0.0.1:8080/";
const engines = process.argv.length > 3 ? process.argv.slice(3) : ["chromium"];

async function inspect(browser, width, errors) {
  const page = await browser.newPage({
    viewport: { width, height: width < 600 ? 844 : 960 },
    colorScheme: "dark", reducedMotion: "reduce",
  });
  page.setDefaultTimeout(7500);
  const assets = [];
  page.on("pageerror", e => errors.push(e.message));
  page.on("response", r => {
    const file = new URL(r.url());
    if (r.status() >= 400) errors.push(r.status() + " " + file.pathname);
    if (file.origin !== new URL(url).origin) errors.push("External request to " + file.origin);
    if (file.pathname.endsWith(".webp")) assets.push(file.pathname);
  });
  const button = name => page.getByRole("button", { name, exact: true });
  const option = name => page.getByRole("radio", { name, exact: true });
  const tab = name => page.getByRole("tab", { name });
  const link = name => page.getByRole("link", { name, exact: true });
  async function theme(value) {
    await page.waitForFunction(mode => document.documentElement.dataset.theme === mode, value);
    await page.locator(".window img").evaluateAll(async (images, mode) => {
      if (images.length !== 2) throw Error("Reader or gallery is missing");
      for (const img of images) {
        if (!img.src.endsWith("-" + mode + ".webp")) throw Error("Wrong preview theme");
        await img.decode();
      }
    }, value);
  }
  async function accessibility(state) {
    if (!await page.evaluate(() => Boolean(window.axe))) await page.addScriptTag({path: axe});
    const violations = await page.evaluate(async () => (await axe.run(document, {
      runOnly: {type:"tag", values:["wcag2a","wcag2aa","wcag21a","wcag21aa","wcag22aa"]},
    })).violations.map(v => [v.id,v.nodes.map(n => [n.target, n.failureSummary])]));
    if (violations.length) errors.push([width, state, violations]);
  }
  const motionState = () => page.evaluate(() =>
    ["::before","::after"].map(pseudo => {
      const style = getComputedStyle(document.querySelector(".wave"),pseudo);
      return style.animationName === "none" ? "none" : style.animationPlayState;
    }));
  const focusIs = locator => locator.evaluate(el => el === document.activeElement);
  await page.goto(url);
  await page.evaluate(() => document.fonts.ready);
  await theme("dark");
  assert(await option("System").isChecked());
  assert(!assets.some(a => /light|code|search/.test(a)), "Extra gallery assets loaded initially");
  assert.deepEqual(await motionState(), ["running","running"]);
  await accessibility("dark");
  await page.emulateMedia({ colorScheme: "light" });
  await theme("light");
  await option("Dark").check();
  await theme("dark");
  await page.reload();
  await theme("dark");
  assert(await option("Dark").isChecked());
  await page.emulateMedia({ colorScheme: "dark" });
  await option("Light").check();
  await theme("light");
  await page.reload();
  await theme("light");
  await accessibility("light");
  await link("See it in action").click();
  assert.equal(new URL(page.url()).hash,"#reading");
  await tab("Live preview").focus();
  await page.keyboard.press(width <= 960 ? "ArrowRight" : "ArrowDown");
  assert(await focusIs(tab("Find in a file")));
  assert.match(await page.locator(".demo-window img").getAttribute("src"), /search-light\.webp$/);
  await page.keyboard.press("End");
  assert(await focusIs(tab("Code and tables")));
  await theme("light");
  assert.match(await page.locator(".demo-window img").getAttribute("src"), /code-light\.webp$/);
  await link("Enlarge preview").focus();
  await page.keyboard.press("Enter");
  const modal = page.getByRole("dialog");
  await modal.waitFor();
  await accessibility("enlarged");
  await button("View at full size").focus();
  await page.keyboard.press("Enter");
  assert.equal(await button("View at full size").getAttribute("aria-pressed"), "true");
  assert(await button("View at full size").evaluate(e => e.scrollWidth > e.clientWidth));
  await page.keyboard.press("Escape");
  await modal.waitFor({state:"hidden"});
  assert(await focusIs(link("Enlarge preview")));
  await option("System").check();
  await theme("dark");
  await tab("Find in a file").click();
  await theme("dark");
  await page.locator(".demo-window").click();
  await modal.waitFor();
  await button("Close preview").click();
  await page.locator(".hero-window").click();
  await modal.waitFor();
  await page.emulateMedia({colorScheme:"light"});
  await theme("light");
  assert.match(await modal.locator("img").getAttribute("src"), /reader-light\.webp$/);
  await page.mouse.click(1,1);
  await modal.waitFor({state:"hidden"});
  await link("Download for Windows").click();
  assert.equal(new URL(page.url()).hash,"#download");
  const version = (await page.locator("#version").textContent()).match(/Version (\d+\.\d+\.\d+)/)[1];
  const setup = await link("Download Setup").getAttribute("href");
  const portable = await link("Download portable").getAttribute("href");
  assert(portable.endsWith("/vmd.exe") && portable.includes("/releases/download/v" + version));
  assert.equal(setup, portable.replace("vmd.exe","VolturaMarkdown-Setup-" + version + "-win-x64.exe"));
  for (const item of await page.locator("summary").all()) {
    await item.focus();
    await page.keyboard.press("Enter");
  }
  assert.equal(await page.locator("details[open]").count(), 5);
  await accessibility("help");
  await button("Pause background motion").click();
  assert.deepEqual(await motionState(), ["paused","paused"]);
  await page.reload();
  assert.deepEqual(await motionState(), ["paused","paused"]);
  await button("Resume background motion").click();
  assert.deepEqual(await motionState(), ["running","running"]);
  await page.close();
}

async function widths(browser, errors) {
  const page = await browser.newPage();
  await page.goto(url);
  await page.evaluate(() => document.fonts.ready);
  for (const width of [320, 350, 360, 361, 375, 390, 414, 445, 446, 480, 600, 620, 621,
    700, 768, 820, 821, 860, 900, 960, 961, 1024, 1100, 1199, 1200, 1280, 1440, 1536, 1920, 2560]) {
    await page.setViewportSize({width, height: 900});
    const bad = await page.evaluate(() => {
      const clipped = [];
      if (document.documentElement.scrollWidth > innerWidth) clipped.push("page");
      for (const el of document.querySelectorAll("h1, h1 span, h2, h3, .actions, .button, .brand, .themes, .features span, .action-link, summary, .footer nav")) {
        const rect = el.getBoundingClientRect();
        // An inline span has a bounding box but no CSS client width in Gecko.
        const overflow = el.clientWidth > 0 && el.scrollWidth > el.clientWidth + 1;
        if (rect.left < 0 || rect.right > innerWidth + .5 || overflow)
          clipped.push(el.className || el.textContent.trim());
      }
      const heading = document.querySelector("h1");
      if (heading.clientHeight > 2.1 * parseFloat(getComputedStyle(heading).lineHeight))
        clipped.push("title wraps");
      for (const el of document.querySelectorAll(".button,.top nav a,.action-link")) {
        const r = document.createRange();
        r.selectNodeContents(el);
        if (r.getBoundingClientRect().height > parseFloat(getComputedStyle(el).lineHeight) * 1.65)
          clipped.push("wrapped " + el.textContent.trim());
      }
      return clipped;
    });
    if (bad.length) errors.push([width, bad]);
  }
  await page.close();
}

async function fallback(browser) {
  const plain = await browser.newPage({javaScriptEnabled:false, viewport:{ width: 360, height: 740 }});
  await plain.goto(url);
  assert.equal(await plain.locator(".window img").count(), 2);
  assert.equal(await plain.locator(".themes").isVisible(), false);
  assert.equal(await plain.locator(".downloads a").count(), 2);
  await plain.locator("summary").first().click();
  assert(await plain.locator("details[open] p").first().isVisible());
  await plain.close();
  const blocked = await browser.newPage({colorScheme:"dark"});
  await blocked.addInitScript(() => Object.defineProperty(window,"localStorage", {
    get() { throw new DOMException("Blocked", "SecurityError"); },
  }));
  await blocked.goto(url);
  await blocked.getByRole("radio",{name:"Light"}).check();
  assert.equal(await blocked.locator("html").getAttribute("data-theme"), "light");
  await blocked.close();
}

(async () => {
  for (const engine of engines) {
    const browser = await playwright[engine].launch({headless:true});
    const errors = [];
    try {
      console.log(engine, browser.version());
      await widths(browser, errors);
      await fallback(browser);
      for (const width of [1536,390]) await inspect(browser, width, errors);
      if (!errors.length) console.log("Site checks passed on " + engine);
    } finally {
      await browser.close();
      if (errors.length) {
        console.error(JSON.stringify(errors,null,2));
        process.exitCode = 1;
      }
    }
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
