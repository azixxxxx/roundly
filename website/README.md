# Roundly website

This is a static React site. Run commands from `website/` with pnpm, Node.js and Chrome installed.

```powershell
pnpm.cmd install --frozen-lockfile
pnpm.cmd dev
```

Build and check the production output separately.

```powershell
pnpm.cmd build
node tests/smoke.mjs
```

The smoke test uses Playwright Core and serves files directly from `dist/` through a request interceptor. It checks nested hosting, desktop and touch input, responsive controls, both locales, motion preferences, local images, presets, links and runtime errors. Set `ROUNDLY_BROWSER=msedge` to test Edge or set `ROUNDLY_SCREENSHOTS` to a local output directory for captures. The pnpm workspace disables the esbuild postinstall script and relies on its platform-specific optional dependency.

## Interactive preview

The browser simulates the native taskbar with CSS, inline SVG and pointer events. A small offscreen 2D canvas reads each local photo once for its dominant hue. The preview has no access to Explorer or native settings. The seven rules use the native priority order and illustrate optional overrides. The performance figures refer to the native x64 tests.

The console API is available as `window.__ROUNDLY_DEMO__` after the app mounts.

```js
const demo = window.__ROUNDLY_DEMO__;
demo.setLocale('ru');
demo.setBackdrop('coral');
demo.setDemoState({shape:'circles', material:'acrylic', compact:true, adaptive:true, frost:65, density:80});
demo.getDemoState();
demo.reset();
```

- Materials include `liquid`, `mica`, `micaAlt`, `acrylic` and `blur`.
- Shapes include `islands`, `capsule`, `circles` and `full`.
- Backdrops include `twilight`, `terraces`, `coral` and `dunes`.
- Frost (Liquid Glass) and Density (Acrylic / Blur) are integers from 0 to 100. Reset restores the preview defaults. The selected language persists independently in `roundly.locale` and defaults to `en`.
- For deterministic captures emulate reduced motion and wait for `document.fonts.ready` and image decoding.

## Release status

The site targets `v1.2.0.0`. Release and portable download destinations are configured in [links.ts](src/config/links.ts) for GitHub Releases. The winget package `azixxxxx.Roundly` follows moderation. Support destinations remain null until agreed. The [repository license](../LICENSE) is GNU GPL v3.0.

Fonts, screenshots and [photography](public/backdrops/CREDITS.txt) are local. Vite emits relative paths for hosting under a subdirectory.
