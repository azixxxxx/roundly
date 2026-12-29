import { useState, type CSSProperties } from 'react';
import { ArrowDown, ArrowUpRight, Check, ChevronRight, ChevronsLeftRight, Cpu, Layers, Maximize2, Plus, Radio, ZoomIn } from 'lucide-react';
import { initial, logo, materialNames, photoUrl, shapeNames, type Demo, type Locale } from './demo';
import { Taskbar } from './Taskbar';
import { ROUNDLY_LINKS as links } from './config/links';

type Props = { locale: Locale };

export function Brand() {
  return <a className="brand" href="#top"><img src={logo} alt="" width="29" height="29"/>Roundly</a>;
}

export function Comparison({locale}: Props) {
  const ru = locale === 'ru';
  const [split, setSplit] = useState(49);
  return <section className="wrap proof" id="compare">
    <div className="architecture">
      <div><Cpu/><h3>{ru ? 'Нативный рендеринг' : 'Native rendering'}</h3><p>C++/WinRT · D3D11 · DirectComposition</p></div>
      <div><Radio/><h3>{ru ? 'Реакция на события' : 'Event-driven updates'}</h3><p>{ru ? 'WinEvent без опроса по таймеру' : 'WinEvent hooks without polling'}</p></div>
      <div><Layers/><h3>{ru ? 'Оптика стекла' : 'Glass optics'}</h3><p>{ru ? 'Блик Френеля в каждом пикселе грани' : 'Per-pixel Fresnel highlights along the rim'}</p></div>
    </div>
    <div className="heading">
      <h2>{ru ? 'Те же приложения.' : 'The same apps.'}<br/><span>{ru ? 'Другая панель.' : 'A different edge.'}</span></h2>
      <p>{ru ? 'Потяните разделитель и сравните стандартную панель Windows 11 с островками Liquid Glass.' :
        'Drag the divider to compare the Windows 11 taskbar with floating Liquid Glass islands.'}</p>
    </div>
    <div className="compare" style={{'--split': split+'%'} as CSSProperties}>
      <div className="slice"><Taskbar demo={{...initial, shape:'full'}} mode="stock"/></div>
      <div className="slice"><Taskbar demo={initial} mode="static"/></div>
      <span>{ru ? 'Стандартная' : 'Stock Win11'}</span><span>Roundly Liquid Glass</span>
      <input type="range" min="0" max="100" value={split} aria-label={ru ? 'Доля стандартной панели' : 'Stock taskbar share'}
        aria-valuetext={split + '% Windows, ' + (100-split) + '% Roundly'} onChange={event => setSplit(event.target.valueAsNumber)}/>
      <div className="divider"><ChevronsLeftRight size={20}/></div>
    </div>
  </section>;
}

type Rule = { id: string; label: [string, string]; trigger: [string, string]; material: Demo['material'] | 'clear'; shape: Demo['shape'] };
const rules: Rule[] = [
  {id:'FullscreenApp', label:['Fullscreen / Games', 'Полный экран / игра'], trigger:['Highest priority when a game or fullscreen app runs. Automatically pauses live glass and WGC capture for zero FPS loss.', 'Высший приоритет в играх и полноэкранных приложениях. Автоматически ставит стекло и захват живых обоев на паузу.'], material:'clear', shape:'islands'},
  {id:'BatterySaver', label:['Laptop Battery Saver', 'Экономия заряда'], trigger:['Matched when Windows Energy Saver is active on battery. Switches to lightweight Clear / T0 rendering automatically.', 'Срабатывает при включённой экономии заряда на ноутбуке. Автоматически переводит панель на лёгкий рендер.'], material:'clear', shape:'islands'},
  {id:'StartOpen', label:['Start Menu Open', 'Открыто меню «Пуск»'], trigger:['Active while the Start menu holds focus. Softens taskbar optics into a calm Mica capsule beneath the menu.', 'Активно, пока меню «Пуск» в фокусе. Переключает панель в мягкую капсулу Mica под меню.'], material:'mica', shape:'capsule'},
  {id:'SearchOpen', label:['Search Open', 'Открыт поиск'], trigger:['Active when Windows Search is open. Example override wraps each icon in Frosted glass medallions.', 'Активно при открытом поиске Windows. В этом примере под значками появляются круги из матового стекла.'], material:'frosted', shape:'circles'},
  {id:'MaximizedWindow', label:['Maximized Window', 'Развёрнутое окно'], trigger:['Matched when a window is maximized on the monitor. Smoothly docks full-width with flush screen-edge SDF.', 'Срабатывает при развёрнутом окне на мониторе. Плавно стыкует панель во всю ширину без угловых фасок.'], material:'liquid', shape:'full'},
  {id:'VisibleWindow', label:['Visible Window', 'Открытое окно'], trigger:['Active when a normal window overlaps the desktop. Anchors icons into a unified Floating Bar.', 'Активно при обычном окне на рабочем столе. Собирает значки в единую плавающую полосу.'], material:'frosted', shape:'capsule'},
  {id:'Desktop', label:['Desktop (Live Wallpapers)', 'Рабочий стол и живые обои'], trigger:['Baseline state with full Liquid Glass 2.1 optics and automatic borderless WGC sampling for Rastra, Wallpaper Engine & Lively.', 'Базовое состояние с полной оптикой Liquid Glass 2.1 и автоподдержкой живых обоев (Rastra, Wallpaper Engine, Lively).'], material:'liquid', shape:'islands'},
];

