<script lang="ts">
  // This computer, on an empty conversation's welcome (docs/screens.md, "Conversation"): the parts
  // the Machine screen draws, in the order the bytes travel and wired the same way: the storage the
  // model is read from, the memory it is held in, a fork from the memory to each device that
  // computes, their wires joining into what they made together, the speed of the last answer. Only
  // what the plan reported: no part the plan did not see, no speed before one was measured. Narrow,
  // the same parts run down one wire. The whole strip leads to the Machine screen.
  import { formatBytes } from '../../lib/format';
  import { heldBytes } from '../../lib/machine';
  import { rateText, speedCheck } from '../../lib/plan';
  import { fileUrl, href } from '../../lib/route';
  import type { DevicePicture, PlanAvailable } from '../../lib/types';
  import { t } from '../../lib/text';
  import Readout from '../Readout.svelte';

  let { plan }: { plan: PlanAvailable } = $props();

  interface Part {
    key: string;
    role: 'storage' | 'memory' | 'compute';
    name: string;
    fact: string;
    picture?: DevicePicture;
  }

  // One plate's geometry, in px: the picture, the words under it (a name on up to two lines and
  // one fact), the gap between stacked plates. The wires are drawn from these, so they land on
  // each picture's middle however many devices compute.
  const PIC_H = 84;
  const WORDS_H = 76;
  const GAP = 12;

  const host = $derived(plan.host!);
  const gbs = $derived(host.storage_mibs > 0 ? (host.storage_mibs * 1048576) / 1e9 : 0);
  const held = $derived(heldBytes(plan));
  const storage = $derived<Part>({ key: 'storage', role: 'storage', name: t('machine.storage'), fact: gbs > 0 ? t('strip.storage', { rate: gbs.toFixed(1) }) : '', picture: host.storage_picture });
  const memory = $derived<Part>({
    key: 'memory',
    role: 'memory',
    name: t('machine.memory.name', { size: formatBytes(host.memory_total) }),
    fact: held > 0 ? t('strip.memory', { held: formatBytes(held) }) : '',
    picture: host.memory_picture,
  });
  const devices = $derived<Part[]>(
    (plan.devices ?? [])
      .filter((d) => d.status === 'used')
      .map((d) => ({ key: d.name, role: 'compute', name: shortDevice(d.description || d.name), fact: d.backend && d.backend !== d.description ? d.backend : '', picture: d.picture })),
  );
  // A device as the strip names it: the system's description without a trailing "8-Core
  // Processor" or "Processor", words that say nothing the picture and the role do not.
  const shortDevice = (name: string) => name.replace(/\s+(?:\d+-Core\s+)?Processor$/i, '').trim() || name;
  const rate = $derived(speedCheck(plan.predicted, plan.measured).measuredTokS);
  const n = $derived(Math.max(1, devices.length));
  // The wires' box runs from the top of the first picture to the bottom of the last: each
  // device's picture middle, as a share of it, on the 100 x 100 box the SVG stretches over.
  const span = $derived(n * (PIC_H + WORDS_H) + (n - 1) * GAP - WORDS_H);
  const ys = $derived(Array.from({ length: n }, (_, i) => ((i * (PIC_H + WORDS_H + GAP) + PIC_H / 2) / span) * 100));
</script>

