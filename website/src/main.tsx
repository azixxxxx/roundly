import { createRoot } from 'react-dom/client';
import '@fontsource-variable/inter';
import '@fontsource-variable/playfair-display';
import '@fontsource-variable/playfair-display/wght-italic.css';
import './site.css';
import './optics.css';
import './sections.css';
import { App } from './App';

createRoot(document.getElementById('root')!).render(<App />);
