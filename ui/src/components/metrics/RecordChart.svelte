<script lang="ts">
  // One or more series of a record on one plain line chart, x by token. The series share one y
  // scale (the lowest to the highest value among them), which is what makes two runs comparable;
  // a caller that wants shapes only hands in squashed series. The scale is the values' own range,
  // not from zero, so a column that moves a little (a temperature) still shows how.
  import { range, seriesPath, type Series } from '../../lib/records';

  let { series, label, height = 64 }: { series: Series[]; label: string; height?: number } = $props();
  const WIDTH = 320;
  let n = $derived(Math.max(0, ...series.map((s) => s.values.length)));
  let scale = $derived.by(() => {
    const all = series.flatMap((s) => s.values);
    const r = range(all);
    return r ? { lo: r.min, hi: r.max } : null;
  });
</script>

<svg viewBox="0 0 {WIDTH} {height}" preserveAspectRatio="none" role="img" aria-label={label} style:height="{height}px">
  <title>{label}</title>
  {#if scale}
    {#each series as s, i (i)}
      <path d={seriesPath(s.values, n, scale.lo, scale.hi, WIDTH, height)} fill="none" stroke={s.color} stroke-width="1.5" vector-effect="non-scaling-stroke" />
    {/each}
  {/if}
</svg>

<style>
  svg {
    width: 100%;
    display: block;
    background: var(--surface-2);
    border-radius: var(--radius-sm);
  }
</style>
