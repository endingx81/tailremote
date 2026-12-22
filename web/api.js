import { localizeError, localizeUnexpectedResponse, t } from './i18n.js';

const CLIENT_ID_KEY = 'tailremote.clientId';
const CLIENT_ID_RE = /^[a-zA-Z0-9_-]{8,64}$/;
let cachedClientId = '';

function resolveStorage(kind) {
  if (kind === 'localStorage') return localStorage;
  if (kind === 'sessionStorage') return sessionStorage;
  return null;
}

export function readStorage(kind, key) {
  try {
    return resolveStorage(kind)?.getItem(key) ?? null;
  } catch {
    return null;
  }
}

export function writeStorage(kind, key, value) {
  try {
    resolveStorage(kind)?.setItem(key, value);
  } catch {}
}

export function removeStorage(kind, key) {
  try {
    resolveStorage(kind)?.removeItem(key);
  } catch {}
}

function generateClientId() {
  const c = globalThis.crypto;
  if (c?.randomUUID) return c.randomUUID();
  if (c?.getRandomValues) {
    const bytes = new Uint8Array(16);
    c.getRandomValues(bytes);
    return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
  }
  return `${Date.now().toString(16)}-${Math.random().toString(16).slice(2, 14)}`;
}

export function getClientId(storage) {
  let store = null;
  try {
    store = storage ?? (typeof localStorage !== 'undefined' ? localStorage : null);
  } catch {}
  if (store) {
    try {
      const existing = store.getItem(CLIENT_ID_KEY)?.trim() || '';
      if (CLIENT_ID_RE.test(existing)) {
        if (!storage) cachedClientId = existing;
        return existing;
      }
    } catch {}
  }
  if (!storage && cachedClientId) return cachedClientId;
  const id = generateClientId();
  if (!storage) cachedClientId = id;
  if (store) {
    try {
      store.setItem(CLIENT_ID_KEY, id);
    } catch {}
  }
  return id;
}

// An authenticated connection belongs to this page only. Reloading or opening
// another tab must never restore it from a shared browser profile.
let session = '';
let heartbeat;
let generation = 0;
export function sessionHeaders() {
  return session ? { 'X-TailRemote-Session': session } : {};
}

export function logout() {
  generation++;
  clearInterval(heartbeat);
  const headers = sessionHeaders();
  if (!session) return;
  session = '';
  fetch('/api/auth/logout', { method: 'POST', headers, keepalive: true, redirect: 'error' }).catch(() => {});
}

export async function login(password) {
  if (location.protocol !== 'https:') throw new Error('HTTPS required');
  logout();
  const attempt = generation;
  const response = await fetch('/api/auth/password', {
    method: 'POST', body: new TextEncoder().encode(password), redirect: 'error', cache: 'no-store',
  });
  const data = await response.json();
  if (!response.ok || !/^[0-9a-f]{64}$/.test(data.session || '')) {
    throw Object.assign(new Error('Login failed'), {
      code: data.code, wait: Number(response.headers.get('Retry-After')) || 1,
    });
  }
  if (generation !== attempt) return false;
  session = data.session;
  heartbeat = setInterval(async () => {
    try {
      const response = await fetch('/api/auth/ping', {
        method: 'POST', headers: sessionHeaders(), cache: 'no-store', redirect: 'error',
      });
      if (response.status === 401 && attempt === generation) {
        logout();
        location.reload();
      }
    } catch { /* Network interruption. Reuse the current grant while it is valid. */ }
  }, 30000);
  return true;
}

export async function api(path, method = 'GET', body, { signal } = {}) {
  if (method === 'GET' && path === '/api/status' && body === undefined && window.__trInitialStatus) {
    const initial = window.__trInitialStatus;
    window.__trInitialStatus = null;
    return initial;
  }
  let response;
  let text;
  try {
    if (method === 'GET' && path === '/api/status' && body === undefined && window.__trStatusFetch) {
      const prefetched = window.__trStatusFetch;
      window.__trStatusFetch = null;
      response = await prefetched;
    } else {
      response = await fetch(path, {
        method,
        cache: 'no-store',
        redirect: 'error',
        headers: body === undefined ? sessionHeaders() : { ...sessionHeaders(), 'Content-Type': 'application/json' },
        body: body === undefined ? undefined : JSON.stringify(body),
        signal,
      });
    }
    text = await response.text();
  } catch (err) {
    if (err instanceof TypeError) {
      const error = new Error(t('conn.lost'));
      error.detail = err.message || String(err);
      error.cause = err;
      throw error;
    }
    throw err;
  }
  let data;
  try {
    data = text ? JSON.parse(text) : {};
  } catch {
    const error = new Error(localizeUnexpectedResponse(response.status));
    error.status = response.status;
    error.detail = `Unexpected response (HTTP ${response.status})`;
    throw error;
  }
  if (!response.ok) {
    const rawError = typeof data.error === 'string' ? data.error.trim() : '';
    const error = new Error(localizeError(rawError, data.code, response.status));
    error.status = response.status;
    error.code = data.code;
    error.authRequired = Boolean(data.authRequired);
    error.detail = rawError || `HTTP ${response.status}`;
    throw error;
  }
  return data;
}
