import { useCallback, useEffect, useRef, useState } from 'react';

export type Locale = 'en' | 'ru';
export const photos = {
  twilight: 'twilight-mountains',
  terraces: 'green-terraces',
  coral: 'coral-dusk',
  dunes: 'desert-dunes',
};
export type Backdrop = keyof typeof photos;
export const backdrops = Object.keys(photos) as Backdrop[];
export const materials = ['liquid', 'frosted', 'mica', 'solid'] as const;
export const shapes = ['islands', 'capsule', 'circles', 'full'] as const;
export const materialNames: Record<Locale, Record<typeof materials[number], string>> = {
  en: {liquid: 'Liquid Glass', frosted: 'Frosted', mica: 'Mica', solid: 'Solid'},
  ru: {liquid: 'Жидкое стекло', frosted: 'Матовое стекло', mica: 'Mica', solid: 'Сплошной'},
};
export const shapeNames: Record<Locale, Record<typeof shapes[number], string>> = {
  en: {islands: 'Islands', capsule: 'Floating Bar', circles: 'Circles', full: 'Docked'},
  ru: {islands: 'Островки', capsule: 'Плавающая полоса', circles: 'Круги', full: 'Во всю ширину'},
};
export const photoUrl = (id: Backdrop) => './backdrops/' + photos[id] + '.jpg';
export const logo = './brand/StoreAppIcon300x300.png';

export interface Demo {
  shape: typeof shapes[number];
  material: typeof materials[number];
  backdrop: Backdrop;
  adaptive: boolean;
  frost: number;
  density: number;
}
export const initial: Demo = {
  shape: 'islands', material: 'liquid', backdrop: 'twilight',
  adaptive: false, frost: 35, density: 55,
};
interface Bridge {
  setDemoState: (patch: Partial<Demo>) => void;
  getDemoState: () => Demo;
  setLocale: (locale: Locale) => void;
  setBackdrop: (backdrop: Backdrop) => void;
  reset: () => void;
}
declare global {
  interface Window { __ROUNDLY_DEMO__?: Bridge }
}
const key = 'roundly.locale';
export function useDemo() {
  const [locale, setLocale] = useState<Locale>(() => {
    try { return localStorage.getItem(key) === 'ru' ? 'ru' : 'en'; }
    catch { return 'en'; }
  });
  const [demo, setDemo] = useState(initial);
  const current = useRef(demo);
  const update = useCallback((patch: Partial<Demo>) => {
    const next = {...current.current, ...patch};
    next.frost = Number.isFinite(next.frost) ? Math.min(100, Math.max(0, Math.round(next.frost))) : current.current.frost;
    next.density = Number.isFinite(next.density) ? Math.min(100, Math.max(0, Math.round(next.density))) : current.current.density;
    if (!materials.includes(next.material) || !shapes.includes(next.shape) || !backdrops.includes(next.backdrop)) return;
    current.current = next;
    setDemo(next);
  }, []);
  useEffect(() => {
    document.documentElement.lang = locale;
    document.title = locale === 'ru' ? 'Roundly 1.3 · Жидкое стекло для панели задач Windows 11' : 'Roundly 1.3 · Liquid Glass for the Windows 11 taskbar';
    try { localStorage.setItem(key, locale); } catch { /* Storage is optional. */ }
  }, [locale]);
  useEffect(() => {
    window.__ROUNDLY_DEMO__ = {
      setDemoState: update, getDemoState: () => ({...current.current}),
      setLocale, setBackdrop: backdrop => update({backdrop}),
      reset: () => update(initial),
    };
    return () => { delete window.__ROUNDLY_DEMO__; };
  }, [update]);
  return {demo, update, locale, setLocale};
}

// Use the most saturated, populous hue group, excluding nearly black pixels.
export function sampleTint(photo: HTMLImageElement) {
  const canvas = document.createElement('canvas');
  canvas.width = 48;
  canvas.height = 32;
  const context = canvas.getContext('2d');
  if (!context) return '128 128 128';
  context.drawImage(photo, 0, 0, 48, 32);
  const pixels = context.getImageData(0, 0, 48, 32).data;
  const groups = Array.from({length: 12}, () => ({r: 0, g: 0, b: 0, weight: 0}));
  for (let i = 0; i < pixels.length; i += 4) {
    const [r, g, b] = [pixels[i], pixels[i + 1], pixels[i + 2]];
    const chroma = Math.max(r,g,b) - Math.min(r,g,b);
    if (r + g + b < 140 || chroma < 10) continue;
    const hue = Math.atan2(Math.sqrt(3) * (g - b), 2 * r - g - b);
    const group = groups[(Math.round(hue * 6 / Math.PI) + 12) % 12];
    group.weight += chroma;
    group.r += r * chroma;
    group.g += g * chroma;
    group.b += b * chroma;
  }
  const {r,g,b,weight} = groups.sort((a,b) => b.weight - a.weight)[0];
  return weight ? [r,g,b].map(v => Math.round(v / weight)).join(' ') : '128 128 128';
}
