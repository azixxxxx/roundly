import { useEffect, useRef, type CSSProperties } from 'react';
import { BatteryFull, ChevronUp, Volume2, Wifi } from 'lucide-react';
import { logo, type Demo } from './demo';

export function OpticalDefs() {
  return <svg className="definitions" width="0" height="0" aria-hidden="true">
    <defs>
      <filter id="grain" x="0%" y="0%" width="100%" height="100%">
        <feTurbulence type="fractalNoise" baseFrequency=".87" numOctaves="3" stitchTiles="stitch"/>
        <feColorMatrix type="saturate" values="0"/>
      </filter>
      <filter id="rim" x="-10%" y="-30%" width="120%" height="160%">
        <feTurbulence type="fractalNoise" baseFrequency=".013 .045" numOctaves="2" result="wave"/>
        <feDisplacementMap in="SourceGraphic" in2="wave" scale="3" xChannelSelector="R" yChannelSelector="G"/>
      </filter>
      {[
        ['start', '#58c0ff', '#0070e8'], ['folder', '#ffec9c', '#ffc332'],
        ['wave', '#36cbb6', '#0862c9'], ['leaf', '#78ed88', '#09a2bf'],
        ['bag', '#fbfdff', '#bacada'], ['sky', '#a8ddff', '#297aea'],
      ].map(([id, top, bottom]) => <linearGradient key={id} id={id} x2=".5" y2="1">
        <stop stopColor={top}/><stop offset="1" stopColor={bottom}/>
      </linearGradient>)}
      <symbol id="windows" viewBox="0 0 32 32">
        <path fill="url(#start)" d="M2 2h13v13H2zm15 0h13v13H17zM2 17h13v13H2zm15 0h13v13H17z"/>
      </symbol>
      <symbol id="explorer" viewBox="0 0 32 32">
        <path fill="#f3ab1c" d="M1 6q0-2 2-2h10l3 3h13q2 0 2 2v17H1z"/>
        <rect x="3" y="9" width="26" height="13" rx="1" fill="#f9ffff"/>
        <path fill="url(#folder)" d="M1 12h13l3-2h14v16q0 2-2 2H3q-2 0-2-2z"/>
        <path fill="#1675ca" d="M6 22h20v4q0 3-3 3H9q-3 0-3-3z"/>
        <path fill="#195696" d="M13 24h6v2h-6z"/>
      </symbol>
      <symbol id="browser" viewBox="0 0 32 32">
        <path fill="#1550a1" d="M30 21C24 36 2 32 2 16Q6 6 17 10C7 17 19 25 30 21"/>
        <path fill="url(#wave)" d="M1 17C1 7 11 2 19 5l4 9C10 9 5 25 19 31 8 33 1 25 1 17"/>
        <path fill="url(#leaf)" d="M1 16C2-3 30-4 31 14 31 22 17 22 17 16 24 11 9 3 1 16"/>
      </symbol>
      <symbol id="store" viewBox="0 0 32 32">
        <rect x="10" y="2" width="12" height="12" rx="4" fill="none" stroke="#f5f5f2" strokeWidth="2"/>
        <rect x="3" y="7" width="26" height="23" rx="4" fill="url(#bag)"/>
        {['#ef532b','#88bc29','#259cdf','#ffb523'].map((color,i) =>
          <rect key={color} fill={color} x={9.5+7*(i%2)} y={12+7*Math.floor(i/2)} width="6" height="6"/>)}
      </symbol>
      <symbol id="photos" viewBox="0 0 32 32">
        <rect x="2" y="3" width="28" height="26" rx="5" fill="url(#sky)"/>
        <circle cx="21" cy="10" r="3" fill="white"/>
        <path d="M2 24L11 12 25 29H7Q2 29 2 24" fill="#0b57bf"/>
        <path d="M9 29L22 15 30 23Q30 29 25 29Z" fill="#53d6c6"/>
      </symbol>
      <symbol id="terminal" viewBox="0 0 32 32">
        <rect x="1" y="4" width="30" height="24" rx="4" fill="#1c1c20" stroke="#888" strokeWidth=".8"/>
        <path d="M7 10l6 6-6 6m8 0h8" stroke="white" fill="none" strokeWidth="2"/>
      </symbol>
    </defs>
  </svg>;
}

function Lens() {
  return <div className="lens"><i/><b/></div>;
}

function useRimLight(enabled: boolean) {
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    const bar = ref.current;
    const stage = bar?.closest<HTMLElement>('.desktop');
    if (!bar || !stage || !enabled) return;
    const motion = matchMedia('(prefers-reduced-motion: no-preference)');
    const surfaces = Array.from(bar.querySelectorAll<HTMLElement>('.lens'));
    let frame = 0, last = 0, target = 0, x = 0;
    function tick(time: number) {
      x += (target - x) * (1 - Math.exp(-Math.max(0, time - last) / 110));
      last = time;
      const left = surfaces.map(el => el.getBoundingClientRect().left);
      surfaces.forEach((el, i) => el.style.setProperty('--beam', (x - left[i]) + 'px'));
      frame = Math.abs(target - x) > .3 ? requestAnimationFrame(tick) : 0;
    }
    function move(event: PointerEvent) {
      if (!motion.matches || event.pointerType === 'touch') return;
      target = event.clientX;
      if (!frame) {
        last = performance.now();
        if (!x) x = innerWidth / 2;
        frame = requestAnimationFrame(tick);
      }
    }
    function reset() {
      cancelAnimationFrame(frame);
      frame = x = 0;
      surfaces.forEach(el => el.style.removeProperty('--beam'));
    }
    stage.addEventListener('pointermove', move);
    stage.addEventListener('pointerleave', reset);
    motion.addEventListener('change', reset);
    return () => {
      reset();
      stage.removeEventListener('pointermove', move);
      stage.removeEventListener('pointerleave', reset);
      motion.removeEventListener('change', reset);
    };
  }, [enabled]);
  return ref;
}

export function Taskbar({demo, mode = 'preview', tint}: {
  demo: Demo; mode?: 'preview' | 'stock' | 'clear' | 'static'; tint?: string;
}) {
  const {compact, shape, material, frost, density, adaptive} = demo;
  const ref = useRimLight(mode === 'preview');
  const style = {'--f': frost / 100, '--d': density / 100, '--pigment': adaptive && tint ? tint : '220 220 222'} as CSSProperties;
  return <div aria-hidden="true" ref={ref} style={style} className={'taskbar ' + mode}
    data-shape={shape} data-material={material} data-compact={compact} data-adaptive={adaptive}>
    <div className="cluster">
      <Lens/>
      <div className="start"><Lens/><svg><use href="#windows"/></svg></div>
      <div className="apps">
        <Lens/>
        {['explorer','browser','store','photos','terminal','roundly'].map(id =>
          <div className={'tile ' + id} key={id}>
            <Lens/>
            {id === 'roundly' ? <img alt="" src={logo}/> : <svg><use href={'#'+id}/></svg>}
          </div>)}
      </div>
      <div className="tray">
        <Lens/><ChevronUp/><span>ENG</span><Wifi/><Volume2/><BatteryFull/><time>12:44</time>
      </div>
    </div>
  </div>;
}
