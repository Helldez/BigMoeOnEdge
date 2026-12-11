<script lang="ts">
  // A workspace folder typed as a path, where there is no folder dialog (a browser): added on the
  // server and chosen for the conversation, or the server's reason in the dialog.
  import Dialog from '../Dialog.svelte';
  import { agent } from '../../stores/agent.svelte';
  import { t } from '../../lib/text';

  let { open = $bindable(false) }: { open?: boolean } = $props();
  let pathText = $state('');
  let pathError = $state('');

  // Each opening starts empty.
  $effect.pre(() => {
    if (open) {
      pathText = '';
      pathError = '';
    }
  });

  async function submitPath(e: SubmitEvent) {
    e.preventDefault();
    if (!pathText.trim()) return;
    const w = await agent.addWorkspace(pathText.trim());
    if (w) {
      open = false;
      agent.setWorkspace(w.id);
    } else {
      pathError = agent.actionError;
      agent.clearError();
    }
  }
</script>

<Dialog bind:open title={t('workspace.add')}>
  <form id="path-form" onsubmit={submitPath}>
    <p class="muted">{t('workspace.path.help')}</p>
    <label for="ws-path">{t('workspace.path')}</label>
    <input id="ws-path" type="text" class="wide" placeholder={t('workspace.path.example')} bind:value={pathText} autocomplete="off" spellcheck="false" />
    {#if pathError}<p class="err small" role="alert">{pathError}</p>{/if}
  </form>
  {#snippet actions()}
    <button type="button" onclick={() => (open = false)}>{t('action.cancel')}</button>
    <button type="submit" form="path-form" class="primary" disabled={!pathText.trim()}>{t('workspace.add.confirm')}</button>
  {/snippet}
</Dialog>

<style>
  .wide {
    width: 100%;
    font-family: var(--mono);
  }
  .err {
    color: var(--err);
  }
  label[for='ws-path'] {
    display: block;
    font-weight: 550;
    margin-bottom: var(--s1);
  }
</style>
