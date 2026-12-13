<script lang="ts">
  // Two columns of one record on one axis, each squashed to its own 0..1 so only the shapes
  // compare (their units differ), with the correlation in a number and in words: "when this rises,
  // does that?"
  import RecordChart from './RecordChart.svelte';
  import { column, columnLabel, correlationKey, formatValue, normalized, pearson, type MetricsRecord } from '../../lib/records';
  import { t } from '../../lib/text';

  let { record, columns }: { record: MetricsRecord; columns: string[] } = $props();
  // Open on the token time against the disk wait: the pair a slow answer is usually about.
  let a = $state('');
  let b = $state('');
  $effect(() => {
    if (!columns.includes(a)) a = columns.includes('wall_ms') ? 'wall_ms' : (columns[0] ?? '');
    if (!columns.includes(b)) b = columns.find((c) => c !== a && (c === 'flash_wait_ms' || c === 'read_mib')) ?? columns.find((c) => c !== a) ?? a;
  });
  let sa = $derived(column(record, a) ?? []);
  let sb = $derived(column(record, b) ?? []);
  let r = $derived(a && b && a !== b ? pearson(sa, sb) : null);
</script>

<section class="correlate" aria-labelledby="corr-title">
  <h3 id="corr-title">{t('metrics.records.correlate')}</h3>
  <div class="pick">
    <label><span class="swatch one"></span><select bind:value={a} aria-label={t('metrics.records.correlate.first')}>{#each columns as c (c)}<option value={c}>{columnLabel(c)}</option>{/each}</select></label>
    <label><span class="swatch two"></span><select bind:value={b} aria-label={t('metrics.records.correlate.second')}>{#each columns as c (c)}<option value={c}>{columnLabel(c)}</option>{/each}</select></label>
  </div>
  <RecordChart
    series={[{ values: normalized(sa), color: 'var(--series-1)' }, { values: normalized(sb), color: 'var(--series-2)' }]}
    label={`${columnLabel(a)}, ${columnLabel(b)}`}
    height={140}
  />
  <p class="figure">{r === null ? t('metrics.records.r.unknown') : t('metrics.records.r.value', { r: formatValue(r), words: t(correlationKey(r)) })}</p>
  <p class="muted small">{t('metrics.records.correlate.axes')}</p>
</section>

<style>
  .correlate h3 {
    margin: var(--s4) 0 var(--s2);
    font-size: var(--fs-base);
  }
  .pick {
    display: flex;
    gap: var(--s3);
    flex-wrap: wrap;
    margin-bottom: var(--s2);
  }
  .pick label {
    display: flex;
    align-items: center;
    gap: var(--s1);
  }
  .swatch {
    width: 0.75rem;
    height: 0.25rem;
    border-radius: 2px;
  }
  .one {
    background: var(--series-1);
  }
  .two {
    background: var(--series-2);
  }
  p {
    margin: var(--s2) 0 0;
  }
</style>
