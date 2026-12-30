<script lang="ts">
  // The machine as the plan uses it, drawn the way the bytes travel: the storage that holds the
  // model's file, a flow in the storage's colour for what it reads (thick while the model streams,
  // a thin dashed one when it loads once), the memory the plan fills, a flow in the memory's colour
  // to every device that computes, and from each of them a flow in the compute colour to the one
  // result: the speed of the last answer. As long as the machine makes it: one part per device the
  // plan saw, none for a storage or a memory the plan did not report, no result figure before a
  // measurement. The flows are drawn between the parts' plates wherever the layout put them, so a
  // narrow window stacks the same parts and the same flows top to bottom.
  import DevicePlate from './DevicePlate.svelte';
  import Readout from '../Readout.svelte';
  import { formatBytes, gbPerSec } from '../../lib/format';
  import { heldBytes, heldRows, modelSpan } from '../../lib/machine';
  import { deviceTone, rateText, speedCheck } from '../../lib/plan';
  import type { PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';

  let { plan }: { plan: PlanAvailable } = $props();

  const host = $derived(plan.host);
  const streamed = $derived(plan.regime === 'experts-stream' && !plan.streaming_declined);
  const gbs = $derived(host && host.storage_mibs > 0 ? gbPerSec(host.storage_mibs) : 0);
  const span = $derived(modelSpan(plan));
  const rows = $derived(heldRows(plan));
  const held = $derived(heldBytes(plan));
  const devices = $derived(
    [...(plan.devices ?? [])].sort((a, b) => Number(b.status === 'used') - Number(a.status === 'used')),
  );
  // Which device computes the prompt and which the answer, by the names the system gives them.
  const named = (id: string) => {
    const d = plan.devices?.find((x) => x.name === id);
    return d?.description && d.description !== id ? d.description : id;
  };
  const lanes = $derived(plan.summary?.lanes ?? []);
  const check = $derived(speedCheck(plan.predicted, plan.measured));

  /** A figure as formatBytes words it, split so the number is set large and the unit small. */
  const split = (s: string) => {
    const i = s.lastIndexOf(' ');
    return i > 0 ? { n: s.slice(0, i), u: s.slice(i + 1) } : { n: s, u: '' };
  };
  const heldFig = $derived(split(formatBytes(held)));

  // ── the flows ────────────────────────────────────────────────────────────────────────────────
  let stage = $state<HTMLElement>();
  let storageEl = $state<HTMLElement>();
  let memoryEl = $state<HTMLElement>();
  let resultEl = $state<HTMLElement>();
  let deviceEls = $state<(HTMLElement | undefined)[]>([]);

  type Role = 'storage' | 'memory' | 'compute';
  interface Edge {
    from: HTMLElement;
    to: HTMLElement;
    role: Role;
    heavy?: boolean;
    dashed?: boolean;
    /** A small side step when two flows share a path in the stacked layout. */
    shift?: number;
  }
  interface Drawn {
    d: string;
    role: Role;
    heavy?: boolean;
    dashed?: boolean;
  }
  const edges = $derived.by(() => {
    const out: Edge[] = [];
    if (storageEl && memoryEl) out.push({ from: storageEl, to: memoryEl, role: 'storage', heavy: streamed, dashed: !streamed });
    const used = devices.map((d, i) => ({ d, el: deviceEls[i] })).filter((x) => x.d.status === 'used' && x.el);
    const source = memoryEl;
    if (source) for (const u of used) out.push({ from: source, to: u.el!, role: 'memory', shift: -4 });
    if (resultEl) {
      for (const u of used) out.push({ from: u.el!, to: resultEl, role: 'compute', shift: 4 });
      if (!used.length && source) out.push({ from: source, to: resultEl, role: 'memory' });
    }
    return out;
  });

  let drawn = $state<Drawn[]>([]);
  let label = $state<{ x: number; y: number; stacked: boolean } | null>(null);
  let box = $state({ w: 0, h: 0 });

  const plates = () => [storageEl, memoryEl, ...deviceEls].filter((el): el is HTMLElement => !!el);

  function draw() {
    if (!stage) return;
    const s = stage.getBoundingClientRect();
    box = { w: s.width, h: s.height };
    const out: Drawn[] = [];
    label = null;
    for (const e of edges) {
      const a = e.from.getBoundingClientRect();
      const b = e.to.getBoundingClientRect();
      const side = b.left >= a.right - 1;
      let d: string;
      let mid: { x: number; y: number };
      if (side) {
        // Side by side: out of the right edge, into the left one, an S between.
        const x1 = a.right - s.left;
        const y1 = a.top + a.height / 2 - s.top;
        const x2 = b.left - s.left;
        const y2 = b.top + b.height / 2 - s.top;
        const mx = (x1 + x2) / 2;
        d = `M${x1} ${y1} C${mx} ${y1} ${mx} ${y2} ${x2} ${y2}`;
        mid = { x: mx, y: (y1 + y2) / 2 };
      } else {
        // Stacked: out of the bottom, into the top.
        const k = e.shift ?? 0;
        const x1 = a.left + a.width / 2 - s.left + k;
        const y1 = a.bottom - s.top;
        const x2 = b.left + b.width / 2 - s.left + k;
        const y2 = b.top - s.top;
        const my = (y1 + y2) / 2;
        // A plate between the two (a device this run does not use, stacked before the result) would
        // have the line run across it: the line leaves by the side instead and runs down the
        // gutter left of the column, into the other end's side.
        const across = plates().some((el) => {
          if (el === e.from || el === e.to) return false;
          const r = el.getBoundingClientRect();
          const x = Math.min(x1, x2) + s.left;
          return r.left < x && r.right > x && r.bottom > a.bottom && r.top < b.top;
        });
        if (across) {
          // Halfway across the mat's own margin, whatever the layout made it.
          const gx = (Math.min(a.left, b.left) - s.left) / 2 + k;
          const ya = a.top + a.height / 2 - s.top;
          const yb = b.top + b.height / 2 - s.top;
          d = `M${a.left - s.left} ${ya} H${gx} V${yb} H${b.left - s.left}`;
          mid = { x: gx, y: (ya + yb) / 2 };
        } else {
          d = `M${x1} ${y1} C${x1} ${my} ${x2} ${my} ${x2} ${y2}`;
          mid = { x: Math.max(x1, x2), y: my };
        }
      }
      if (e.role === 'storage') label = { ...mid, stacked: !side };
      out.push({ d, role: e.role, heavy: e.heavy, dashed: e.dashed });
    }
    drawn = out;
  }

  $effect(() => {
    const els = edges.flatMap((e) => [e.from, e.to]);
    if (!stage) return;
    const ro = new ResizeObserver(() => draw());
    ro.observe(stage);
    for (const el of new Set(els)) ro.observe(el);
    draw();
    return () => ro.disconnect();
  });

  const flowText = $derived(
    streamed && span && span.onStorage > 0 ? t('machine.flow.streams', { size: formatBytes(span.onStorage) }) : streamed ? t('machine.flow.stream') : t('machine.flow.load'),
  );
</script>

<div class="wrap">
<div class="stage mat" class:hosted={!!host} bind:this={stage} role="group" aria-label={t('machine.stage')}>
  <svg class="flows" width={box.w} height={box.h} viewBox="0 0 {box.w || 1} {box.h || 1}" aria-hidden="true">
    {#each drawn as f, i (i)}
      {#if f.role === 'compute'}<path d={f.d} class="flow casing" class:heavy={f.heavy} class:dashed={f.dashed} />{/if}
      <path d={f.d} class="flow {f.role}" class:heavy={f.heavy} class:dashed={f.dashed} />
    {/each}
  </svg>
  {#if host && label && !label.stacked}
    <span class="flow-label figure" style:left="{label.x}px" style:top="{label.y}px">{flowText}</span>
  {/if}

  {#if host}
    <div class="part storage-part">
      <DevicePlate
        role="storage"
        picture={host.storage_picture}
        name={t('machine.storage')}
        figure={gbs > 0 ? gbs.toFixed(1) : ''}
        unit={gbs > 0 ? t('unit.gbPerSec') : ''}
        sub={t('machine.storage.holds', { size: formatBytes(plan.model_facts?.file_bytes ?? 0) })}
        why={streamed ? t('machine.storage.streams') : t('machine.storage.once')}
        bind:anchor={storageEl}
      />
      <!-- Stacked, the flow runs down beside the storage's own words: its label follows them. -->
      {#if label?.stacked}<p class="flow-note figure">{flowText}</p>{/if}
    </div>
    <div class="part memory-part">
      <DevicePlate
        role="memory"
        picture={host.memory_picture}
        name={t('machine.memory.name', { size: formatBytes(host.memory_total) })}
        figure={held > 0 ? heldFig.n : ''}
        unit={held > 0 ? `${heldFig.u} ${t('machine.memory.held')}` : ''}
        sub={t('machine.memory.free', { size: formatBytes(host.holdable) })}
        why={rows.map((r) => `${r.label ?? r.name} ${formatBytes(r.bytes)}`).join(', ')}
        bind:anchor={memoryEl}
      />
    </div>
  {/if}

  <div class="part compute-part" class:many={devices.length > 1}>
    {#each devices as d, i (d.name)}
      <DevicePlate
        role="compute"
        picture={d.picture}
        name={d.description || d.name}
        sub={[d.backend && d.backend !== d.description ? d.backend : '', d.own_memory && d.memory_total > 0 ? t('machine.device.own', { size: formatBytes(d.memory_total) }) : ''].filter(Boolean).join(', ')}
        roles={d.badge ? [{ text: d.badge, tone: deviceTone(d) }] : []}
        why={[d.rate_text, d.why].filter(Boolean).join('. ')}
        dim={d.status !== 'used'}
        bind:anchor={deviceEls[i]}
      />
    {/each}
    {#if plan.devices_none_text}<p class="muted none">{plan.devices_none_text}</p>{/if}
  </div>

  <div class="part result-part">
    <span class="end" bind:this={resultEl} aria-hidden="true"></span>
    <div class="result" aria-live="polite">
      {#if check.measuredTokS !== null}
        <p class="big"><Readout value={rateText(check.measuredTokS)} size="clamp(3rem, 8cqi, 5rem)" /></p>
        <p class="said">{t('machine.result.measured')}</p>
        {#if plan.speed_check}
          <p class="said"><span class="badge {plan.speed_check.tone === 'ok' ? 'ok' : 'warn'}">{plan.speed_check.badge}</span> {plan.speed_check.against}</p>
        {/if}
      {:else if check.predictedTokS !== null}
        <p class="said">{t('machine.result.expected', { rate: rateText(check.predictedTokS) })}</p>
      {:else}
        <p class="said">{t('machine.result.none')}</p>
      {/if}
    </div>
  </div>
</div>
</div>
{#if lanes.length}
  <p class="lanes">
    {#each lanes as l (l.phase)}<span><strong>{l.label ?? l.phase}</strong> {l.on.map(named).join(' + ')}</span>{/each}
  </p>
{/if}

<style>
  .wrap {
    --pic: 6.5rem;
    container-type: inline-size;
  }
  .stage {
    position: relative;
    display: grid;
    grid-template-columns: minmax(0, 1fr) minmax(0, 1.25fr);
    grid-template-areas: 'compute result';
    column-gap: clamp(3rem, 7cqi, 5.5rem);
    row-gap: var(--s5);
    align-items: center;
    /* The parts lie on the cutting mat, framed like the bench they are on. */
    padding: var(--s6) var(--s5) var(--s5) var(--s6);
    border: var(--edge) solid var(--line-strong);
    border-radius: var(--radius);
  }
  .stage.hosted {
    grid-template-columns: minmax(0, 1fr) minmax(0, 1fr) minmax(0, 1fr) minmax(0, 1fr);
    grid-template-areas: 'storage memory compute result';
  }
  .flows {
    position: absolute;
    inset: 0;
    pointer-events: none;
    overflow: visible;
  }
  .flow {
    fill: none;
    stroke-width: 3;
    stroke-linecap: square;
  }
  .flow.storage {
    stroke: var(--series-1);
  }
  .flow.memory {
    stroke: var(--series-2);
  }
  .flow.compute {
    stroke: var(--series-3);
  }
  /* The yellow runs over an ink casing a pixel wider on each side, so a light yellow wire still
     holds on paper. */
  .flow.casing {
    stroke: var(--shadow);
    stroke-width: 5;
  }
  .flow.casing.heavy {
    stroke-width: 9;
  }
  .flow.casing.dashed {
    stroke-width: 4;
  }
  .flow.heavy {
    stroke-width: 7;
  }
  .flow.dashed {
    stroke-width: 2;
    stroke-dasharray: 2 7;
  }
  /* The flow's words sit in the free corner beside its middle (the S runs from upper left to lower
     right), so the wire never runs through them. */
  .flow-label {
    position: absolute;
    z-index: 2;
    transform: translate(6px, calc(-100% - 2px));
    text-align: left;
    max-width: 7.5rem;
    padding: 0.125rem var(--s2);
    border-radius: var(--pill);
    background: var(--bg);
    color: var(--text);
    font-size: var(--fs-sm);
    font-weight: 550;
    line-height: 1.3;
  }
  .flow-note {
    margin: var(--s3) 0 0 calc(var(--pic) + var(--s4));
    font-size: var(--fs-sm);
    font-weight: 600;
    color: var(--text);
  }
  .part {
    min-width: 0;
  }
  .storage-part {
    grid-area: storage;
    align-self: start;
  }
  .memory-part {
    grid-area: memory;
  }
  .compute-part {
    grid-area: compute;
    display: flex;
    flex-direction: column;
    gap: var(--s5);
  }
  .result-part {
    grid-area: result;
    display: flex;
    align-items: center;
    gap: var(--s3);
  }
  /* Where the compute flows meet: a point the size of a line's end. */
  .end {
    flex: none;
    width: 1px;
    height: 1px;
    align-self: center;
  }
  .result {
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .big {
    margin: 0 0 var(--s1);
  }
  .said {
    margin: 0;
    color: var(--muted);
    font-size: var(--fs-body);
    line-height: 1.45;
    max-width: 22ch;
    text-wrap: pretty;
  }
  .none {
    margin: 0;
    font-size: var(--fs-md);
  }
  .lanes {
    display: flex;
    flex-wrap: wrap;
    gap: var(--s2) var(--s5);
    margin: var(--s5) 0 0;
    font-size: var(--fs-md);
    color: var(--muted);
  }
  .lanes strong {
    font-weight: 600;
    color: var(--text);
    margin-right: 0.35rem;
  }

  /* Side by side only where four columns leave each part's words a line worth reading; below it the
     parts stack: picture left, words right, the flows down the pictures' edge. */
  @container (max-width: 64rem) {
    .stage,
    .stage.hosted {
      grid-template-columns: minmax(0, 1fr);
      grid-template-areas: 'storage' 'memory' 'compute' 'result';
      row-gap: var(--s6);
    }
    .compute-part {
      gap: var(--s6);
    }
    .part :global(.node) {
      display: grid;
      grid-template-columns: var(--pic) minmax(0, 1fr);
      align-items: start;
      gap: var(--s4);
    }
    .result-part {
      display: grid;
      grid-template-columns: var(--pic) minmax(0, 1fr);
      gap: var(--s4);
      align-items: start;
    }
    .end {
      justify-self: center;
      align-self: start;
    }
    .said {
      max-width: none;
    }
  }
  /* A phone: the words take the width the picture and the frame can give up. */
  @container (max-width: 30rem) {
    .stage,
    .stage.hosted {
      --pic: 4rem;
      padding: var(--s5) var(--s3) var(--s4) var(--s5);
    }
    .part :global(.node),
    .result-part {
      gap: var(--s3);
    }
  }
</style>
