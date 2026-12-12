// A per-token metrics record, as the server writes it (one CSV per loaded model, opt-in): what the
// run was (`#` preamble lines of key=value), one row per token under a header, and a `# summary`
// line per answer. Everything is read by name, so a record from an older or newer engine (fewer
// or more columns, keys in another order) still opens and charts what it has. The phone apps read
// the same files the same way.
import { en } from './text/en';
import { t } from './text';

export interface MetricsRecord {
  header: string[];
  /** One row per token, the cells as written. */
  rows: string[][];
  /** The preamble's key=value pairs, every `#` line but the summaries. */
  info: Record<string, string>;
  /** One per answer, its key=value fields. */
  summaries: Record<string, string>[];
}

/** The columns the server writes, in its order: the glossary explains each. */
export const COLUMNS = [
  'step', 'steps', 'wall_ms', 'io_ms', 'compute_ms', 'mgmt_ms', 'stall_ms', 'flash_wait_ms', 'read_mib', 'cache_hit_pct',
  'cache_budget_mib', 'rss_mib', 'mem_available_mib', 'majflt', 'cpu_ms', 'dense_resident_frac', 'mtp_batch', 'cpu_temp_c', 'turn',
] as const;

const known = (key: string) => key in en;

/** A column's name in words; a column this UI does not know is shown under its own name. */
export function columnLabel(name: string): string {
  return known(`metrics.column.${name}`) ? t(`metrics.column.${name}`) : name;
}

/** What a column measures, in one sentence; empty for a column this UI does not know. */
export function columnHelp(name: string): string {
  return known(`metrics.column.${name}.help`) ? t(`metrics.column.${name}.help`) : '';
}

/** The answers' speeds in a record ("12.5 → 14.3 tok/s"), for its heading; empty with no summary. */
export function speeds(r: MetricsRecord): string {
  const tps = r.summaries.map((s) => Number(s['tok/s'])).filter((v) => Number.isFinite(v) && v > 0);
  return tps.length ? `${tps.map((v) => v.toFixed(1)).join(' → ')} ${t('unit.tokPerSec')}` : '';
}

/** Columns that are an axis or a label, not a measurement to chart. */
const AXES = new Set(['step', 'steps', 'turn']);
/** Columns where -1 means "not sampled yet", missing data rather than a value. */
const NOT_SAMPLED = new Set(['cache_hit_pct', 'dense_resident_frac']);

/** `key=value` tokens separated by spaces; a token without `=` is skipped. */
export function fields(line: string): Record<string, string> {
  const out: Record<string, string> = {};
  for (const tok of line.trim().split(/\s+/)) {
    const eq = tok.indexOf('=');
    if (eq > 0) out[tok.slice(0, eq)] = tok.slice(eq + 1);
  }
  return out;
}

export function parseRecord(text: string): MetricsRecord {
  const lines = text.split(/\r?\n/);
  const info: Record<string, string> = {};
  const summaries: Record<string, string>[] = [];
  let header: string[] = [];
  const rows: string[][] = [];
  for (const line of lines) {
    if (!line.trim()) continue;
    if (line.startsWith('#')) {
      const body = line.slice(1).trim();
      if (body.startsWith('summary')) summaries.push(fields(body.slice('summary'.length)));
      else Object.assign(info, fields(body.replace(/^bmoe_metrics\b/, '')));
      continue;
    }
    if (header.length === 0) header = line.split(',').map((h) => h.trim());
    else rows.push(line.split(','));
  }
  return { header, rows, info, summaries };
}

/**
 * One column's values by row, null where the column is absent from a row, the cell is empty or not
 * a number, or it is the "not sampled" -1. Null keeps every series aligned by row, so two columns
 * pair by position. Undefined when the record has no such column.
 */
