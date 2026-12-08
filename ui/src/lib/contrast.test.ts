import css from '../palettes.css?raw';
import { describe, expect, it } from 'vitest';
import { AA_LARGE, AA_TEXT, contrastRatio, readTokens } from './contrast';
import { PALETTES, SYSTEM_PALETTE } from './palettes';

// Every palette design/palettes.json defines, as scripts/design.py wrote it into palettes.css.
const themes = Object.fromEntries(PALETTES.map((p) => [p.id, readTokens(css, p.id)]));

// Every pair the UI draws words on: [foreground, background].
const TEXT: [string, string][] = [
  ...['bg', 'surface', 'surface-2', 'hover', 'code-bg', 'accent-tint'].map((b): [string, string] => ['text', b]),
  ...['bg', 'surface', 'surface-2', 'hover', 'code-bg'].map((b): [string, string] => ['muted', b]),
  ...['bg', 'surface', 'surface-2', 'hover', 'code-bg', 'accent-tint'].map((b): [string, string] => ['accent-ink', b]),
  ['on-accent', 'accent-fill'],
  ['on-accent', 'accent-fill-hover'],
  // The ink shell and what sits on it: the brand, the conversations, the open one.
  ['on-shell', 'shell'],
  ['on-shell-muted', 'shell'],
  ['on-shell', 'shell-hi'],
  ['on-shell-muted', 'shell-hi'],
  // The person's own message.
  ['on-bubble', 'bubble'],
  ['surface', 'err'],
  ...(['ok', 'warn', 'err'] as const).flatMap((c): [string, string][] => [
    [c, `${c}-tint`],
    [c, 'surface'],
    [c, 'bg'],
    [c, 'code-bg'],
    ['text', `${c}-tint`],
  ]),
];

// The edges of controls and the marks that carry meaning without words: 3:1.
const UI: [string, string][] = [
  ['line-strong', 'surface'],
  ['line-strong', 'bg'],
  ['focus', 'bg'],
  ['focus', 'surface'],
  ['accent', 'surface-2'],
  // The primary button's edge against the sheet and the ground.
  ['accent-edge', 'surface'],
  ['accent-edge', 'bg'],
  ...[1, 2, 4, 5, 6].map((i): [string, string] => [`series-${i}`, 'surface']),
  // The compute yellow is a mark never left bare on the sheet: a key with an ink edge, a wire over
  // an ink casing (both the shadow token, the scheme's darkest ink; docs/design.md, "Colour"). So it
  // is held against that ink, and against the shell where the meters draw it alone.
  ['series-3', 'shadow'],
  ['series-3', 'shell'],
];

describe('palette contrast (WCAG AA)', () => {
  for (const [name, t] of Object.entries(themes)) {
    it.each(TEXT)(`${name}: %s on %s reads as body text`, (fg, bg) => {
      expect(t[fg], fg).toBeDefined();
      expect(t[bg], bg).toBeDefined();
      expect(contrastRatio(t[fg], t[bg])).toBeGreaterThanOrEqual(AA_TEXT);
    });
    it.each(UI)(`${name}: %s on %s is a visible edge`, (fg, bg) => {
      expect(contrastRatio(t[fg], t[bg])).toBeGreaterThanOrEqual(AA_LARGE);
    });
  }

  it("the system's light and dark are the palettes it names", () => {
    expect(readTokens(css, 'system-light')).toEqual(themes[SYSTEM_PALETTE.light]);
    expect(readTokens(css, 'system-dark')).toEqual(themes[SYSTEM_PALETTE.dark]);
  });

  it('every palette defines the same tokens', () => {
    const keys = Object.keys(themes[PALETTES[0].id]).sort();
    for (const p of PALETTES) expect(Object.keys(themes[p.id]).sort(), p.id).toEqual(keys);
  });
});

describe('contrastRatio', () => {
  it('is 21 for black on white and 1 for a colour on itself', () => {
    expect(contrastRatio('#000000', '#ffffff')).toBeCloseTo(21, 5);
    expect(contrastRatio('#0891b2', '#0891b2')).toBe(1);
  });
  it('accepts the short form', () => {
    expect(contrastRatio('#fff', '#ffffff')).toBe(1);
  });
});
