<script lang="ts">
  // One column across two records, on one shared scale: the only way a claim such as "this setting
  // reads less from the disk" is settled. Only the columns both records have are offered.
  import RecordChart from './RecordChart.svelte';
  import RecordFacts from './RecordFacts.svelte';
  import { api, errorText } from '../../lib/api';
  import { column, columnHelp, columnLabel, formatValue, parseRecord, plottable, range, type MetricsRecord } from '../../lib/records';
  import { t } from '../../lib/text';

  let { a, b, onback }: { a: string; b: string; onback: () => void } = $props();
  let ra = $state<MetricsRecord | null>(null);
  let rb = $state<MetricsRecord | null>(null);
  let error = $state('');
  $effect(() => {
    const [na, nb] = [a, b];
    ra = rb = null;
    error = '';
    Promise.all([api.metricsRecord(na), api.metricsRecord(nb)]).then(
      ([ta, tb]) => {
        ra = parseRecord(ta);
        rb = parseRecord(tb);
      },
      (e) => (error = errorText(e)),
    );
  });
  let shared = $derived(ra && rb ? plottable(ra).filter((c) => plottable(rb!).includes(c)) : []);
  let picked = $state('');
  $effect(() => {
    if (!shared.includes(picked)) picked = shared.includes('wall_ms') ? 'wall_ms' : (shared[0] ?? '');
  });
  let sides = $derived(
    ra && rb
      ? [
          { name: a, record: ra, values: column(ra, picked) ?? [], color: 'var(--series-1)' },
          { name: b, record: rb, values: column(rb, picked) ?? [], color: 'var(--series-2)' },
        ]
      : [],
  );
</script>

<div class="head">
  <button type="button" class="small" onclick={onback}>← {t('metrics.records.back')}</button>
  <h3>{t('metrics.records.compare')}</h3>
</div>
{#if error}
  <p class="banner error" role="alert">{t('metrics.records.openFailed')} {error}</p>
{:else if !ra || !rb}
  <div class="skeleton" style:height="6rem"></div>
{:else if shared.length === 0}
  <p class="muted">{t('metrics.records.compare.none')}</p>
{:else}
  <select bind:value={picked} aria-label={t('metrics.records.compare.column')}>{#each shared as c (c)}<option value={c}>{columnLabel(c)}</option>{/each}</select>
  {#if columnHelp(picked)}<p class="muted small">{columnHelp(picked)}</p>{/if}
  <RecordChart series={sides.map((s) => ({ values: s.values, color: s.color }))} label={columnLabel(picked)} height={180} />
  <p class="muted small">{t('metrics.records.compare.axes')}</p>
  {#each sides as s (s.name)}
    {@const r = range(s.values)}
    <div class="side">
      <p class="legend"><span class="swatch" style:background={s.color}></span><span class="figure">{s.name}</span>
        {#if r}<span class="muted small figure">{t('metrics.records.range', { min: formatValue(r.min), mean: formatValue(r.mean), max: formatValue(r.max) })}</span>{/if}
      </p>
      <RecordFacts record={s.record} />
    </div>
  {/each}
{/if}

<style>
  .head {
    display: flex;
    align-items: center;
    gap: var(--s3);
    margin: var(--s2) 0 var(--s3);
  }
  .head h3 {
    margin: 0;
    font-size: var(--fs-base);
  }
  select {
    margin-bottom: var(--s2);
  }
  .side {
    margin-top: var(--s3);
    padding-top: var(--s2);
    border-top: var(--edge) solid var(--line);
  }
  .legend {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--s2);
    margin: 0 0 var(--s2);
    overflow-wrap: anywhere;
  }
  .swatch {
    width: 0.75rem;
    height: 0.25rem;
    border-radius: 2px;
  }
</style>
