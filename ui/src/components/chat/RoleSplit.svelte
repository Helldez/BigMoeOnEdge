<script lang="ts">
  // Where a token's time went, as one thin bar in the machine's role colours (docs/design.md,
  // "Colour"): computing in the compute colour, waiting on storage in the storage colour, the
  // cache's upkeep and the rest in neutrals. It leads an answer's figures once they are opened
  // (TurnFigures): closed, an answer carries no figure.
  import type { TimeShare } from '../../lib/turnMetrics';
  import { t } from '../../lib/text';

  let { shares, legend = false }: { shares: TimeShare[]; legend?: boolean } = $props();
  // In the order the bytes travel on the Machine screen: storage first, then the work, then upkeep.
  const ORDER: TimeShare['key'][] = ['disk', 'compute', 'mgmt', 'other'];
  const ordered = $derived([...shares].sort((a, b) => ORDER.indexOf(a.key) - ORDER.indexOf(b.key)));
  // The words name every part the bar draws, so what is read adds up to the whole: the two roles
  // by name, the cache's upkeep and the unclaimed rest together as one neutral tail.
  const named = $derived.by(() => {
    const rest = ordered.filter((s) => s.key === 'mgmt' || s.key === 'other').reduce((a, s) => a + s.pct, 0);
    const out = ordered.filter((s) => s.key === 'disk' || s.key === 'compute');
    return rest > 0 ? [...out, { key: 'other' as const, pct: rest }] : out;
  });
</script>

{#if shares.length}
  <span class="split">
    <span class="bar" role="img" aria-label={named.map((s) => `${t(`metrics.split.${s.key}`)} ${s.pct}%`).join(', ')}>
      {#each named as s (s.key)}<span class="seg {s.key}" style:flex-grow={s.pct} title="{t(`metrics.split.${s.key}`)} {s.pct}%"></span>{/each}
    </span>
    {#if legend}
      <span class="legend figure" aria-hidden="true">
        {#each named as s (s.key)}<span class="key"><span class="sw {s.key}"></span>{t(`metrics.split.${s.key}`)} {s.pct}%</span>{/each}
      </span>
    {/if}
  </span>
{/if}

<style>
  .split {
    display: flex;
    align-items: center;
    flex-wrap: wrap;
    gap: var(--s1) var(--s3);
    min-width: 0;
  }
  /* One length everywhere, live and done, so the parts compare from answer to answer. */
  .bar {
    flex: none;
    width: 10rem;
    display: flex;
    gap: 2px;
    height: 7px;
  }
  /* Each share a cell edged in ink, so the light compute yellow holds on the sheet. */
  .seg {
    box-shadow: 0 0 0 1px var(--shadow);
  }
  .legend {
    display: flex;
    flex-wrap: wrap;
    gap: 0 var(--s3);
    font-size: var(--fs-xs);
    color: var(--muted);
    font-weight: 500;
  }
  .key {
    display: inline-flex;
    align-items: center;
    gap: var(--s1);
    white-space: nowrap;
  }
  .sw {
    width: 0.5rem;
    height: 0.5rem;
    border-radius: 1px;
    box-shadow: 0 0 0 1px var(--shadow);
  }
  .seg {
    flex-basis: 0;
    border-radius: var(--pill);
  }
  .sw.other {
    background: var(--line-strong);
  }
  .compute,
  .sw.compute {
    background: var(--series-3);
  }
  .disk,
  .sw.disk {
    background: var(--series-1);
  }
  .mgmt {
    background: var(--series-5);
  }
  .other {
    background: var(--line-strong);
  }
</style>
