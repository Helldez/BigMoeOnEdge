<script lang="ts">
  // The mark (docs/design.md, "The logo"), drawn from design/logo.json through the generated
  // lib/logo.ts, in the palette's `--logo-line`: the ground's ink, never a colour of its own. Below
  // `small.below` px it is drawn as the stamp, whose eyes are cut out so the ground shows through.
  import { LOGO, type LogoInk, type LogoShape } from '../lib/logo';

  let { size = 24 }: { size?: number } = $props();

  const paint = (k: LogoInk | undefined) => (k ? `var(--logo-${k})` : 'none');
  const box = LOGO.box.join(' ');
  let shapes: readonly LogoShape[] = $derived(LOGO.small && size < LOGO.small.below ? LOGO.small.shapes : LOGO.shapes);

  /** A rect with its corners rounded and circles cut out of it, as one path filled even-odd. */
  function cut(rect: readonly number[], r: number, holes: readonly (readonly number[])[]): string {
    const [x, y, w, h] = rect;
    let d =
      `M${x + r},${y}h${w - 2 * r}a${r},${r} 0 0,1 ${r},${r}v${h - 2 * r}a${r},${r} 0 0,1 ${-r},${r}` +
      `h${2 * r - w}a${r},${r} 0 0,1 ${-r},${-r}v${2 * r - h}a${r},${r} 0 0,1 ${r},${-r}z`;
    for (const [cx, cy, cr] of holes) d += `M${cx - cr},${cy}a${cr},${cr} 0 1,0 ${2 * cr},0a${cr},${cr} 0 1,0 ${-2 * cr},0z`;
    return d;
  }
</script>

<svg class="logo" viewBox={box} width={size} height={size} aria-hidden="true">
  {#each shapes as s, i (i)}
    {#if 'line' in s}
      <line
        x1={s.line[0]}
        y1={s.line[1]}
        x2={s.line[2]}
        y2={s.line[3]}
        stroke={paint(s.stroke)}
        stroke-width={s.width}
        stroke-linecap={s.cap ?? 'butt'}
      />
    {:else if 'circle' in s}
      <circle
        cx={s.circle[0]}
        cy={s.circle[1]}
        r={s.circle[2]}
        fill={paint(s.fill)}
        stroke={paint(s.stroke)}
        stroke-width={s.width ?? 0}
      />
    {:else if s.holes}
      <path
        d={cut(s.rect, s.radius ?? 0, s.holes)}
        fill-rule="evenodd"
        fill={paint(s.fill)}
        stroke={paint(s.stroke)}
        stroke-width={s.width ?? 0}
      />
    {:else}
      <rect
        x={s.rect[0]}
        y={s.rect[1]}
        width={s.rect[2]}
        height={s.rect[3]}
        rx={s.radius ?? 0}
        fill={paint(s.fill)}
        stroke={paint(s.stroke)}
        stroke-width={s.width ?? 0}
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
