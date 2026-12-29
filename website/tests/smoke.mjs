import assert from 'node:assert/strict';
import { mkdir } from 'node:fs/promises';
import { resolve, sep } from 'node:path';
import { chromium } from 'playwright-core';

const dist = resolve('dist');
const output = process.env.ROUNDLY_SCREENSHOTS;
if (output) await mkdir(output, {recursive: true});
const browser = await chromium.launch({channel: process.env.ROUNDLY_BROWSER || 'chrome'});
try {
  const page = await browser.newPage({reducedMotion: 'reduce', hasTouch: true});
  const errors = [];
  page.on('pageerror', e => errors.push(e.message));
  page.on('console', message => { if (message.type() === 'error') errors.push(message.text()); });
  // Fulfill a nested static deployment from disk. No server or network access.
  await page.route('**/*', async route => {
    const url = new URL(route.request().url());
    const path = resolve(dist, url.pathname.slice('/roundly/'.length) || 'index.html');
    if (url.origin !== 'https://test.invalid' || !url.pathname.startsWith('/roundly/') || !path.startsWith(dist + sep)) {
      errors.push(url.href);
      return route.abort();
    }
    try { await route.fulfill({path}); }
    catch { errors.push(path); await route.abort(); }
  });
  const capture = async (name, fullPage = false) => {
    if (output) await page.screenshot({path: resolve(output, name + '.png'), fullPage, animations:'disabled'});
  };
  await page.goto('https://test.invalid/roundly/');
  await page.waitForFunction(() => window.__ROUNDLY_DEMO__);
  assert.equal(await page.locator('html').getAttribute('lang'), 'en');
  for (const locale of ['en','ru']) {
    await page.evaluate(locale => window.__ROUNDLY_DEMO__.setLocale(locale), locale);
    await page.waitForFunction(locale => document.documentElement.lang === locale, locale);
    await page.evaluate(async () => {
      for (const img of document.images) img.loading = 'eager';
      await Promise.all([...document.images].map(img => img.decode()));
      await document.fonts.ready;
    });
    for (const width of [1440,1280,1024,940,768,760,581,480,390,360]) {
      await page.setViewportSize({width,height:width < 700 ? 844 : 960});
      const overflow = await page.evaluate(() => ({
        document: document.documentElement.scrollWidth - innerWidth,
        controls: [...document.querySelectorAll('header,.materials,.controls,.shapes,.quick,.gallery-tabs')].filter(el => el.scrollWidth > el.clientWidth + 1).map(el => el.className || el.tagName),
      }));
      assert.deepEqual(overflow, {document:0,controls:[]}, locale + ' ' + width + ' ' + JSON.stringify(overflow));
      if ([1440,390,360].includes(width)) await capture(locale + width);
      if (width === 1440 || width === 360) await capture(locale+width+'-all',true);
    }
    console.log(locale + ': 10 widths, no horizontal overflow');
  }
  await page.reload();
  await page.waitForFunction(() => document.documentElement.lang === 'ru');
  await page.locator('.language button').first().click();
  await page.waitForFunction(() => localStorage.getItem('roundly.locale') === 'en');
  await page.locator('.menu').tap();
  assert.ok(await page.locator('nav').isVisible());
  await page.keyboard.press('Escape');
  assert.ok(!await page.locator('nav').isVisible());
  for (const [width,height] of [[1366,768],[1440,900],[1920,1080]]) {
    await page.setViewportSize({width,height});
    const bar = await page.locator('.preview').boundingBox();
    assert.ok(bar.y + bar.height <= height, 'Taskbar below first screen at ' + width);
    await capture('laptop'+width);
  }
  for (const width of [360,1440]) {
    await page.setViewportSize({width,height:960});
    for (const shape of ['islands','capsule','circles','full']) {
      await page.evaluate(patch => window.__ROUNDLY_DEMO__.setDemoState(patch), {shape});
      await page.waitForSelector('.preview[data-shape="'+shape+'"]');
      const ok = await page.evaluate(() => {
        const stage = document.querySelector('.desktop').getBoundingClientRect();
        const rects = [...document.querySelectorAll('.preview .start,.preview .apps,.preview .tray')].map(el => el.getBoundingClientRect());
        return rects.every((r,i) => r.left >= stage.left && r.right <= stage.right && (!i || rects[i-1].right <= r.left+.1));
      });
      assert.ok(ok, JSON.stringify({shape,width}));
      await capture(shape+width);
    }
  }
  const state = () => page.evaluate(() => window.__ROUNDLY_DEMO__.getDemoState());
  await page.evaluate(() => window.__ROUNDLY_DEMO__.reset());
  const stage = await page.locator('.desktop').boundingBox();
  const beam = () => page.locator('.preview .apps > .lens').evaluate(el => el.style.getPropertyValue('--beam'));
  await page.mouse.move(stage.x+100, stage.y+95);
  assert.equal(await beam(), '');
  await page.emulateMedia({reducedMotion:'no-preference'});
  await page.waitForFunction(() => matchMedia('(prefers-reduced-motion: no-preference)').matches);
  await page.mouse.move(stage.x+200, stage.y+95, {steps: 6});
  await page.waitForFunction(() => document.querySelector('.preview .apps > .lens').style.getPropertyValue('--beam'), null, {timeout:3000});
  await page.mouse.move(0,0);
  assert.equal(await beam(), '');
  await page.emulateMedia({reducedMotion:'reduce'});
  for (const [i,id] of ['twilight','terraces','coral','dunes'].entries()) {
    await page.locator('.swatches button').nth(i).click();
    assert.equal((await state()).backdrop, id);
    assert.equal(await page.locator('.shown').count(), 2);
    await page.evaluate(() => window.__ROUNDLY_DEMO__.setDemoState({adaptive:true}));
    console.log(id, await page.locator('.preview').evaluate(el => el.style.getPropertyValue('--pigment')));
    await capture(id);
  }
  await page.evaluate(() => window.__ROUNDLY_DEMO__.setBackdrop('coral'));
  const appearances = new Set();
  for (const [i,id] of ['liquid','frosted','mica','solid'].entries()) {
    await page.locator('.materials button').nth(i).click();
    assert.equal((await state()).material,id);
    const hasInput = await page.locator('.quick input').count();
    const hasNote = await page.locator('.quick .material-note').count();
    if (id === 'mica' || id === 'solid') {
      assert.equal(hasInput, 0, id + ' should hide range slider');
      assert.equal(hasNote, 1, id + ' should show material info note');
    } else {
      assert.equal(hasInput, 1, id + ' should show contextual slider');
    }
    appearances.add(await page.locator('.preview .apps > .lens').evaluate(el => getComputedStyle(el).backgroundImage));
    await capture(id);
  }
  assert.equal(appearances.size, 4);
  await page.locator('.materials button').nth(1).click();
  await page.locator('.quick input').press('End');
  assert.equal((await state()).density, 100);
  const frostedMax = await page.locator('.preview .apps > .lens').evaluate(el => getComputedStyle(el).backdropFilter);
  assert.ok(frostedMax.includes('blur(24px)'), 'frosted@100 should use 24px: ' + frostedMax);
  await page.locator('.quick input').press('Home');
  assert.equal((await state()).density, 0);
  const frostedMin = await page.locator('.preview .apps > .lens').evaluate(el => getComputedStyle(el).backdropFilter);
  assert.ok(frostedMin.includes('blur(6px)'), 'frosted@0 should use 6px: ' + frostedMin);
  await page.locator('.materials button').nth(0).click();
  await page.locator('.quick input').press('Home');
  assert.equal((await state()).frost, 0);
  assert.equal((await state()).density, 0);
  for (const [idx, m] of [[2, 'mica'], [3, 'solid']]) {
    await page.locator('.materials button').nth(idx).click();
    await page.evaluate(() => window.__ROUNDLY_DEMO__.setDemoState({frost: 0, density: 0}));
    const low = await page.locator('.preview').evaluate(el =>
      ['.apps > .lens', '.tray > .lens'].map(sel => {
        const s = getComputedStyle(el.querySelector(sel));
        return s.backgroundImage + '|' + s.backdropFilter;
      })
    );
    await page.evaluate(() => window.__ROUNDLY_DEMO__.setDemoState({frost: 100, density: 100}));
    const high = await page.locator('.preview').evaluate(el =>
      ['.apps > .lens', '.tray > .lens'].map(sel => {
        const s = getComputedStyle(el.querySelector(sel));
        return s.backgroundImage + '|' + s.backdropFilter;
      })
    );
    assert.deepEqual(low, high, m + ' must stay invariant across frost/density');
  }
  await page.locator('.materials button').nth(0).click();
  const prevAdaptive = (await state()).adaptive;
  await page.locator('.quick button').first().click();
  assert.equal((await state()).adaptive, !prevAdaptive);
  const slider = page.locator('.compare input');
  await slider.press('Home');
  assert.equal(await slider.inputValue(),'0');
  await slider.scrollIntoViewIfNeeded();
  const box = await slider.boundingBox();
  await page.mouse.move(box.x+2,box.y+55);
  await page.mouse.down();
  await page.mouse.move(box.x+box.width*.72,box.y+55,{steps:5});
  await page.mouse.up();
  assert.ok(Math.abs(Number(await slider.inputValue())-72) < 2);
  await page.touchscreen.tap(box.x+box.width*.29,box.y+55);
  assert.ok(Math.abs(Number(await slider.inputValue())-29) < 2);
  for (const button of await page.locator('.rule-list button,.gallery-tabs button').all()) {
    await button.click();
    assert.equal(await button.getAttribute('aria-pressed'),'true');
  }
  assert.equal(await page.locator('details').count(),6);
  assert.equal(await page.locator('.credit-card').count(),6);
  assert.deepEqual(await page.locator('a').evaluateAll(anchors => anchors.filter(a => a.hash && !document.getElementById(a.hash.slice(1)) || a.getAttribute('href') === '#').map(a=>a.href)),[]);
  assert.deepEqual(errors,[]);
  console.log('PASS: v1.3 demo (4 materials x 4 shapes), gallery, priority states, model credits, comparison, links, media and runtime');
} finally {
  await browser.close();
}
