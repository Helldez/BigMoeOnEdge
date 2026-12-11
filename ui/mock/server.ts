// A stand-in for bmoe-server, for developing and looking at the UI without an engine or a model:
// `npm run dev:mock` (or `npx vite preview --mode mock` over a build). It answers the routes the UI calls with made-up
// data shaped as docs/server-api.md, docs/agent.md and docs/desktop-app.md say, keeps conversations
// in memory, and plays a short agent run (reasoning, tool calls, an approval, an answer) on every
// message. Nothing here is the server's behaviour: it is a fixture.
import type { Plugin, ViteDevServer, PreviewServer } from 'vite';
import PLAN_FIXTURE from './plan.json';
import PLAN_PARAMS from './params.json';

type Json = Record<string, unknown>;
// The response object the dev server hands a middleware, as far as this uses it.
interface Res {
  statusCode: number;
  setHeader(k: string, v: string): void;
  write(s: string): void;
  end(s?: string): void;
  on(ev: 'close', fn: () => void): void;
}
interface Req {
  method?: string;
  url?: string;
  on(ev: 'data', fn: (c: Uint8Array) => void): void;
  on(ev: 'end', fn: () => void): void;
}

const now = () => new Date().toISOString();
const ago = (min: number) => new Date(Date.now() - min * 60_000).toISOString();
let seq = 100;
const id = (p: string) => `${p}${++seq}`;

const MODEL = {
  path: '/home/me/models/Example-MoE-30B-A3B-Q4_K_M.gguf',
  name: 'Example-MoE-30B-A3B-Q4_K_M.gguf',
  arch: 'qwen3moe',
  n_ctx: 16384,
  n_expert_used: 8,
  think_ctl: 'template',
  load_s: 6.2,
  streaming: true,
  compute_threads: 8,
  busy_threads: 10,
  ctx_advice: { recommended: 16384, short: false, param: 'ctx-size', refused: false, warn: false },
};

// The engine's state, which a download and a load move: a first run can be walked through end to
// end. Open the mock with `?first` (before the hash) to start with no model on the computer.
const engine: { state: string; model: typeof MODEL | null; generating: boolean } = { state: 'ready', model: MODEL, generating: false };
const info = () => ({
  version: '0.39.0',
  overlap_available: true,
  planner_available: true,
  host: { ram_total_mib: 16384, ram_available_mib: 9100, cpu_threads: 10 },
  state: engine.state,
  error: '',
  model: engine.model,
  generating: engine.generating,
  load_model: engine.model?.path ?? '',
});

const workspaces = [{ id: 'w1', name: 'website', path: '/home/me/projects/website' }];

const DIFF = `--- a/src/style.css
+++ b/src/style.css
@@ -1,6 +1,9 @@
 body {
-  font-family: serif;
-  color: #333;
+  font-family: system-ui, sans-serif;
+  color: #1f2933;
+  line-height: 1.6;
 }
+
+.hero { padding: 4rem 1rem; }
 h1 { margin: 0; }`;

type Item = Json & { id: string; kind: string };
interface Conv {
  id: string;
  title: string;
  workspace: string | null;
  mode: string;
  route: string;
  state: string;
  updated: string;
  task: string | null;
  items: Item[];
}

const conversations: Conv[] = [
  {
    id: 'c1',
    title: 'Refresh the landing page',
    workspace: 'w1',
    mode: 'ask',
    route: 'local',
    state: 'waiting',
    updated: ago(3),
    task: null,
    items: [
      { id: 'i1', kind: 'user', text: 'Make the landing page look more modern, then check that the build still passes.' },
      {
        id: 'i2',
        kind: 'assistant',
        text: 'I will look at the page and its stylesheet first.',
        reasoning: 'The page is index.html with styles in src/style.css. Read both, then adjust typography and spacing.',
        streaming: false,
      },
      { id: 'i3', kind: 'tool', tool: 'read_file', title: 'Read index.html', args: { path: 'index.html' }, state: 'done', result: '<!doctype html>…' },
      { id: 'i4', kind: 'tool', tool: 'read_file', title: 'Read src/style.css', args: { path: 'src/style.css' }, state: 'done', result: 'body { font-family: serif; }' },
      { id: 'i5', kind: 'tool', tool: 'grep_search', title: 'Search for "hero"', args: { path: 'src', pattern: 'hero' }, state: 'done', result: 'index.ts:hero()\n\n---\nTotal matches: 1\n' },
      { id: 'i6', kind: 'tool', tool: 'edit_file', title: 'Edit src/style.css', args: { path: 'src/style.css' }, state: 'done', diff: DIFF, file: 'src/style.css' },
      { id: 'i7', kind: 'tool', tool: 'write_file', title: 'Write index.html', args: { path: 'index.html' }, state: 'done', file: 'index.html', diff: '--- a/index.html\n+++ b/index.html\n@@ -3 +3,2 @@\n-<h1>Hello</h1>\n+<section class="hero"><h1>Hello</h1>\n+<p>Fast, local, private.</p></section>' },
      {
        id: 'i8',
        kind: 'assistant',
        text: 'The page now uses a sans-serif face, darker text and more room around the hero. Here is the main change:\n\n```css\nbody {\n  font-family: system-ui, sans-serif;\n  line-height: 1.6; /* easier to read */\n}\n```\n\nNext I want to run the build to check nothing broke.',
        streaming: false,
      },
      { id: 'i9', kind: 'tool', tool: 'exec_shell_command', title: 'Run npm run build', args: { command: 'npm run build' }, state: 'waiting' },
    ],
  },
  {
    id: 'c2',
    title: 'What is a mixture of experts?',
    workspace: null,
    mode: 'ask',
    route: 'local',
    state: 'idle',
    updated: ago(60 * 26),
    task: null,
    items: [
      { id: 'j1', kind: 'user', text: 'What is a mixture of experts, in two sentences?' },
      {
        id: 'j2',
        kind: 'assistant',
        text: 'A **mixture of experts** is a model made of many smaller sub-networks ("experts") and a router that picks a few of them for each token. Only the picked experts run, so a very large model costs about as much per token as a small one.',
        streaming: false,
      },
    ],
  },
  {
    id: 'c3',
    title: 'Morning summary',
    workspace: 'w1',
    mode: 'read_only',
    route: 'local',
    state: 'idle',
    updated: ago(60 * 24 * 3),
    task: 't1',
    items: [
      { id: 'k1', kind: 'user', text: 'Summarise what changed in this folder since yesterday.' },
      { id: 'k2', kind: 'notice', level: 'info', text: 'This ran as a scheduled task: nothing was changed, and nothing waited for an approval.' },
      { id: 'k3', kind: 'assistant', text: 'Two files changed: `index.html` and `src/style.css`.', streaming: false },
    ],
  },
];

