// What came of the last load that did not open the model (`Info.last_load`), in the words every screen
// says it with.
import { modelTitle } from './modelName';
import { t } from './text';
import type { LastLoad } from './types';

export function lastLoadText(l: LastLoad): string {
  const model = modelTitle(l.model) || l.model;
  if (l.outcome === 'ended_engine') return t('lastLoad.ended', { model });
  return l.message ? t('lastLoad.failed', { model, why: l.message }) : t('lastLoad.failedPlain', { model });
}
