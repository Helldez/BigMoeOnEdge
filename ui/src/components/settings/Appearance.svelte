<script lang="ts">
  // How the UI looks, kept in this browser: the palette and the text size.
  import Segmented from './Segmented.svelte';
  import { SYSTEM_PALETTE } from '../../lib/palettes';
  import { prefs, TEXT_SCALES, THEMES, type Theme } from '../../stores/prefs.svelte';
  import { t } from '../../lib/text';
</script>

<section class="section" aria-labelledby="appearance-title">
  <h2 id="appearance-title">{t('settings.appearance')}</h2>
  <div class="setting">
    <div class="what">
      <span class="label" id="theme-label">{t('settings.theme')}</span>
      <span class="muted small">{t('settings.theme.help', {
          light: t(`settings.theme.${SYSTEM_PALETTE.light}`),
          dark: t(`settings.theme.${SYSTEM_PALETTE.dark}`),
        })}</span>
    </div>
    <Segmented
      label={t('settings.theme')}
      value={prefs.theme}
      options={THEMES.map((v) => ({ value: v, label: t(`settings.theme.${v}`) }))}
      onchange={(v: Theme) => prefs.setTheme(v)}
    />
  </div>
  <div class="setting">
    <div class="what">
      <span class="label">{t('settings.textSize')}</span>
      <span class="muted small">{t('settings.textSize.help')}</span>
    </div>
    <Segmented
      label={t('settings.textSize')}
      value={prefs.textScale}
      options={TEXT_SCALES.map((v) => ({ value: v, label: `${Math.round(v * 100)}%` }))}
      onchange={(v: number) => prefs.setTextScale(v)}
    />
  </div>
</section>

<style>
  h2 {
    overflow-wrap: break-word;
    min-width: 0;
  }
</style>