const skills = [
  { name: 'release-notes', title: 'Release notes', description: 'Write release notes from the changes since the last tag.', source: 'bundled', enabled: true, body: '1. List the commits…' },
  { name: 'code-review', title: 'Code review', description: 'Review a change for bugs and unclear names.', source: 'bundled', enabled: false, body: 'Read the diff…' },
  { name: 'my-style', title: 'My writing style', description: 'Short sentences, no jargon.', source: 'user', enabled: true, body: 'Write short sentences.' },
];

const tasks = [
  {
    id: 't1',
    title: 'Morning summary',
    prompt: 'Summarise what changed in this folder since yesterday.',
    workspace: 'w1',
    mode: 'read_only',
    route: 'local',
    schedule: { kind: 'weekly', at: '08:30', every_minutes: null, weekdays: [1, 2, 3, 4, 5] },
    enabled: true,
    last_run: { at: ago(60 * 24 * 3), conversation: 'c3', outcome: 'done' },
    next_run: new Date(Date.now() + 14 * 3600_000).toISOString(),
  },
];

const providers = [{ id: 'p1', name: 'Example Cloud', base_url: 'https://api.example.com/v1', models: ['example-large', 'example-small'], has_key: true }];

// Connect apps (docs/agent.md): two agents on this computer, one connected, and an app set up by hand.
const connectClients = [
  { id: 'agent-cli', name: 'A coding agent', kind: 'agent', about: 'A coding agent, in the terminal.', how: 'Add this provider to its settings.', snippet: '{\n  "baseURL": "http://127.0.0.1:8765/v1",\n  "model": "local"\n}', start: 'agent', install: 'https://example.com/agent', writable: true, installed: true, state: 'off', outdated: false, needs_key: false, key_env: null, files: ['/home/me/.config/agent/settings.json'] },
  { id: 'other-cli', name: 'Another agent', kind: 'agent', about: 'Another coding agent.', how: 'Add this provider to its config.', snippet: 'model = "local"', start: 'other', install: 'https://example.com/other', writable: true, installed: false, state: 'off', outdated: false, needs_key: false, key_env: null, files: ['/home/me/.other/config.toml'] },
  { id: 'editor', name: 'An editor extension', kind: 'app', about: 'An extension in your editor.', how: 'Paste these settings in the extension.', snippet: 'endpoint = http://127.0.0.1:8765/v1\nmodel = local', start: '', install: '', writable: false, installed: null, state: 'off', outdated: false, needs_key: false, key_env: null, files: [] },
];
const connectList = () => ({ local: true, home: true, key: false, model: 'model.gguf', network: false, clients: connectClients });

const PARAMS = [
  { key: 'ctx-size', label: 'Context size', type: 'int', group: 'context', group_label: 'Context', group_help: 'How much text the model holds at once.', group_order: 1, level: 'basic', scope: 'session', help: 'Tokens the model holds at once. More takes memory from the expert cache.', flag: '--ctx-size', default: 4096, min: 256, max: 262144, unit: 'tokens', typical: { min: 4096, max: 32768 } },
  { key: 'n-predict', label: 'Answer length limit', type: 'int', group: 'context', group_label: 'Context', group_order: 1, level: 'basic', scope: 'request', help: 'The most tokens one answer may have.', flag: '--n-predict', default: 2048, min: 1, max: 65536, unit: 'tokens' },
  { key: 'think', label: 'Reasoning', type: 'bool', group: 'context', group_label: 'Context', group_order: 1, level: 'basic', scope: 'request', help: 'Let a reasoning model think first.', flag: '--think', default: true },
  { key: 'cache-mib', label: 'Expert cache', type: 'int', group: 'memory', group_label: 'Memory', group_help: 'What stays in memory.', group_order: 2, level: 'advanced', scope: 'session', help: 'Memory kept for experts.', flag: '--cache-mib', default: 0, accepts_auto: true, unit: 'MiB', special: [{ value: 0, label: 'off' }] },
];

