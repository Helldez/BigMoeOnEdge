<script lang="ts">
  // Who does the work (GET /api/agent): offered where more than the built-in agent can run, and
  // chosen before the first message, since another agent would not know what was said; after it,
  // the conversation is theirs and the chip is gone.
  import Icon from '../Icon.svelte';
  import Menu, { type MenuItem } from '../Menu.svelte';
  import { BUILTIN_AGENT } from '../../lib/agent';
  import { agent } from '../../stores/agent.svelte';
  import { t } from '../../lib/text';

  let { label }: { label: string } = $props();

  let choices = $derived(agent.caps.agents);
  let locked = $derived(agent.items.length > 0);
  let items = $derived<MenuItem[]>(
    choices.map((a) => ({
      value: a.id,
      label: a.id === BUILTIN_AGENT ? t('agent.builtin') : a.name,
      description: !a.available
        ? t('agent.missing', { programs: (a.missing ?? []).join(', ') })
        : a.id === BUILTIN_AGENT
          ? t('agent.builtin.desc')
          : t('agent.external.desc'),
      tone: a.available ? ('' as const) : ('err' as const),
    })),
  );

  function pick(id: string): void {
    const a = choices.find((x) => x.id === id);
    if (!a || !a.available || locked) return;
    agent.setAgent(id);
  }
</script>

{#if choices.length > 1 && !locked}
  <Menu {items} value={agent.agentId} label={t('agent.label')} onselect={pick}>
    {#snippet trigger()}
      <Icon name="spark" size={15} /><span class="chip-text squeeze">{label}</span>
    {/snippet}
  </Menu>
{/if}
