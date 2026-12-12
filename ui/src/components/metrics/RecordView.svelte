<script lang="ts">
  // One record opened: what the run was, each answer's summary, one small chart per column, and two
  // of its columns side by side. Read once when opened; the file is small (a row per token).
  import Correlate from './Correlate.svelte';
  import RecordChart from './RecordChart.svelte';
  import RecordFacts from './RecordFacts.svelte';
  import { api, errorText } from '../../lib/api';
  import { column, columnHelp, columnLabel, formatValue, parseRecord, plottable, range, type MetricsRecord } from '../../lib/records';
  import { t } from '../../lib/text';

  let { name, onback, ondownload, ondelete }: { name: string; onback: () => void; ondownload: (name: string) => void; ondelete: (name: string) => void } =
    $props();

  let record = $state<MetricsRecord | null>(null);
  let error = $state('');
  $effect(() => {
    const n = name;
    record = null;
    error = '';
    api.metricsRecord(n).then(
      (text) => (record = parseRecord(text)),
      (e) => (error = errorText(e)),
    );
  });
  let columns = $derived(record ? plottable(record) : []);
</script>

<div class="head">
  <button type="button" class="small" onclick={onback}>← {t('metrics.records.back')}</button>
  <span class="figure muted name">{name}</span>
  <button type="button" class="small" onclick={() => ondownload(name)}>{t('metrics.records.download')}</button>
  <button type="button" class="small" onclick={() => ondelete(name)}>{t('action.delete')}</button>
</div>

{#if error}
  <p class="banner error" role="alert">{t('metrics.records.openFailed')} {error}</p>
{:else if !record}
  <div class="skeleton" style:height="6rem"></div>
{:else}
  <RecordFacts {record} />
  <p class="muted small">{t('metrics.records.rows', { n: record.rows.length, columns: record.header.length })}</p>
  {#if columns.length === 0}
    <p class="muted">{t('metrics.records.nothing')}</p>
  {:else}
    <div class="charts">
      {#each columns as c (c)}
        {@const values = column(record, c) ?? []}
        {@const r = range(values)}
        <figure>
          <figcaption title={columnHelp(c)}>
            <span>{columnLabel(c)}</span>
            {#if r}<span class="muted small figure">{t('metrics.records.range', { min: formatValue(r.min), mean: formatValue(r.mean), max: formatValue(r.max) })}</span>{/if}
          </figcaption>
          <RecordChart series={[{ values, color: 'var(--series-1)' }]} label={columnLabel(c)} />
        </figure>
      {/each}
    </div>
    <Correlate {record} {columns} />
  {/if}
{/if}

<style>
  .head {
    display: flex;
    align-items: center;
    gap: var(--s2);
    flex-wrap: wrap;
    margin: var(--s2) 0 var(--s3);
  }
  .name {
    flex: 1;
    min-width: 0;
    overflow-wrap: anywhere;
  }
  .charts {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(min(100%, 15rem), 1fr));
    gap: var(--s3);
    margin: var(--s3) 0;
  }
  figure {
    margin: 0;
  }
  figcaption {
    display: flex;
    flex-direction: column;
    margin-bottom: var(--s1);
    font-size: var(--fs-md);
    font-weight: 550;
    cursor: help;
  }
  figcaption .small {
    font-weight: 400;
  }
</style>
