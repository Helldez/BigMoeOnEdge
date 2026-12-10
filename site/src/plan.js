// The plan figure, live: pick a machine and a model, put the prompt and the tokens on a processor,
// and the figure redraws with the speed for that choice. The numbers are data (numbers.json): the
// measured `--auto` runs of the README where there is one, the planner's own estimate elsewhere.
// Moving the memory, card, drive or cache sliders off a machine's own values switches the number to a
// rough guide (rough() below), and the chart beside places every catalog model at those values.
// Without script the page keeps the drawing it was served with.

const NS = 'http://www.w3.org/2000/svg';
const KIND_SYMBOL = { storage: 'storage', memory: 'memory', gpu: 'card', igpu: 'shared', cpu: 'cpu', npu: 'npu' };

const el = (name, attrs = {}, text) => {
  const node = document.createElementNS(NS, name);
  for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
  if (text !== undefined) node.textContent = text;
  return node;
};

const speed = (v) => (v == null ? null : Array.isArray(v) ? (v[0] === v[1] ? `${v[0]}` : `${v[0]}-${v[1]}`) : `${v}`);

// A measured speed as a range: the run itself at the bottom, half as much again at the top, since
// the engine gets faster release by release and a run ages (site/README.md).
const HEADROOM = 1.5;
const fork = (v) => { const lo = Array.isArray(v) ? Math.min(...v) : v; const hi = Array.isArray(v) ? Math.max(...v) : v; const top = Math.round(hi * HEADROOM); return top > lo ? `${lo}-${top}` : `${lo}`; };
const round = (v) => (v >= 10 ? Math.round(v) : Math.round(v * 10) / 10);

// The rough guide: the time of one token as the bytes it reads over the bandwidth of where they sit.
// The layers' own weights are read every token; of the experts, the hottest share sits on the card,
// the next in memory and the rest on the drive. `fit` holds the hit curve and the share of each
// bandwidth reached, fitted on the measured runs (site/README.md), so it lands near them, not on them.
function rough(fit, hw, diskGbps, shape, onCard, cacheGb) {
  const ramFree = Math.max(0, hw.ram * 0.8 - 2);
  const card = onCard && hw.vram > 0 && !hw.shared;
  const vFree = card ? Math.max(0, hw.vram - 1.5) : 0;
  const denseOnCard = card && shape.dense <= vFree;
  const cpuBw = hw.bw * (hw.shared && onCard ? fit.eg : fit.ec);
  const denseBw = denseOnCard ? hw.vbw * fit.eg : cpuBw;
  if (shape.E <= 1) return 1 / (shape.dense / denseBw + fit.o);
  const perToken = (shape.exp * shape.K) / shape.E;
  const onVram = denseOnCard ? Math.max(0, vFree - shape.dense) : 0;
  let inRam = Math.max(0, ramFree - (denseOnCard ? 0 : shape.dense));
  if (cacheGb != null) inRam = Math.min(inRam, cacheGb);
  const fv = Math.min(1, onVram / shape.exp);
  const fr = Math.min(1 - fv, inRam / shape.exp);
  const hit = (f) => 1 - (1 - f) ** fit.k;
  const hv = hit(fv); const hr = hit(fv + fr) - hv; const miss = 1 - hit(fv + fr);
  const t = shape.dense / denseBw + (hv ? (perToken * hv) / (hw.vbw * fit.eg) : 0) + (perToken * hr) / cpuBw + (perToken * miss) / (diskGbps * fit.ed) + fit.o;
  return 1 / t;
}
// Whether the model is held whole at these values, or read from the drive as it answers.
const heldWhole = (hw, shape) => shape.dense + shape.exp <= Math.max(0, hw.ram * 0.8 - 2) + (hw.shared ? 0 : Math.max(0, hw.vram - 1.5));

// Which parts a choice uses: a part id, or several joined by "+" (both cards).
const ids = (choice) => (choice ? choice.split('+') : []);

function roleOf(part, prompt, tokens) {
  const p = ids(prompt).includes(part.id);
  const t = ids(tokens).includes(part.id);
  return p && t ? 'Prompt and tokens' : p ? 'Prompt' : t ? 'Tokens' : null;
}

