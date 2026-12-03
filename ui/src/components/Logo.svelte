<script lang="ts">
  // The mark (docs/design.md, "The logo"), drawn from design/logo.json through the generated
  // lib/logo.ts. Its lines take the palette's `--logo-line`, so it reads on a light and a dark
  // ground alike; the body, the gold and the eyes are the mark's own colours on every palette.
  import { LOGO, type LogoInk } from '../lib/logo';

  let { size = 24 }: { size?: number } = $props();

  const paint = (k: LogoInk | undefined) => (!k ? 'none' : k === 'line' ? 'var(--logo-line)' : LOGO.colours[k]);
  const box = LOGO.box.join(' ');
</script>

<svg class="logo" viewBox={box} width={size} height={size} aria-hidden="true">
  {#each LOGO.shapes as s, i (i)}
    {#if 'line' in s}
      <line x1={s.line[0]} y1={s.line[1]} x2={s.line[2]} y2={s.line[3]} stroke={paint(s.stroke)} stroke-width={s.width} />
    {:else if 'circle' in s}
      <circle
        cx={s.circle[0]}
        cy={s.circle[1]}
        r={s.circle[2]}
        fill={paint('fill' in s ? s.fill : undefined)}
        stroke={paint('stroke' in s ? s.stroke : undefined)}
        stroke-width={'width' in s ? s.width : 0}
      />
    {:else}
      <rect
        x={s.rect[0]}
        y={s.rect[1]}
        width={s.rect[2]}
        height={s.rect[3]}
        fill={paint('fill' in s ? s.fill : undefined)}
        stroke={paint('stroke' in s ? s.stroke : undefined)}
        stroke-width={'width' in s ? s.width : 0}
      />
    {/if}
  {/each}
</svg>

<style>
  .logo {
    flex: none;
    display: block;
  }
</style>
