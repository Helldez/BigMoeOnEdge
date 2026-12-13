<script lang="ts">
  // What each column of a record means: its name in words, the column as the file writes it, and
  // one plain sentence.
  import { COLUMNS } from '../../lib/records';
  import { t } from '../../lib/text';
</script>

<details class="glossary">
  <summary>{t('metrics.records.columns')}</summary>
  <dl>
    {#each COLUMNS as c (c)}
      <dt>{t(`metrics.column.${c}`)} <code class="muted">{c}</code></dt>
      <dd>{t(`metrics.column.${c}.help`)}</dd>
    {/each}
  </dl>
</details>

<style>
  .glossary {
    margin-top: var(--s3);
    font-size: var(--fs-md);
  }
  dl {
    display: grid;
    grid-template-columns: minmax(10rem, max-content) 1fr;
    gap: var(--s1) var(--s4);
    margin: var(--s2) 0 0;
  }
  dt {
    font-weight: 550;
  }
  dt code {
    display: block;
    font-size: var(--fs-sm);
    font-weight: 400;
  }
  dd {
    margin: 0;
    color: var(--muted);
  }
</style>
