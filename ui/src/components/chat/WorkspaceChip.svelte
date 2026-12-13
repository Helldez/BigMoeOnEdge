<script lang="ts">
  // Where the agent works: a folder the server knows, none (a plain chat), or a new one, picked by
  // the desktop app's own dialog. A browser has no folder dialog: `ontype` asks for the path in
  // words (WorkspacePath), which the composer draws outside its form, since forms do not nest.
  import Icon from '../Icon.svelte';
  import Menu, { type MenuItem } from '../Menu.svelte';
  import { desktop, isDesktop } from '../../lib/desktop';
  import { agent } from '../../stores/agent.svelte';
  import { t } from '../../lib/text';

  let { ontype }: { ontype: () => void } = $props();

  let ws = $derived(agent.workspaces.find((w) => w.id === agent.workspace) ?? null);
  let items = $derived<MenuItem[]>([
    { value: '', label: t('workspace.none'), description: t('workspace.none.desc') },
    ...agent.workspaces.map((w) => ({ value: w.id, label: w.name, description: w.path })),
  ]);

  async function addFolder(close: () => void) {
    close();
    if (!isDesktop()) {
      ontype();
      return;
    }
    const path = await desktop.pickFolder();
    if (path) {
      const w = await agent.addWorkspace(path);
      if (w) agent.setWorkspace(w.id);
    }
  }
</script>

<Menu {items} value={agent.workspace ?? ''} label={t('workspace.label')} onselect={(v) => agent.setWorkspace(v || null)}>
  {#snippet trigger()}
    <Icon name="folder" size={15} /><span class="chip-text squeeze">{ws ? ws.name : t('workspace.none.short')}</span>
  {/snippet}
  {#snippet footer(close)}
    <button type="button" onclick={() => addFolder(close)}><Icon name="plus" size={15} />{t('workspace.add')}</button>
  {/snippet}
</Menu>
