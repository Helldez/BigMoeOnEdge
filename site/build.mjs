// Assembles the showcase site into site/dist from site/src and the files scripts/design.py already
// writes for the web UI (palettes, fonts, the parts' drawings, the cutting mat), so nothing about the
// look is written twice: a palette or a face changed in design/ reaches the site on the next build.
//
//   node site/build.mjs            # writes site/dist
//   python3 -m http.server -d site/dist 8080
import { cpSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const site = dirname(fileURLToPath(import.meta.url));
const root = join(site, '..');
const dist = join(site, 'dist');
const ui = join(root, 'ui');

rmSync(dist, { recursive: true, force: true });
mkdirSync(dist, { recursive: true });

cpSync(join(site, 'src'), dist, { recursive: true });
// The figure draws the app's own part drawings, inlined as symbols in the ink of the scheme
// (currentColor), so the night palette redraws them and a drawing changed in design/ follows.
const symbols = ['storage', 'memory', 'card', 'cpu', 'shared', 'npu'].map((name) => {
  const svg = readFileSync(join(ui, 'public', 'devices', `${name}.svg`), 'utf8').replaceAll('#111111', 'currentColor');
  const body = svg.replace(/^[\s\S]*?<svg[^>]*>/, '').replace(/<\/svg>\s*$/, '');
  return `<symbol id="d-${name}" viewBox="0 0 240 160" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square" stroke-linejoin="miter">${body}</symbol>`;
}).join('');
const page = join(dist, 'index.html');
writeFileSync(page, readFileSync(page, 'utf8').replace('<!-- devices -->', symbols));
for (const dir of ['fonts', 'devices', 'mat']) cpSync(join(ui, 'public', dir), join(dist, dir), { recursive: true });
cpSync(join(ui, 'public', 'logo.svg'), join(dist, 'logo.svg'));
cpSync(join(ui, 'src', 'palettes.css'), join(dist, 'palettes.css'));
// The UI serves its fonts from the server's root; the site is plain files at any mount point.
const fonts = readFileSync(join(ui, 'src', 'fonts.css'), 'utf8').replaceAll("url('/fonts/", "url('fonts/");
writeFileSync(join(dist, 'fonts.css'), fonts);

console.log(`built ${dist}`);