export function Behavior({locale}: Props) {
  const [index, select] = useState(0);
  const ru = locale === 'ru';
  const {id, trigger, material, shape} = rules[index];
  return <section className="paper" id="behavior"><div className="wrap block">
    <div className="heading">
      <h2>{ru ? 'Одна панель.' : 'One taskbar.'}<br/><em>{ru ? 'Семь состояний.' : 'Seven states.'}</em></h2>
      <p>{ru ? 'Roundly сначала выбирает высшее по приоритету активное состояние Windows, затем проверяет его правило. Если правило выключено, остаётся базовая настройка.' :
        'Roundly resolves the highest-priority active Windows state first, then applies its rule if enabled. A disabled rule keeps your base settings.'}</p>
    </div>
    <div className="rules">
      <div className="rule-list">{rules.map((rule,i) => <button key={rule.id} aria-pressed={i===index} onClick={() => select(i)}>
        <small>0{i+1}</small>{rule.label[ru ? 1 : 0]}<ChevronRight size={17}/></button>)}</div>
      <div className="rule-preview" aria-live="polite">
        <div className="simulation">
          <div className={'context ' + id}>
            {index === 0 && <Maximize2 size={26}/>}
            {index === 1 && <BatterySaverIcon/>}
            {index > 1 && index < 6 && <div className="window"><i/><i/><i/><span/></div>}
          </div>
          <Taskbar mode={material === 'clear' ? 'clear' : 'static'} demo={{...initial, shape, material: material === 'clear' ? 'liquid' : material}}/>
        </div>
        <div className="readout"><h3>{material === 'clear' ? 'Clear / T0' : materialNames[locale][material]} · {shapeNames[locale][shape]}</h3>
          <p>{trigger[ru ? 1 : 0]}</p></div>
      </div>
    </div>
  </div></section>;
}

function BatterySaverIcon() {
  return <svg width="37" height="22" viewBox="0 0 37 22" fill="none" stroke="currentColor" strokeWidth="2" aria-hidden="true">
    <rect x="1" y="1" width="30" height="20" rx="4"/><path d="M35 8v6M6 6h3v10H6Z"/>
  </svg>;
}

