<script lang="ts">
  // The models of the catalog set against this machine, for a person choosing one, as a table: does
  // it fit (the server's verdict, drawn as the file against the memory it used: the part held in
  // memory, the part read from storage), how fast would it answer here (the plan's price, once this
  // machine has been measured), and how large is it (its parameters). Ordered three ways: a balance
  // of the two, the best answers that run, the fastest. Beside the table, the picked row: the
  // trade-off chart and the server's sentence for it. Nothing here decides what fits: the server
  // does; this only orders and draws what it said.
  import TradeoffChart from './TradeoffChart.svelte';
  import { server } from '../../stores/server.svelte';
  import { advisorRow, hideDominated, paramsShort, sortAdvisor, type AdvisorSort } from '../../lib/machine';
  import { checkSentence, fitShare } from '../../lib/modelCheck';
  import { modelTitle } from '../../lib/modelName';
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
    compact = false,
    dominated = 'show',
  }: {
    entries: CatalogEntry[];
    selected?: string;
    onPick?: (id: string) => void;
    /** What a row offers beside it (Download, Load), drawn by the screen that owns the action. */
    action?: import('svelte').Snippet<[CatalogEntry]>;
    /** The table alone, without the panel beside it (the first run's pick, which says the verdict itself). */
    compact?: boolean;
    /** `hide` leaves out a model another one here beats on speed, size and bits a weight at once:
     *  for a list of models to get, never for the person's own. */
    dominated?: 'show' | 'hide';
  } = $props();

  let sort = $state<AdvisorSort>('balanced');
  // Speeds are priced from the machine's measurement and set right by the answers it timed: a new
  // measurement (the first load measures) or a finished answer asks again, once this list is shown.
  $effect(() => {
    const p = server.plan;
    advisor.measuredAs(p?.available && !p.none ? `${p.model ?? ''}|${server.turnsDone}` : '');
  });
  $effect(() => advisor.want(entries.map((e) => e.id), selected || undefined));
  const rows = $derived.by(() => {
    const all = entries.map((e) => {
      const c = advisor.checks[e.id];
      return advisorRow(e, c?.state === 'done' ? c.check : null);
    });
    // A list to choose from leaves out what the server does not offer here, not behind "Show more".
    const offered = all.filter((r) => r.check?.verdict?.offered !== false);
    return sortAdvisor(dominated === 'hide' ? hideDominated(offered) : all, sort);
  });
  // A list of models to get shows the ones good here (fit, and at a reader's pace once the machine
  // is priced; only the fit before): the rest wait behind one button. A row not checked yet stays,
  // so the list fills in as answers come instead of starting empty.
  const machinePriced = $derived(rows.some((r) => r.tokS));
  const suits = (r: (typeof rows)[number]) => !r.check || (machinePriced ? r.good : r.check.verdict?.runs_here === true);
  let showAll = $state(false);
  const shown = $derived(dominated === 'hide' && !showAll ? rows.filter(suits) : rows);
  const hiddenCount = $derived(rows.length - shown.length);
  // One ruler for every row's bar: the largest model listed. A bar's length is the model's size on
  // it, cyan for what this computer holds in memory, blue for what it would read from storage.
  const ruler = $derived(Math.max(1, ...rows.map((r) => r.bytes || 0)));
  const byId = $derived(new Map(entries.map((e) => [e.id, e])));
  const priced = $derived(rows.some((r) => r.tokS));
  const pending = $derived(entries.some((e) => !advisor.checks[e.id] || advisor.checks[e.id].state === 'pending'));
  // The row the panel speaks of: the one picked, else the first of the order.
  const focus = $derived(rows.find((r) => r.id === selected) ?? (compact ? undefined : rows[0]));
  const focusCheck = $derived(focus ? advisor.checks[focus.id] : undefined);
</script>

