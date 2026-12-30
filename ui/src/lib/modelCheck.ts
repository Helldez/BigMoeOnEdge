// The server's check of a model against this machine (`POST /api/models/inspect`), as a first run
// holds it: asked when a model is picked, kept for the visit, shown as the server worded it. No
// threshold and no wording of the verdict lives here: the sentence and its tone are the server's.
import type { CatalogCheck } from './types';

export type CheckState =
  | { state: 'pending' }
  | { state: 'done'; check: CatalogCheck }
  | { state: 'failed'; why: string };

/** The tone the server said its sentence in, as a class a screen colours by; '' where it claimed none. */
export function checkTone(c: CheckState | undefined): 'ok' | 'warn' | 'err' | '' {
  if (c?.state !== 'done') return '';
  const tone = c.check.verdict.tone;
  return tone === 'ok' || tone === 'warn' || tone === 'err' ? tone : '';
}

/** The sentence to show for a finished check: the plain one, or the headline from a server without it. */
export function checkSentence(c: CatalogCheck): string {
  return c.verdict.summary || c.verdict.headline || c.verdict.mode;
}

/**
 * Whether the download may start: not while the check runs (its answer is a second away), and not
 * when the server said the model cannot be downloaded here. A check that could not be made refuses
 * nothing: the download has its own checks.
 */
export function mayDownload(c: CheckState | undefined): boolean {
  if (!c || c.state === 'pending') return false;
  return c.state === 'failed' || c.check.verdict.downloadable;
}

/** How a model sits on this machine, as a code a screen words: whole in memory, streaming its
 *  experts, read back from the file, or the server's refusals. */
export type FitKind = 'whole' | 'streams' | 'reads' | 'tooLarge' | 'noDisk' | 'notModel' | 'unknown';

export interface FitShare {
  kind: FitKind;
  /** The share of the file memory holds (0 to 1); the rest is read from storage. null when the
   *  memory free here is not known, or the model is not one to run. */
  held: number | null;
  /** The bytes memory holds and the bytes read from storage, for words beside the bar. */
  heldBytes: number;
  streamedBytes: number;
}

/**
 * The fit as a bar draws it: the file against the memory the server's verdict used (what is free,
 * plus what the loaded model gives back). Only the server's codes and figures: `fit` says whether
 * the model streams, the budget and the file's size say how much of it memory holds.
 */
export function fitShare(c: CatalogCheck): FitShare {
  const fit = c.verdict.fit ?? '';
  const bytes = c.bytes;
  const budget = c.machine?.budget_if_loaded || c.machine?.residency_budget || 0;
  const none = (kind: FitKind): FitShare => ({ kind, held: null, heldBytes: 0, streamedBytes: 0 });
  if (fit === 'no_disk') return none('noDisk');
  if (fit === 'not_a_model') return none('notModel');
  if (!(budget > 0) || !(bytes > 0)) return none('unknown');
  const heldBytes = Math.min(bytes, budget);
  const share = { held: heldBytes / bytes, heldBytes, streamedBytes: bytes - heldBytes };
  if (fit === 'will_not_fit') return { kind: 'tooLarge', ...share };
  if (bytes <= budget) return { kind: 'whole', ...share };
  return { kind: fit === 'fits' ? 'streams' : 'reads', ...share };
}
