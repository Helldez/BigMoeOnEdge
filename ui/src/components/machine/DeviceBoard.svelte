<script lang="ts">
  // The machine as the plan uses it, drawn left to right the way the bytes travel: the storage that
  // holds the model's file, the memory the plan fills, and every device that computes, each with
  // its picture and what it does in this plan. As long as the machine makes it: one plate per
  // device the plan saw, with no list of devices of its own.
  import DevicePlate from './DevicePlate.svelte';
  import { formatBytes } from '../../lib/format';
  import { deviceTone } from '../../lib/plan';
  import type { PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();

  const host = $derived(plan.host);
  const streamed = $derived(plan.regime === 'experts-stream' && !plan.streaming_declined);
  const gbs = $derived(host && host.storage_mibs > 0 ? (host.storage_mibs * 1048576) / 1e9 : 0);
  const devices = $derived(
    [...(plan.devices ?? [])].sort((a, b) => Number(b.status === 'used') - Number(a.status === 'used')),
  );
  // Which device computes the prompt and which the answer, by the names the system gives them.
  const named = (id: string) => {
    const d = plan.devices?.find((x) => x.name === id);
    return d?.description && d.description !== id ? d.description : id;
  };
  const lanes = $derived(plan.summary?.lanes ?? []);
</script>

<div class="board">
  {#if host}
    <div class="stage">
      <DevicePlate
        picture={host.storage_picture}
        name={t('machine.storage')}
        sub={gbs > 0 ? t('machine.storage.rate', { rate: gbs.toFixed(1) }) : ''}
        roles={[{ text: t('machine.storage.holds', { size: formatBytes(plan.model_facts?.file_bytes ?? 0) }) }]}
        why={streamed ? t('machine.storage.streams') : t('machine.storage.once')}
        tone={streamed ? 'ok' : ''}
      />
    </div>
    <div class="flow" aria-hidden="true">
      <span class="arrow"></span>
      <span class="flow-text figure">{streamed ? t('machine.flow.stream') : t('machine.flow.load')}</span>
    </div>
    <div class="stage">
      <DevicePlate
        picture={host.memory_picture}
        name={t('machine.memory.name', { size: formatBytes(host.memory_total) })}
        sub={t('machine.memory.free', { size: formatBytes(host.holdable) })}
        roles={(plan.memory?.pools?.[0]?.rows ?? []).filter((r) => !r.in_turn && r.bytes > 0).map((r) => ({ text: `${r.label ?? r.name} ${formatBytes(r.bytes)}` }))}
        tone="ok"
      />
    </div>
    <div class="flow" aria-hidden="true">
      <span class="arrow"></span>
      <span class="flow-text figure">{t('machine.flow.compute')}</span>
    </div>
  {/if}
  <div class="stage compute" class:many={devices.length > 1}>
    {#each devices as d (d.name)}
      <DevicePlate
        picture={d.picture}
        name={d.description || d.name}
        sub={[d.backend && d.backend !== d.description ? d.backend : '', d.own_memory && d.memory_total > 0 ? t('machine.device.own', { size: formatBytes(d.memory_total) }) : '', d.rate_text ?? ''].filter(Boolean).join(' · ')}
        roles={d.badge ? [{ text: d.badge, tone: deviceTone(d) }] : []}
        why={d.why}
        dim={d.status !== 'used'}
        tone={d.status === 'used' ? 'ok' : ''}
      />
    {/each}
  </div>
</div>
{#if lanes.length}
  <p class="lanes">
    {#each lanes as l (l.phase)}<span><strong>{l.label ?? l.phase}</strong> {l.on.map(named).join(' + ')}</span>{/each}
  </p>
{/if}
{#if plan.devices_none_text}<p class="muted none">{plan.devices_none_text}</p>{/if}

<style>
  .lanes {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s5);
    margin: var(--s3) 0 0;
    font-size: 0.9rem;
  }
  .lanes strong {
    font-weight: 600;
    margin-right: 0.35rem;
  }
  .board {
    display: grid;
    grid-template-columns: minmax(0, 1fr) 4.5rem minmax(0, 1fr) 4.5rem minmax(0, 1.6fr);
    align-items: stretch;
    gap: 0;
  }
  .stage {
    display: flex;
    flex-direction: column;
    min-width: 0;
  }
  .compute {
    display: grid;
    gap: var(--s3);
    grid-template-columns: minmax(0, 1fr);
  }
  .compute.many {
    grid-template-columns: repeat(auto-fit, minmax(10.5rem, 1fr));
  }
  .flow {
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: var(--s2);
    padding: 0 var(--s1);
    min-width: 0;
  }
  .arrow {
    position: relative;
    width: 100%;
    height: 2px;
    background: repeating-linear-gradient(90deg, var(--accent) 0 6px, transparent 6px 10px);
    background-size: 20px 2px;
    animation: flow 1.2s linear infinite;
  }
  .arrow::after {
    content: '';
    position: absolute;
    right: -1px;
    top: -4px;
    border: 5px solid transparent;
    border-left: 7px solid var(--accent);
    border-right: 0;
  }
  @keyframes flow {
    to {
      background-position: 20px 0;
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .arrow {
      animation: none;
    }
  }
  .flow-text {
    font-size: 0.68rem;
    color: var(--muted);
    text-align: center;
    display: flex;
    flex-direction: column;
    gap: 0.15rem;
    overflow-wrap: anywhere;
  }
  .none {
    margin: var(--s3) 0 0;
    font-size: 0.9rem;
  }
  @media (max-width: 1100px) {
    .board {
      grid-template-columns: minmax(0, 1fr);
    }
    .flow {
      flex-direction: row;
      padding: var(--s2) 0;
      justify-content: flex-start;
    }
    .arrow {
      width: 2px;
      height: 2rem;
      flex: none;
      margin-left: 2rem;
      background: repeating-linear-gradient(180deg, var(--accent) 0 6px, transparent 6px 10px);
      background-size: 2px 20px;
    }
    .arrow::after {
      right: auto;
      left: -4px;
      top: auto;
      bottom: -2px;
      border: 5px solid transparent;
      border-top: 7px solid var(--accent);
      border-bottom: 0;
    }
    @keyframes flow {
      to {
        background-position: 0 20px;
      }
    }
    .flow-text {
      text-align: left;
    }
    .stage:not(.compute) {
      max-width: 22rem;
    }
  }
</style>
