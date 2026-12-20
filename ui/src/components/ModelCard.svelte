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
  // Beside it, the one action that belongs to the model in use wherever the person is: Unload when one
  // is loaded, Stop while one is measured for or loads.
  import Icon from './Icon.svelte';
  import Moe from './Moe.svelte';
  import { api } from '../lib/api';
  import { prefillShare } from '../lib/agent';
  import { justEnded } from '../lib/ended.svelte';
  import { formatBytes, formatRate } from '../lib/format';
  import { downloadSummary } from '../lib/library';
  import { LOGO, type LogoMood } from '../lib/logo';
  import { heldBytes } from '../lib/machine';
  import { modelTitle } from '../lib/modelName';
  import { engineMood } from '../lib/mood';
  import { href } from '../lib/route';
  import { agent } from '../stores/agent.svelte';
  import { server } from '../stores/server.svelte';
  import { t } from '../lib/text';

  let { compact = false, inline = false, onNavigate = () => {} }: { compact?: boolean; inline?: boolean; onNavigate?: () => void } = $props();

  let info = $derived(server.info);
  let downloads = $derived(downloadSummary(server.downloads));
  // A tool of some conversation waits for the person's yes or no.
  let asking = $derived(agent.conversations.some((c) => c.state === 'waiting'));
  let stateText = $derived(
    !server.connected
      ? t('status.unreachable')
      : !info
        ? t('status.connecting')
        : info.state === 'ready'
          ? info.generating
            ? t('status.generating')
            : asking
              ? t('state.waiting')
              : t('status.ready')
          : t(`status.${info.state}`),
  );
  // Ready, Moe says what the model is at: the open conversation's message being read, an answer
  // being written, an approval waited for, an answer just done.
  const answered = justEnded(() => !!info?.generating, () => '', LOGO.motion.gladMs);
  let mood = $derived.by((): LogoMood => {
    const m = engineMood(server.connected, info?.state);
    if (m !== 'idle') return m;
    if (info?.generating) return agent.prefill && prefillShare(agent.prefill) < 1 ? 'read' : 'write';
    if (asking) return 'ask';
    return answered.now ? 'glad' : 'idle';
  });
  let title = $derived((info?.model?.name ? modelTitle(info.model.name) : null) ?? (info?.state === 'empty' ? t('status.noModel') : ''));
  // Ready and idle: how the model runs and how fast it last wrote, in place of a bare "Ready".
  let detail = $derived.by(() => {
    const m = info?.model;
    if (!m || info?.state !== 'ready') return '';
    // A person reads that it is theirs and private; how it streams and how fast is on Plan.
    return m ? t('model.card.private') : '';
  });

  // What the button beside the card does now, if anything.
  let action = $derived.by((): 'unload' | 'stop' | null => {
    if (!server.connected || !info) return null;
    if (info.state === 'planning' || info.state === 'loading') return 'stop';
    return info.state === 'ready' ? 'unload' : null;
  });
  let unloading = $state(false);
  async function act() {
    if (action === 'stop') return server.stopLoad();
    unloading = true;
    try {
      await api.unload();
    } catch {
      // The engine's next state says whether it unloaded; the button stays to be pressed again.
    } finally {
      unloading = false;
    }
  }
  let actionLabel = $derived(action === 'stop' ? t('model.card.stop') : t('model.card.unload'));
  let actionBusy = $derived(action === 'stop' ? server.stopping : unloading);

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
      { role: 'storage', label: t('machine.storage'), frac: p.host.storage_mibs > 0 ? clamp(read / p.host.storage_mibs) : 0, value: read > 0 ? formatRate(read) : idle },
      { role: 'memory', label: t('machine.memory'), frac: p.host.memory_total > 0 ? clamp(held / p.host.memory_total) : 0, value: held > 0 ? formatBytes(held) : idle },
      { role: 'compute', label: t('meter.compute'), frac: clamp(busy), value: live && busy > 0 ? t('meter.busy', { pct: Math.round(clamp(busy) * 100) }) : idle },
    ];
  });
</script>

{#snippet actionButton()}
  <button type="button" class="ghost icon small act" aria-label={actionLabel} title={actionLabel} disabled={actionBusy} onclick={act}>
    <Icon name={action === 'stop' ? 'stop' : 'close'} size={16} />
  </button>
{/snippet}

{#if inline}
  <span class="inline-wrap">
    <a class="inline" href={href('models')} onclick={onNavigate} aria-label="{stateText}{title ? `, ${title}` : ''}">
      <Moe {mood} size={20} /><span class="word">{stateText}</span>
    </a>
    {#if action}{@render actionButton()}{/if}
  </span>
{:else}
<div class="card" class:compact>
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
{#if action && !compact}{@render actionButton()}{/if}
</div>
{/if}

<style>
  .card {
    position: relative;
  }
  /* Over the card's corner, outside its link: a button inside a link is no button. */
  .card .act {
    position: absolute;
    top: var(--s1);
    right: var(--s1);
  }
  .card:has(.act) .card-link {
    padding-right: calc(var(--s3) + 1.75rem);
  }
  .inline-wrap {
    display: inline-flex;
    align-items: center;
  }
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
    font-size: var(--fs-sm);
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
    font-size: var(--fs-md);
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
    font-size: var(--fs-xs);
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
  .state {
    font-size: var(--fs-xs);
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
</style>
