<script lang="ts" module>
  export type Mood = 'idle' | 'busy' | 'alert' | 'sleep';
</script>

<script lang="ts">
  // The mark in the engine's mood (docs/design.md, "The mascot"): ready, working, in trouble or
  // asleep, told by the eyes alone. Drawn from design/mascot (public/mascot) as a mask, so it takes
  // the ink of the text around it on either ground. Never decoration: it stands where a person
  // looks for the engine's state, always beside the words that say it.
  let { mood = 'idle', size = 28 }: { mood?: Mood; size?: number } = $props();
</script>

<span class="moe {mood}" style:--moe-size="{size}px" style:--moe-src="url(/mascot/{mood}.svg)" aria-hidden="true"></span>

<style>
  .moe {
    display: inline-block;
    flex: none;
    width: var(--moe-size);
    height: var(--moe-size);
    background: currentColor;
    mask: var(--moe-src) center / contain no-repeat;
    -webkit-mask: var(--moe-src) center / contain no-repeat;
  }
  /* Working, the mark breathes: the one motion that says "busy". */
  .busy {
    animation: breathe 1.6s var(--ease) infinite alternate;
  }
  .alert {
    color: var(--err);
  }
  @keyframes breathe {
    from {
      opacity: 1;
    }
    to {
      opacity: 0.55;
    }
  }
  @media (prefers-reduced-motion: reduce) {
    .busy {
      animation: none;
    }
  }
</style>
