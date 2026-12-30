<script lang="ts">
  // The sidebar's conversations, by workspace and by date (lib/items' groupConversations), each a
  // link with its state, renamed in place and deleted on a second press.
  import Icon from '../Icon.svelte';
  import { timeMs, type ConversationSummary } from '../../lib/agent';
  import { groupConversations } from '../../lib/items';
  import { conversationHref } from '../../lib/route';
  import { agent } from '../../stores/agent.svelte';
  import { LOCALE, t } from '../../lib/text';
  import { router } from '../../stores/router.svelte';
  import { clock } from '../../stores/clock.svelte';

  let { query, onNavigate }: { query: string; onNavigate: () => void } = $props();

  let renaming = $state('');
  let renameText = $state('');
  let confirmDelete = $state('');
  // Once a minute is enough for the day groups and the times beside each entry.
  let now = $derived(clock.minute);
  let groups = $derived(groupConversations(agent.conversations, agent.workspaces, now, query));

  function startRename(c: ConversationSummary) {
    renaming = c.id;
    renameText = c.title;
  }
  async function commitRename(id: string) {
    const title = renameText.trim();
    renaming = '';
    if (title) await agent.rename(id, title);
  }
  async function remove(id: string) {
    if (confirmDelete !== id) {
      confirmDelete = id;
      return;
    }
    confirmDelete = '';
    await agent.remove(id);
  }

  const isOpen = (id: string) => router.route === 'chat' && agent.currentId === id;
  const stamp = (c: ConversationSummary) => {
    const ms = timeMs(c.updated);
    if (Number.isNaN(ms)) return '';
    const d = new Date(ms);
    const sameDay = new Date(now).toDateString() === d.toDateString();
    return new Intl.DateTimeFormat(LOCALE, sameDay ? { hour: '2-digit', minute: '2-digit' } : { day: 'numeric', month: 'short' }).format(d);
  };
</script>

<div class="list" role="list" aria-label={t('conversation.list')}>
  {#if agent.listState === 'loading'}
    {#each [0, 1, 2, 3] as i (i)}<span class="skeleton row-skel"></span>{/each}
  {:else if agent.listState === 'unavailable'}
    <p class="note muted small">{t('conversation.unavailable')}</p>
  {:else if agent.listState === 'error'}
    <p class="note small err">{t('conversation.listFailed')} <button type="button" class="link" onclick={() => agent.refreshList()}>{t('action.retry')}</button></p>
  {:else if groups.length === 0}
    <p class="note muted small">{query ? t('conversation.noMatch') : t('conversation.none')}</p>
  {/if}
  {#each groups as g (g.key)}
    <div class="group" role="presentation">
      <h2 class="group-title" title={g.workspace?.path}>
        {#if g.workspace}<Icon name="folder" size={14} />{g.workspace.name}{:else}{t(`date.${g.bucket}`)}{/if}
      </h2>
      {#each g.items as c (c.id)}
        <div class="conv" role="listitem" class:open={isOpen(c.id)}>
          {#if renaming === c.id}
            <form
              class="rename"
              onsubmit={(e) => {
                e.preventDefault();
                commitRename(c.id);
              }}
            >
              <label class="visually-hidden" for="rename-{c.id}">{t('conversation.rename')}</label>
              <!-- svelte-ignore a11y_autofocus -->
              <input id="rename-{c.id}" type="text" bind:value={renameText} autofocus onblur={() => commitRename(c.id)} onkeydown={(e) => e.key === 'Escape' && (renaming = '')} />
            </form>
          {:else}
            <a class="entry" href={conversationHref(c.id)} onclick={onNavigate} aria-current={isOpen(c.id) ? 'page' : undefined}>
              <span class="title">{c.title || t('conversation.untitled')}</span>
              {#if c.state === 'running'}
                <span class="writing" title={t('state.running')}></span><span class="visually-hidden">{t('state.running')}</span>
              {:else if c.state === 'waiting'}
                <span class="badge warn">{t('state.waiting')}</span>
              {:else if c.state === 'error'}
                <span class="dot err" title={t('state.error')}></span><span class="visually-hidden">{t('state.error')}</span>
              {:else}
                <span class="when muted figure">{stamp(c)}</span>
              {/if}
            </a>
            <span class="row-actions">
              {#if confirmDelete === c.id}
                <button type="button" class="small danger" onclick={() => remove(c.id)}>{t('action.delete')}</button>
                <button type="button" class="small" onclick={() => (confirmDelete = '')}>{t('action.keep')}</button>
              {:else}
                <button type="button" class="ghost icon tiny" title={t('conversation.rename')} aria-label="{t('conversation.rename')}: {c.title}" onclick={() => startRename(c)}><Icon name="edit" size={15} /></button>
                <button type="button" class="ghost icon tiny" title={t('action.delete')} aria-label="{t('action.delete')}: {c.title}" onclick={() => remove(c.id)}><Icon name="trash" size={15} /></button>
              {/if}
            </span>
          {/if}
        </div>
      {/each}
    </div>
  {/each}
</div>

<style>
  .list {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
    display: flex;
    flex-direction: column;
    gap: 2px;
    margin: 0 calc(-1 * var(--s1));
    padding: 0 var(--s1);
  }
  .group {
    display: flex;
    flex-direction: column;
    gap: 2px;
  }
  .group-title {
    overflow-wrap: break-word;
    min-width: 0;
    display: flex;
    align-items: center;
    gap: var(--s1);
    margin: var(--s3) var(--s2) var(--s1);
    font-size: var(--fs-xs);
    font-weight: 600;
    color: var(--muted);
    letter-spacing: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .conv {
    position: relative;
    display: flex;
    align-items: center;
    border-radius: var(--radius);
  }
  .conv:hover,
  .conv:focus-within {
    background: var(--hover);
  }
  .conv.open {
    background: var(--shell-hi);
  }
  .entry {
    display: flex;
    align-items: center;
    gap: var(--s2);
    flex: 1;
    min-width: 0;
    min-height: 2.25rem;
    padding: 0 var(--s2);
    border-radius: var(--radius);
    color: var(--text);
    text-decoration: none;
    font-size: var(--fs-md);
  }
  .title {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  /* A conversation being written carries the mark the answer's end does: the compute colour. */
  .writing {
    flex: none;
    width: 0.4375rem;
    height: 0.875rem;
    border-radius: 1px;
    background: var(--series-3);
    animation: tick 1s steps(2, jump-none) infinite;
  }
  .when {
    font-size: var(--fs-xs);
  }
  .row-actions {
    display: none;
    gap: 2px;
    padding-right: var(--s1);
  }
  .conv:hover .row-actions,
  .conv:focus-within .row-actions {
    display: flex;
  }
  .conv:hover .when,
  .conv:focus-within .when {
    display: none;
  }
  button.tiny {
    width: 1.75rem;
    min-height: 1.75rem;
  }
  .rename {
    flex: 1;
    padding: 2px;
  }
  .rename input {
    width: 100%;
  }
  .note {
    padding: var(--s2);
    margin: 0;
  }
  .err {
    color: var(--err);
  }
  .row-skel {
    height: 1.75rem;
    margin: 2px var(--s2);
  }
  @media (pointer: coarse) {
    .row-actions {
      display: flex;
    }
    .when {
      display: none;
    }
    .entry {
      min-height: 2.75rem;
    }
  }
</style>