<div class="advisor" class:compact>
  <div class="bar">
    <div class="seg" role="radiogroup" aria-label={t('advisor.sort')}>
      {#each ['balanced', 'quality', 'speed'] as const as s (s)}
        <button type="button" role="radio" aria-checked={sort === s} class:on={sort === s} onclick={() => (sort = s)}>{t(`advisor.sort.${s}`)}</button>
      {/each}
    </div>
    {#if pending}<span class="muted small"><span class="spinner" aria-hidden="true"></span>{t('advisor.checking')}</span>{/if}
  </div>

  <div class="layout">
    <div class="table-box">
      <table>
        <thead>
          <tr>
            <th scope="col">{t('advisor.col.model')}</th>
            <th scope="col">
              {t('advisor.col.fit')}
              <!-- The bars' ruler, once: from nothing to the largest model listed. -->
              <span class="scale figure" aria-hidden="true"><span>0</span><span>{formatBytes(ruler)}</span></span>
            </th>
            <th scope="col" class="num">{t('advisor.col.speed')}</th>
            <th scope="col" class="num">{t('advisor.col.size')}</th>
            {#if action}<th scope="col"><span class="visually-hidden">{t('advisor.col.action')}</span></th>{/if}
          </tr>
        </thead>
        <tbody>
          {#each shown as r (r.id)}
            {@const e = byId.get(r.id)!}
            {@const c = advisor.checks[r.id]}
            {@const fit = c?.state === 'done' ? fitShare(c.check) : null}
            <tr class:sel={r.id === focus?.id}>
              <td class="model">
                <button type="button" class="pick" onclick={() => onPick?.(r.id)} aria-pressed={r.id === focus?.id}>
                  <strong>{modelTitle(r.title)}</strong>
                  <!-- The quantization, what it comes to a weight, and the size: the file's own name only on hover. -->
                  <span class="sub figure" title={r.title}>{#if r.quant}<span class="nw q">{r.quant}</span>{/if}{#if r.params > 0}<span class="nw">{t('advisor.bits', { n: ((8 * r.bytes) / r.params).toFixed(1) })}</span>{/if}<span class="nw">{formatBytes(r.bytes)}</span></span>
                </button>
              </td>
              <td class="fit">
                {#if fit}
                  <span class="fit-cell" title={c?.state === 'done' ? checkSentence(c.check) : undefined}>
                    {#if fit.held !== null}
                      <span class="track" role="img" aria-label={t('advisor.fit.bar', { held: formatBytes(fit.heldBytes), streamed: formatBytes(fit.streamedBytes) })}>
                        <span class="span" style:width="{Math.max(4, (100 * r.bytes) / ruler)}%"><span class="held" style:flex-grow={fit.held}></span>{#if fit.held < 1}<span class="streamed" style:flex-grow={1 - fit.held}></span>{/if}</span>
                      </span>
                    {/if}
                    <span class="word" class:bad={r.tone === 'err'}>{t(`advisor.fit.${fit.kind}`)}</span>
                  </span>
                {:else if c?.state === 'failed'}
                  <span class="muted small" title={c.why}>{t('advisor.notChecked')}</span>
                {:else}
                  <span class="skeleton sk-fit" aria-hidden="true"></span>
                {/if}
              </td>
              <td class="num speed figure">
                {#if r.tokS}
                  <strong>{rateText(r.tokS)}</strong> <span class="muted">{t('machine.tokensPerSecond')}</span>
                {:else if c?.state === 'done'}
                  <span class="muted small">{t('advisor.speed.unmeasured')}</span>
                {:else if !c || c.state === 'pending'}
                  <span class="skeleton sk-num" aria-hidden="true"></span>
                {/if}
              </td>
              <td class="num size figure">
                {#if r.params > 0}{paramsShort(r.params)}{:else if !c || c.state === 'pending'}<span class="skeleton sk-num" aria-hidden="true"></span>{/if}
              </td>
              {#if action}<td class="act">{@render action(e)}</td>{/if}
            </tr>
          {/each}
        </tbody>
      </table>
      {#if dominated === 'hide' && (hiddenCount > 0 || showAll)}
        <button type="button" class="link more-rows" onclick={() => (showAll = !showAll)}>
          {showAll ? t('advisor.showGood') : t('advisor.showAll', { n: hiddenCount })}
        </button>
      {/if}
    </div>

    {#if !compact}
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
    {/if}
  </div>
</div>

<style>
  .advisor {
    display: flex;
    flex-direction: column;
    gap: var(--s3);
    container-type: inline-size;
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
    background: var(--surface);
  }
  .seg button {
    border: 0;
    background: transparent;
    border-radius: var(--pill);
    min-height: 2rem;
    padding: 0 var(--s3);
    font-size: 0.8125rem;
  }
  .seg button.on {
    background: var(--accent-fill);
    color: var(--on-accent);
  }
  .layout {
    display: grid;
    grid-template-columns: minmax(0, 1fr);
    gap: var(--s5);
    align-items: start;
  }
  /* Beside the table from a laptop's width on (the content beside the sidebar of a 1280 px window is
     about 950 px): below it the table would be too narrow for its five columns. */
  @container (min-width: 50rem) {
    .advisor:not(.compact) .layout {
      grid-template-columns: minmax(0, 1fr) 18rem;
    }
    .panel {
      position: sticky;
      top: var(--s4);
    }
  }
  /* The table scrolls inside its own track rather than running under the panel beside it; positioned,
     so what is laid over a row is clipped with it instead of widening the page. */
  .layout > :first-child {
    position: relative;
    min-width: 0;
    overflow-x: auto;
  }
  table {
    font-size: 0.9375rem;
  }
  th {
    padding: var(--s2) var(--s3);
    white-space: nowrap;
  }
  td {
    padding: var(--s3);
    vertical-align: middle;
  }
  .num {
    text-align: right;
  }
  /* The picked row: the selection tint, no bar down its side. */
  tr.sel td {
    background: var(--accent-tint);
  }
  .pick {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 2px;
    min-height: 0;
    padding: 0;
    border: 0;
    background: none;
    text-align: left;
    white-space: normal;
    font-weight: inherit;
    border-radius: var(--radius-sm);
  }
  .pick:hover:not(:disabled) {
    background: none;
  }
  .pick:hover strong {
    text-decoration: underline;
    text-underline-offset: 2px;
  }
  .pick strong {
    font-weight: 650;
  }
  .sub {
    color: var(--muted);
    font-size: 0.8125rem;
  }
  /* The word under its bar, so the column stays as narrow as the bar and the row's action keeps
     its place beside the table instead of scrolling out of it. */
  .fit-cell {
    display: inline-flex;
    flex-direction: column;
    align-items: flex-start;
    gap: var(--s1);
  }
  .track {
    display: flex;
    width: 6rem;
    height: 8px;
    border-radius: var(--pill);
    overflow: hidden;
    background: var(--surface-2);
    flex: none;
  }
  .span {
    display: flex;
    height: 100%;
    gap: 1px;
  }
  /* A part as small as a byte still shows: the blue of a model that only just spills is drawn. */
  .held {
    background: var(--series-2);
    flex-basis: 0;
    min-width: 2px;
  }
  .streamed {
    background: var(--series-1);
    flex-basis: 0;
    min-width: 3px;
  }
  .scale {
    display: flex;
    justify-content: space-between;
    width: 6rem;
    margin-top: 2px;
    padding-top: 2px;
    border-top: var(--edge) solid var(--line-strong);
    font-size: 0.6875rem;
    font-weight: 500;
    color: var(--muted);
  }
  /* One second line in every row: quantization, bits a weight, size, each kept whole. */
  .sub {
    display: flex;
    flex-wrap: wrap;
    min-width: 0;
  }
  .nw {
    flex: none;
    white-space: nowrap;
  }
  .word {
    white-space: nowrap;
    font-size: 0.875rem;
  }
  .bad {
    color: var(--err);
  }
  .speed strong {
    font-size: 1.0625rem;
    font-weight: 700;
  }
  .speed,
  .size {
    white-space: nowrap;
  }
  .sub .nw + .nw::before {
    content: '·';
    padding: 0 0.35em;
  }
  .sub .q {
    color: var(--text);
    font-weight: 600;
  }
  .act {
    text-align: right;
    white-space: nowrap;
  }
  .sk-fit {
    width: 9rem;
    height: 0.75rem;
  }
  .sk-num {
    display: inline-block;
    width: 3.5rem;
    height: 0.9rem;
    vertical-align: middle;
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
    font-size: 1.125rem;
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
  .small {
    font-size: 0.8125rem;
  }
  .spinner {
    display: inline-block;
    width: 0.9em;
    height: 0.9em;
    margin-right: 0.5em;
    border: 2px solid currentColor;
    border-right-color: transparent;
    border-radius: 50%;
    vertical-align: -0.1em;
    animation: spin 0.8s linear infinite;
  }
  @keyframes spin {
    to {
      transform: rotate(360deg);
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .spinner {
      animation: none;
    }
  }
  /* A narrow column: each model is a block, its fit under its name, the figures beside. */
  @container (max-width: 36rem) {
    thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip: rect(0 0 0 0);
    }
    table,
    tbody {
      display: block;
    }
    tr {
      display: grid;
      grid-template-columns: minmax(0, 1fr) auto auto;
      align-items: center;
      gap: var(--s2) var(--s3);
      padding: var(--s3) var(--s2);
      border-bottom: var(--edge) solid var(--line);
    }
    td {
      padding: 0;
      border: 0;
    }
    .model {
      grid-column: 1 / -1;
    }
    .pick strong {
      white-space: normal;
      overflow-wrap: anywhere;
    }
    .fit {
      grid-column: 1 / -1;
    }
    .speed {
      grid-column: 1;
      text-align: left;
    }
    .size {
      grid-column: 2;
    }
    .act {
      grid-column: 3;
    }
    .track {
      width: 6rem;
    }
    tr.sel td {
      background: none;
    }
    tr.sel {
      background: var(--accent-tint);
    }
  }
  .more-rows {
    margin-top: var(--s2);
  }
</style>
