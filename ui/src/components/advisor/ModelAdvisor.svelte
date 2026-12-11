<script lang="ts">
  // The models of the catalog set against this machine, for a person choosing one, as a table: does
  // it fit (the server's verdict, drawn as the file against the memory it used: the part held in
  // memory, the part read from storage), how fast would it answer here (the plan's price, once this
  // machine has been measured), and how large is it (its parameters). Ordered three ways: a balance
  // of the two, the best answers that run, the fastest. Beside the table, the picked row: the
  // trade-off chart and the server's sentence for it (AdvisorTable, AdvisorPanel). Nothing here
  // decides what fits: the server does; this only orders and draws what it said.
  import AdvisorPanel from './AdvisorPanel.svelte';
  import AdvisorTable from './AdvisorTable.svelte';
  import { server } from '../../stores/server.svelte';
  import { advisorRow, hideDominated, sortAdvisor, type AdvisorSort } from '../../lib/machine';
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
  const priced = $derived(rows.some((r) => r.tokS));
  const suits = (r: (typeof rows)[number]) => !r.check || (priced ? r.good : r.check.verdict?.runs_here === true);
  let showAll = $state(false);
  const shown = $derived(dominated === 'hide' && !showAll ? rows.filter(suits) : rows);
  const hiddenCount = $derived(rows.length - shown.length);
  // One ruler for every row's bar: the largest model listed. A bar's length is the model's size on
  // it, cyan for what this computer holds in memory, blue for what it would read from storage.
  const ruler = $derived(Math.max(1, ...rows.map((r) => r.bytes || 0)));
  const byId = $derived(new Map(entries.map((e) => [e.id, e])));
  const pending = $derived(entries.some((e) => !advisor.checks[e.id] || advisor.checks[e.id].state === 'pending'));
  // The row the panel speaks of: the one picked, else the first of the order.
  const focus = $derived(rows.find((r) => r.id === selected) ?? (compact ? undefined : rows[0]));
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
    <AdvisorTable rows={shown} {ruler} focusId={focus?.id ?? ''} {byId} {onPick} {action} more={dominated === 'hide' && (hiddenCount > 0 || showAll)} {hiddenCount} bind:showAll />
    {#if !compact}<AdvisorPanel {rows} {focus} {priced} {onPick} />{/if}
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
    font-size: var(--fs-sm);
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
  }
</style>