// The drawing, in one of two layouts: wide (a row per tier) or tall (a phone's column).
function draw(svg, machine, prompt, tokens, cell, tall, guide, file) {
  svg.replaceChildren();
  const devices = machine.parts.filter((p) => !['storage', 'memory'].includes(p.kind));
  const storage = machine.parts.find((p) => p.kind === 'storage');
  const memory = machine.parts.find((p) => p.kind === 'memory');
  const n = devices.length;
  const wires = el('g'); const nodes = el('g'); const pulses = el('g');
  svg.append(wires, pulses, nodes);
  let pid = 0;

  const wire = (d, role, live, count = 1, dur = 2.4) => {
    const id = `${tall ? 't' : 'w'}-w${pid++}`;
    if (role === 'c') wires.append(el('path', { class: `edge${live ? '' : ' off'}`, d }));
    wires.append(el('path', { id, class: `w w--${role}${live ? '' : ' off'}`, d }));
    if (!live) return;
    for (let k = 0; k < count; k++) {
      const r = el('rect', { class: `pulse pulse--${role}`, x: -5, y: -5, width: 10, height: 10, rx: 1 });
      const m = el('animateMotion', { dur: `${dur}s`, begin: `${(-k * dur) / count}s`, repeatCount: 'indefinite' });
      m.append(el('mpath', { href: `#${id}` }));
      r.append(m); pulses.append(r);
    }
  };

  const plate = (x, y, w, h, part, live = true) => {
    const g = el('g', { class: live ? '' : 'off' });
    g.append(el('rect', { class: 'plate', x, y, width: w, height: h, rx: 4 }));
    const iw = w - 24; const ih = (iw * 160) / 240;
    g.append(el('use', { href: `#d-${KIND_SYMBOL[part.kind]}`, class: 'ink', x: x + 12, y: y + (h - ih) / 2, width: iw, height: ih }));
    nodes.append(g);
  };

  const label = (x, y, part, role, tag, lines, s) => {
    const g = el('g', { class: role === 'c' && !tag ? 'off' : '' });
    g.append(el('rect', { class: `key key--${role}`, x, y, width: s.k, height: s.k, rx: 1 }));
    g.append(el('text', { class: 't', x: x + s.k + 8, y: y + s.k - 1, 'font-size': s.ts }, part.label));
    let yy = y + s.k + 12;
    if (role === 'c') {
      const text = tag || 'Not used';
      const w = Math.round(text.length * s.gs * 0.56) + 30;
      g.append(el('rect', { class: 'tag', x, y: yy, width: w, height: s.th, rx: 2 }));
      if (tag) g.append(el('rect', { class: 'key key--c', x: x + 7, y: yy + (s.th - 10) / 2, width: 10, height: 10, rx: 1 }));
      g.append(el('text', { class: 'g', x: x + (tag ? 23 : 8), y: yy + s.th / 2 + s.gs * 0.36, 'font-size': s.gs }, text));
      yy += s.th + 6;
    }
    lines.forEach((l, i) => g.append(el('text', { class: 's', x, y: yy + s.ss + 2 + i * s.gap, 'font-size': s.ss }, l)));
    nodes.append(g);
  };

  const readout = (x, y, s) => {
    const g = el('g', { class: 'readout-g' });
    if (guide != null) {
      g.append(el('text', { class: 'r', x, y, 'font-size': s.rs }, `${round(guide)}`));
      g.append(el('text', { class: 's', x, y: y + s.ss + 12, 'font-size': s.ss }, 'tokens a second'));
      let yy = y + 2 * s.ss + 22;
      if (file) { g.append(el('text', { class: 's', x, y: yy, 'font-size': s.ss }, file)); yy += s.ss + 10; }
      const badge = 'Rough guide';
      g.append(el('rect', { class: 'tag', x, y: yy, width: Math.round(badge.length * s.gs * 0.56) + 16, height: s.th, rx: 2 }));
      g.append(el('text', { class: 'g', x: x + 8, y: yy + s.th / 2 + s.gs * 0.36, 'font-size': s.gs }, badge));
      nodes.append(g);
      return;
    }
    const value = cell && speed(cell.decode);
    if (value) {
      const measured = cell.kind === 'measured';
      g.append(el('text', { class: 'r', x, y, 'font-size': s.rs }, measured ? fork(cell.decode) : value));
      g.append(el('text', { class: 's', x, y: y + s.ss + 12, 'font-size': s.ss }, 'tokens a second'));
      let yy = y + 2 * s.ss + 22;
      if (file) { g.append(el('text', { class: 's', x, y: yy, 'font-size': s.ss }, file)); yy += s.ss + 10; }
      if (cell.prefill) { g.append(el('text', { class: 's', x, y: yy, 'font-size': s.ss }, `prompt ${speed(cell.prefill)}/s`)); yy += s.ss + 10; }
      if (cell.band) { g.append(el('text', { class: 's', x, y: yy, 'font-size': s.ss }, `likely ${cell.band[0]} to ${cell.band[1]}`)); yy += s.ss + 10; }
      const badge = cell.kind === 'measured' ? 'Measured' : 'Planner estimate';
      const w = Math.round(badge.length * s.gs * 0.56) + 16;
      g.append(el('rect', { class: cell.kind === 'measured' ? 'tag tag--ink' : 'tag', x, y: yy, width: w, height: s.th, rx: 2 }));
      g.append(el('text', { class: cell.kind === 'measured' ? 'g g--on' : 'g', x: x + 8, y: yy + s.th / 2 + s.gs * 0.36, 'font-size': s.gs }, badge));
    } else {
      const msg = ['Not measured', 'yet'];
      msg.forEach((m, i) => g.append(el('text', { class: 't', x, y: y - 20 + i * (s.ts + 6), 'font-size': s.ts }, m)));
    }
    nodes.append(g);
  };

  const used = (p) => ids(prompt).includes(p.id) || ids(tokens).includes(p.id);
  const writes = (p) => ids(tokens).includes(p.id);

  if (!tall) {
    const s = { ts: 27, ss: 21, gap: 26, gs: 18, th: 32, k: 16, rs: 72 };
    const rowGap = 220; const H = Math.max(n * rowGap, 470); const mid = (H - 116) / 2 - 30;
    svg.setAttribute('viewBox', `0 0 1200 ${H}`);
    const top = (H - n * rowGap) / 2 + 10;
    const ys = devices.map((_, i) => top + i * rowGap);
    const jx = 950; const jy = mid + 58;
    wire(`M200 ${jy} H380`, 's', true, 2);
    devices.forEach((p, i) => {
      const y = ys[i] + 58;
      wire(`M560 ${jy} C630 ${jy} 630 ${y} 700 ${y}`, 'm', used(p));
      if (writes(p)) wire(y === jy ? `M880 ${y} H${jx}` : `M880 ${y} C925 ${y} 910 ${jy} ${jx} ${jy}`, 'c', true, 1, 2);
    });
    nodes.append(el('text', { class: 'n', x: 218, y: jy - 38, 'font-size': 20 }, 'Experts read'));
    nodes.append(el('text', { class: 'n', x: 218, y: jy - 16, 'font-size': 20 }, 'as it writes'));
    plate(20, mid, 180, 116, storage); label(20, mid + 134, storage, 's', null, ['Holds the whole model.'], s);
    plate(380, mid, 180, 116, memory); label(380, mid + 134, memory, 'm', null, ['The weights every token', 'reads, and the experts', 'used most.'], s);
    devices.forEach((p, i) => { plate(700, ys[i], 180, 116, p, used(p)); label(700, ys[i] + 128, p, 'c', roleOf(p, prompt, tokens), [], s); });
    nodes.append(el('rect', { class: 'out', x: jx - 8, y: jy - 8, width: 16, height: 16, rx: 1 }));
    readout(jx + 24, jy + 22, s);
  } else {
    const s = { ts: 16, ss: 13, gap: 18, gs: 12, th: 22, k: 12, rs: 44 };
    const top = 330; const rowGap = 140; const H = top + n * rowGap + 170;
    svg.setAttribute('viewBox', `0 0 360 ${H}`);
    const ys = devices.map((_, i) => top + i * rowGap);
    const bus = ys[ys.length - 1] + 40; const outY = top + n * rowGap + 20;
    wire('M86 100 V170', 's', true, 1, 1.6);
    devices.forEach((p, i) => {
      const y = ys[i] + 40;
      wire(`M24 210 H16 Q10 210 10 216 V${y - 6} Q10 ${y} 16 ${y} H24`, 'm', used(p));
      if (writes(p)) wire(`M148 ${y} H150 Q156 ${y} 156 ${y + 6} V${outY}`, 'c', true, 1, 2.6);
    });
    nodes.append(el('text', { class: 'n', x: 98, y: 140, 'font-size': 14 }, 'Experts read as it writes'));
    plate(24, 20, 124, 80, storage); label(164, 24, storage, 's', null, ['Holds the whole model.'], s);
    plate(24, 170, 124, 80, memory); label(164, 174, memory, 'm', null, ['The weights every token', 'reads, and the experts', 'used most.'], s);
    devices.forEach((p, i) => { plate(24, ys[i], 124, 80, p, used(p)); label(164, ys[i] + 4, p, 'c', roleOf(p, prompt, tokens), [], s); });
    nodes.append(el('rect', { class: 'out', x: 149, y: outY, width: 14, height: 14, rx: 1 }));
    readout(174, outY + 44, s);
    void bus;
  }
}

