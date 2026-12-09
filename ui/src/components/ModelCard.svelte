<script lang="ts">
  // The loaded model and what the engine is doing, at the foot of the sidebar (docs/screens.md,
  // "The status line"): Moe in the engine's mood, the state in words, the model's name, a running
  // download.
  // It leads to Models, where every one of these is acted on. Ready, it says whether the experts
  // stream from disk and the last answer's speed: the engine's own state, one glance from any
  // screen. `inline` is the phone's form, in the top bar: the dot and the state in one word.
  // Under the name, the machine as an instrument: one meter per role, in the role's colour, the
  // storage's read rate and the compute's share of each token live while the model writes, and
  // the memory the run holds; at rest the two live meters read empty, never a made-up figure.
  import Moe, { type Mood } from './Moe.svelte';
  import { formatBytes } from '../lib/format';
  import { downloadSummary } from '../lib/library';
  import { heldBytes } from '../lib/machine';
  import { modelTitle } from '../lib/modelName';
  import { href } from '../lib/route';
  import { server } from '../stores/server.svelte';
  import { t } from '../lib/text';

  let { compact = false, inline = false, onNavigate = () => {} }: { compact?: boolean; inline?: boolean; onNavigate?: () => void } = $props();

  let info = $derived(server.info);
  let downloads = $derived(downloadSummary(server.downloads));
  let stateText = $derived(
    !server.connected
      ? t('status.unreachable')
      : !info
        ? t('status.connecting')
        : info.state === 'ready'
          ? info.generating
            ? t('status.generating')
            : t('status.ready')
          : t(`status.${info.state}`),
  );
  let mood: Mood = $derived(
    !server.connected || !info || info.state === 'empty' ? 'sleep' : info.state === 'error' ? 'alert' : info.state === 'ready' && !info.generating ? 'idle' : 'busy',
  );
  let title = $derived((info?.model?.name ? modelTitle(info.model.name) : null) ?? (info?.state === 'empty' ? t('status.noModel') : ''));
  // Ready and idle: how the model runs and how fast it last wrote, in place of a bare "Ready".
  let detail = $derived.by(() => {
    const m = info?.model;
    if (!m || info?.state !== 'ready') return '';
    // A person reads that it is theirs and private; how it streams and how fast is on Plan.
    return m ? t('model.card.private') : '';
  });

  interface Meter {
    role: 'storage' | 'memory' | 'compute';
    label: string;
    frac: number;
    value: string;
  }
  const clamp = (x: number) => (Number.isFinite(x) ? Math.min(1, Math.max(0, x)) : 0);
  let meters = $derived.by((): Meter[] => {
    const p = server.plan;
    if (info?.state !== 'ready' || !p?.available || p.error || !p.host) return [];
    const live = !!info.generating && server.metrics.last !== null;
    const m = server.metrics;
    const read = live && m.readMibS !== null ? m.readMibS : 0;
    const last = m.last;
    const busy = live && last && last.wall_ms > 0 ? last.compute_ms / last.wall_ms : 0;
    const held = heldBytes(p);
    const idle = t('meter.idle');
    return [
      { role: 'storage', label: t('machine.storage'), frac: p.host.storage_mibs > 0 ? clamp(read / p.host.storage_mibs) : 0, value: read > 0 ? `${((read * 1048576) / 1e9).toFixed(1)} ${t('machine.storage.unit')}` : idle },
      { role: 'memory', label: t('machine.memory'), frac: p.host.memory_total > 0 ? clamp(held / p.host.memory_total) : 0, value: held > 0 ? formatBytes(held) : idle },
      { role: 'compute', label: t('meter.compute'), frac: clamp(busy), value: live && busy > 0 ? t('meter.busy', { pct: Math.round(clamp(busy) * 100) }) : idle },
    ];
  });
</script>

{#if inline}
  <a class="inline" href={href('models')} onclick={onNavigate} aria-label="{stateText}{title ? `, ${title}` : ''}">
    <Moe {mood} size={20} /><span class="word">{stateText}</span>
  </a>
{:else}
<a class="card-link" class:compact href={href('models')} onclick={onNavigate} title={compact ? `${stateText}${title ? `, ${title}` : ''}` : t('model.card.hint')}>
  <Moe {mood} size={compact ? 22 : 30} />
  {#if compact}
    <span class="visually-hidden">{stateText} {title}</span>
  {:else}
    <span class="text">
      <span class="name">{title || stateText}</span>
      {#if title && title !== stateText}<span class="state">{stateText}</span>{/if}
      {#if meters.length}
        <span class="meters">
          {#each meters as k (k.role)}
            <span class="meter {k.role}">
              <span class="lbl">{k.label}</span>
              <span class="track" aria-hidden="true"><span class="fill" style:transform="scaleX({k.frac})"></span></span>
              <span class="val figure">{k.value}</span>
            </span>
          {/each}
        </span>
      {:else if detail}<span class="state muted">{detail}</span>{/if}
      {#if downloads}
        <span class="state muted figure">{t('model.card.downloading', { pct: downloads.fraction !== null ? Math.round(downloads.fraction * 100) : 0 })}</span>
      {/if}
    </span>
  {/if}
</a>
{/if}

<style>
  .card-link {
    display: flex;
    align-items: center;
    gap: var(--s3);
    padding: var(--s2) var(--s3);
    border: var(--edge) solid var(--line);
    border-radius: var(--radius);
    background: var(--bg);
    color: var(--text);
    text-decoration: none;
    min-height: 3.5rem;
  }
  .card-link {
    transition: background-color 0.12s ease-out, border-color 0.12s ease-out;
  }
  .card-link:hover {
    background: var(--hover);
    border-color: var(--muted);
  }
  .card-link:active {
    background: var(--surface);
  }
  @media (prefers-reduced-motion: reduce) {
    .card-link {
      transition: none;
    }
  }
  .card-link.compact {
    justify-content: center;
    padding: 0;
    width: 2.25rem;
    min-height: 2.25rem;
    margin: 0 auto;
    border-radius: var(--radius-sm);
  }
  .inline {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
    min-height: 44px;
    padding: 0 var(--s2);
    color: var(--muted);
    font-size: 0.8125rem;
    text-decoration: none;
    white-space: nowrap;
  }
  .text {
    display: flex;
    flex-direction: column;
    min-width: 0;
    overflow: hidden;
  }
  .name {
    font-size: 0.875rem;
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .meters {
    display: grid;
    grid-template-columns: auto 1fr auto;
    gap: 3px var(--s2);
    margin-top: var(--s1);
    font-size: 0.75rem;
  }
  .meter {
    --role: var(--series-3);
    display: contents;
  }
  .meter.storage {
    --role: var(--series-1);
  }
  .meter.memory {
    --role: var(--series-2);
  }
  .lbl {
    color: var(--muted);
  }
  /* A meter is a row of cells, like an instrument's level: the track and its fill cut by one mask. */
  .track {
    align-self: center;
    height: 7px;
    background: var(--shell-hi);
    overflow: hidden;
    -webkit-mask: url('/mat/cells.svg') 0 0 / 6px 100% repeat-x;
    mask: url('/mat/cells.svg') 0 0 / 6px 100% repeat-x;
  }
  .fill {
    display: block;
    height: 100%;
    background: var(--role);
    transform-origin: left;
    transition: transform 0.4s ease-out;
  }
  .val {
    color: var(--text);
    text-align: right;
  }
  @media (prefers-reduced-motion: reduce) {
    .fill {
      transition: none;
    }
  }
  .state {
    font-size: 0.75rem;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
</style>