{#snippet plate(p: Part)}
  <span class="part {p.role}">
    <span class="pic"
      >{#if p.picture?.credit}<img src={p.picture.src} alt="" loading="lazy" />{:else if p.picture}<span class="drawn" style:--pic="url('{fileUrl(p.picture.src)}')"></span>{/if}</span
    >
    <span class="words">
      <span class="name"><span class="role-key" aria-hidden="true"></span><span class="nm">{p.name}</span></span>
      {#if p.fact}<span class="fact figure">{p.fact}</span>{/if}
    </span>
  </span>
{/snippet}

<div class="frame">
  <a class="strip mat" href={href('plan')} aria-label={t('conversation.machine')} style:--pic-h="{PIC_H}px" style:--words-h="{WORDS_H}px" style:--gap="{GAP}px">
    <span class="cell">{@render plate(storage)}</span>
    <span class="wire" aria-hidden="true"><svg viewBox="0 0 100 100" preserveAspectRatio="none"><path class="storage" d="M0 50 H100" /></svg></span>
    <span class="cell">{@render plate(memory)}</span>
    {#if devices.length}
      <span class="wire" aria-hidden="true">
        <svg viewBox="0 0 100 100" preserveAspectRatio="none">{#each ys as y, i (i)}<path class="memory" d="M0 50 C50 50 50 {y} 100 {y}" />{/each}</svg>
      </span>
      <span class="cell devices">{#each devices as d (d.key)}{@render plate(d)}{/each}</span>
    {/if}
    {#if rate !== null}
      <span class="wire" aria-hidden="true">
        <svg viewBox="0 0 100 100" preserveAspectRatio="none">{#each ys as y, i (i)}<path class="casing" d="M0 {y} C50 {y} 50 50 100 50" /><path class="compute" d="M0 {y} C50 {y} 50 50 100 50" />{/each}</svg>
      </span>
      <span class="result">
        <Readout value={rateText(rate)} size="4rem" />
        <span class="said">{t('machine.result.measured')}</span>
      </span>
    {/if}
  </a>
</div>

<style>
  .frame {
    container-type: inline-size;
    width: 100%;
  }
  /* The parts lie on the cutting mat, framed like the bench they are on. */
  .strip {
    --pic-w: 8.5rem;
    display: flex;
    align-items: center;
    padding: var(--s5) var(--s4) var(--s4) var(--s5);
    color: var(--text);
    text-decoration: none;
    border: var(--edge) solid var(--line-strong);
    border-radius: var(--radius);
    background: var(--bg);
  }
  .strip:hover .nm {
    text-decoration: underline;
  }
  .cell {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    flex: none;
  }
  .part {
    --role: var(--series-3);
    display: flex;
    flex-direction: column;
    width: var(--pic-w);
  }
  .storage {
    --role: var(--series-1);
  }
  .memory {
    --role: var(--series-2);
  }
  /* Each part on a plate of its own, laid on the mat: the drawing whole, at one size. */
  .pic {
    position: relative;
    flex: none;
    height: var(--pic-h);
    background: var(--surface);
    border: var(--edge) solid var(--line-strong);
    border-radius: var(--radius-sm);
    overflow: hidden;
  }
  /* A drawing in the ink of the scheme: the file gives the lines, the UI their colour. */
  .drawn {
    position: absolute;
    inset: 8%;
    background: var(--text);
    -webkit-mask: var(--pic) center / contain no-repeat;
    mask: var(--pic) center / contain no-repeat;
  }
  .pic img {
    position: absolute;
    inset: 6px;
    width: calc(100% - 12px);
    height: calc(100% - 12px);
    object-fit: contain;
  }
  .words {
    display: flex;
    flex-direction: column;
    gap: 2px;
    height: var(--words-h);
    padding-top: var(--s2);
    min-width: 0;
    overflow: hidden;
  }
  .name {
    display: flex;
    align-items: baseline;
    gap: var(--s1);
    font-size: 0.8125rem;
    font-weight: 600;
    line-height: 1.25;
  }
  /* A name on three lines at most; the whole name is the Machine screen's. */
  .nm {
    display: -webkit-box;
    -webkit-line-clamp: 3;
    line-clamp: 3;
    -webkit-box-orient: vertical;
    overflow: hidden;
  }
  .fact {
    font-size: 0.75rem;
    color: var(--muted);
    padding-left: calc(0.5rem + var(--s1));
    white-space: nowrap;
  }
  /* A wire's box spans the pictures only (the words hang below it), so a straight wire, a fork
     and a join all land on picture middles. */
  .wire {
    flex: 1 1 2rem;
    min-width: 1.25rem;
    align-self: stretch;
    margin-bottom: var(--words-h);
  }
  .wire svg {
    display: block;
    width: 100%;
    height: 100%;
    overflow: visible;
  }
  .wire path {
    fill: none;
    stroke-width: 2px;
    vector-effect: non-scaling-stroke;
  }
  path.storage {
    stroke: var(--series-1);
  }
  path.memory {
    stroke: var(--series-2);
  }
  path.compute {
    stroke: var(--series-3);
  }
  /* The yellow over an ink casing, so a light yellow wire still holds on paper. */
  path.casing {
    stroke: var(--shadow);
    stroke-width: 4px;
  }
  .result {
    display: flex;
    flex-direction: column;
    flex: none;
    padding-left: var(--s2);
    margin-bottom: var(--words-h);
  }
  .said {
    font-size: 0.75rem;
    color: var(--muted);
    max-width: 8rem;
    margin-top: var(--s1);
  }

  /* Narrow (a phone): the parts one under the other beside one spine, coloured by what travels it:
     blue from the storage to the memory, cyan from the memory past every device that computes (a
     tick into each), yellow from the devices to the number. The spine runs beside the pictures,
     so it never crosses a word. */
  @container (max-width: 40rem) {
    .strip {
      --pic-w: 4.5rem;
      --spine: var(--series-1);
      flex-direction: column;
      align-items: stretch;
      padding: var(--s4) var(--s3) var(--s3) calc(var(--s4) + var(--s5));
    }
    .wire {
      display: none;
    }
    .cell {
      position: relative;
      gap: 0;
    }
    .cell::before {
      content: '';
      position: absolute;
      left: calc(-1 * var(--s4));
      top: 0;
      bottom: 0;
      width: 2px;
      background: var(--spine);
    }
    .cell:first-child::before {
      top: 1.5rem;
    }
    .cell.devices {
      --spine: var(--series-2);
    }
    /* The memory: the blue arrives at its picture, the cyan leaves it. */
    .cell:nth-child(3) {
      --spine: var(--series-2);
    }
    .cell:nth-child(3)::before {
      top: 50%;
    }
    .cell:nth-child(3)::after {
      content: '';
      position: absolute;
      left: calc(-1 * var(--s4));
      top: 0;
      height: 50%;
      width: 2px;
      background: var(--series-1);
    }
    .cell:nth-child(3) .part::before {
      background: var(--series-1);
    }
    .part {
      position: relative;
      flex-direction: row;
      align-items: center;
      gap: var(--s3);
      width: auto;
      padding: var(--s1) 0;
    }
    .pic {
      height: 3rem;
      width: var(--pic-w);
    }
    .words {
      height: auto;
      padding: 0;
    }
    /* The tick from the spine into each picture's middle. */
    .part::before {
      content: '';
      position: absolute;
      left: calc(-1 * var(--s4));
      top: 50%;
      width: var(--s4);
      height: 2px;
      background: var(--spine);
    }
    .result {
      position: relative;
      flex-direction: row;
      align-items: baseline;
      gap: var(--s2);
      padding: var(--s4) 0 0;
      margin: 0;
    }
    /* The yellow from the devices down to the number, ending level with its figure. */
    .result::before {
      content: '';
      position: absolute;
      left: calc(-1 * var(--s4));
      top: 0;
      height: calc(var(--s4) + 1.25rem);
      width: 2px;
      background: var(--series-3);
    }
    .result::after {
      content: '';
      position: absolute;
      left: calc(-1 * var(--s4));
      top: calc(var(--s4) + 1.25rem);
      width: calc(var(--s4) - var(--s1));
      height: 2px;
      background: var(--series-3);
    }
    .result :global(.readout) {
      --readout-size: 2.75rem;
    }
    .said {
      max-width: none;
    }
  }
</style>