// Every catalog model at the sliders' values: across, the rough guide's tokens a second; up, its
// parameters. Both on log scales, as the app's model chart draws them; right of the reading pace a
// model answers as fast as a person reads. Colour: memory when held whole, storage when streamed.
function drawChart(svg, points, pace) {
  svg.replaceChildren();
  const W = Math.round(Math.min(720, Math.max(340, svg.clientWidth || 640))); const H = W < 500 ? 300 : 320; const M = { l: 64, r: 16, t: 38, b: 44 };
  svg.setAttribute('viewBox', `0 0 ${W} ${H}`);
  const lg = Math.log10;
  const xs = points.map((p) => lg(p.tok)).concat([lg(pace)]);
  const xr = [Math.min(...xs, lg(0.5)) - 0.12, Math.max(...xs, lg(50)) + 0.12];
  const ys = points.map((p) => lg(p.params));
  const yr = [Math.min(...ys) - 0.15, Math.max(...ys) + 0.15];
  const x = (v) => M.l + ((lg(v) - xr[0]) / (xr[1] - xr[0])) * (W - M.l - M.r);
  const y = (v) => H - M.b - ((lg(v) - yr[0]) / (yr[1] - yr[0])) * (H - M.t - M.b);
  const ticks = (lo, hi) => { const out = []; for (let e = Math.floor(lo); e <= Math.ceil(hi); e++) for (const m of [1, 2, 5]) { const v = m * 10 ** e; if (lg(v) >= lo && lg(v) <= hi) out.push(v); } return out; };
  svg.append(el('rect', { class: 'c-zone', x: x(pace), y: M.t, width: W - M.r - x(pace), height: H - M.t - M.b }));
  svg.append(el('line', { class: 'c-pace', x1: x(pace), x2: x(pace), y1: M.t, y2: H - M.b }));
  for (const v of ticks(xr[0], xr[1])) {
    svg.append(el('line', { class: 'c-axis', x1: x(v), x2: x(v), y1: H - M.b, y2: H - M.b + 5 }));
    svg.append(el('text', { class: 'c-tick', x: x(v), y: H - M.b + 20, 'text-anchor': 'middle' }, `${v}`));
  }
  for (const v of ticks(yr[0], yr[1])) {
    svg.append(el('line', { class: 'c-grid', x1: M.l - 5, x2: W - M.r, y1: y(v), y2: y(v) }));
    svg.append(el('text', { class: 'c-tick', x: M.l - 9, y: y(v) + 5, 'text-anchor': 'end' }, `${v}B`));
  }
  svg.append(el('line', { class: 'c-axis', x1: M.l, x2: W - M.r, y1: H - M.b, y2: H - M.b }));
  svg.append(el('text', { class: 'c-note', x: (M.l + W - M.r) / 2, y: H - 6, 'text-anchor': 'middle' }, 'tokens a second, rough guide'));
  svg.append(el('text', { class: 'c-note', x: 4, y: M.t - 14 }, 'parameters'));
  // Names beside their points; two models on one spot share a line.
  const spots = [];
  for (const p of [...points].sort((a, b) => b.params - a.params || a.tok - b.tok)) {
    const px = x(p.tok); const py = y(p.params);
    const near = spots.find((q) => Math.abs(q.px - px) < 30 && Math.abs(q.py - py) < 12);
    if (near) near.names.push(p.title); else spots.push({ px, py, names: [p.title], held: p.held });
    const g = el('g', { class: `c-pt ${p.held ? 'c-pt--held' : 'c-pt--streamed'}` });
    g.append(el('rect', { x: px - 6, y: py - 6, width: 12, height: 12, rx: 1 }));
    g.append(el('title', {}, `${p.title}: ${round(p.tok)} tokens a second, ${p.held ? 'held whole in memory' : 'read from flash as it answers'}`));
    svg.append(g);
  }
  const labels = [];
  for (const q of spots) {
    // One line when it fits on either side, else a line per name.
    const one = q.names.join(' · ');
    const fits = (t) => q.px + t.length * 7.2 + 14 < W - M.r ? 'start' : q.px - t.length * 7.2 - 14 > M.l ? 'end' : null;
    const lines = fits(one) ? [one] : q.names;
    lines.forEach((t, i) => {
      // Too long for either side: under the point, flush with the plot's right edge.
      const side = fits(t) || 'end';
      const lx = fits(t) ? (side === 'start' ? q.px + 12 : q.px - 12) : W - M.r;
      const w = t.length * 7.2;
      const ly = q.py + 5 + (fits(t) ? (i - (lines.length - 1) / 2) * 16 : 18);
      labels.push({ t, side, x: lx, y: ly, lo: side === 'start' ? lx : lx - w, hi: side === 'start' ? lx + w : lx });
    });
  }
  // Labels that would overlap step down, top to bottom.
  labels.sort((a, b) => a.y - b.y);
  labels.forEach((l, i) => {
    for (const o of labels.slice(0, i)) if (o.lo < l.hi && l.lo < o.hi && l.y < o.y + 16) l.y = o.y + 16;
    svg.append(el('text', { class: 'c-name', x: l.x, y: l.y, 'text-anchor': l.side }, l.t));
  });
}

