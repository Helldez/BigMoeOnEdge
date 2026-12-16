<script lang="ts">
  // The conversation (docs/screens.md, "Conversation"): the server's items as messages, tool cards
  // and notices, the composer under them. The run belongs to the server: this screen shows it as
  // it goes and sends what the person says or decides.
  import ChipBuddy from '../components/ChipBuddy.svelte';
  import MachineStrip from '../components/machine/MachineStrip.svelte';
  import Icon from '../components/Icon.svelte';
  import Composer from '../components/chat/Composer.svelte';
  import MessageItem from '../components/chat/MessageItem.svelte';
  import RunGroup from '../components/chat/RunGroup.svelte';
  import SystemPrompt from '../components/chat/SystemPrompt.svelte';
  import Waiting from '../components/chat/Waiting.svelte';
  import { modelTitle } from '../lib/modelName';
  import { contextAdvice } from '../lib/context';
  import { justEnded } from '../lib/ended.svelte';
  import { blocks, latestFile } from '../lib/items';
  import { LOGO } from '../lib/logo';
  import { agent } from '../stores/agent.svelte';
  import { preview } from '../stores/preview.svelte';
  import { t, tp } from '../lib/text';
  import { server } from '../stores/server.svelte';
  import { CODE_CONTEXT_FULL, CODE_NO_MODEL, errorKey } from '../lib/api';
  import { href } from '../lib/route';
  import { decisions } from '../stores/decisions.svelte';

  let log: HTMLElement | undefined = $state();
  let showSystem = $state(false);
  let view = $derived(blocks(agent.items));
  let lastAssistant = $derived.by(() => {
    for (let i = agent.items.length - 1; i >= 0; i--) if (agent.items[i].kind === 'assistant') return agent.items[i].id;
    return '';
  });
  let file = $derived(latestFile(agent.items));
  // Moe stays at the conversation's end for the whole round, and is glad a moment once it is answered
  // (a stop or a failure ends on a notice, not on an answer).
  let inRound = $derived(agent.sending || agent.running);
  const ended = justEnded(() => inRound, () => agent.currentId, LOGO.motion.gladMs);
  let answered = $derived.by(() => {
    const last = agent.items[agent.items.length - 1];
    return ended.since && last?.kind === 'assistant' && !!last.text && !agent.actionError;
  });
  let ctx = $derived(contextAdvice(server.info?.model, server.params));
  let ws = $derived(agent.workspaces.find((w) => w.id === agent.workspace) ?? null);
  // Questions to try on an empty conversation, once a model can answer them.
  const TRIES = ['conversation.try.1', 'conversation.try.2', 'conversation.try.3'] as const;
  let canTry = $derived(!ws && !agent.sending && (agent.route !== 'local' || server.ready));
  // Ready, with a plan that saw the machine: the welcome is this computer, wired as the Machine
  // screen draws it, instead of a greeting any app could make.
  let machinePlan = $derived.by(() => {
    const p = server.plan;
    return !ws && agent.route === 'local' && server.ready && p?.available && !p.error && p.host ? p : null;
  });
  // A refusal the UI has words for says them; any other shows the server's message.
  let actionText = $derived.by(() => {
    const key = errorKey(agent.actionCode);
    return key ? t(key) : agent.actionError;
  });
  let title = $derived(agent.current?.title || (agent.currentId ? t('conversation.untitled') : t('conversation.new')));

  // Keep the newest words in view while they stream, unless the person scrolled up to read: then
  // the view stays where they are and Jump to latest pins it again (the same on every UI).
  let pinned = $state(true);
  function onScroll() {
    if (!log) return;
    pinned = log.scrollHeight - log.scrollTop - log.clientHeight < 96;
  }
  $effect.pre(() => {
    void agent.items;
    void decisions.list.length;
    if (!log || !pinned) return;
    queueMicrotask(() => log && (log.scrollTop = log.scrollHeight));
  });
  $effect(() => {
    void agent.currentId;
    pinned = true;
  });
  function jumpToLatest() {
    pinned = true;
    log?.scrollTo({ top: log.scrollHeight, behavior: 'smooth' });
  }
</script>

<SystemPrompt bind:open={showSystem} />