const shots = ['v13-appearance-liquid','v13-shapes-circles','v13-edges-vertical','v13-automation-battery'];
export function Settings({locale}: Props) {
  const ru = locale === 'ru';
  const [choice, choose] = useState<number>(0);
  const current = choice;
  const labels = ru ? ['Жидкое стекло','Круги','Вертикальный край','Автоматика · Батарея'] : ['Liquid Glass','Circles','Vertical Edge','Automation · Battery'];
  const src = './media/' + shots[current] + '.png';
  const metrics = [
    ['0.000%', ru ? 'CPU в статическом простое¹' : 'Static idle CPU¹'],
    ['0.197 ms', ru ? 'GPU средн. · 24 SDF¹' : 'GPU avg · 24 SDF¹'],
    ['<= 4 MB', ru ? 'Бюджет VRAM на полосу' : 'VRAM budget per strip'],
    ['0', ru ? 'Таймеров опроса' : 'Polling timers'],
    ['24H2+', 'Windows 11'],
    ['100%', ru ? 'Офлайн · без телеметрии' : 'Offline · zero telemetry'],
  ];
  const showcaseCards: { backdrop: 'terraces' | 'coral' | 'dunes'; material: Demo['material']; shape: Demo['shape']; caption: [string, string] }[] = [
    {backdrop:'terraces', material:'liquid', shape:'islands', caption:['Liquid Glass · Islands', 'Жидкое стекло · Островки']},
    {backdrop:'coral', material:'liquid', shape:'circles', caption:['Liquid Glass · Circles', 'Жидкое стекло · Круги']},
    {backdrop:'dunes', material:'frosted', shape:'capsule', caption:['Frosted · Floating Bar', 'Матовое стекло · Полоса']},
  ];
  return <section id="settings" className="light"><div className="wrap block">
    <div className="heading">
      <h2>{ru ? 'Настройте панель' : 'Make it yours'}<br/><span>{ru ? 'до мелочей.' : 'down to the pixel.'}</span></h2>
      <p>{ru ? 'В приложении на WinUI 3 виден результат каждой правки. Закройте настройки, и редактор выгрузится из памяти.' :
        'Preview each change in the native WinUI 3 settings window. Close it and the editor unloads from memory.'}</p>
    </div>
    <div className="gallery">
      <div className="gallery-tabs">{labels.map((label,i) => <button key={i} aria-pressed={i===current} onClick={() => choose(i)}>{label}</button>)}</div>
      <a href={src} target="_blank" rel="noreferrer" className="screen">
        <img loading="lazy" width="1164" height="811" src={src} alt={'Roundly · WinUI 3 · ' + labels[current]}/>
        <ZoomIn size={18}/>
      </a>
    </div>
    <div className="closeups">
      {showcaseCards.map((card) => (
        <div key={card.caption[0]} className="closeup-card" style={{backgroundImage:'linear-gradient(#0808091a,#08080952),url('+photoUrl(card.backdrop)+')'}}>
          <Taskbar mode="static" demo={{...initial, backdrop:card.backdrop, material:card.material, shape:card.shape, adaptive:card.backdrop !== 'terraces'}}/>
          <span>{card.caption[ru ? 1 : 0]}</span>
        </div>
      ))}
    </div>
    <div className="metrics">{metrics.map(([value,caption]) => <div key={value}><strong>{value}</strong><span>{caption}</span></div>)}</div>
    <small className="note">{ru ? '¹ Изолированные тесты x64. CPU указан в долях одного ядра. Результаты зависят от оборудования.' :
      '¹ Isolated x64 tests. CPU is measured against a single core. Results vary by hardware.'}</small>
  </div></section>;
}

