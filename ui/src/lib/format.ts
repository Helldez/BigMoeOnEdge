// Display formatting and small string helpers.
import { t } from './text';

const UNITS = ['B', 'KiB', 'MiB', 'GiB', 'TiB'];

export function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes < 0) return '?';
  let v = bytes;
  let u = 0;
  while (v >= 1024 && u < UNITS.length - 1) {
    v /= 1024;
    u++;
  }
  return `${v.toFixed(u === 0 ? 0 : v >= 100 ? 0 : 1)} ${UNITS[u]}`;
}

export function formatMib(mib: number): string {
  return formatBytes(mib * 1024 * 1024);
}

export function formatNum(n: number | null | undefined, digits = 1): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return '-';
  return n.toFixed(digits);
}

/** A storage read rate, measured in MiB/s, in the decimal GB/s drives are rated in: the one unit
 *  every screen shows a read rate in. */
export function gbPerSec(mibs: number): number {
  return (mibs * 1024 * 1024) / 1e9;
}

/** A read rate in MiB/s as text with its unit ("1.2 GB/s"). */
export function formatRate(mibs: number, digits = 1): string {
  return `${gbPerSec(mibs).toFixed(digits)} ${t('unit.gbPerSec')}`;
}

/**
 * Shares of a whole as whole percentages that add up to exactly 100 (all zeros when the parts do):
 * each part's floor, then the points left over to the largest remainders, ties to the earlier part.
 * Every UI splits a token's time this way (ui/src/lib/parity.json holds the shared cases), so no
 * screen shows a split of 99 or 101.
 */
export function largestRemainder(parts: readonly number[]): number[] {
  const clean = parts.map((v) => (Number.isFinite(v) && v > 0 ? v : 0));
  const total = clean.reduce((a, b) => a + b, 0);
  if (total <= 0) return clean.map(() => 0);
  const exact = clean.map((v) => (100 * v) / total);
  const pct = exact.map((x) => Math.floor(x));
  let left = 100 - pct.reduce((a, b) => a + b, 0);
  // Array sort is stable, so equal remainders keep their order: the earlier part wins the tie.
  const order = exact.map((x, i) => ({ i, r: x - Math.floor(x) })).sort((a, b) => b.r - a.r);
  for (const { i } of order) {
    if (left <= 0) break;
    pct[i]++;
    left--;
  }
  return pct;
}

export function formatPct(fraction: number, digits = 0): string {
  return `${(fraction * 100).toFixed(digits)}%`;
}

/** Quotes a shell argument that contains whitespace or quotes. */
export function quoteArg(arg: string): string {
  if (arg === '') return '""';
  if (!/[\s"']/.test(arg)) return arg;
  return `"${arg.replace(/(["\\])/g, '\\$1')}"`;
}

/** The `bmoe-cli` command line for a config's `args`. */
export function commandLine(args: readonly string[]): string {
  return ['bmoe-cli', ...args.map(quoteArg)].join(' ');
}

/**
 * The label of a catalog row's action when part of it is already on disk: what is there and the
 * whole, in the binary units every other size on the screen uses, so the button and the progress
 * bar beside it read the same number.
 */
export function resumeLabel(received: number, total: number): string {
  return t('models.resume', { got: formatBytes(received), total: formatBytes(total) });
}

/** Download progress in [0, 1], or null when the total is unknown. */
export function progress(received: number, total: number): number | null {
  if (!(total > 0)) return null;
  return Math.min(1, Math.max(0, received / total));
}
