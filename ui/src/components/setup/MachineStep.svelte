<script lang="ts">
  // The first run's step one: this computer as the planner found it. What a model may hold, and its
  // parts as pictures, each picture the server's (a photo, or a drawing it names); no part is named
  // here. Without a plan, the plain facts the server reports. What comes next (the graphics pack,
  // or the way on) is the caller's, drawn under it.
  import type { Snippet } from 'svelte';
  import PartPicture from '../machine/PartPicture.svelte';
  import { formatBytes, formatRate } from '../../lib/format';
  import { deviceBackend, machineParts, type MachinePart } from '../../lib/machine';
  import type { Info, PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let {
    plan,
    host,
    gfxLine,
    children,
  }: {
    plan: PlanAvailable | null;
    host: Info['host'] | null;
    /** What the graphics are, said under the machine's facts; "" when there is a step to take. */
    gfxLine: string;
    children: Snippet;
  } = $props();

  let holdable = $derived(plan?.host?.holdable ?? 0);
  let gpus = $derived((plan?.devices ?? []).filter((d) => !d.cpu).map((d) => d.description || d.name));
  const gb = (mib: number) => Math.round(mib / 1024);

  interface Part extends MachinePart {
    name: string;
    sub: string;
  }
  // The devices first (the cards before the processor), then the memory and the storage.
  let parts = $derived.by<Part[]>(() => {
    if (!plan) return [];
    const p = plan;
    const all = machineParts(p);
    const order = (x: MachinePart) => (x.device ? Number(x.device.cpu) : x.role === 'memory' ? 2 : 3);
    const words = (x: MachinePart): Part => {
      const d = x.device;
      const h = p.host;
      if (d) {
        const sub = d.cpu
          ? h?.cores
            ? t('setup.part.threads', { n: h.cores })
            : ''
          : [d.own_memory && d.memory_total > 0 ? formatBytes(d.memory_total) : '', deviceBackend(d)].filter(Boolean).join(', ');
        return { ...x, name: d.description || d.name, sub };
      }
      if (x.role === 'memory') return { ...x, name: t('setup.part.memory'), sub: h ? t('setup.part.memory.sub', { total: formatBytes(h.memory_total), free: formatBytes(h.holdable) }) : '' };
      return { ...x, name: t('machine.storage'), sub: h && h.storage_mibs > 0 ? t('machine.storage.rate', { rate: formatRate(h.storage_mibs) }) : '' };
    };
    return [...all].sort((a, b) => order(a) - order(b)).map(words);
  });
</script>

<h1 class="claim">{holdable > 0 ? t('setup.machine.title', { size: formatBytes(holdable) }) : t('setup.machine.unknown')}</h1>
<div class="lead">
  {#if plan?.host?.text}<p>{plan.host.text}</p>{/if}
  <p>{t('setup.machine.streams')}</p>
  <p class="muted">{t('setup.lead')}</p>
</div>
{#if parts.length}
  <ul class="parts">
    {#each parts as p (p.key)}
      <li>
        <div class="pic" class:drawing={!!p.picture && !p.picture.credit}>
          <!-- A drawing takes the ink of the words, as Moe does. -->
          {#if p.picture}<span class="art"><PartPicture picture={p.picture} alt={p.name} /></span>{/if}
        </div>
        <strong>{p.name}</strong>
        {#if p.sub}<span class="sub figure">{p.sub}</span>{/if}
      </li>
    {/each}
  </ul>
{:else if host}
  <p class="muted small">{[t('setup.memory', { gb: gb(host.ram_total_mib) }), t('setup.cores', { n: host.cpu_threads }), ...gpus].join(', ')}</p>
{/if}
{#if gfxLine}<p class="muted small">{gfxLine}</p>{/if}
{@render children()}

<style>
  .claim {
    overflow-wrap: break-word;
    min-width: 0;
    margin: 0;
    font-size: clamp(1.75rem, 1.2rem + 2.2vw, 2.5rem);
    font-weight: 700;
    letter-spacing: -0.025em;
    line-height: 1.12;
    max-width: 28em;
  }
  .lead {
    max-width: 40rem;
    color: var(--muted);
    font-size: var(--fs-lg);
  }
  .lead p {
    margin: 0 0 var(--s1);
  }
  .lead p:first-child {
    color: var(--text);
  }
  .parts {
    list-style: none;
    margin: var(--s2) 0 0;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(min(11rem, calc(50% - var(--s2))), 1fr));
    gap: var(--s4);
  }
  .parts li {
    display: flex;
    flex-direction: column;
    gap: 2px;
    min-width: 0;
  }
  .pic {
    position: relative;
    aspect-ratio: 16 / 9;
    border-radius: var(--radius);
    background: var(--surface-2);
    display: grid;
    place-items: center;
    overflow: hidden;
    margin-bottom: var(--s2);
  }
  /* Laid over the tile, not in its grid track, so a square photo cannot grow past the tile. */
  .art {
    position: absolute;
    inset: 0;
    padding: var(--s2);
    box-sizing: border-box;
  }
  .art :global(img) {
    border-radius: var(--radius-sm);
  }
  /* The server's drawings are coloured files: shown in the ink of the words instead. */
  .drawing .art {
    position: static;
    width: 60%;
    height: 60%;
    padding: 0;
    color: var(--muted);
  }
  .parts strong {
    font-weight: 650;
    overflow-wrap: anywhere;
  }
  .sub {
    color: var(--muted);
    font-size: var(--fs-sm);
  }
</style>
