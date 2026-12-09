<script lang="ts">
  // One part of the machine on the stage: its picture on a plate, its name beside its role's colour,
  // the one figure it is known by set large, and what it does in this plan. The picture and every
  // word are the server's; `role` (storage, memory, compute) only picks the colour, and `tone` the
  // badge's. A photograph keeps its credit under it; a drawing takes the ink of the words around it.
  import type { DevicePicture } from '../../lib/types';
  import { fileUrl } from '../../lib/route';
  import { t } from '../../lib/text';

  let {
    picture,
    name,
    role,
    figure = '',
    unit = '',
    sub = '',
    roles = [],
    why = '',
    dim = false,
    anchor = $bindable(),
  }: {
    picture?: DevicePicture;
    name: string;
    role: 'storage' | 'memory' | 'compute';
    /** The part's one figure, set large; `unit` follows it small. */
    figure?: string;
    unit?: string;
    sub?: string;
    roles?: { text: string; tone?: string }[];
    why?: string;
    /** Not used in this plan: drawn quieter. */
    dim?: boolean;
    /** The picture's plate: where the stage's flows meet this part. */
    anchor?: HTMLElement;
  } = $props();
  let broken = $state(false);
  const photo = $derived(!!picture?.credit);
</script>

<article class="node {role}" class:dim>
  <div class="pic" bind:this={anchor}>
    {#if picture && !broken}
      {#if photo}
        <img src={picture.src} alt={picture.alt ?? name} loading="lazy" onerror={() => (broken = true)} />
      {:else}
        <!-- A drawing is an outline: drawn as a mask, so it takes the ink of the page, never its own. -->
        <span class="drawn" role="img" aria-label={picture.alt ?? name} style:--pic="url('{fileUrl(picture.src)}')"></span>
      {/if}
    {/if}
  </div>
  <div class="body">
    <h3 title={name}><span class="sw" aria-hidden="true"></span><span class="nm">{name}</span></h3>
    {#if figure}<p class="fig figure">{figure}{#if unit}<small>{unit}</small>{/if}</p>{/if}
    {#if sub}<p class="sub figure">{sub}</p>{/if}
    {#if roles.length}
      <p class="roles">
        <!-- A job the device does is the plate's role, not a success: the role's square and ink words;
             only a refusal takes a state's colour. -->
        {#each roles as r (r.text)}<span class="badge {r.tone === 'ok' ? 'job' : (r.tone ?? '')}">{r.text}</span>{/each}
      </p>
    {/if}
    {#if why}<p class="why">{why}</p>{/if}
    {#if photo && picture}
      <p class="credit">
        {#if picture.source}<a href={picture.source} target="_blank" rel="noopener noreferrer">{t('machine.photo')}</a>{:else}{t('machine.photo')}{/if}:
        {picture.credit}{picture.license ? `, ${picture.license}` : ''}
      </p>
    {/if}
  </div>
</article>

<style>
  .node {
    --role: var(--series-3);
    display: flex;
    flex-direction: column;
    gap: var(--s3);
    min-width: 0;
    transition: opacity var(--slow) var(--ease);
  }
  .storage {
    --role: var(--series-1);
  }
  .memory {
    --role: var(--series-2);
  }
  .dim {
    opacity: 0.55;
  }
  .dim .sw {
    background: var(--line-strong);
  }
  /* The plate the flows meet: opaque, so a flow drawn behind it ends at its edge. */
  .pic {
    position: relative;
    z-index: 1;
    aspect-ratio: 16 / 10;
    background: var(--surface);
    border: var(--edge) solid var(--line-strong);
    border-radius: var(--radius);
    display: grid;
    place-items: center;
    overflow: hidden;
  }
  /* Laid over the plate, not in its grid track: a square photo would grow the track past the
     plate's ratio and be cut by its overflow. */
  .pic img {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    object-fit: contain;
    padding: var(--s3);
    box-sizing: border-box;
    border-radius: var(--radius);
  }
  .drawn {
    width: 80%;
    height: 80%;
    background: var(--text);
    -webkit-mask: var(--pic) center / contain no-repeat;
    mask: var(--pic) center / contain no-repeat;
  }
  .body {
    display: flex;
    flex-direction: column;
    gap: var(--s1);
    min-width: 0;
  }
  h3 {
    margin: 0;
    display: flex;
    align-items: baseline;
    gap: var(--s2);
    font-size: 1rem;
    font-weight: 650;
    line-height: 1.25;
  }
  .nm {
    overflow-wrap: anywhere;
    min-width: 0;
  }
  .sw {
    flex: none;
    width: 0.625rem;
    height: 0.625rem;
    border-radius: 1px;
    background: var(--role);
    box-shadow: 0 0 0 1px var(--shadow);
    transform: translateY(-1px);
  }
  .fig {
    margin: 0;
    font-size: 2rem;
    font-weight: 700;
    letter-spacing: -0.02em;
    line-height: 1.1;
  }
  .fig small {
    margin-left: 0.3rem;
    font-size: 0.875rem;
    font-weight: 500;
    letter-spacing: 0;
    color: var(--muted);
  }
  .sub,
  .why {
    margin: 0;
    font-size: 0.8125rem;
    color: var(--muted);
    line-height: 1.4;
  }
  .roles {
    margin: var(--s1) 0 0;
    display: flex;
    flex-wrap: wrap;
    gap: var(--s1);
  }
  .badge.job {
    background: var(--surface-2);
    color: var(--text);
    border-color: transparent;
  }
  .badge.job::before {
    content: '';
    width: 0.5rem;
    height: 0.5rem;
    border-radius: 1px;
    background: var(--role);
    box-shadow: 0 0 0 1px var(--shadow);
  }
  .credit {
    margin: var(--s1) 0 0;
    font-size: 0.75rem;
    color: var(--muted);
    overflow-wrap: anywhere;
  }
</style>