export function column(r: MetricsRecord, name: string): (number | null)[] | undefined {
  const i = r.header.indexOf(name);
  if (i < 0) return undefined;
  const sentinel = NOT_SAMPLED.has(name);
  return r.rows.map((row) => {
    const cell = row[i]?.trim();
    if (!cell) return null;
    const v = Number(cell);
    if (!Number.isFinite(v) || (sentinel && v === -1)) return null;
    return v;
  });
}

/** The columns worth a chart: measurements with at least one value. */
export function plottable(r: MetricsRecord): string[] {
  return r.header.filter((h) => !AXES.has(h) && (column(r, h) ?? []).some((v) => v !== null));
}

/** One line of a chart. */
export interface Series {
  values: (number | null)[];
  /** A palette token, e.g. `var(--series-1)`. */
  color: string;
}

export interface Range {
  min: number;
  mean: number;
  max: number;
}

/** The lowest, average and highest of a series' values; null when it has none. */
export function range(values: readonly (number | null)[]): Range | null {
  const v = values.filter((x): x is number => x !== null);
  if (v.length === 0) return null;
  return { min: Math.min(...v), mean: v.reduce((a, b) => a + b, 0) / v.length, max: Math.max(...v) };
}

/** Pearson correlation over the rows where both series have a value; null with fewer than 3 or a flat series. */
export function pearson(a: readonly (number | null)[], b: readonly (number | null)[]): number | null {
  const pairs: [number, number][] = [];
  for (let i = 0; i < Math.min(a.length, b.length); i++) {
    const x = a[i];
    const y = b[i];
    if (x !== null && y !== null) pairs.push([x, y]);
  }
  if (pairs.length < 3) return null;
  const mx = pairs.reduce((s, [x]) => s + x, 0) / pairs.length;
  const my = pairs.reduce((s, [, y]) => s + y, 0) / pairs.length;
  let sxy = 0;
  let sxx = 0;
  let syy = 0;
  for (const [x, y] of pairs) {
    sxy += (x - mx) * (y - my);
    sxx += (x - mx) ** 2;
    syy += (y - my) ** 2;
  }
  if (sxx <= 0 || syy <= 0) return null;
  return sxy / Math.sqrt(sxx * syy);
}

/** How a correlation reads in words, by dictionary key, so the number is not the only cue. */
export function correlationKey(r: number): string {
  const a = Math.abs(r);
  if (a >= 0.8) return r > 0 ? 'metrics.records.r.together' : 'metrics.records.r.opposite';
  if (a >= 0.4) return r > 0 ? 'metrics.records.r.looseTogether' : 'metrics.records.r.looseOpposite';
  return 'metrics.records.r.none';
}

/**
 * SVG path data for one series in a `width` x `height` box on the y scale [lo, hi], x by row over
 * `n` rows. A missing value breaks the line rather than drawing it to zero.
 */
export function seriesPath(values: readonly (number | null)[], n: number, lo: number, hi: number, width: number, height: number): string {
  const span = hi - lo || 1;
  const step = n > 1 ? width / (n - 1) : 0;
  let d = '';
  let pen = false;
  values.forEach((v, i) => {
    if (v === null) {
      pen = false;
      return;
    }
    const x = n > 1 ? i * step : width / 2;
    const y = height - ((v - lo) / span) * height;
    d += `${pen ? 'L' : 'M'}${round(x)},${round(y)}`;
    pen = true;
  });
  return d;
}

/** A series squashed to its own 0..1, for drawing columns of different units on one axis. */
export function normalized(values: readonly (number | null)[]): (number | null)[] {
  const r = range(values);
  if (!r) return values.map(() => null);
  const span = r.max - r.min || 1;
  return values.map((v) => (v === null ? null : (v - r.min) / span));
}

/** A value with enough digits to tell two runs apart, without a column of noise. */
export function formatValue(v: number): string {
  const a = Math.abs(v);
  return v.toFixed(a >= 1000 ? 0 : a >= 10 ? 1 : 2);
}

function round(n: number): number {
  return Math.round(n * 10) / 10;
}