const CONFIG = { values: { 'ctx-size': 16384, 'n-predict': 2048, think: true, 'cache-mib': 'auto' }, user_keys: ['ctx-size'], launch_keys: [], args: ['--ctx-size', '16384'], valid: true, error: '', reload_required: false, reload_keys: [], plan: null, auto_plan: true };

const MODELS = {
  models_dir: '/home/me/models',
  scan_dirs: [],
  local: [{ name: MODEL.name, path: MODEL.path, dir: '/home/me/models', folder: '', role: 'model', files: [MODEL.name], bytes: 18_600_000_000, shards: 1, arch: 'qwen3moe', streamable: true, complete: true }],
  catalog: [
    { id: 'big', title: 'Example-MoE-35B', quant: 'Q4_K_M', file: 'Example-MoE-35B-Q4_K_M.gguf', bytes: 20_419_565_568, blurb: '3B active of 35B. Past the memory of most laptops.', status: 'available', note: '' },
    { id: 'small', title: 'Example-MoE-26B', quant: 'Q4_0', file: 'Example-MoE-26B-Q4_0.gguf', bytes: 14_618_145_824, blurb: '4B active of 26B. The gentlest start.', status: 'available', note: '', received: 5_100_000_000, partial: true },
  ],
};

// What GET /api/discover answers: models the publishers in catalog/sources.json hold, pinned to a
// commit, shaped like catalog entries. Example repositories, not real ones.
const discovered = (publisher: string, repo: string, name: string, quant: string, bytes: number, downloads: number) => {
  const revision = '0123456789abcdef0123456789abcdef01234567';
  const file = name.split('/').pop()!;
  return {
    id: `hf:${publisher}/${repo}/${name}`,
    title: file.replace(/\.gguf$/, ''),
    quant,
    bytes,
    blurb: `Found on Hugging Face: ${publisher}/${repo}`,
    files: [{ name: file, url: `https://huggingface.co/${publisher}/${repo}/resolve/${revision}/${name}?download=true`, bytes, sha256: '' }],
    publisher,
    repo: `${publisher}/${repo}`,
    revision,
    name,
    downloads,
    likes: Math.round(downloads / 900),
    modified: '2026-11-30T12:00:00.000Z',
    pipeline_tag: 'text-generation',
  };
};
const DISCOVER = {
  configured: true,
  fetched_at: Math.floor(Date.now() / 1000) - 3600,
  stale: false,
  refreshing: false,
  error: '',
  ttl_s: 21600,
  models: [
    discovered('ggml-org', 'Example-MoE-120B-GGUF', 'Example-MoE-120B-MXFP4.gguf', 'MXFP4', 63_387_346_464, 412_000),
    discovered('unsloth', 'Example-MoE-30B-GGUF', 'Example-MoE-30B-UD-Q4_K_XL.gguf', 'UD-Q4_K_XL', 17_664_000_000, 288_000),
    discovered('bartowski', 'Example-Dense-8B-GGUF', 'Example-Dense-8B-Q4_K_M.gguf', 'Q4_K_M', 4_920_000_000, 191_000),
    discovered('lmstudio-community', 'Example-Dense-4B-GGUF', 'Example-Dense-4B-Q4_K_M.gguf', 'Q4_K_M', 2_490_000_000, 97_000),
  ],
};

const RUNS = [
  { model: 'Example-MoE-35B-A3B-Q4_K_M.gguf', started: Date.now() / 1000 - 3600, auto: true, sentence: 'Experts stream from storage, with a 5.0 GiB cache', predicted_tok_s: 28, measured_tok_s: 29.4, tokens: 412, changed: [] },
  { model: 'Example-MoE-35B-A3B-Q4_K_M.gguf', started: Date.now() / 1000 - 7200, auto: false, sentence: 'Experts stream from storage, with a 1.5 GiB cache', predicted_tok_s: 17, measured_tok_s: 15.8, tokens: 230, changed: [{ key: 'cache-mb', label: 'Expert cache', value_text: '1.5 GiB' }] },
];

const BACKENDS = {
  registered: ['CPU', 'Metal'],
  graphics: [{ backend: 'Metal', description: 'Example integrated graphics' }],
  packs: [
    { id: 'cuda', title: 'NVIDIA graphics (CUDA)', size: 520_000_000, applies: false, installed: false },
    { id: 'hip', title: 'AMD graphics (HIP)', size: 610_000_000, applies: false, installed: false },
  ],
};

