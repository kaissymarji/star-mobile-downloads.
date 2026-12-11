(() => {
  'use strict';

  const signInPrompt = document.getElementById('v200AccountSignIn');
  const signInStatus = document.getElementById('v200SignInStatus');
  const panel = document.getElementById('v200AccountTools');
  const title = document.getElementById('v200BundleTitle');
  const description = document.getElementById('v200BundleDescription');
  const file = document.getElementById('v200BundleFile');
  const notes = document.getElementById('v200BundleNotes');
  const downloadButton = document.getElementById('v200BundleDownload');
  const status = document.getElementById('v200BundleStatus');
  const config = window.V200_COMMUNITY_CONFIG;
  const origin = 'https://marji-cem-reader-delivery.tranquilpangolin9.chatgpt.site';

  if (!panel || !signInPrompt || !signInStatus || !window.supabase?.createClient || !config?.supabaseUrl || !config?.supabasePublishableKey) {
    return;
  }

  const client = window.supabase.createClient(config.supabaseUrl, config.supabasePublishableKey, {
    auth: { persistSession: true, autoRefreshToken: true, detectSessionInUrl: false }
  });
  let metadata = null;

  async function token() {
    const { data, error } = await client.auth.getSession();
    return error ? null : data.session?.access_token || null;
  }

  async function showTools() {
    const accessToken = await token();
    if (!accessToken) {
      panel.hidden = true;
      signInPrompt.hidden = false;
      signInStatus.textContent = '';
      return;
    }
    try {
      const response = await fetch(origin + '/special/api/manifest', {
        headers: { Authorization: 'Bearer ' + accessToken },
        cache: 'no-store'
      });
      if (response.status === 401 || response.status === 403) {
        panel.hidden = true;
        signInPrompt.hidden = false;
        signInStatus.textContent = 'Your V200 account needs a confirmed sign-in. Please sign in again.';
        return;
      }
      if (!response.ok) throw new Error('The account tools are temporarily unavailable.');
      metadata = await response.json();
      title.textContent = metadata.title || 'Account tool';
      description.textContent = metadata.description || '';
      file.textContent = metadata.filename || '';
      notes.replaceChildren();
      for (const item of Array.isArray(metadata.notes) ? metadata.notes : []) {
        const li = document.createElement('li');
        li.textContent = item;
        notes.appendChild(li);
      }
      signInPrompt.hidden = true;
      panel.hidden = false;
      signInStatus.textContent = '';
      downloadButton.disabled = !metadata.available;
      status.textContent = metadata.available ? '' : 'The ZIP is temporarily unavailable. Please check again later.';
    } catch (error) {
      panel.hidden = true;
      signInPrompt.hidden = false;
      signInStatus.textContent = error.message || 'The account tools are temporarily unavailable.';
    }
  }

  downloadButton.addEventListener('click', async () => {
    downloadButton.disabled = true;
    status.textContent = 'Checking your V200 account and preparing the ZIP…';
    try {
      const accessToken = await token();
      if (!accessToken) throw new Error('Please sign in to your V200 account again.');
      const response = await fetch(origin + '/special/api/download', {
        method: 'POST',
        headers: { Authorization: 'Bearer ' + accessToken },
        cache: 'no-store'
      });
      if (response.status === 401 || response.status === 403) throw new Error('Please sign in to your V200 account again.');
      if (!response.ok) throw new Error('The ZIP is temporarily unavailable. Please retry shortly.');
      const blob = await response.blob();
      if (!blob.size) throw new Error('The ZIP download was empty. Please retry.');
      const url = URL.createObjectURL(blob);
      const link = document.createElement('a');
      link.href = url;
      link.download = metadata?.filename || 'Volvo_CEM_ESP32S3_P2_P3.zip';
      document.body.appendChild(link);
      link.click();
      link.remove();
      setTimeout(() => URL.revokeObjectURL(url), 60000);
      status.textContent = 'Your ZIP download has started.';
    } catch (error) {
      status.textContent = error.message || 'The ZIP could not be downloaded.';
    } finally {
      downloadButton.disabled = false;
    }
  });

  client.auth.onAuthStateChange(() => setTimeout(showTools, 0));
  showTools();
})();

