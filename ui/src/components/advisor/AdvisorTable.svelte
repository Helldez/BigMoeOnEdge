<script lang="ts">
  // The advisor's table: a row a model, its fit drawn as the file against the memory it used (the
  // part held, the part read from storage) on one ruler for every row, its speed here once the
  // machine is priced, and its size. ModelAdvisor orders the rows; this only draws them.
  import { checkSentence, fitShare } from '../../lib/modelCheck';
  import { modelTitle } from '../../lib/modelName';
  import { formatBytes } from '../../lib/format';
  import { paramsShort, type AdvisorRow } from '../../lib/machine';
  import { rateText } from '../../lib/plan';
  import type { CatalogEntry } from '../../lib/types';
  import { advisor } from '../../stores/advisor.svelte';
  import { t } from '../../lib/text';

  let {
    rows,
    ruler,
    focusId,
    byId,
    onPick,
    action,
    more,
    hiddenCount,
    showAll = $bindable(false),
  }: {
    rows: AdvisorRow[];
    /** Bytes of the bars' ruler: the largest model listed. */
    ruler: number;
    focusId: string;
    byId: Map<string, CatalogEntry>;
    onPick?: (id: string) => void;
    action?: import('svelte').Snippet<[CatalogEntry]>;
    /** Whether the rows left out (or all of them) are a button away. */
    more: boolean;
    hiddenCount: number;
    showAll?: boolean;
  } = $props();
</script>

