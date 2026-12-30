<script lang="ts">
  // The left column (docs/screens.md, "Layout"): the mark, New conversation, search, the way to
  // every other screen, the conversations by workspace and by date, and at the foot the engine:
  // the loaded model, what it is doing, and its version, the one a bug report needs. Folded, it is a
  // rail of icons; on a phone, a drawer.
  import Icon, { type IconName } from './Icon.svelte';
  import Logo from './Logo.svelte';
  import { WORDMARK } from '../lib/logo';
  import ModelCard from './ModelCard.svelte';
  import ConversationList from './sidebar/ConversationList.svelte';
  import { tabTitle } from '../lib/machine';
  import { href, type Route } from '../lib/route';
  import { agent } from '../stores/agent.svelte';
  import { prefs } from '../stores/prefs.svelte';
  import { t } from '../lib/text';
  import { router } from '../stores/router.svelte';
  import { server } from '../stores/server.svelte';

  let { drawer = false, onNavigate = () => {} }: { drawer?: boolean; onNavigate?: () => void } = $props();

  let query = $state('');
  let collapsed = $derived(prefs.sidebarCollapsed && !drawer);
  // Which computer answers: with several servers open in a browser the pages are otherwise the same (#953).
  let computer = $derived(server.info?.host.name);

  // The screens, the machine first: it is what the app is about. One column, open or folded.
  const NAV: { route: Route; icon: IconName; key: string }[] = [
    { route: 'plan', icon: 'gauge', key: 'nav.plan' },
    { route: 'models', icon: 'box', key: 'nav.models' },
    { route: 'skills', icon: 'spark', key: 'nav.skills' },
    { route: 'tasks', icon: 'clock', key: 'nav.tasks' },
    { route: 'connect', icon: 'plug', key: 'nav.connect' },
    { route: 'settings', icon: 'gear', key: 'nav.settings' },
  ];

  function newConversation() {
    agent.newConversation();
    location.hash = href('chat');
    onNavigate();
  }
</script>

