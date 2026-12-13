// What a gguf file is for, as the server reports it (`role`, docs/server-api.md, "Models"): a
// model to chat with, or a companion file that only goes with one. The server decides; this only
// names the answer and keeps the companions apart so they do not read as models.
import { t } from './text';

/** True for a file the server says is not a model to load: a projector, an adapter, a draft head, anything else. */
export function isCompanion(role: string | undefined): boolean {
  // "" is a header that could not be read: nothing is known, so it is not set aside.
  return !!role && role !== 'model';
}

/** A person's word for a role. */
export function roleLabel(role: string): string {
  switch (role) {
    case 'projector':
      return t('role.projector');
    case 'draft':
      return t('role.draft');
    case 'adapter':
      return t('role.adapter');
    case 'model':
      return t('role.model');
    default:
      return t('role.other');
  }
}

/** How many of the models a companion goes with are named; the rest are counted. */
const NAMED = 2;

/** Which of the models listed a companion file goes with, in words; "" where the server does not say. */
export function goesWith(models: readonly string[] | undefined): string {
  if (!models) return '';
  if (!models.length) return t('models.companion.forNone');
  const names = models.slice(0, NAMED).join(', ');
  const n = models.length - NAMED;
  return n > 0 ? t('models.companion.forMore', { names, n }) : t('models.companion.for', { names });
}

/** The models first, the companion files after them, each in the order given. */
export function splitByRole<T extends { role?: string }>(items: readonly T[]): { models: T[]; companions: T[] } {
  const models: T[] = [];
  const companions: T[] = [];
  for (const i of items) (isCompanion(i.role) ? companions : models).push(i);
  return { models, companions };
}

/** The date part of an ISO timestamp, "" when there is none. */
export function isoDate(ts: string | undefined): string {
  return ts && /^\d{4}-\d{2}-\d{2}/.test(ts) ? ts.slice(0, 10) : '';
}
