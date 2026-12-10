// Copy the install command; the status line says whether it worked.
document.querySelectorAll('[data-copy]').forEach((button) => {
  const source = document.getElementById(button.dataset.copy);
  const status = button.closest('.install').querySelector('[role="status"]');
  button.addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText(source.textContent.trim());
      status.textContent = 'Copied. Paste it in a terminal.';
    } catch {
      status.textContent = 'Copying was refused here: select the command and copy it.';
    }
  });
});
