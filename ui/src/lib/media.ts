// Media queries a script needs; the stylesheets write the same ones (app.css lists the breakpoints).

/** A phone, or a window as narrow as one: the 640px breakpoint of app.css. */
export const NARROW = '(max-width: 640px)';

/** A finger rather than a mouse, or a window as narrow as a phone: no Enter key to speak of. */
export const TOUCH_OR_NARROW = `(pointer: coarse), ${NARROW}`;
