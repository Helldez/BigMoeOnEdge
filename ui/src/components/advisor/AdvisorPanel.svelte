<script lang="ts">
  // Beside the advisor's table, the picked row: the trade-off chart once speeds are priced, and the
  // server's sentence for the row with the figures behind it on asking.
  import TradeoffChart from './TradeoffChart.svelte';
  import { checkSentence } from '../../lib/modelCheck';
  import { modelTitle } from '../../lib/modelName';
  import type { AdvisorRow } from '../../lib/machine';
  import { rateText } from '../../lib/plan';
  import { advisor } from '../../stores/advisor.svelte';
  import { t } from '../../lib/text';

  let { rows, focus, priced, onPick }: { rows: AdvisorRow[]; focus: AdvisorRow | undefined; priced: boolean; onPick?: (id: string) => void } = $props();
  const focusCheck = $derived(focus ? advisor.checks[focus.id] : undefined);
</script>

<aside class="panel" aria-label={t('advisor.panel.title')}>
  <h2>{t('advisor.panel.title')}</h2>
  {#if priced}
    <TradeoffChart {rows} selected={focus?.id ?? ''} {onPick} />
    <p class="legend small">
      <span><i class="key held"></i>{t('advisor.fit.whole')}</span>
      <span><i class="key streamed"></i>{t('advisor.fit.streams')}</span>
    </p>
  {:else}
    <!-- No chart before speeds are known: an empty grey box reads as something broken. -->
    <p class="muted small">{t('advisor.noSpeed')}</p>
  {/if}
  {#if focus}
    <div class="focus" aria-live="polite">
      <strong>{modelTitle(focus.title)}</strong>
      {#if focusCheck?.state === 'done'}
        {@const est = focusCheck.check.estimate}
        <p class:bad={focus.tone === 'err'}>{checkSentence(focusCheck.check)}</p>
        {#if focusCheck.check.model?.size_text || est?.scope_text || est?.calibration || est?.kept}
          <!-- The figures behind the sentence, for whoever asks: the chart itself needs none. -->
          <details class="why small">
            <summary class="muted">{t('advisor.details')}</summary>
            {#if focusCheck.check.model?.size_text}<p class="muted">{focusCheck.check.model.size_text}</p>{/if}
            {#if est?.scope_text}<p class="muted">{est.scope_text}</p>{/if}
            {#if est?.calibration && est.planned_tok_s}
              <p class="muted">{t('advisor.calibrated', { share: Math.round(100 * est.calibration), planned: rateText(est.planned_tok_s) })}</p>
            {/if}
            {#if est?.kept}<p class="muted">{t('advisor.kept')}</p>{/if}
          </details>
        {/if}
      {:else if focusCheck?.state === 'failed'}
        <p class="muted small">{t('advisor.failed')}</p>
      {/if}
    </div>
  {/if}
</aside>

<style>
  /* Beside the table (ModelAdvisor's layout), it stays in view while the table scrolls. */
  @container (min-width: 50rem) {
    .panel {
      position: sticky;
      top: var(--s4);
    }
  }
  .bad {
    color: var(--err);
  }
  .panel {
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    padding: var(--s4);
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .panel h2 {
    overflow-wrap: break-word;
    min-width: 0;
    margin: 0;
    font-size: var(--fs-xl);
  }
  .focus {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    border-top: var(--edge) solid var(--line);
    padding-top: var(--s3);
  }
  .legend {
    display: flex;
    gap: var(--s4);
    margin: calc(-1 * var(--s2)) 0 0;
    color: var(--muted);
  }
  .legend span {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
  }
  .key {
    display: inline-block;
    flex: none;
    width: 0.625rem;
    height: 0.625rem;
    border-radius: 1px;
    box-shadow: 0 0 0 1px var(--shadow);
  }
  .key.held {
    background: var(--series-2);
  }
  .key.streamed {
    background: var(--series-1);
  }
  .focus p {
    margin: 0;
  }
  .why summary {
    cursor: pointer;
  }
  .why p {
    margin-top: var(--s1);
  }
</style>
