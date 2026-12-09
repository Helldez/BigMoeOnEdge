import { describe, expect, it } from 'vitest';
import { DEFAULT_THEME, PALETTES, SYSTEM_PALETTE } from './palettes';
import { readTheme, THEMES } from './theme';

describe('readTheme', () => {
  it('keeps a palette or the system', () => {
    for (const th of THEMES) expect(readTheme(th)).toBe(th);
  });
  it('moves the two-theme names to the palettes the system picks', () => {
    expect(readTheme('light')).toBe(SYSTEM_PALETTE.light);
    expect(readTheme('dark')).toBe(SYSTEM_PALETTE.dark);
  });
  it('falls back to the default on nothing or an unknown name', () => {
    expect(readTheme(null)).toBe(DEFAULT_THEME);
    expect(readTheme('sepia')).toBe(DEFAULT_THEME);
  });
  it('offers the system and every palette', () => {
    expect(THEMES).toEqual(['system', ...PALETTES.map((p) => p.id)]);
  });
});
