import { useState, type CSSProperties } from 'react';
import { ArrowDown, Download, Menu, RotateCcw, X } from 'lucide-react';
import { backdrops, initial, materialNames, materials, photoUrl, sampleTint, shapeNames, shapes, useDemo, type Backdrop, type Locale } from './demo';
import { OpticalDefs, Taskbar } from './Taskbar';
import { Brand, Comparison, Behavior, Settings, Distribution, Footer } from './Sections';
import { ROUNDLY_LINKS as links } from './config/links';

const hasRelease = Boolean(links.download || links.githubRelease);

function Navigation({locale, setLocale}: Pick<ReturnType<typeof useDemo>, 'locale' | 'setLocale'>) {
  const [open, setOpen] = useState(false);
  const ru = locale === 'ru';
  return <header onKeyDown={e => { if (e.key === 'Escape') setOpen(false); }}
    onBlur={e => { if (!e.currentTarget.contains(e.relatedTarget)) setOpen(false); }}>
    <Brand/>
    <nav id="navigation" className={open ? 'open' : ''} onClick={() => setOpen(false)}>
      <a href="#optics">{ru ? 'Оптика' : 'Optics'}</a>
      <a href="#behavior">{ru ? 'Автоматика' : 'Automation'}</a>
      <a href="#settings">{ru ? 'Настройки' : 'Settings'}</a>
      <a href="#models">{ru ? 'Модели' : 'Models'}</a>
      <a href="#faq">FAQ</a>
    </nav>
    <div className="language">
      {(['en','ru'] as const).map(lang => <button key={lang} aria-pressed={lang === locale}
        onClick={() => setLocale(lang)}>{lang.toUpperCase()}</button>)}
    </div>
    <a className="button" href="#download" onClick={() => setOpen(false)}>
      {hasRelease ? (ru ? 'Скачать' : 'Download') : (ru ? 'Статус' : 'Status')}
      {hasRelease && <Download size={14}/>}
    </a>
    <button className="menu" aria-label={ru ? 'Меню' : 'Menu'} aria-controls="navigation" aria-expanded={open} onClick={() => setOpen(!open)}>
      {open ? <X size={18}/> : <Menu size={18}/>}
    </button>
  </header>;
}

function Landscape({active, onSample}: {active: Backdrop; onSample?: (id: Backdrop, rgb: string) => void}) {
  return <div className="landscape" aria-hidden="true">{backdrops.map(id =>
    <img key={id} alt="" src={photoUrl(id)} data-id={id} className={active === id ? 'shown' : ''}
      fetchPriority={id === 'twilight' ? 'high' : 'auto'}
      onLoad={onSample && (e => onSample(id, sampleTint(e.currentTarget)))}/>)}</div>;
}

const diagrams = {
  islands: [[1,6], [9,13], [24,7]],
  capsule: [[1,30]],
  circles: [[1,9], [11.5,9], [22,9]],
  full: [[0,32]],
};

function Controls({locale, demo, update}: Pick<ReturnType<typeof useDemo>, 'locale' | 'demo' | 'update'>) {
  const ru = locale === 'ru';
  const hasSlider = demo.material === 'liquid' || demo.material === 'frosted';
  const isLiquid = demo.material === 'liquid';
  const sliderValue = isLiquid ? demo.frost : demo.density;
  const sliderLabel = isLiquid
    ? (ru ? 'Матовость' : 'Frost')
    : (ru ? 'Плотность' : 'Density');
  const materialNote = demo.material === 'mica'
    ? (ru ? 'Оттенок обоев · мягкий матовый' : 'Desktop tint · fixed matte')
    : (ru ? 'Непрозрачное покрытие · максимум контраста' : 'Opaque surface · high contrast');
  return <div className="controls">
    <div className="shapes" role="group" aria-label={ru ? 'Форма' : 'Shape'}>
      {shapes.map(shape => {
        const name = shapeNames[locale][shape];
        return <button key={shape} aria-label={name} title={name} aria-pressed={demo.shape === shape} onClick={() => update({shape})}>
          <svg width="32" height="12" viewBox="0 0 32 12" aria-hidden="true">
            {diagrams[shape].map(([x,width]) => <rect key={x} x={x} y="1.5" width={width} height="9" rx={shape === 'full' ? 0 : 5} fill="currentColor"/>)}
          </svg><span>{name}</span>
        </button>;
      })}
    </div>
    <div className="quick">
      <button role="switch" aria-checked={demo.adaptive} onClick={() => update({adaptive: !demo.adaptive})}>
        <i/>{ru ? 'Адаптивный цвет' : 'Adaptive Tint'}
      </button>
      {hasSlider
        ? <label>{sliderLabel}
            <input aria-label={sliderLabel} type="range" min="0" max="100" value={sliderValue}
              style={{'--value': sliderValue + '%'} as CSSProperties}
              onChange={event => update(isLiquid ? {frost: event.target.valueAsNumber} : {density: event.target.valueAsNumber})}/>
            <output>{sliderValue}%</output>
          </label>
        : <span className="material-note">{materialNote}</span>}
    </div>
  </div>;
}

