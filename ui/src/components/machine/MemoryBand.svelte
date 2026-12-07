<script lang="ts">
  // The machine's memory and the model on one ruler. The top bar is all of this computer's memory:
  // what the system and other apps hold, what the plan holds for the run (the ledger's own rows), what
  // stays free. The bar under it is the model's file at the same scale: the part kept in memory and
  // the part left on storage, read as it writes. A model larger than the memory reads as longer.
  import { formatBytes } from '../../lib/format';
  import { memoryBand, modelSpan } from '../../lib/machine';
  import type { PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();

  const parts = $derived(memoryBand(plan, t('machine.band.other'), t('machine.band.free')));
  const span = $derived(modelSpan(plan));
  // The model bar may run past the memory bar's end; the frame is the longer of the two.
  const frame = $derived(span ? Math.max(1, span.file / span.scale) : 1);
  const pct = (bytes: number, scale: number) => `${(100 * bytes) / scale / frame}%`;
  // What the plan holds is memory's: its rows are steps of the memory colour, the first the strongest.
  const shade = (i: number) => `color-mix(in srgb, var(--series-2) ${Math.max(28, 100 - i * 18)}%, var(--surface))`;
</script>

{#if parts.length}
  {@const total = plan.host?.memory_total ?? 1}
  <div class="band" role="img" aria-label={parts.map((p) => `${p.label} ${formatBytes(p.bytes)}`).join(', ')}>
    <div class="row">
      <span class="name">{t('machine.band.memory')}</span>
      <div class="track">
        {#each parts as p, i (p.key)}
          {@const h = p.kind === 'held' ? parts.slice(0, i).filter((x) => x.kind === 'held').length : 0}
          <span
            class="part {p.kind}"
            style:width={pct(p.bytes, total)}
            style:background={p.kind === 'held' ? shade(h) : undefined}
            title="{p.label}: {formatBytes(p.bytes)}"
          ></span>
        {/each}
      </div>
    </div>
    {#if span}
      <div class="row">
        <span class="name">{t('machine.band.model')}</span>
        <div class="track model">
          <span class="part inmem" style:width={pct(span.inMemory, span.scale)} title={t('machine.band.inMemory')}></span>
          {#if span.onStorage > 0}<span class="part onstorage" style:width={pct(span.onStorage, span.scale)} title={t('machine.band.onStorage')}></span>{/if}
          <span class="edge" style:left={pct(total, span.scale)} title={t('machine.band.edge')}></span>
        </div>
      </div>
    {/if}
    <ul class="legend">
      {#each parts as p, i (p.key)}
        {@const h = p.kind === 'held' ? parts.slice(0, i).filter((x) => x.kind === 'held').length : 0}
        <li><span class="sw {p.kind}" style:background={p.kind === 'held' ? shade(h) : undefined}></span>{p.label} <span class="figure">{formatBytes(p.bytes)}</span></li>
      {/each}
      {#if span && span.onStorage > 0}
        <li><span class="sw onstorage"></span>{t('machine.band.onStorage')} <span class="figure">{formatBytes(span.onStorage)}</span></li>
      {/if}
    </ul>
  </div>
{/if}

<style>
  .band {
    display: flex;
    flex-direction: column;
    gap: var(--s3);
  }
  .row {
    display: grid;
    grid-template-columns: 6.5rem minmax(0, 1fr);
    align-items: center;
    gap: var(--s3);
  }
  .name {
    font-size: 0.8rem;
    color: var(--muted);
  }
  .track {
    position: relative;
    display: flex;
    height: 1.6rem;
    border-radius: var(--radius-sm);
    overflow: visible;
    gap: 2px;
  }
  .track.model {
    height: 0.9rem;
  }
  .part {
    height: 100%;
    border-radius: 3px;
    min-width: 2px;
    transition: width var(--slow) var(--ease);
  }
  .part.other,
  .sw.other {
    background: var(--line);
  }
  .part.free,
  .sw.free {
    background: var(--surface-2);
    box-shadow: inset 0 0 0 1px var(--line);
  }
  .part.inmem {
    background: var(--series-2);
  }
  .part.onstorage,
  .sw.onstorage {
    /* Left on storage, read as it writes: the storage colour, open. */
    background: color-mix(in srgb, var(--series-1) 22%, transparent);
    box-shadow: inset 0 0 0 1.5px var(--series-1);
  }
  /* Where this computer's memory ends, carried down onto the model's bar. */
  .edge {
    position: absolute;
    top: -0.55rem;
    bottom: -0.3rem;
    width: 0;
    border-left: 2px dashed var(--text);
  }
  .legend {
    list-style: none;
    margin: 0;
    padding: 0 0 0 calc(6.5rem + var(--s3));
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s4);
    font-size: 0.82rem;
  }
  .legend li {
    display: inline-flex;
    align-items: center;
    gap: 0.4rem;
  }
  .sw {
    width: 0.8rem;
    height: 0.8rem;
    border-radius: 3px;
    display: inline-block;
  }
  @media (max-width: 640px) {
    .row {
      grid-template-columns: minmax(0, 1fr);
      gap: var(--s1);
    }
    .legend {
      padding-left: 0;
    }
  }
</style>