<div class="conversation">
  <header class="head">
    <h1 title={title}>{title}</h1>
    {#if ws}<span class="badge" title={ws.path}><Icon name="folder" size={13} />{ws.name}</span>{/if}
    {#if agent.current && agent.mode !== 'ask'}<span class="badge {agent.mode === 'full' ? 'warn' : ''}">{t(`mode.${agent.mode}`)}</span>{/if}
    <span class="spacer"></span>
    <button type="button" class="ghost small" onclick={() => (showSystem = true)}>{t('system.show')}</button>
    {#if file && !preview.open}
      <button type="button" class="ghost small" onclick={() => preview.show(agent.currentId, file)}><Icon name="eye" size={15} />{t('preview.show')}</button>
    {/if}
  </header>

  <!-- The conversation lies on the cutting mat, as the machine's parts do in the Wizard. The mat
       stays where it is while the messages scroll over it. -->
  <div class="bench mat">
    <div class="log" bind:this={log} onscroll={onScroll}>
      <div class="column">
        {#if agent.imported > 0}
          <p class="banner ok" role="status">
            {tp('conversation.imported', agent.imported)}
            <button type="button" class="ghost small" onclick={() => (agent.imported = 0)}>{t('action.dismiss')}</button>
          </p>
        {/if}
        {#if agent.currentError}
          <div class="banner error" role="alert">
            <span>{t('conversation.openFailed')} {agent.currentError}</span>
            <button type="button" onclick={() => agent.open(agent.currentId)}>{t('action.retry')}</button>
          </div>
        {:else if agent.loadingCurrent && agent.items.length === 0}
          <div class="skel" aria-hidden="true">
            <span class="skeleton user-skel"></span>
            <span class="skeleton"></span><span class="skeleton"></span><span class="skeleton short"></span>
          </div>
        {:else if agent.items.length === 0 && decisions.list.length === 0}
          <div class="welcome" class:machine={!!machinePlan}>
            {#if machinePlan}
              <MachineStrip plan={machinePlan} />
              <h2 class="on-mat">{t('conversation.welcome.here')}</h2>
              <p class="muted on-mat">{t('conversation.welcome.loaded', { name: modelTitle(server.info?.model?.name ?? '') })}</p>
            {:else}
              <ChipBuddy />
              <h2 class="on-mat">{t('conversation.welcome')}</h2>
              <p class="muted on-mat">{ws ? t('conversation.welcome.folder', { name: ws.name }) : t('conversation.welcome.plain')}</p>
            {/if}
            {#if canTry}
              <!-- The first success is one click away: a question that shows what the model does,
                   sent as it is, editable afterwards like any message. -->
              <div class="tries on-mat" role="group" aria-label={t('conversation.try')}>
                {#each TRIES as key (key)}
                  <button type="button" class="try" title={t(key)} onclick={() => agent.send(t(key))}><span>{t(key)}</span></button>
                {/each}
              </div>
            {/if}
          </div>
        {/if}

        {#each view as b (b.kind === 'run' ? `run:${b.id}` : b.item.id)}
          {#if b.kind === 'run'}
            <RunGroup items={b.items} conversation={agent.currentId} />
          {:else if b.item.kind === 'user' || b.item.kind === 'assistant' || b.item.kind === 'notice'}
            <MessageItem item={b.item} last={b.item.id === lastAssistant} />
          {/if}
        {/each}

        {#if inRound || answered}<Waiting done={!inRound} gone={!inRound && !ended.now} />{/if}

        {#each decisions.list as d (d.id)}
          <section class="decision card" aria-label={t('choose.result')}>
            <p class="q"><strong>{d.question}</strong></p>
            {#if d.pending}
              <p class="muted">{t('choose.pending')}</p>
            {:else if d.error}
              <p class="err">{d.error}</p>
            {:else if d.choices}
              <ul>
                {#each d.choices as c, i (c.label)}
                  <li class:picked={i === d.best}>
                    <span class="label">{c.label}</span>
                    <span class="text">{c.text}</span>
                    <meter min="0" max="1" value={c.prob}></meter>
                    <span class="figure prob">{Math.round(100 * c.prob)}%</span>
                  </li>
                {/each}
              </ul>
              {#if d.metrics}<p class="muted small figure">{d.metrics}</p>{/if}
            {/if}
            <button type="button" class="ghost small" onclick={() => decisions.dismiss(d.id)}>{t('action.dismiss')}</button>
          </section>
        {/each}
      </div>
    </div>

    <div class="foot">
      <div class="column">
        {#if !pinned && agent.items.length > 0}
          <button type="button" class="jump small" onclick={jumpToLatest}>↓ {t('conversation.jump')}</button>
        {/if}
        {#if agent.actionError}
          <div class="banner error" role="alert">
            <span class="grow">{actionText}</span>
            {#if agent.actionCode === CODE_NO_MODEL}
              <a class="button small" href={href('models')}>{t('nav.models')}</a>
            {:else if agent.actionCode === CODE_CONTEXT_FULL}
              <a class="button small" href={href('chat')} onclick={() => agent.newConversation()}>{t('conversation.new')}</a>
              {#if ctx}<a class="button small" href={ctx.href}>{t('context.raise', { label: ctx.label })}</a>{/if}
            {/if}
            <button type="button" class="ghost small" onclick={() => agent.clearError()}>{t('action.dismiss')}</button>
          </div>
        {/if}
        <Composer />
      </div>
    </div>
  </div>
</div>

<style>
  .conversation {
    display: flex;
    flex-direction: column;
    height: 100%;
    min-height: 0;
  }
  .head {
    display: flex;
    align-items: center;
    gap: var(--s2);
    min-height: 3rem;
    padding: 0 var(--s4);
  }
  .head h1 {
    margin: 0;
    font-size: var(--fs-body);
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    min-width: 0;
  }
  /* The conversation's title, and no status words (the model card says what the engine does). On
     a phone the top bar names it (App.svelte): the head keeps only the folder, the mode, the system
     prompt and the preview. */
  @media (max-width: 899px) {
    .head h1 {
      display: none;
    }
    .head {
      min-height: 2.5rem;
    }
  }
  .bench {
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
    border-top: var(--edge) solid var(--line-strong);
  }
  .log {
    flex: 1;
    min-height: 0;
    overflow-y: auto;
  }
  .column {
    width: 100%;
    max-width: 48rem;
    margin: 0 auto;
    padding: 0 var(--s4);
  }
  .log .column {
    display: flex;
    flex-direction: column;
    gap: var(--s4);
    padding-top: var(--s5);
    padding-bottom: var(--s5);
  }
  .foot .column {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    padding-top: var(--s3);
    padding-bottom: var(--s4);
  }
  .foot .banner {
    margin: 0;
  }
  .jump {
    align-self: center;
    border-radius: var(--pill);
    box-shadow: var(--shadow-sm, none);
  }
  .grow {
    flex: 1;
    min-width: 12rem;
  }
  /* The welcome reads from the left like the answers that will follow it: who answers, the
     question, then things to try as rows of a list, not a centred stack of buttons. */
  .welcome {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
    margin: 10vh 0 0;
  }
  /* With the machine drawn, the strip is the welcome's top: it starts close under the head. */
  .welcome.machine {
    margin-top: clamp(var(--s3), 4vh, var(--s6));
  }
  .welcome h2 {
    margin: var(--s5) 0 0;
    font-size: clamp(1.75rem, 1.2rem + 2vw, 2.5rem);
    font-weight: 700;
    letter-spacing: -0.03em;
    line-height: 1.1;
    overflow-wrap: break-word;
    min-width: 0;
  }
  .tries {
    display: flex;
    flex-direction: column;
    margin-top: var(--s4);
    border-top: var(--edge) solid var(--line);
  }
  .try {
    justify-content: flex-start;
    text-align: left;
    white-space: normal;
    font-weight: 500;
    min-height: 3rem;
    padding: var(--s2) 0;
    background: transparent;
    border: none;
    border-bottom: var(--edge) solid var(--line);
    border-radius: 0;
  }
  /* One line each: a long try ends in an ellipsis on a narrow screen; its title holds it whole. */
  .try span {
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .try:hover:not(:disabled) {
    background: var(--hover);
  }
  .skel {
    display: flex;
    flex-direction: column;
    gap: var(--s2);
  }
  .skel .skeleton {
    height: 1rem;
  }
  .skel .user-skel {
    align-self: flex-end;
    width: 40%;
    height: 2.5rem;
    margin-bottom: var(--s3);
  }
  .skel .short {
    width: 55%;
  }
  .decision ul {
    list-style: none;
    margin: var(--s2) 0;
    padding: 0;
    display: flex;
    flex-direction: column;
    gap: var(--s1);
  }
  .decision li {
    display: grid;
    grid-template-columns: 1.5rem minmax(0, 1fr) 6rem 3rem;
    align-items: center;
    gap: var(--s2);
  }
  .decision li.picked {
    font-weight: 650;
  }
  .decision .text {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .decision meter {
    width: 100%;
  }
  .decision .prob {
    text-align: right;
  }
  .q {
    margin: 0;
  }
  .err {
    color: var(--err);
  }
</style>