const wallpaperNames = {
  en: ['Twilight','Terraces','Coral dusk','Dunes'],
  ru: ['Сумерки','Террасы','Закат','Дюны'],
};

function Hero({locale, demo, update, setLocale}: ReturnType<typeof useDemo>) {
  const ru = locale === 'ru';
  const [palette, setPalette] = useState<Partial<Record<Backdrop,string>>>({});
  return <section className="hero" id="top">
    <Landscape active={demo.backdrop}/>
    <Navigation locale={locale} setLocale={setLocale}/>
    <div className="intro">
      <h1>{ru ? 'Панель задач Windows' : 'Your Windows taskbar,'}<br/>
        <em>{ru ? 'из жидкого стекла.' : 'in liquid glass.'}</em>
      </h1>
      <p>{ru ? 'Четыре чистых материала, четыре формы на любом крае экрана, живые обои и экономный режим для ноутбуков.' :
        'Four clean materials, four native shapes on any screen edge, live wallpaper refraction, and laptop Battery Saver.'}</p>
      <div className="actions">
        <a className="button" href="#download">
          {hasRelease
            ? <><Download size={16}/>{ru ? 'Скачать v1.3.0.0' : 'Download v1.3.0.0'}</>
            : <>{ru ? 'Статус выпуска' : 'Release status'}<span>·</span>v1.3.0.0</>}
        </a>
        <a className="subtle" href="#optics">{ru ? 'Изучить оптику' : 'Explore optics'}<ArrowDown size={16}/></a>
      </div>
    </div>
    <div className="instrument wrap" id="optics">
      <div className="materials" role="group" aria-label={ru ? 'Материал' : 'Material'}>
        {materials.map(material => <button key={material} aria-pressed={demo.material === material}
          onClick={() => update({material})}>
          <i className={material}/>{materialNames[locale][material]}
        </button>)}
      </div>
      <div className="console">
        <div className="desktop" role="group" aria-label={ru ? 'Предпросмотр панели задач' : 'Taskbar preview'}>
          <Landscape active={demo.backdrop} onSample={(id, color) => setPalette(old => ({...old, [id]: color}))}/>
          <div className="stage-head">
            <div className="stage-label"><svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true">
              <path fill="currentColor" d="M0 0h6.5v6.5H0zM7.5 0H14v6.5H7.5zM0 7.5h6.5V14H0zm7.5 0H14V14H7.5z"/>
            </svg>Windows 11 · {ru ? 'Все 4 края' : 'All 4 Edges'}</div>
            <div className="swatches" role="group" aria-label={ru ? 'Обои' : 'Wallpaper'}>
              {backdrops.map((backdrop,i) => <button key={backdrop} aria-label={wallpaperNames[locale][i]}
                title={wallpaperNames[locale][i]} aria-pressed={backdrop === demo.backdrop} onClick={() => update({backdrop})}>
                <img alt="" src={photoUrl(backdrop)}/>
              </button>)}
              <button aria-label={ru ? 'Сбросить' : 'Reset'} onClick={() => update(initial)}><RotateCcw size={15}/></button>
            </div>
          </div>
          <Taskbar demo={demo} tint={palette[demo.backdrop]}/>
        </div>
        <Controls demo={demo} update={update} locale={locale}/>
      </div>
    </div>
  </section>;
}

export function App() {
  const state = useDemo();
  const locale: Locale = state.locale;
  return <>
    <OpticalDefs/>
    <main>
      <Hero {...state}/>
      <Comparison locale={locale}/>
      <Behavior locale={locale}/>
      <Settings locale={locale}/>
      <Distribution locale={locale}/>
    </main>
    <Footer locale={locale}/>
  </>;
}
