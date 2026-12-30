import { describe, expect, it } from 'vitest';
import { MODES } from '../agent';
import { THEMES } from '../theme';
import { t, tp } from './index';
import { en } from './en';

const sources = import.meta.glob('../../**/*.{svelte,ts}', { query: '?raw', import: 'default', eager: true }) as Record<string, string>;
/** The code that names keys: not the tests, not this folder (its paths are `./...`, the dictionary's own). */
const code = Object.entries(sources).filter(([file]) => !file.startsWith('./') && !file.endsWith('.test.ts'));

describe('text', () => {
  it('leaves no word empty', () => {
    for (const [k, v] of Object.entries(en)) expect(v.trim(), k).not.toBe('');
  });

  it('has a word for every key the code names', () => {
    const missing = new Set<string>();
    for (const [file, text] of code) {
      for (const m of text.matchAll(/\bt\('([a-zA-Z0-9_.]+)'/g)) if (!(m[1] in en)) missing.add(`${m[1]} (${file})`);
      for (const m of text.matchAll(/\btp\('([a-zA-Z0-9_.]+)'/g))
        for (const f of ['one', 'other']) if (!(`${m[1]}.${f}` in en)) missing.add(`${m[1]}.${f} (${file})`);
    }
    expect([...missing]).toEqual([]);
  });

  it('names no key the code never uses', () => {
    // A key is used when the code quotes it, or quotes a dotted head it is built from: a plural's
    // base (`tp('a.b', n)`), a family head handed on (`['run.read', n]` then `${key}.first`), or a
    // template head (`nav.${route}`).
    const heads = new Set<string>();
    for (const [, text] of code) {
      for (const m of text.matchAll(/'([a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+)'|"([a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+)"/g)) heads.add(m[1] ?? m[2]);
      for (const m of text.matchAll(/`([a-zA-Z0-9_.]*?[a-zA-Z0-9_]\.)\$\{/g)) heads.add(m[1].slice(0, -1));
      for (const m of text.matchAll(/`([a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+)`/g)) heads.add(m[1]);
    }
    const used = (k: string) => {
      for (let i = k.length; i > 0; i = k.lastIndexOf('.', i - 1)) if (heads.has(k.slice(0, i))) return true;
      return false;
    };
    expect(Object.keys(en).filter((k) => !used(k))).toEqual([]);
  });

  it('has the families the code builds keys from', () => {
    const need = [
      ...MODES.flatMap((m) => [`mode.${m}`, `mode.${m}.desc`, `tasks.mode.${m}`]),
      ...['running', 'waiting', 'done', 'denied', 'error'].map((s) => `tool.state.${s}`),
      ...['today', 'yesterday', 'week', 'month', 'older'].map((b) => `date.${b}`),
      ...['empty', 'planning', 'loading', 'error'].map((s) => `status.${s}`),
      ...['chat', 'models', 'plan', 'settings', 'skills', 'tasks', 'connect', 'setup'].map((r) => `nav.${r}`),
      ...['general', 'providers', 'system', 'engine', 'metrics'].map((s) => `settings.section.${s}`),
      ...THEMES.map((s) => `settings.theme.${s}`),
      ...['bundled', 'user', 'workspace'].map((s) => `skills.source.${s}`),
      ...['once', 'interval', 'daily', 'weekly'].map((k) => `tasks.kind.${k}`),
      ...['you', 'default'].map((s) => `param.source.${s}`),
      ...['measured', 'derived', 'policy', 'operator', 'unprobed'].map((s) => `source.${s}`),
      ...['user', 'plan', 'auto', 'launch'].map((s) => `machine.runs.source.${s}`),
      ...['available', 'downloading', 'partial', 'on_disk', 'loaded', 'incomplete'].map((s) => `models.state.${s}`),
      ...['find', 'pick', 'check', 'download'].map((s) => `hf.step.${s}`),
      ...['compute', 'disk', 'mgmt', 'other'].flatMap((k) => [`metrics.split.${k}`, `metrics.split.${k}.hint`]),
      ...['read', 'edited', 'created', 'listed', 'searched', 'commands', 'pages', 'skills', 'other'].flatMap((k) =>
        ['first', 'next'].flatMap((p) => ['one', 'other'].map((f) => `run.${k}.${p}.${f}`)),
      ),
    ];
    expect(need.filter((k) => !(k in en))).toEqual([]);
  });

  it('fills placeholders and picks plurals', () => {
    expect(t('models.loadTime', { s: '1.5' })).toBe('loaded in 1.5 s');
    expect(tp('providers.models', 1)).toBe('1 model');
    expect(tp('providers.models', 3)).toBe('3 models');
    expect(t('no.such.key')).toBe('no.such.key');
  });
});
