<script lang="ts">
  // Speed against size for the models that have both: across, the words a second the plan prices
  // each at here; up, its parameters (more usually answer better). Both on log scales, since a
  // catalog spans 4B to 400B and 0.5 to 100 words a second. The reading pace is marked: right of it
  // a model answers as fast as a person reads. The colour is the machine's role that carries it:
  // memory where the model is held whole, storage where it is read as it answers; a refusal in err.
  import { READING_TOK_S, paramsShort, type AdvisorRow } from '../../lib/machine';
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
  const lg = Math.log10;
  const xr = $derived.by(() => {
    const v = pts.map((p) => lg(p.tokS!)).concat([lg(READING_TOK_S)]);
    return [Math.min(...v) - 0.15, Math.max(...v) + 0.15];
  });
  const yr = $derived.by(() => {
    const v = pts.map((p) => lg(p.params));
    return [Math.min(...v) - 0.15, Math.max(...v) + 0.15];
  });
  const x = (tok: number) => M.l + ((lg(tok) - xr[0]) / (xr[1] - xr[0])) * (W - M.l - M.r);
  const y = (n: number) => H - M.b - ((lg(n) - yr[0]) / (yr[1] - yr[0])) * (H - M.t - M.b);
  // Labels nudged apart: a label that would sit on one above it moves down a line, so close models
  // stay legible. Placed from the top, in the order the points sit.
  const labelY = $derived.by(() => {
    const out = new Map<string, number>();
    const placed: { x: number; y: number }[] = [];
    for (const p of [...pts].sort((a, b) => y(a.params) - y(b.params))) {
      let ly = y(p.params) + 4;
      const px = x(p.tokS!);
      while (placed.some((q) => Math.abs(q.y - ly) < 13 && Math.abs(q.x - px) < 90)) ly += 13;
      placed.push({ x: px, y: ly });
      out.set(p.id, ly);
    }
    return out;
  });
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
</script>

{#if pts.length >= 1}
  <svg viewBox="0 0 {W} {H}" class="chart" role="img" aria-label={t('advisor.chart.label')}>
    <rect x={x(READING_TOK_S)} y={M.t} width={W - M.r - x(READING_TOK_S)} height={H - M.t - M.b} class="zone" />
    <line x1={x(READING_TOK_S)} x2={x(READING_TOK_S)} y1={M.t} y2={H - M.b} class="pace" />
    <text x={x(READING_TOK_S) + 6} y={M.t + 12} class="pace-label">{t('advisor.chart.pace')}</text>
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
        <circle cx={x(p.tokS!)} cy={y(p.params)} r={p.id === selected ? 8 : 6} />
        <text x={x(p.tokS!) + 11} y={labelY.get(p.id)} text-anchor={x(p.tokS!) > W * 0.55 ? 'end' : 'start'} dx={x(p.tokS!) > W * 0.55 ? -20 : 0}>{p.title}</text>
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
    font-size: 11px;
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
    font-size: 10px;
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
    font-size: 10px;
  }
  .axis-label {
    fill: var(--muted);
    font-size: 11px;
  }
  .pt {
    cursor: pointer;
  }
  .pt circle {
    fill: var(--line-strong);
    stroke: var(--surface);
    stroke-width: 2;
    transition: r var(--fast) var(--ease);
  }
  .pt.held circle {
    fill: var(--series-2);
  }
  .pt.streamed circle {
    fill: var(--series-1);
  }
  .pt.err circle {
    fill: var(--err);
  }
  .pt.sel circle {
    stroke: var(--text);
  }
  .pt text {
    fill: var(--text);
    font-size: 11px;
  }
  .pt.sel text {
    font-weight: 650;
  }
  .pt:focus-visible {
    outline: none;
  }
  .pt:focus-visible circle {
    stroke: var(--focus);
    stroke-width: 3;
  }
</style>