const faq = {
  en: [
    ['Why might SmartScreen show a warning?', 'Windows may not recognize a new download. Check the source and compare the file hash with the published release checksum before running it.'],
    ['How does Roundly interact with Explorer?', 'Roundly applies reversible changes to the taskbar through XAML Diagnostics. A watchdog can enter Safe Mode after repeated startup failures. Reset Taskbar restores the original styling.'],
    ['What is the performance impact?', 'In isolated x64 release tests, static idle CPU is 0.000% (zero polling timers) and average 24-SDF Liquid Glass GPU time is 0.197 ms (0.224 ms p95) at 2880x96. Results vary by hardware, wallpaper, and material.'],
    ['Which versions of Windows are supported?', 'Windows 11 24H2 or newer, starting at build 26100. On unfamiliar builds, Roundly checks the taskbar structure before enabling effects.'],
    ['How do I restore the taskbar and uninstall?', 'Use Reset Taskbar in Roundly, then exit from the tray. Disable launch at sign-in if enabled. For a portable copy, remove the extracted app folder.'],
    ['When and how will Roundly be released?', 'Roundly v1.3.0.0 is available on GitHub Releases. The winget package azixxxxx.Roundly follows moderation. Roundly is licensed under GPL-3.0.'],
  ],
  ru: [
    ['Почему SmartScreen может показать предупреждение?', 'Windows может не распознать новый файл. Перед запуском проверьте источник и сверьте хеш файла с контрольной суммой релиза.'],
    ['Как Roundly взаимодействует с Проводником?', 'Roundly применяет обратимые изменения через XAML Diagnostics. При повторных сбоях запуска предусмотрен безопасный режим. Команда сброса возвращает стандартное оформление панели.'],
    ['Какова нагрузка на систему?', 'В изолированном релизном тесте x64 нагрузка CPU в статическом простое составила 0,000% (без таймеров опроса), а среднее время GPU на кадр 24-SDF Liquid Glass — 0,197 мс (p95 0,224 мс) при 2880x96. Результат зависит от оборудования, обоев и материала.'],
    ['Какие версии Windows поддерживаются?', 'Windows 11 24H2 и новее, начиная со сборки 26100. На незнакомых сборках Roundly проверяет структуру панели перед включением эффектов.'],
    ['Как восстановить панель и удалить Roundly?', 'Сбросьте панель задач в настройках Roundly. Отключите автозапуск, если он включён, и закройте приложение через трей. Для портативной версии удалите папку с распакованными файлами.'],
    ['Когда и как выйдет Roundly?', 'Roundly v1.3.0.0 доступен на GitHub Releases. Пакет winget azixxxxx.Roundly появится после модерации. Roundly распространяется под лицензией GPL-3.0.'],
  ],
};

const modelCredits: { name: string; tag: string; role: [string, string] }[] = [
  {name:'Google Gemini', tag:'Neon · Carbon · Helium', role:['Orchestration, HLSL Liquid Glass 2.1, Surface v2, WinUI 3 Workbench & 1h live QA', 'Оркестрация, HLSL Liquid Glass 2.1, Surface v2, интерфейс WinUI 3 и 1-часовой стресс-QA']},
  {name:'Anthropic Claude', tag:'Opus', role:['Architecture council, adversarial concurrency & WGC security reviews, GA sign-off', 'Архитектурный совет, аудит гонок и безопасности WGC, финальный релизный допуск']},
  {name:'OpenAI', tag:'Astra · Codex', role:['Single-owner SceneSnapshot motion pipeline, corridor choreography & promo direction', 'Единый конвейер анимаций SceneSnapshot, хореография индикаторов и режиссура промо']},
  {name:'DeepSeek', tag:'DS 1214', role:['C++20 RoundlyTAP native layout engine, 4-edge geometry & deep static core reviews', 'Ядро C++20 RoundlyTAP, геометрия 4 краёв экрана и глубокий статический аудит']},
  {name:'Mistral', tag:'Mistral 5', role:['Daemon IPC refactoring, Schema v4 backward-compatible codec & durability suites', 'Рефакторинг IPC демона, совместимый кодек Schema v4 и тесты отказоустойчивости']},
  {name:'StepFun', tag:'Audit Fleet', role:['Parallel subsystem exploration & multi-agent defect discovery across GA sweeps', 'Параллельное исследование подсистем и поиск дефектов в мультиагентном аудите']},
];

