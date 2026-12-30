// Media queries a script needs; the stylesheets write the same ones (app.css lists the breakpoints).

/** A phone, or a window as narrow as one: the 640px breakpoint of app.css. */
export const NARROW = '(max-width: 640px)';

/** A finger rather than a mouse, or a window as narrow as a phone: no Enter key to speak of. */
export const TOUCH_OR_NARROW = `(pointer: coarse), ${NARROW}`;

/** The person asked the system for less motion: what a script times (a blink) is skipped, as app.css does for the rest. */
export function reducedMotion(): boolean {
  return matchMedia('(prefers-reduced-motion: reduce)').matches;
}