function segment(fieldset, name, options, current, onChange) {
  const box = fieldset.querySelector('.seg');
  box.replaceChildren();
  for (const o of options) {
    const lab = document.createElement('label');
    const input = Object.assign(document.createElement('input'), { type: 'radio', name, value: o.id, checked: o.id === current });
    input.addEventListener('change', () => onChange(o.id));
    const span = document.createElement('span');
    span.textContent = o.label;
    lab.append(input, span);
    box.append(lab);
  }
}

const RAM_STEPS = [4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256];
const VRAM_STEPS = [0, 4, 6, 8, 10, 12, 16, 20, 24, 32, 48, 64, 96];

// A range over fixed steps, with its value said beside the legend.
function slider(fieldset, steps, value, say, onInput) {
  // A machine's own value is always a stop, so its preset sits on the scale.
  if (typeof value === 'number' && !steps.includes(value)) steps = [...steps, value].sort((a, b) => a - b);
  const box = fieldset.querySelector('.slot');
  const out = fieldset.querySelector('output');
  let input = box.querySelector('input');
  if (!input) {
    input = Object.assign(document.createElement('input'), { type: 'range', min: 0, step: 1 });
    input.setAttribute('aria-describedby', out.id);
    box.append(input);
  }
  input.max = steps.length - 1;
  const at = steps.indexOf(value);
  input.value = at < 0 ? steps.length - 1 : at;
  out.textContent = say(steps[input.value]);
  input.oninput = () => { out.textContent = say(steps[input.value]); onInput(steps[input.value]); };
}