const FILES: Record<string, [string, string]> = {
  'index.html': [
    'text/html',
    `<!doctype html><html><head><style>body{font-family:system-ui,sans-serif;margin:0;color:#1f2933}.hero{padding:4rem 1.5rem;background:linear-gradient(135deg,#e0f2fe,#f0fdfa)}h1{margin:0 0 .5rem;font-size:2.5rem}button{font:inherit;padding:.6rem 1rem;border-radius:8px;border:0;background:#0e7490;color:#fff}</style></head><body><section class="hero"><h1>Hello</h1><p>Fast, local, private.</p><button id="b">Try it</button><p id="o"></p></section><script>document.getElementById('b').onclick=()=>{document.getElementById('o').textContent='Scripts run inside the preview only.'}</script></body></html>`,
  ],
  'src/style.css': ['text/css', 'body {\n  font-family: system-ui, sans-serif;\n  color: #1f2933;\n  line-height: 1.6;\n}\n\n.hero { padding: 4rem 1rem; }\nh1 { margin: 0; }\n'],
  'README.md': ['text/markdown', '# Website\n\nThe landing page.\n\n- `index.html`: the page\n- `src/style.css`: its styles\n'],
};

const streams = new Set<Res>();
function emit(event: string, data: unknown) {
  const msg = `event: ${event}\ndata: ${JSON.stringify(data)}\n\n`;
  for (const s of streams) s.write(msg);
}
function summary(c: Conv) {
  const { items: _items, ...rest } = c;
  return rest;
}
function touch(c: Conv, state?: string) {
  c.updated = now();
  if (state) c.state = state;
  emit('conversation', { id: c.id, title: c.title, state: c.state, updated: c.updated });
}
function upsert(c: Conv, item: Item) {
  const i = c.items.findIndex((x) => x.id === item.id);
  if (i < 0) c.items.push(item);
  else c.items[i] = item;
  emit('item', { conversation: c.id, item });
}
const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));

// One scripted run: reasoning, two reads, an edit, an answer, streamed as the server would.
async function play(c: Conv) {
  touch(c, 'running');
  engine.generating = true;
  emit('state', info());
  const a: Item = { id: id('a'), kind: 'assistant', text: '', reasoning: '', streaming: true };
  upsert(c, a);
  for (const r of ['Looking at ', 'what is asked. ', 'I will read the files first.']) {
    await wait(200);
    a.reasoning += r;
    emit('delta', { conversation: c.id, item: a.id, reasoning: r });
  }
  if (c.workspace) {
    for (const p of ['README.md', 'index.html']) {
      const tl: Item = { id: id('t'), kind: 'tool', tool: 'read_file', title: `Read ${p}`, args: { path: p }, state: 'running' };
      upsert(c, tl);
      await wait(300);
      upsert(c, { ...tl, state: 'done', result: FILES[p][1].slice(0, 200) });
    }
  }
  const words = (c.workspace ? 'Done. Here is what I found: the page is small and clean, with one stylesheet. Nothing needed changing.' : 'Day one: Alfama and the castle on foot, lunch at a tasca. Day two: tram 28 to Estrela, then Bairro Alto. Day three: Belém by train for under two euros.').split(' ');
  for (const w of words) {
    await wait(70);
    const piece = (a.text ? ' ' : '') + w;
    a.text += piece;
    emit('delta', { conversation: c.id, item: a.id, text: piece });
    emit('token', { step: 1, steps: 100, wall_ms: 80 + Math.random() * 20, io_ms: 10, compute_ms: 55, mgmt_ms: 2, stall_ms: 8, flash_wait_ms: 12, read_mib: 40, cache_hit_pct: 72, cache_budget_mib: 7300, rss_mib: 9800, mem_available_mib: 4100, majflt: 0, cpu_ms: 400, dense_resident_frac: 1, mtp_batch: 0 });
  }
  upsert(c, { ...a, streaming: false });
  emit('done', { cancelled: false, tokens: words.length * 2, tok_s: 12.4, load_s: 6.2, prefill_s: 0.9, prefill_tps: 140, prefill_read_mib: 300, prefill_dev_tokens: 0, n_prompt: 126, n_past: 900, cache_hit_pct: 72, read_mib: 900, io_s_tok: 0.01, compute_s_tok: 0.055, stall_s_tok: 0.008, flash_wait_s_tok: 0.012, mgmt_s_tok: 0.002, majflt_tok: 0, cpu_s_tok: 0.4, loop_overhead_s_tok: 0.001, cache_resident_mib: 7000, cache_budget_mib: 7300, cache_evictions: 10, cache_rereads: 2, token_demand_mib: 40, mtp_drafted: 0, mtp_accepted: 0, mtp_decodes: 0, drafted_steps: 0, mtp_draft_s_tok: 0, ttft_s: 1.1 });
  engine.generating = false;
  emit('state', info());
  touch(c, 'idle');
}

function body(req: Req): Promise<Json> {
  return new Promise((resolve) => {
    let s = '';
    req.on('data', (c) => (s += new TextDecoder().decode(c)));
    req.on('end', () => {
      try {
        resolve(s ? (JSON.parse(s) as Json) : {});
      } catch {
        resolve({});
      }
    });
  });
}

