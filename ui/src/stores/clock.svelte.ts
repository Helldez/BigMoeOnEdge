// The one clock the screens read for "how long ago" and "for how long". It ticks once a second, and
// only while something on screen reads it: no component keeps a timer of its own. A screen that
// needs a slower tick reads `minute` (or rounds `now` itself in a $derived), so what depends on it
// is not recomputed every second.
import { createSubscriber } from 'svelte/reactivity';

const TICK_MS = 1000;

class Clock {
  #subscribe = createSubscriber((update) => {
    const id = setInterval(update, TICK_MS);
    return () => clearInterval(id);
  });

  /** The time now, in ms since the epoch; read in a reactive context, it changes every second. */
  get now(): number {
    this.#subscribe();
    return Date.now();
  }

  /** `now` cut to the minute: what a list grouped by day or a "5 min ago" needs, once a minute. */
  get minute(): number {
    return Math.floor(this.now / 60_000) * 60_000;
  }
}

export const clock = new Clock();
