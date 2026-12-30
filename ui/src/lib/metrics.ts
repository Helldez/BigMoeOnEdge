// Live metric math over `token` events. All inputs are the raw per-token fields.
import type { TokenEvent } from './types';

/** Number of tokens confirmed by a timed decode pass (legacy/missing/0 defaults to 1). */
export function batchSize(mtpBatch?: number): number {
  return mtpBatch !== undefined && Number.isFinite(mtpBatch) && mtpBatch > 0 ? Math.floor(mtpBatch) : 1;
}

/** Instantaneous tokens per second from one timed pass's wall time and batch size; 0 when unmeasured. */
export function tokPerSec(wallMs: number, mtpBatch = 1): number {
  return wallMs > 0 ? (1000 * batchSize(mtpBatch)) / wallMs : 0;
}

/** Flash read rate in MiB/s for one token. */
export function mibPerSec(readMib: number, wallMs: number): number {
  return wallMs > 0 ? (readMib * 1000) / wallMs : 0;
}

/** Share of the token's wall time a wall-additive term took (the flash wait), clamped to [0, 1]. */
export function wallShare(termMs: number, wallMs: number): number {
  if (wallMs <= 0) return 0;
  return Math.min(1, Math.max(0, termMs / wallMs));
}

/**
 * Exponential moving average. `prev` null starts the series at the first sample, so the first
 * reading is not dragged toward zero.
 */
export function ema(prev: number | null, sample: number, alpha = 0.2): number {
  if (prev === null || !Number.isFinite(prev)) return sample;
  return prev + alpha * (sample - prev);
}

export interface LiveMetrics {
  last: TokenEvent | null;
  tokS: number | null;
  readMibS: number | null;
  /** Share of the wall the flash wait took (the term the server chose for the run's mode). */
  flashWait: number | null;
  /** Share of the wall compute took on timed passes. */
  computeBusy: number | null;
  tokHistory: number[];
  readHistory: number[];
  emaTokens: number | null;
  emaWallMs: number | null;
  emaReadMib: number | null;
  emaFlashMs: number | null;
  emaComputeMs: number | null;
}

export function emptyLiveMetrics(): LiveMetrics {
  return {
    last: null,
    tokS: null,
    readMibS: null,
    flashWait: null,
    computeBusy: null,
    tokHistory: [],
    readHistory: [],
    emaTokens: null,
    emaWallMs: null,
    emaReadMib: null,
    emaFlashMs: null,
    emaComputeMs: null,
  };
}

/**
 * Applies one `token` event to live metrics.
 * Under speculative decoding a verify decode emits `mtp_batch` events: the first carries the pass
 * cost (`wall_ms > 0`) and the rest are carry-along rows with `wall_ms === 0`. State fields update
 * on every event; rate/bandwidth EMAs and sparklines advance only on timed passes, using a ratio of
 * EMAs (`emaTokens / emaWallMs`) so varying batch sizes stay aligned with `done.tok_s`.
 */
export function applyTokenMetrics(m: LiveMetrics, t: TokenEvent, maxHistory: number): LiveMetrics {
  if (!(t.wall_ms > 0)) return { ...m, last: t };
  const b = batchSize(t.mtp_batch);
  const emaTokens = ema(m.emaTokens, b);
  const emaWallMs = ema(m.emaWallMs, t.wall_ms);
  const emaReadMib = ema(m.emaReadMib, t.read_mib);
  const emaFlashMs = ema(m.emaFlashMs, Math.max(0, t.flash_wait_ms ?? 0));
  const emaComputeMs = ema(m.emaComputeMs, Math.max(0, t.compute_ms ?? 0));
  return {
    last: t,
    tokS: emaWallMs > 0 ? (emaTokens * 1000) / emaWallMs : 0,
    readMibS: emaWallMs > 0 ? (emaReadMib * 1000) / emaWallMs : 0,
    flashWait: wallShare(emaFlashMs, emaWallMs),
    computeBusy: wallShare(emaComputeMs, emaWallMs),
    tokHistory: pushSample(m.tokHistory, tokPerSec(t.wall_ms, b), maxHistory),
    readHistory: pushSample(m.readHistory, mibPerSec(t.read_mib, t.wall_ms), maxHistory),
    emaTokens,
    emaWallMs,
    emaReadMib,
    emaFlashMs,
    emaComputeMs,
  };
}

/** Appends to a bounded history, dropping the oldest samples. Returns a new array. */
export function pushSample(history: readonly number[], sample: number, max: number): number[] {
  const next = history.length >= max ? history.slice(history.length - max + 1) : history.slice();
  next.push(sample);
  return next;
}

/** SVG polyline points for a sparkline of `values` in a `width` x `height` box. */
export function sparklinePoints(values: readonly number[], width: number, height: number): string {
  if (values.length === 0) return '';
  const max = Math.max(...values);
  const min = Math.min(0, ...values);
  const span = max - min || 1;
  const step = values.length > 1 ? width / (values.length - 1) : 0;
  return values
    .map((v, i) => {
      const x = values.length > 1 ? i * step : width;
      const y = height - ((v - min) / span) * height;
      return `${round(x)},${round(y)}`;
    })
    .join(' ');
}

function round(n: number): number {
  return Math.round(n * 10) / 10;
}
