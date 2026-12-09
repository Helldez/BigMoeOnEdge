// The theme a person picks: 'system' (the device's light or dark appearance picks a palette) or a
// palette's id. The palettes themselves are data (design/palettes.json, through lib/palettes.ts).
import { DEFAULT_THEME, PALETTES, type PaletteId } from './palettes';

export type Theme = 'system' | PaletteId;

/** Every choice, in the order a person is offered them. */
export const THEMES: readonly Theme[] = ['system', ...PALETTES.map((p) => p.id)];

// What the two-theme UI stored before the palettes: its light and dark were the system's palettes.
const RENAMED: Record<string, Theme> = { light: 'mist', dark: 'ink' };

/** The theme a stored value names: an old name is moved over, anything else unknown is the default. */
export function readTheme(stored: string | null): Theme {
  const v = stored && (RENAMED[stored] ?? stored);
  return v && (THEMES as readonly string[]).includes(v) ? (v as Theme) : DEFAULT_THEME;
}
