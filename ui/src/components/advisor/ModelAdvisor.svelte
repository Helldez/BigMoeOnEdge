<script lang="ts">
  // The models of the catalog set against this machine, for a person choosing one: does it fit
  // (the server's verdict, in its words), how fast would it answer here (the plan's price, once this
  // machine has been measured), and how large is it (its parameters and the bits each takes). Ordered
  // three ways: a balance of the two, the best answers that run, the fastest. Nothing here decides
  // what fits: the server does; this only orders what it said.
  import TradeoffChart from './TradeoffChart.svelte';
  import { advisorRow, sortAdvisor, type AdvisorSort } from '../../lib/machine';
  import { checkSentence } from '../../lib/modelCheck';
  import { formatBytes } from '../../lib/format';
  import { rateText } from '../../lib/plan';
  import type { CatalogEntry } from '../../lib/types';
  import { advisor } from '../../stores/advisor.svelte';
  import { t } from '../../lib/text';

  let {
    entries,
    selected = '',
    onPick,
    action,
  }: {
    entries: CatalogEntry[];
    selected?: string;
    onPick?: (id: string) => void;
    /** What a row offers beside it (Download, Load), drawn by the screen that owns the action. */
    action?: import('svelte').Snippet<[CatalogEntry]>;
  } = $props();

  let sort = $state<AdvisorSort>('balanced');
  $effect(() => advisor.want(entries.map((e) => e.id), selected || undefined));
  const rows = $derived(
    sortAdvisor(
      entries.map((e) => {
        const c = advisor.checks[e.id];
        return advisorRow(e, c?.state === 'done' ? c.check : null);
      }),
      sort,
    ),
  );
  const byId = $derived(new Map(entries.map((e) => [e.id, e])));
  const priced = $derived(rows.some((r) => r.tokS));
  const pending = $derived(entries.some((e) => !advisor.checks[e.id] || advisor.checks[e.id].state === 'pending'));
</script>

<div class="advisor">
  <div class="bar">
    <div class="seg" role="radiogroup" aria-label={t('advisor.sort')}>
      {#each ['balanced', 'quality', 'speed'] as const as s (s)}
        <button type="button" role="radio" aria-checked={sort === s} class:on={sort === s} onclick={() => (sort = s)}>{t(`advisor.sort.${s}`)}</button>
      {/each}
    </div>
    {#if pending}<span class="muted small"><span class="spinner" aria-hidden="true"></span>{t('advisor.checking')}</span>{/if}
  </div>

  {#if priced}
    <div class="chart-card"><TradeoffChart {rows} {selected} {onPick} /></div>
  {:else if !pending}
    <p class="muted small">{t('advisor.noSpeed')}</p>
  {/if}

  <ol class="list">
    {#each rows as r, i (r.id)}
      {@const e = byId.get(r.id)!}
      {@const c = advisor.checks[r.id]}
      <li class:sel={r.id === selected}>
        <button type="button" class="pick" onclick={() => onPick?.(r.id)} aria-pressed={r.id === selected}>
          <span class="rank figure">{i + 1}</span>
          <span class="what">
            <strong>{r.title}</strong> <span class="muted figure">{r.quant} · {formatBytes(r.bytes)}</span>
            {#if r.check?.model?.size_text}<span class="size">{r.check.model.size_text}</span>{/if}
          </span>
          <span class="speed figure">
            {#if r.tokS}<span class="big">{rateText(r.tokS)}</span> <span class="muted">{t('machine.wordsPerSecond')}</span>{:else if c?.state === 'pending'}<span class="skeleton sk"></span>{/if}
          </span>
        </button>
        <div class="verdict">
          {#if c?.state === 'done'}
            <span class="dot {r.tone}"></span><span class={r.tone === 'err' ? 'err-text' : ''}>{checkSentence(c.check)}</span>
            {#if c.check.estimate?.scope_text}<span class="muted small"> {c.check.estimate.scope_text}</span>{/if}
          {:else if c?.state === 'failed'}
            <span class="muted small">{t('advisor.failed')}</span>
          {/if}
        </div>
        {#if action}<div class="act">{@render action(e)}</div>{/if}
      </li>
    {/each}
  </ol>
  <p class="muted small">{t('advisor.note')}</p>
</div>

<style>
  .advisor {
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: var(--s3);
    flex-wrap: wrap;
  }
  .seg {
    display: inline-flex;
    border: var(--edge) solid var(--line);
    border-radius: var(--pill);
    padding: 2px;
  }
  .seg button {
    border: 0;
    background: transparent;
    border-radius: var(--pill);
    padding: 0.3rem 0.9rem;
    font-size: 0.88rem;
  }
  .seg button.on {
    background: var(--accent-fill);
    color: var(--on-accent);
  }
  .chart-card {
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    padding: var(--s3);
  }
  .list {
    list-style: none;
    margin: 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  li {
    display: grid;
    grid-template-columns: minmax(0, 1fr) auto;
    gap: var(--s1) var(--s3);
    padding: var(--s3) var(--s4);
    background: var(--surface);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
  }
  li.sel {
    border-color: var(--accent);
    box-shadow: 0 0 0 1px var(--accent);
  }
  .pick {
    grid-column: 1 / -1;
    display: grid;
    grid-template-columns: 1.5rem minmax(0, 1fr) auto;
    gap: var(--s3);
    align-items: center;
    background: none;
    border: 0;
    padding: 0;
    text-align: left;
    color: inherit;
    cursor: pointer;
  }
  .rank {
    color: var(--muted);
  }
  .what {
    display: flex;
    flex-direction: column;
    gap: 0.1rem;
    min-width: 0;
  }
  .size {
    font-size: 0.85rem;
    color: var(--muted);
  }
  .speed {
    text-align: right;
    white-space: nowrap;
  }
  .big {
    font-size: 1.3rem;
    font-weight: 600;
  }
  .sk {
    display: inline-block;
    width: 4rem;
    height: 1.2rem;
  }
  .verdict {
    grid-column: 1;
    padding-left: calc(1.5rem + var(--s3));
    font-size: 0.88rem;
    display: flex;
    align-items: baseline;
    gap: 0.4rem;
    flex-wrap: wrap;
  }
  .act {
    grid-column: 2;
    grid-row: 2;
    justify-self: end;
  }
  .dot {
    width: 0.55rem;
    height: 0.55rem;
    border-radius: 50%;
    background: var(--line-strong);
    flex: none;
    align-self: center;
  }
  .dot.ok {
    background: var(--ok);
  }
  .dot.warn {
    background: var(--warn);
  }
  .dot.err {
    background: var(--err);
  }
  .err-text {
    color: var(--err);
  }
  .small {
    font-size: 0.82rem;
  }
</style>