let mockRecording = false;
let mockRecords = ['bmoe-20261211-101500.csv', 'bmoe-20261210-183000.csv'];
const RECORD_CSV = [
  '# bmoe_metrics v=server engine=0.56.0 model=Qwen3-30B-A3B-Q4_K_M.gguf arch=qwen3moe n_ctx=8192 n_expert_used=8 streaming=1 compute_threads=6 busy_threads=8',
  '# cache_mb=4096 dense=anon',
  'step,steps,wall_ms,io_ms,compute_ms,mgmt_ms,stall_ms,flash_wait_ms,read_mib,cache_hit_pct,cache_budget_mib,rss_mib,mem_available_mib,majflt,cpu_ms,dense_resident_frac,mtp_batch,cpu_temp_c,turn',
  ...Array.from({ length: 60 }, (_, i) => {
    const wall = 90 + 30 * Math.sin(i / 5);
    const io = 25 + 15 * Math.sin(i / 5 + 0.3);
    return [i + 1, 60, wall.toFixed(2), io.toFixed(2), (wall - io - 4).toFixed(2), 4, 0, io.toFixed(2), (io / 3).toFixed(2), i < 2 ? -1 : (60 + i / 3).toFixed(1), 4096, 9000 + i, 3000 - i, i % 7 === 0 ? 3 : 0, (wall * 5).toFixed(1), 0.98, 1, (50 + i / 10).toFixed(1), 0].join(',');
  }),
  '# summary turn=0 tokens=60 tok/s=11.1 prefill_s=1.2 n_prompt=40 n_past=100 cache_hit_pct=70 read_mib=600 majflt_tok=0.2 cpu_s_tok=0.45',
  '',
].join('\n');
const LOG_LINES = ['bmoe-server: listening on 127.0.0.1:8765', 'plan: measured storage 3.1 GB/s', 'session: loaded Qwen3-30B-A3B-Q4_K_M.gguf'];

function send(res: Res, status: number, data: unknown, type = 'application/json') {
  res.statusCode = status;
  res.setHeader('Content-Type', type);
  res.end(typeof data === 'string' && type !== 'application/json' ? data : JSON.stringify(data));
}

// A load: measuring, then loading, then ready, a few seconds each.
function startLoad(model?: string) {
  engine.state = 'planning';
  emit('state', info());
  setTimeout(() => {
    engine.state = 'loading';
    emit('state', info());
  }, 2500);
  setTimeout(() => {
    engine.state = 'ready';
    engine.model = { ...MODEL, path: model ?? MODEL.path, name: (model ?? MODEL.path).split('/').pop() ?? MODEL.name };
    emit('state', info());
  }, 5000);
}