<div class="table-box">
  <table>
    <thead>
      <tr>
        <th scope="col">{t('advisor.col.model')}</th>
        <th scope="col">
          {t('advisor.col.fit')}
          <!-- The bars' ruler, once: from nothing to the largest model listed. -->
          <span class="scale figure" aria-hidden="true"><span>0</span><span>{formatBytes(ruler)}</span></span>
        </th>
        <th scope="col" class="num">{t('advisor.col.speed')}</th>
        <th scope="col" class="num">{t('advisor.col.size')}</th>
        {#if action}<th scope="col"><span class="visually-hidden">{t('advisor.col.action')}</span></th>{/if}
      </tr>
    </thead>
    <tbody>
      {#each rows as r (r.id)}
        {@const e = byId.get(r.id)!}
        {@const c = advisor.checks[r.id]}
        {@const fit = c?.state === 'done' ? fitShare(c.check) : null}
        <tr class:sel={r.id === focusId}>
          <td class="model">
            <button type="button" class="pick" onclick={() => onPick?.(r.id)} aria-pressed={r.id === focusId}>
              <strong>{modelTitle(r.title)}</strong>
              <!-- The quantization, what it comes to a weight, and the size: the file's own name only on hover. -->
              <span class="sub figure" title={r.title}>{#if r.quant}<span class="nw q">{r.quant}</span>{/if}{#if r.params > 0}<span class="nw">{t('advisor.bits', { n: ((8 * r.bytes) / r.params).toFixed(1) })}</span>{/if}<span class="nw">{formatBytes(r.bytes)}</span></span>
            </button>
          </td>
          <td class="fit">
            {#if fit}
              <span class="fit-cell" title={c?.state === 'done' ? checkSentence(c.check) : undefined}>
                {#if fit.held !== null}
                  <span class="track" role="img" aria-label={t('advisor.fit.bar', { held: formatBytes(fit.heldBytes), streamed: formatBytes(fit.streamedBytes) })}>
                    <span class="span" style:width="{Math.max(4, (100 * r.bytes) / ruler)}%"><span class="held" style:flex-grow={fit.held}></span>{#if fit.held < 1}<span class="streamed" style:flex-grow={1 - fit.held}></span>{/if}</span>
                  </span>
                {/if}
                <span class="word" class:bad={r.tone === 'err'}>{t(`advisor.fit.${fit.kind}`)}</span>
              </span>
            {:else if c?.state === 'failed'}
              <span class="muted small" title={c.why}>{t('advisor.notChecked')}</span>
            {:else}
              <span class="skeleton sk-fit" aria-hidden="true"></span>
            {/if}
          </td>
          <td class="num speed figure">
            {#if r.tokS}
              <strong>{rateText(r.tokS)}</strong> <span class="muted">{t('unit.tokPerSec')}</span>
            {:else if c?.state === 'done'}
              <span class="muted small">{t('advisor.speed.unmeasured')}</span>
            {:else if !c || c.state === 'pending'}
              <span class="skeleton sk-num" aria-hidden="true"></span>
            {/if}
          </td>
          <td class="num size figure">
            {#if r.params > 0}{paramsShort(r.params)}{:else if !c || c.state === 'pending'}<span class="skeleton sk-num" aria-hidden="true"></span>{/if}
          </td>
          {#if action}<td class="act">{@render action(e)}</td>{/if}
        </tr>
      {/each}
    </tbody>
  </table>
  {#if more}
    <button type="button" class="link more-rows" onclick={() => (showAll = !showAll)}>
      {showAll ? t('advisor.showGood') : t('advisor.showAll', { n: hiddenCount })}
    </button>
  {/if}
</div>

<style>
  /* The table scrolls inside its own track rather than running under the panel beside it; positioned,
     so what is laid over a row is clipped with it instead of widening the page. */
  .table-box {
    position: relative;
    min-width: 0;
    overflow-x: auto;
  }
  table {
    font-size: var(--fs-body);
  }
  th {
    padding: var(--s2) var(--s3);
    white-space: nowrap;
  }
  td {
    padding: var(--s3);
    vertical-align: middle;
  }
  .num {
    text-align: right;
  }
  /* The picked row: the selection tint, no bar down its side. */
  tr.sel td {
    background: var(--accent-tint);
  }
  .pick {
    display: flex;
    flex-direction: column;
    align-items: flex-start;
    gap: 2px;
    min-height: 0;
    padding: 0;
    border: 0;
    background: none;
    text-align: left;
    white-space: normal;
    font-weight: inherit;
    border-radius: var(--radius-sm);
  }
  .pick:hover:not(:disabled) {
    background: none;
  }
  .pick:hover strong {
    text-decoration: underline;
    text-underline-offset: 2px;
  }
  .pick strong {
    font-weight: 650;
  }
  /* One second line in every row: quantization, bits a weight, size, each kept whole. */
  .sub {
    display: flex;
    flex-wrap: wrap;
    min-width: 0;
    color: var(--muted);
    font-size: var(--fs-sm);
  }
  /* The word under its bar, so the column stays as narrow as the bar and the row's action keeps
     its place beside the table instead of scrolling out of it. */
  .fit-cell {
    display: inline-flex;
    flex-direction: column;
    align-items: flex-start;
    gap: var(--s1);
  }
  .track {
    display: flex;
    width: 6rem;
    height: 8px;
    border-radius: var(--pill);
    overflow: hidden;
    background: var(--surface-2);
    flex: none;
  }
  .span {
    display: flex;
    height: 100%;
    gap: 1px;
  }
  /* A part as small as a byte still shows: the blue of a model that only just spills is drawn. */
  .held {
    background: var(--series-2);
    flex-basis: 0;
    min-width: 2px;
  }
  .streamed {
    background: var(--series-1);
    flex-basis: 0;
    min-width: 3px;
  }
  .scale {
    display: flex;
    justify-content: space-between;
    width: 6rem;
    margin-top: 2px;
    padding-top: 2px;
    border-top: var(--edge) solid var(--line-strong);
    font-size: var(--fs-2xs);
    font-weight: 500;
    color: var(--muted);
  }
  .nw {
    flex: none;
    white-space: nowrap;
  }
  .word {
    white-space: nowrap;
    font-size: var(--fs-md);
  }
  .bad {
    color: var(--err);
  }
  .speed strong {
    font-size: var(--fs-lg);
    font-weight: 700;
  }
  .speed,
  .size {
    white-space: nowrap;
  }
  .sub .nw + .nw::before {
    content: '·';
    padding: 0 0.35em;
  }
  .sub .q {
    color: var(--text);
    font-weight: 600;
  }
  .act {
    text-align: right;
    white-space: nowrap;
  }
  .sk-fit {
    width: 9rem;
    height: 0.75rem;
  }
  .sk-num {
    display: inline-block;
    width: 3.5rem;
    height: 0.9rem;
    vertical-align: middle;
  }
  /* A narrow column: each model is a block, its fit under its name, the figures beside. */
  @container (max-width: 36rem) {
    thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip: rect(0 0 0 0);
    }
    table,
    tbody {
      display: block;
    }
    tr {
      display: grid;
      grid-template-columns: minmax(0, 1fr) auto auto;
      align-items: center;
      gap: var(--s2) var(--s3);
      padding: var(--s3) var(--s2);
      border-bottom: var(--edge) solid var(--line);
    }
    td {
      padding: 0;
      border: 0;
    }
    .model {
      grid-column: 1 / -1;
    }
    .pick strong {
      white-space: normal;
      overflow-wrap: anywhere;
    }
    .fit {
      grid-column: 1 / -1;
    }
    .speed {
      grid-column: 1;
      text-align: left;
    }
    .size {
      grid-column: 2;
    }
    .act {
      grid-column: 3;
    }
    .track {
      width: 6rem;
    }
    tr.sel td {
      background: none;
    }
    tr.sel {
      background: var(--accent-tint);
    }
  }
  .more-rows {
    margin-top: var(--s2);
  }
</style>
