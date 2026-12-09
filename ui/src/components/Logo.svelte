<script lang="ts">
  // The mark (docs/design.md, "The logo"), drawn from design/logo.json through the generated
  // lib/logo.ts: the body in the palette's `--logo-line` (the ground's ink), the two coloured pins in
  // `--logo-storage` and `--logo-compute` (storage's and compute's colours), all from the palette. With a
  // mood it is the mascot: the eyes cut out of the body are that mood's (LOGO.moods).
  import { LOGO, type LogoHole, type LogoInk, type LogoMood, type LogoShape } from '../lib/logo';

  type LogoRect = Extract<LogoShape, { rect: unknown }>;

  let { size = 24, mood }: { size?: number; mood?: LogoMood } = $props();

  const paint = (k: LogoInk | undefined) => (k ? `var(--logo-${k})` : 'none');
  const box = LOGO.box.join(' ');
  // The stamp, where the mark has one: the generated data may say none.
  const small = LOGO.small as { below: number; shapes: readonly LogoShape[] } | null;
  let shapes: readonly LogoShape[] = $derived(small && size < small.below ? small.shapes : LOGO.shapes);

  function round(x: number, y: number, w: number, h: number, r: number): string {
    if (!r) return `M${x},${y}h${w}v${h}h${-w}z`;
    return (
      `M${x + r},${y}h${w - 2 * r}a${r},${r} 0 0,1 ${r},${r}v${h - 2 * r}a${r},${r} 0 0,1 ${-r},${r}` +
      `h${2 * r - w}a${r},${r} 0 0,1 ${-r},${-r}v${2 * r - h}a${r},${r} 0 0,1 ${r},${-r}z`
    );
  }

  /** A hole: a circle (cx, cy, r) or a rounded slit (x, y, w, h, r). */
  function hole(h: LogoHole): string {
    if (h.length === 5) return round(h[0], h[1], h[2], h[3], h[4]);
    const [cx, cy, r] = h;
    return `M${cx - r},${cy}a${r},${r} 0 1,0 ${2 * r},0a${r},${r} 0 1,0 ${-2 * r},0z`;
  }

  /** A rect with its corners rounded and its holes cut out, as one path filled even-odd. */
  function cut(s: LogoRect): string {
    const holes = s.face && mood ? LOGO.moods[mood] : (s.holes ?? []);
    const [x, y, w, h] = s.rect;
    return round(x, y, w, h, s.radius ?? 0) + holes.map(hole).join('');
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
      <path d={cut(s)} fill-rule="evenodd" fill={paint(s.fill)} stroke={paint(s.stroke)} stroke-width={s.width ?? 0} />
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