async function handle(req: Req, res: Res, next: () => void) {
  const url = new URL(req.url ?? '/', 'http://mock');
  const p = url.pathname;
  const m = req.method ?? 'GET';
  if (!p.startsWith('/api/')) return next();
  const parts = p.split('/').slice(2).map(decodeURIComponent);
  const conv = (cid: string) => conversations.find((c) => c.id === cid);

  if (p === '/api/events') {
    res.statusCode = 200;
    res.setHeader('Content-Type', 'text/event-stream');
    res.setHeader('Cache-Control', 'no-cache');
    res.write(`event: state\ndata: ${JSON.stringify(info())}\n\n`);
    streams.add(res);
    const ping = setInterval(() => res.write(': ping\n\n'), 15000);
    res.on('close', () => {
      clearInterval(ping);
      streams.delete(res);
    });
    return;
  }
  if (p === '/api/info') return send(res, 200, info());
  // The settings' own rows, then the planner's: the Machine screen's steps are drawn from these.
  if (p === '/api/params') return send(res, 200, [...PARAMS, ...PLAN_PARAMS.filter((q) => !PARAMS.some((r) => r.key === q.key))]);
  if (p === '/api/config') return send(res, 200, CONFIG);
  if (p === '/api/models') return send(res, 200, MODELS);
  // A first run: no model on this computer, no model loaded.
  if (p === '/api/mock/first' && m === 'POST') {
    // `{ "gpu": "nvidia" }`: a computer whose NVIDIA driver loads, so the CUDA pack applies.
    const opts = (await body(req)) as { gpu?: string };
    BACKENDS.registered = opts.gpu === 'nvidia' ? ['CPU', 'Vulkan'] : ['CPU', 'Metal'];
    BACKENDS.graphics = [{ backend: BACKENDS.registered[1], description: opts.gpu === 'nvidia' ? 'Example discrete card' : 'Example integrated graphics' }];
    for (const pk of BACKENDS.packs) pk.applies = opts.gpu === 'nvidia' && pk.id === 'cuda';
    MODELS.local = [];
    engine.state = 'empty';
    engine.model = null;
    emit('state', info());
    return send(res, 200, {});
  }
  // A download in about eight seconds, then the file is on disk.
  if (p === '/api/models/download' && m === 'POST') {
    const { id: entryId } = (await body(req)) as { id: string };
    const entry = MODELS.catalog.find((e) => e.id === entryId);
    if (!entry) return send(res, 404, { error: 'no such entry' });
    let got = entry.partial ? (entry.received ?? 0) : 0;
    const step = (entry.bytes - got) / 16;
    const tick = setInterval(() => {
      got = Math.min(entry.bytes, got + step);
      const done = got >= entry.bytes;
      emit('download', { id: entry.id, file: entry.file, received: got, total: entry.bytes, state: done ? 'done' : 'running', error: '' });
      if (done) {
        clearInterval(tick);
        // As the server: the catalog keeps its entry, and the file in the models folder is matched to it.
        entry.partial = false;
        entry.received = entry.bytes;
        MODELS.local.push({ name: entry.file, path: `/home/me/models/${entry.file}`, dir: '/home/me/models', folder: '', role: 'model', files: [entry.file], bytes: entry.bytes, shards: 1, arch: 'qwen3moe', streamable: true, complete: true });
      }
    }, 500);
    return send(res, 200, {});
  }
  if (p === '/api/session/load' && m === 'POST') {
    const { model } = (await body(req)) as { model?: string };
    startLoad(model);
    return send(res, 200, {});
  }
  // The plan's values taken; with `load`, the plan's model loads unless it is already open.
  if (p === '/api/plan/apply' && m === 'POST') {
    const { load } = (await body(req)) as { load?: boolean };
    if (load && engine.model?.path !== PLAN_FIXTURE.model) startLoad(PLAN_FIXTURE.model);
    return send(res, 200, CONFIG);
  }
  if (p === '/api/plan') return send(res, 200, PLAN_FIXTURE);
  // A tried change, priced: a smaller cache is slower, a larger one does not fit; anything else moves nothing.
  if (p === '/api/plan/try' && m === 'POST') {
    const { values = {} } = (await body(req)) as { values?: Record<string, unknown> };
    const cache = Number(values['cache-mb'] ?? values['cache-mib']);
    const base = 1 / PLAN_FIXTURE.predicted.s_per_token;
    const effects: unknown[] = [];
    let rate = base;
    if (cache > 0 && cache < 5000) {
      rate = base * (0.4 + (0.6 * cache) / 5000);
      effects.push({ code: 'speed', tone: 'warn', text: `Answers about ${Math.round((1 - rate / base) * 100)}% slower than the automatic plan.`, before: base, after: rate });
    } else if (cache > 12000) {
      effects.push({ code: 'memory', tone: 'err', text: 'Needs more memory than is free for it: the system may slow everything down, or close the model.' });
    } else {
      effects.push({ code: 'speed', tone: 'ok', text: 'About as fast as the automatic plan.', before: base, after: rate });
    }
    const tried = { ...PLAN_FIXTURE, predicted: { ...PLAN_FIXTURE.predicted, s_per_token: 1 / rate } };
    return send(res, 200, { ...tried, effects, tried: values });
  }
  if (p === '/api/runs') return send(res, 200, { runs: RUNS });
  // Metrics records and the engine log: one record, kept in memory while the mock runs.
  if (p === '/api/metrics/records' && m === 'GET')
    return send(res, 200, { recording: mockRecording, records: mockRecords.map((name) => ({ name, bytes: RECORD_CSV.length, modified: 1797000000, current: false })) });
  if (p === '/api/metrics/recording' && m === 'POST') {
    const { on } = (await body(req)) as { on?: boolean };
    mockRecording = on === true;
    return send(res, 200, { recording: mockRecording });
  }
  if (p.startsWith('/api/metrics/records/')) {
    const name = decodeURIComponent(p.slice('/api/metrics/records/'.length));
    if (!mockRecords.includes(name)) return send(res, 404, { error: 'no such record' });
    if (m === 'DELETE') {
      mockRecords = mockRecords.filter((n) => n !== name);
      return send(res, 200, { ok: true });
    }
    return send(res, 200, RECORD_CSV, 'text/csv');
  }
  if (p === '/api/log') return send(res, 200, { lines: LOG_LINES });
  if (p === '/api/log/text') return send(res, 200, LOG_LINES.join('\n') + '\n', 'text/plain');
  if (p === '/api/discover') return send(res, 200, DISCOVER);
  // The header check of a catalog entry, with the plan's price for this machine.
  if (p === '/api/models/inspect' && m === 'POST') {
    const { id, entry } = (await body(req)) as { id?: string; entry?: string };
    const want = id ?? entry;
    const e = [...MODELS.catalog, ...DISCOVER.models].find((c) => c.id === want);
    if (!e) return send(res, 404, { error: 'no such entry' });
    await wait(400);
    // The server's shape (server/model_inspect.cpp): a 32 GiB machine with 19 GiB a model may hold.
    const GIB = 1024 ** 3;
    const budget = 19 * GIB;
    const n = (e.bytes * 8) / 4.8;
    const room = e.bytes < 200 * GIB;
    const whole = e.bytes <= budget;
    const tok = room ? Math.max(1.5, (whole ? 70 : 45) / Math.sqrt(n / 1e9)) : 0;
    return send(res, 200, {
      id: e.id,
      title: e.title,
      quant: e.quant,
      bytes: e.bytes,
      files: 1,
      model: { readable: true, arch: 'qwen3moe', is_moe: true, streamable: true, n_params: n, n_params_active: n / 10, size_text: `${Math.round(n / 1e9)}B parameters, 4.8 bits each` },
      machine: { residency_budget: budget, budget_if_loaded: budget, memory_total: 32 * GIB, disk_free: 200 * GIB, present_bytes: 0 },
      verdict: {
        downloadable: room,
        mode: whole ? 'plain mmap' : 'streams',
        fit: room ? 'fits' : 'no_disk',
        disk: room ? 'Fits on this disk.' : 'Not enough free storage here to download it.',
        memory: whole ? 'Fits in memory whole.' : 'Streams its experts from storage.',
        headline: '',
        summary: room ? 'Runs here.' : 'Not enough free storage here to download it.',
        tone: room ? 'ok' : 'err',
      },
      estimate: room ? { regime: whole ? 'resident' : 'experts-stream', tok_s: tok, s_per_token: 1 / tok, text: `About ${tok.toFixed(1)} words a second here`, scope: 'machine' } : null,
    });
  }
  if (p === '/api/agent' && m === 'GET')
    return send(res, 200, {
      tools: true,
      commands: true,
      image_limits: { max_images: 8, max_bytes: 16 * 1024 * 1024 },
      agents: [
        { id: 'builtin', name: 'Built-in', available: true },
        { id: 'claude-code', name: 'Claude Code', available: true, missing: [] },
        { id: 'codex', name: 'Codex CLI', available: false, missing: ['npx'] },
        { id: 'opencode', name: 'OpenCode', available: true, missing: [] },
        { id: 'pi', name: 'Pi', available: false, missing: ['pi'] },
      ],
      mcp: [
        {
          name: 'docs',
          command: 'npx',
          state: 'running',
          tools: [{ name: 'docs_search', description: 'Search the documentation' }],
        },
      ],
    });
  if (p === '/api/workspaces' && m === 'GET') return send(res, 200, workspaces);
  if (p === '/api/workspaces' && m === 'POST') {
    const b = await body(req);
    const path = String(b.path ?? '');
    if (!path.startsWith('/')) return send(res, 400, { error: 'not a folder', code: 'not_a_folder' });
    const w = { id: id('w'), name: path.split('/').filter(Boolean).pop() ?? path, path };
    workspaces.push(w);
    return send(res, 200, w);
  }
  if (p === '/api/conversations' && m === 'GET') return send(res, 200, conversations.map(summary));
  if (p === '/api/conversations' && m === 'POST') {
    const b = await body(req);
    const c: Conv = { id: id('c'), title: String(b.title ?? ''), workspace: (b.workspace as string) ?? null, mode: String(b.mode ?? 'ask'), route: String(b.route ?? 'local'), state: 'idle', updated: now(), task: null, items: [] };
    for (const it of (b.items as Item[] | undefined) ?? []) c.items.push({ ...it, id: id('i') });
    conversations.unshift(c);
    return send(res, 200, summary(c));
  }
  if (parts[0] === 'conversations' && parts[1]) {
    const c = conv(parts[1]);
    if (!c) return send(res, 404, { error: 'no such conversation', code: 'not_found' });
    if (parts.length === 2 && m === 'GET') return send(res, 200, c);
    if (parts.length === 2 && m === 'PATCH') {
      Object.assign(c, await body(req));
      touch(c);
      return send(res, 200, summary(c));
    }
    if (parts.length === 2 && m === 'DELETE') {
      conversations.splice(conversations.indexOf(c), 1);
      return send(res, 200, {});
    }
    if (parts[2] === 'messages') {
      if (c.state === 'running') return send(res, 409, { error: 'a run is going on', code: 'busy' });
      const b = await body(req);
      const u: Item = { id: id('u'), kind: 'user', text: String(b.text ?? '') };
      c.items.push(u);
      if (!c.title) c.title = String(u.text).slice(0, 80);
      setTimeout(() => void play(c), 50);
      return send(res, 202, { item: u });
    }
    if (parts[2] === 'edit') {
      const b = await body(req);
      const i = c.items.findIndex((x) => x.id === b.item);
      if (i >= 0) c.items.splice(i);
      const u: Item = { id: id('u'), kind: 'user', text: String(b.text ?? '') };
      upsert(c, u);
      setTimeout(() => void play(c), 50);
      return send(res, 202, {});
    }
    if (parts[2] === 'approval') {
      const b = await body(req);
      const t = c.items.find((x) => x.id === b.item);
      if (t) {
        const ok = b.decision === 'approve';
        upsert(c, { ...t, state: ok ? 'running' : 'denied' });
        setTimeout(() => {
          if (ok) upsert(c, { ...t, state: 'done', result: '> vite build\n✓ built in 412ms' });
          upsert(c, { id: id('a'), kind: 'assistant', text: ok ? 'The build passes.' : 'I did not run the build, as you asked.', streaming: false });
          touch(c, 'idle');
        }, 900);
      }
      return send(res, 200, {});
    }
    if (parts[2] === 'stop') {
      touch(c, 'idle');
      return send(res, 200, {});
    }
    if (parts[2] === 'file') {
      const f = FILES[url.searchParams.get('path') ?? ''];
      if (!f) return send(res, 404, { error: 'no such file', code: 'not_found' });
      res.setHeader('Content-Security-Policy', "sandbox allow-scripts; default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data: blob:; frame-ancestors 'self'");
      return send(res, 200, f[1], f[0]);
    }
  }
  if (p === '/api/skills' && m === 'GET') return send(res, 200, skills);
  if (parts[0] === 'skills' && m === 'PATCH') {
    const s = skills.find((x) => x.name === parts[1]);
    if (s) s.enabled = Boolean((await body(req)).enabled);
    return send(res, 200, {});
  }
  if (parts[0] === 'skills' && (m === 'POST' || m === 'PUT')) {
    const b = await body(req);
    const s = skills.find((x) => x.name === (parts[1] ?? b.name));
    if (s) Object.assign(s, b);
    else skills.push({ name: String(b.name), title: String(b.name), description: String(b.description), source: 'user', enabled: true, body: String(b.body) });
    return send(res, 200, {});
  }
  if (parts[0] === 'skills' && m === 'DELETE') {
    skills.splice(skills.findIndex((x) => x.name === parts[1]), 1);
    return send(res, 200, {});
  }
  if (p === '/api/tasks' && m === 'GET') return send(res, 200, tasks);
  if (parts[0] === 'tasks') {
    if (parts[2] === 'run') return send(res, 200, {});
    if (m === 'POST') tasks.push({ ...(await body(req)), id: id('t'), last_run: null, next_run: now() } as unknown as (typeof tasks)[number]);
    if (m === 'PUT') Object.assign(tasks.find((x) => x.id === parts[1]) ?? {}, await body(req));
    if (m === 'DELETE') tasks.splice(tasks.findIndex((x) => x.id === parts[1]), 1);
    return send(res, 200, {});
  }
  if (p === '/api/providers' && m === 'GET') return send(res, 200, providers);
  if (parts[0] === 'providers') return send(res, 200, {});
  if (p === '/api/connect') return send(res, 200, connectList());
  if (parts[0] === 'connect') {
    const c = connectClients.find((x) => x.id === parts[1]);
    if (!c || !c.writable) return send(res, c ? 400 : 404, { error: 'not an agent Connect can set up' });
    c.state = m === 'DELETE' ? 'off' : 'connected';
    if (m === 'DELETE') return send(res, 200, { state: 'off', files: c.files, kept: [] });
    return send(res, 200, { state: 'connected', files: c.files.map((f) => ({ path: f, backup: `${f}.bmoe-backup`, changed: true })), skipped: [] });
  }
  if (p === '/api/backends') return send(res, 200, BACKENDS);
  // A pack install: progress over three seconds, then installed.
  if (p.startsWith('/api/backends/') && p.endsWith('/install') && m === 'POST') {
    const packId = decodeURIComponent(p.split('/')[3]);
    const pk = BACKENDS.packs.find((x) => x.id === packId);
    if (!pk) return send(res, 404, { error: 'no such pack' });
    for (let i = 1; i <= 6; i++)
      await new Promise<void>((r) => setTimeout(() => {
        emit('backend', { id: pk.id, received: (pk.size * i) / 6, total: pk.size, state: i === 6 ? 'done' : 'running' });
        r();
      }, 500));
    pk.installed = true;
    return send(res, 200, { ok: true, id: pk.id, restart_required: true });
  }
  if (parts[0] === 'backends' && parts[2] === 'install') {
    for (let i = 1; i <= 5; i++) setTimeout(() => emit('backend', { id: parts[1], received: i * 104_000_000, total: 520_000_000, state: i === 5 ? 'done' : 'running' }), i * 300);
    await wait(1600);
    BACKENDS.packs[0].installed = true;
    return send(res, 200, { restart: true });
  }
  if (p === '/api/update') return send(res, 200, { current: '0.39.0', latest: '0.40.0', available: true, notes: 'https://example.com/notes', installer: { url: 'https://example.com/setup', sha256: '0'.repeat(64), size: 1, file: 'setup' } });
  if (p === '/api/update/download') return send(res, 200, { path: '/tmp/installer' });
  return send(res, 404, { error: `the mock has no ${m} ${p}`, code: 'not_found' });
}

// The server's own policy for the UI's files (server/access.cpp), so a preview of the build shows
// what the CSP would refuse. Not in dev mode, where Vite injects styles inline.
const CSP =
  "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; font-src 'self'; connect-src 'self'; " +
  "media-src 'none'; object-src 'none'; frame-src 'self' blob:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'";

/** The mock as a Vite plugin: it answers `/api/*` before the proxy would. */
export function mockServer(): Plugin {
  const install = (server: ViteDevServer | PreviewServer, csp: boolean) => {
    server.middlewares.use((req, res, next) => {
      if (csp && !((req as unknown as Req).url ?? '').includes('/file?')) res.setHeader('Content-Security-Policy', CSP);
      void handle(req as unknown as Req, res as unknown as Res, next);
    });
  };
  return {
    name: 'bmoe-mock-server',
    configureServer: (s) => install(s, false),
    configurePreviewServer: (s) => install(s, true),
  };
}