export function Distribution({locale}: Props) {
  const ru = locale === 'ru';
  const release = links.download || links.githubRelease;
  const support = [['Boosty',links.supportBoosty],['Tribute',links.supportTribute],['Lava',links.supportLava]] as const;
  const features = ru ? ['Приложение для Windows 11 (все 4 края экрана)', '4 материала и 4 нативные формы','Живые обои WGC и режим экономии батареи','Лицензия GPL-3.0'] :
    ['Native Windows 11 app (all 4 screen edges)','4 clean materials and 4 native shapes','Live wallpaper refraction and Battery Saver','GPL-3.0 license'];
  return <section className="wrap block distribution" id="download">
    <h2>{release ? (ru ? 'Скачать' : 'Get') : (ru ? 'Выпуск' : 'Release')} <em>Roundly.</em></h2>
    <div className="cards">
      <article>
        <div className="card-title"><h3>{ru ? 'Релиз v1.3.0.0' : 'v1.3.0.0 release'}</h3><span>GitHub Releases</span></div>
        <strong>v1.3.0.0</strong>
        <ul>{features.map(text => <li key={text}><Check size={16}/>{text}</li>)}</ul>
        {release ? <a href={release} className="button">{ru ? 'Скачать сборку' : 'Download build'}<ArrowDown size={16}/></a> :
          <p className="pending">{ru ? 'Сборка v1.3.0.0 готовится к публикации' : 'Build v1.3.0.0 is being prepared for release'}</p>}
        <p className="pending">{ru ? 'Portable x64 доступен на GitHub Releases. Пакет winget azixxxxx.Roundly появится после модерации.' :
          'Portable x64 is available on GitHub Releases. The winget package azixxxxx.Roundly follows moderation.'}</p>
      </article>
      <article id="support">
        <div className="card-title"><h3>{ru ? 'Поддержать Roundly' : 'Support Roundly'}</h3><span>{ru ? 'По желанию' : 'Voluntary'}</span></div>
        <p>{ru ? 'Добровольные взносы помогают тестировать новые сборки Windows и развивать Roundly.' :
          'Voluntary contributions help test new Windows builds and improve Roundly.'}</p>
        <div className="channels">{support.map(([name,url]) => url ? <a key={name} href={url}>{name}<ArrowUpRight size={14}/></a> : <span key={name}>{name}</span>)}</div>
        {!support.some(([,url]) => url) && <p className="pending">{ru ? 'Ссылки для поддержки появятся позже' : 'Support links opening soon'}</p>}
      </article>
    </div>
    <div className="credits" id="models">
      <div className="credits-head">
        <h2>{ru ? 'Создано с помощью' : 'Crafted with'} <em>{ru ? 'ИИ-моделей.' : 'AI models.'}</em></h2>
        <p>{ru ? 'Roundly 1.3 разработан, проверен и доведён до GA-релиза в мультиагентном конвейере под руководством автора.' :
          'Roundly 1.3 was engineered, audited, and stress-tested through a multi-model AI pipeline under human direction.'}</p>
      </div>
      <div className="credits-grid">
        {modelCredits.map(m => (
          <div key={m.name} className="credit-card">
            <div className="credit-top"><strong>{m.name}</strong><span>{m.tag}</span></div>
            <p>{m.role[ru ? 1 : 0]}</p>
          </div>
        ))}
      </div>
    </div>
    <div id="faq"><h2>FAQ</h2><div>{faq[locale].map(([q,a]) => <details key={q}><summary>{q}<Plus size={19}/></summary><p>{a}</p></details>)}</div></div>
    <div className="closing" style={{backgroundImage:'linear-gradient(#08080954,#08080988), url('+photoUrl('coral')+')'}}>
      <h2>{ru ? 'Рабочий стол.' : 'Your desktop,'}<br/><em>{ru ? 'Чище и спокойнее.' : 'calmer and clearer.'}</em></h2>
      <div className="actions">
        <a className="button" href={release || '#download'}>
          {release ? (ru ? 'Скачать' : 'Download') : (ru ? 'Статус выпуска' : 'Release status')}
          <ArrowDown size={16}/>
        </a>
        <a className="subtle" href="#support">{ru ? 'Поддержать' : 'Support Roundly'}</a>
      </div>
    </div>
  </section>;
}

export function Footer({locale}: Props) {
  const ru = locale === 'ru';
  return <footer>
    <div className="wrap footer-links">
      <div><Brand/><p>© 2026 Roundly · {ru ? 'Работает офлайн' : 'Works offline'}</p></div>
      <div><strong>{ru ? 'Продукт' : 'Product'}</strong>
        <a href="#optics">{ru ? 'Оптика' : 'Optics'}</a><a href="#behavior">{ru ? 'Автоматика' : 'Automation'}</a></div>
      <div><strong>{ru ? 'Ресурсы' : 'Resources'}</strong>
        <a href="#settings">{ru ? 'Настройки' : 'Settings'}</a><a href="#models">{ru ? 'Модели' : 'Models'}</a><a href="#faq">FAQ</a></div>
      <div><strong>{ru ? 'Релиз' : 'Release'}</strong><a href="#download">v1.3.0.0</a><a href="#support">{ru ? 'Поддержать' : 'Support'}</a></div>
    </div>
    <div className="wordmark" aria-hidden="true">Roundly</div>
  </footer>;
}
