<script lang="ts">
  // While an answer is being written: its writing speed, live, where the finished answer's line
  // (TurnFigures) will land, in the same words, and where the last token's time went as one thin
  // bar in the machine's role colours (computing blue, waiting on storage amber), the same split
  // Metrics draws for a finished answer.
  import { formatNum } from '../../lib/format';
  import { timeShares } from '../../lib/turnMetrics';
  import type { DoneSummary } from '../../lib/types';
  import { server } from '../../stores/server.svelte';
  import { t } from '../../lib/text';

  let m = $derived(server.metrics);
  // The last token's own terms, read as a one-token summary: the split's rule is timeShares' alone.
  let split = $derived.by(() => {
    const k = m.last;
    if (!k || !(k.wall_ms > 0)) return [];
    const one = { tok_s: 1000 / k.wall_ms, compute_s_tok: k.compute_ms / 1000, flash_wait_s_tok: (k.flash_wait_ms ?? 0) / 1000, mgmt_s_tok: k.mgmt_ms / 1000 };
    return timeShares(one as unknown as DoneSummary);
  });
</script>

{#if m.last}
  <div class="live" aria-live="off">
    <span class="rate figure">{t('figure.tg', { rate: formatNum(m.tokS, 1) })}</span>
    {#if split.length}
      <span class="bar" role="img" aria-label={split.map((s) => `${t(`metrics.split.${s.key}`)} ${s.pct}%`).join(', ')}>
        {#each split as s (s.key)}<span class="seg {s.key}" style:flex-grow={s.pct}></span>{/each}
      </span>
    {/if}
  </div>
{/if}

<style>
  .live {
    display: flex;
    align-items: center;
    gap: var(--s3);
    margin: var(--s2) 0 0;
    max-width: 28rem;
    font-size: 0.8125rem;
  }
  .rate {
    font-weight: 600;
    color: var(--text);
    white-space: nowrap;
  }
  .bar {
    flex: 1;
    display: flex;
    gap: 2px;
    height: 4px;
  }
  .seg {
    flex-basis: 0;
    border-radius: var(--pill);
  }
  .compute {
    background: var(--series-3);
  }
  .disk {
    background: var(--series-1);
  }
  .mgmt {
    background: var(--series-5);
  }
  .other {
    background: var(--line-strong);
  }
</style>