async function main() {
  const root = document.querySelector('[data-plan]');
  if (!root) return;
  let data;
  try { data = await (await fetch(root.dataset.plan)).json(); } catch { return; }
  const wide = root.querySelector('.fig--wide');
  const tall = root.querySelector('.fig--tall');
  const caption = root.querySelector('.plan__note');
  const state = { machine: root.dataset.machine, model: root.dataset.model, prompt: null, tokens: null, hw: null, disk: null, cache: null };
  const chart = root.querySelector('.plan__chart');
  const field = (name) => root.querySelector(`[data-field="${name}"]`);
  const preset = () => { const h = machine().hw; state.hw = { ...h }; state.disk = h.disk; state.cache = null; };

  const machine = () => data.machines.find((m) => m.id === state.machine);
  const modelsFor = () => data.models.filter((m) => data.auto[`${state.machine}|${m.id}`]);
  const cellKey = () => `${state.machine}|${state.model}|${state.prompt}|${state.tokens}`;

  const choicesFor = (role) => {
    const m = machine();
    const opts = new Map();
    for (const key of Object.keys(data.cells)) {
      const [mi, mo, p, t] = key.split('|');
      if (mi !== state.machine || mo !== state.model) continue;
      const id = role === 'prompt' ? p : t;
      if (!opts.has(id)) opts.set(id, data.labels?.[id] || ids(id).map((x) => m.parts.find((q) => q.id === x)?.short || x).join(' + '));
    }
    return [...opts].map(([id, label]) => ({ id, label }));
  };

  const toAuto = () => { const a = data.auto[`${state.machine}|${state.model}`]; state.prompt = a.prompt; state.tokens = a.tokens; };

  const render = () => {
    const m = machine();
    segment(root.querySelector('[data-field="machine"]'), 'machine', data.machines.map((x) => ({ id: x.id, label: x.label })), state.machine, (v) => {
      state.machine = v; if (!data.auto[`${v}|${state.model}`]) state.model = modelsFor()[0].id; toAuto(); preset(); render();
    });
    segment(root.querySelector('[data-field="model"]'), 'model', modelsFor(), state.model, (v) => { state.model = v; toAuto(); render(); });
    segment(root.querySelector('[data-field="prompt"]'), 'prompt', choicesFor('prompt'), state.prompt, (v) => { state.prompt = v; fix('tokens'); render(); });
    segment(root.querySelector('[data-field="tokens"]'), 'tokens', choicesFor('tokens'), state.tokens, (v) => { state.tokens = v; fix('prompt'); render(); });
    const hw = state.hw; const own = m.hw;
    const cards = m.parts.filter((p) => p.kind === 'gpu');
    const cardless = !hw.shared && hw.vram === 0;
    const free = Math.max(0, Math.floor(hw.ram * 0.8 - 2));
    slider(field('ram'), RAM_STEPS, hw.ram, (v) => `${v} GB`, (v) => { hw.ram = v; if (state.cache != null) state.cache = Math.min(state.cache, Math.max(0, Math.floor(v * 0.8 - 2))); render(); });
    field('vram').hidden = hw.shared;
    if (!hw.shared) slider(field('vram'), VRAM_STEPS, hw.vram, (v) => (v ? (cards.length > 1 ? `${v} GB on ${cards.length} cards` : `${v} GB`) : 'No card'), (v) => { hw.vram = v; render(); });
    segment(field('disk'), 'disk', data.disks, state.disk, (v) => { state.disk = v; render(); });
    const cacheSteps = [...Array(free + 1).keys(), 'auto'];
    slider(field('cache'), cacheSteps, state.cache ?? 'auto', (v) => (v === 'auto' ? `All free memory, ${free} GB` : `${v} GB`), (v) => { state.cache = v === 'auto' ? null : v; render(); });
    const moved = hw.ram !== own.ram || hw.vram !== own.vram || state.disk !== own.disk || state.cache != null;
    const shown = { ...m, parts: m.parts.map((p) => (p.kind === 'memory' ? { ...p, label: `Memory, ${hw.ram} GB` } : p.kind === 'gpu' && hw.vram ? { ...p, label: `${round(hw.vram / cards.length)} GB card` } : p)) };
    const prompt = cardless ? 'cpu' : state.prompt; const tokens = cardless ? 'cpu' : state.tokens;
    const diskGbps = data.disks.find((d) => d.id === state.disk).gbps;
    const onCard = ids(tokens).some((id) => ['gpu', 'igpu'].includes(m.parts.find((p) => p.id === id)?.kind));
    const model = data.models.find((x) => x.id === state.model);
    // The file measured on this machine: its quantization and size, the shape scaled to it.
    const [quant, gb] = data.files[`${state.machine}|${state.model}`] || [null, model.shape.gb];
    const k = gb / model.shape.gb;
    const shape = { ...model.shape, gb, dense: model.shape.dense * k, exp: model.shape.exp * k };
    const file = `${quant ? `${quant}, ` : ''}${gb} GB file`;
    const guide = moved ? rough(data.rough, hw, diskGbps, shape, onCard, state.cache) : null;
    const cell = data.cells[cellKey()];
    draw(wide, shown, prompt, tokens, cell, false, guide, file);
    draw(tall, shown, prompt, tokens, cell, true, guide, file);
    const chartOnCard = hw.shared ? hw.gpuTokens : hw.vram > 0;
    drawChart(chart, data.catalog.map((c) => ({ title: `${c.title} ${c.quant}`, params: c.params, held: heldWhole(hw, c), tok: rough(data.rough, hw, diskGbps, c, chartOnCard, state.cache) })), data.reading);
    const a = data.auto[`${state.machine}|${state.model}`];
    const isAuto = a.prompt === state.prompt && a.tokens === state.tokens && !moved;
    caption.textContent = isAuto ? 'This is the plan --auto makes on this machine.' : moved ? 'A rough guide: a model of the bytes each token reads, fitted on the measured runs, which it lands within about 40% of.' : '';
    root.querySelector('[data-auto]').hidden = isAuto;
    wide.querySelector('title')?.remove();
    const nameOf = (id) => data.labels?.[id] || ids(id).map((x) => m.parts.find((q) => q.id === x)?.label || x).join(' and ');
    const label = `${m.label} running ${model.label}: the prompt on ${nameOf(state.prompt)}, the tokens on ${nameOf(state.tokens)}. ${guide != null ? `About ${round(guide)} tokens a second, a rough guide.` : cell && speed(cell.decode) ? (cell.kind === 'measured' ? `${fork(cell.decode)} tokens a second, measured.` : `${speed(cell.decode)} tokens a second, the planner’s estimate.`) : 'No number for this choice.'}`;
    for (const svg of [wide, tall]) svg.setAttribute('aria-label', label);
    root.querySelector('[role="status"]').textContent = label;
  };

  // A choice with no cell for the other role falls back to the first that has one.
  const fix = (role) => {
    if (data.cells[cellKey()]) return;
    const other = role === 'prompt' ? 'tokens' : 'prompt';
    const keep = state[other];
    const hit = Object.keys(data.cells).find((k) => {
      const [mi, mo, p, t] = k.split('|');
      return mi === state.machine && mo === state.model && (other === 'prompt' ? p === keep : t === keep);
    });
    if (hit) state[role] = hit.split('|')[role === 'prompt' ? 2 : 3];
  };

  if (!data.auto[`${state.machine}|${state.model}`]) [state.machine, state.model] = Object.keys(data.auto)[0].split('|');
  root.querySelector('[data-auto]').addEventListener('click', () => { toAuto(); preset(); render(); });
  for (const svg of [wide, tall]) { svg.removeAttribute('aria-labelledby'); svg.querySelector('desc')?.remove(); }
  toAuto();
  preset();
  root.classList.add('is-live');
  render();
  let wasNarrow = chart.clientWidth < 500;
  addEventListener('resize', () => { const narrow = chart.clientWidth < 500; if (narrow !== wasNarrow) { wasNarrow = narrow; render(); } });
}

main();
