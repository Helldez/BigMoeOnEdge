// Hands text to the person as a file. Fetched first rather than linked, because a link cannot send
// the key a server may want; the browser (or the app's web view) saves the blob as a download.
export function saveText(name: string, text: string, type = 'text/plain', doc: Document = document): void {
  const url = URL.createObjectURL(new Blob([text], { type }));
  const a = doc.createElement('a');
  a.href = url;
  a.download = name;
  a.rel = 'noopener';
  doc.body.appendChild(a);
  a.click();
  a.remove();
  // After the click has handed the blob over: revoking at once can cancel the download.
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