<nav class="side" class:collapsed aria-label={t('nav.label')}>
  <div class="brand-row">
    <a class="brand" href={href('chat')} onclick={onNavigate} aria-label={tabTitle(t('app.name'), computer)} title={collapsed ? computer : undefined}>
      <span class="mark"><Logo size={24} /></span>
      {#if !collapsed}
        <span class="names">
          <span>{WORDMARK.name}</span>
          {#if computer}<span class="computer muted" title={computer}>{computer}</span>{/if}
        </span>
      {/if}
    </a>
    {#if !drawer}
      <button
        type="button"
        class="ghost icon"
        title={collapsed ? t('nav.expand') : t('nav.collapse')}
        aria-label={collapsed ? t('nav.expand') : t('nav.collapse')}
        aria-expanded={!collapsed}
        onclick={() => prefs.setSidebarCollapsed(!collapsed)}
      >
        <Icon name="sidebar" />
      </button>
    {/if}
  </div>

  <div class="actions">
    <button type="button" class="new" class:icon={collapsed} onclick={newConversation} title={t('conversation.new')}>
      <Icon name="plus" />
      {#if !collapsed}<span>{t('conversation.new')}</span>{/if}
    </button>
    {#if !collapsed}
      <label class="search">
        <Icon name="search" size={16} />
        <span class="visually-hidden">{t('conversation.search')}</span>
        <input type="search" placeholder={t('conversation.search')} bind:value={query} />
      </label>
    {:else}
      <button type="button" class="ghost icon" title={t('conversation.search')} aria-label={t('conversation.search')} onclick={() => prefs.setSidebarCollapsed(false)}>
        <Icon name="search" />
      </button>
    {/if}
  </div>

  <ul class="nav" class:rail={collapsed}>
    {#each NAV as n (n.route)}
      <li>
        <a href={href(n.route)} onclick={onNavigate} aria-current={router.route === n.route ? 'page' : undefined} title={collapsed ? t(n.key) : undefined}>
          <Icon name={n.icon} size={18} />
          {#if collapsed}<span class="visually-hidden">{t(n.key)}</span>{:else}<span>{t(n.key)}</span>{/if}
        </a>
      </li>
    {/each}
  </ul>

  {#if !collapsed}
    <ConversationList {query} {onNavigate} />
  {:else}
    <div class="fill"></div>
  {/if}

  <div class="foot">
    <ModelCard compact={collapsed} {onNavigate} />
    <!-- The engine's own number (GET /api/info), so a browser on another machine's server names that server's. -->
    {#if !collapsed && server.info?.version}<p class="version muted">{t('nav.version', { version: server.info.version })}</p>{/if}
  </div>
</nav>

<style>
  /* The shell (docs/design.md, "The shell"). Everything inside reads its colours from the shell,
     so the shared tokens are redefined for it here: the shell is night in both schemes, so its
     one filled action is the shell's own light ink, and the logo and the focus ring are too. */
  .side {
    --text: var(--on-shell);
    --muted: var(--on-shell-muted);
    --line: var(--shell-2);
    --bg: var(--shell-2);
    --surface: var(--shell);
    --accent-tint: var(--shell-hi);
    /* The page's hover is a day colour in the light scheme: under the shell's light ink it read as
       a white block. The shell's own raised tone stands in, in both schemes. */
    --hover: var(--shell-hi);
    --accent-ink: var(--on-shell);
    --accent-fill: var(--on-shell);
    --accent-fill-hover: var(--on-shell-muted);
    --on-accent: var(--shell);
    --logo-line: var(--on-shell);
    --focus: var(--on-shell);
    display: flex;
    flex-direction: column;
    height: 100%;
    min-height: 0;
    background: var(--shell);
    color: var(--text);
    padding: var(--s3) var(--s2) var(--s2);
    gap: var(--s2);
    width: 100%;
  }
  .brand-row {
    display: flex;
    align-items: center;
    gap: var(--s2);
    padding: 0 var(--s1) 0 var(--s2);
    min-height: 2.25rem;
  }
  .collapsed .brand-row {
    flex-direction: column;
    padding: 0;
  }
  .brand {
    display: inline-flex;
    align-items: center;
    gap: var(--s2);
    flex: 1;
    min-width: 0;
    color: var(--text);
    text-decoration: none;
    /* The wordmark: the name in the display face at its heaviest cut (design/logo.json). */
    font-family: var(--display);
    font-weight: 800;
    font-size: 1.2rem;
    letter-spacing: -0.03em;
  }
  .brand .mark {
    flex: none;
  }
  .names {
    display: flex;
    flex-direction: column;
    min-width: 0;
    line-height: 1.15;
  }
  .computer {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-weight: 400;
    font-size: 0.8rem;
    letter-spacing: normal;
  }
  .actions {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .collapsed .actions {
    align-items: center;
  }
  /* One filled key in the panel, the place you are (below): New conversation is an outlined key. */
  .new {
    justify-content: flex-start;
    background: transparent;
    border-color: var(--on-shell-muted);
    color: var(--on-shell);
  }
  .new:hover:not(:disabled) {
    background: var(--shell-hi);
  }
  .search {
    display: flex;
    align-items: center;
    gap: var(--s2);
    padding: 0 var(--s3);
    border: var(--edge) solid var(--line-strong);
    border-radius: var(--pill);
    background: var(--bg);
    color: var(--muted);
  }
  .search:focus-within {
    border-color: var(--focus);
    outline: 2px solid var(--focus);
    outline-offset: 0;
  }
  .search input {
    border: none;
    background: transparent;
    padding: 0;
    min-height: 2.125rem;
    width: 100%;
    outline: none;
    color: var(--text);
  }
  .fill {
    flex: 1;
    min-height: 0;
  }
  .foot {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    border-top: var(--edge) solid var(--line);
    padding-top: var(--s2);
  }
  .version {
    margin: 0;
    padding: 0 var(--s2);
    font-size: var(--fs-2xs);
  }
  .nav {
    list-style: none;
    margin: 0;
    padding: 0 0 var(--s2);
    display: flex;
    flex-direction: column;
    gap: 2px;
    border-bottom: var(--edge) solid var(--line);
  }
  .nav.rail {
    align-items: center;
  }
  .nav a {
    display: flex;
    align-items: center;
    gap: var(--s2);
    min-height: 2.25rem;
    padding: 0 var(--s2);
    border-radius: var(--radius);
    color: var(--muted);
    text-decoration: none;
    font-size: var(--fs-body);
    font-weight: 500;
  }
  .nav.rail a {
    width: 2.25rem;
    justify-content: center;
    padding: 0;
  }
  .nav a:hover {
    background: var(--hover);
    color: var(--text);
  }
  .nav a[aria-current='page'] {
    background: var(--on-shell);
    color: var(--shell);
    font-weight: 600;
  }
  @media (pointer: coarse) {
    .nav a {
      min-height: 2.75rem;
    }
  }
</style>
