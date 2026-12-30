<script lang="ts">
  // Speed against size for the models that have both: across, the tokens a second the plan prices
  // each at here; up, its parameters (more usually answer better). Both on log scales, since a
  // catalog spans 4B to 400B and 0.5 to 100 tokens a second. The reading pace is marked: right of it
  // a model answers as fast as a person reads. The colour is the machine's role that carries it:
  // memory where the model is held whole, storage where it is read as it answers; a refusal in err.
  import { paramsShort, readingPace, type AdvisorRow } from '../../lib/machine';
  import { fitShare } from '../../lib/modelCheck';
  import { t } from '../../lib/text';

  let { rows, selected = '', onPick }: { rows: AdvisorRow[]; selected?: string; onPick?: (id: string) => void } = $props();

  // Drawn for the panel beside the table: a narrow, tall field.
  const W = 256;
  const H = 220;
  const M = { l: 44, r: 6, t: 12, b: 34 };
  const role = (p: AdvisorRow) => {
    if (p.tone === 'err') return 'err';
    if (!p.check) return '';
    const k = fitShare(p.check).kind;
    return k === 'whole' ? 'held' : k === 'streams' || k === 'reads' ? 'streamed' : '';
  };
  const pts = $derived(rows.filter((r) => r.tokS && r.tokS > 0 && r.params > 0));
  // The pace the server judged by; the chart draws none of its own.
  const pace = $derived(readingPace(rows));
  const lg = Math.log10;
  const xr = $derived.by(() => {
    const v = pts.map((p) => lg(p.tokS!)).concat(pace ? [lg(pace)] : []);
    return [Math.min(...v) - 0.15, Math.max(...v) + 0.15];
  });
  const yr = $derived.by(() => {
    const v = pts.map((p) => lg(p.params));
    return [Math.min(...v) - 0.15, Math.max(...v) + 0.15];
  });
  const x = (tok: number) => M.l + ((lg(tok) - xr[0]) / (xr[1] - xr[0])) * (W - M.l - M.r);
  const y = (n: number) => H - M.b - ((lg(n) - yr[0]) / (yr[1] - yr[0])) * (H - M.t - M.b);
  // Round ticks inside the range: 1, 2, 5 per decade.
  const ticks = (lo: number, hi: number) => {
    const out: number[] = [];
    for (let e = Math.floor(lo); e <= Math.ceil(hi); e++)
      for (const m of [1, 2, 5]) {
        const v = m * 10 ** e;
        if (lg(v) >= lo && lg(v) <= hi) out.push(v);
      }
    return out;
  };
  // Half a point's side: the picked one larger.
  const half = (id: string) => (id === selected ? 7 : 5);
</script>

{#if pts.length >= 1}
  <svg viewBox="0 0 {W} {H}" class="chart" role="img" aria-label={t('advisor.chart.label')}>
    {#if pace}
      <rect x={x(pace)} y={M.t} width={W - M.r - x(pace)} height={H - M.t - M.b} class="zone" />
      <line x1={x(pace)} x2={x(pace)} y1={M.t} y2={H - M.b} class="pace" />
      <text x={x(pace) + 6} y={M.t + 12} class="pace-label">{t('advisor.chart.pace')}</text>
    {/if}
    {#each ticks(xr[0], xr[1]) as v (v)}
      <line x1={x(v)} x2={x(v)} y1={H - M.b} y2={H - M.b + 4} class="axis" />
      <text x={x(v)} y={H - M.b + 16} text-anchor="middle" class="tick">{v}</text>
    {/each}
    {#each ticks(yr[0], yr[1]) as v (v)}
      <line x1={M.l - 4} x2={W - M.r} y1={y(v)} y2={y(v)} class="grid" />
      <text x={M.l - 8} y={y(v) + 4} text-anchor="end" class="tick">{paramsShort(v)}</text>
    {/each}
    <line x1={M.l} x2={W - M.r} y1={H - M.b} y2={H - M.b} class="axis" />
    <text x={(M.l + W - M.r) / 2} y={H - 6} text-anchor="middle" class="axis-label">{t('advisor.chart.x')}</text>
    <text x={10} y={(M.t + H - M.b) / 2} text-anchor="middle" transform="rotate(-90 10 {(M.t + H - M.b) / 2})" class="axis-label">{t('advisor.chart.y')}</text>
    {#each pts as p (p.id)}
      <g class="pt {role(p)}" class:sel={p.id === selected} role="button" tabindex="0" aria-label={p.title}
        onclick={() => onPick?.(p.id)} onkeydown={(e) => e.key === 'Enter' && onPick?.(p.id)}>
        <rect x={x(p.tokS!) - half(p.id)} y={y(p.params) - half(p.id)} width={2 * half(p.id)} height={2 * half(p.id)} />
        <title>{p.title}</title>
        <!-- No name on the chart: the picked point is drawn larger, named under it in the panel, and
             every point is named on hover and to a screen reader. -->
      </g>
    {/each}
  </svg>
{/if}

<style>
  .chart {
    width: 100%;
    max-width: 22rem;
    height: auto;
    display: block;
    font-size: var(--fs-2xs);
    font-family: var(--ui);
  }
  .zone {
    fill: var(--surface-2);
  }
  .pace {
    stroke: var(--line-strong);
    stroke-dasharray: 4 3;
  }
  .pace-label {
    fill: var(--muted);
    font-size: 0.625rem;
  }
  .axis {
    stroke: var(--line-strong);
  }
  .grid {
    stroke: var(--line);
  }
  .tick {
    fill: var(--muted);
    font-variant-numeric: tabular-nums;
    font-size: 0.625rem;
  }
  .axis-label {
    fill: var(--muted);
    font-size: var(--fs-2xs);
  }
  .pt {
    cursor: pointer;
  }
  /* A point is a role's key, square with an ink edge, as in every legend. */
  .pt rect {
    fill: var(--line-strong);
    stroke: var(--shadow);
    stroke-width: 1;
  }
  .pt.held rect {
    fill: var(--series-2);
  }
  .pt.streamed rect {
    fill: var(--series-1);
  }
  .pt.err rect {
    fill: var(--err);
  }
  .pt.sel rect {
    stroke-width: 2;
  }
  .pt:focus-visible {
    outline: none;
  }
  .pt:focus-visible rect {
    stroke: var(--focus);
    stroke-width: 3;
  }
</style>
