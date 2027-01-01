// Fork module: manual Wake-on-LAN targets (see FORK.md).
// Entries are stored on this client only (browser localStorage). Two
// modes, chosen in the form: direct (host sends the magic packet to
// address/ports/MAC) and ipTIME-only (the connected host logs in to
// the ipTIME router admin page and asks the router to wake the MAC;
// the router password is stored in this browser's localStorage as
// plaintext - the form warns about that - and is sent to the user's
// own host over the authenticated session for that one login only,
// never stored by the host).
import { api, readStorage, writeStorage } from './api.js';
import { t } from './i18n.js';

const STORAGE_KEY = 'tailremote.wolTargets';
const ADDRESS_RE = /^[A-Za-z0-9]([A-Za-z0-9._-]*[A-Za-z0-9])?$/;

// Same MAC input rules as the host (wol::parseMac): colon
// 34:5A:60:05:92:C4, hyphen 34-5A-60-05-92-C4 (Windows ipconfig),
// plain 345A600592C4, Cisco dot 345a.6005.92c4; case-insensitive,
// surrounding whitespace ignored, mixed separators rejected.
// Returns the canonical stored form XX:XX:XX:XX:XX:XX, or '' if invalid.
function normalizeMac(value) {
  const text = String(value || '').trim();
  let hex = '';
  if (/^[0-9a-fA-F]{2}([:-])[0-9a-fA-F]{2}(\1[0-9a-fA-F]{2}){4}$/.test(text)) {
    hex = text.replace(/[:-]/g, '');
  } else if (/^[0-9a-fA-F]{4}(\.[0-9a-fA-F]{4}){2}$/.test(text)) {
    hex = text.replace(/\./g, '');
  } else if (/^[0-9a-fA-F]{12}$/.test(text)) {
    hex = text;
  } else {
    return '';
  }
  hex = hex.toUpperCase();
  if (hex === '000000000000' || hex === 'FFFFFFFFFFFF') return '';
  return hex.match(/.{2}/g).join(':');
}

// Port list input: one port ("9") or several separated by commas
// ("40007, 40009"), e.g. two router external forwarding ports.
// Returns {ports:[...]} or {error:'<offending value>'}.
function parsePorts(value) {
  const ports = [];
  for (const raw of String(value ?? '').split(',')) {
    const item = raw.trim();
    if (!/^\d+$/.test(item)) return { error: item || String(value ?? '') };
    const port = Number(item);
    if (port < 1 || port > 65535) return { error: item };
    if (!ports.includes(port)) ports.push(port);
  }
  return ports.length ? { ports } : { error: String(value ?? '') };
}

function portsOf(target) {
  if (Array.isArray(target.ports) && target.ports.length) return target.ports;
  return Number.isInteger(target.port) ? [target.port] : [9];
}

function loadTargets() {
  try {
    const parsed = JSON.parse(readStorage('localStorage', STORAGE_KEY) || '[]');
    if (!Array.isArray(parsed)) return [];
    return parsed
      .filter((x) => x && typeof x.name === 'string' && typeof x.address === 'string' &&
        typeof x.mac === 'string' &&
        (x.mode === 'iptime' || Number.isInteger(x.port) ||
          (Array.isArray(x.ports) && x.ports.length)))
      // Legacy entries have a single numeric port; normalize to ports[]
      // and keep port (first) so older versions can still read them.
      .map((x) => {
        const ports = portsOf(x).filter((q) => Number.isInteger(q) && q >= 1 && q <= 65535);
        return {
          ...x,
          mode: x.mode === 'iptime' ? 'iptime' : 'direct',
          ports: ports.length ? ports : [9],
          port: ports.length ? ports[0] : 9,
          mac: normalizeMac(x.mac),
          routerUser: typeof x.routerUser === 'string' ? x.routerUser : '',
          routerPassword: typeof x.routerPassword === 'string' ? x.routerPassword : '',
        };
      })
      .filter((x) => x.mac);
  } catch {
    return [];
  }
}

function saveTargets(targets) {
  writeStorage('localStorage', STORAGE_KEY, JSON.stringify(targets));
}

const ROUTER_ADDRESS_RE =
  /^(https?:\/\/)?[A-Za-z0-9]([A-Za-z0-9._-]*[A-Za-z0-9])?(:\d{1,5})?\/?$/;

function validate(target) {
  if (!target.name) return t('wolTarget.errName');
  if (target.name.length > 64) return t('wolTarget.errNameLong');
  if (target.mode === 'iptime') {
    if (!target.address || !ROUTER_ADDRESS_RE.test(target.address) ||
        target.address.includes('..')) return t('wolTarget.errRouterAddress');
    const portMatch = target.address.match(/:(\d{1,5})\/?$/);
    if (portMatch && (Number(portMatch[1]) < 1 || Number(portMatch[1]) > 65535)) {
      return t('wolTarget.errRouterAddress');
    }
    if (!target.routerUser) return t('wolTarget.errRouterUser');
    if (!target.routerPassword) return t('wolTarget.errRouterPassword');
    if (!normalizeMac(target.mac)) return t('wolTarget.errMac');
    return '';
  }
  if (!target.address || target.address.length > 253 || !ADDRESS_RE.test(target.address) ||
      target.address.includes('..')) return t('wolTarget.errAddress');
  if (!Array.isArray(target.ports) || !target.ports.length ||
      target.ports.some((q) => !Number.isInteger(q) || q < 1 || q > 65535)) {
    return t('wolTarget.errPort');
  }
  if (!normalizeMac(target.mac)) return t('wolTarget.errMac');
  return '';
}

function injectStyle() {
  if (document.getElementById('forkWolStyle')) return;
  const style = document.createElement('style');
  style.id = 'forkWolStyle';
  style.textContent = `
    .forkWol { display: flex; flex-direction: column; gap: 10px; min-width: min(320px, 86vw); }
    .forkWolNote { color: var(--faint); font-size: 12px; line-height: 1.45; }
    .forkWolRow { display: flex; align-items: center; gap: 8px; padding: 8px 10px;
      border: 1px solid var(--line); border-radius: 4px; background: var(--surface); }
    .forkWolMeta { flex: 1; min-width: 0; }
    .forkWolName { color: var(--ink); font-size: 13px; font-weight: 600;
      white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
    .forkWolSub { color: var(--faint); font-size: 11px;
      white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
    .forkWolBtn { border: 1px solid var(--line-strong); background: transparent; color: var(--ink);
      border-radius: 3px; padding: 6px 10px; font-size: 12px; cursor: pointer; }
    .forkWolBtn:hover { background: var(--accent-soft); }
    .forkWolBtn:disabled { opacity: 0.5; cursor: default; }
    .forkWolWake { border-color: var(--accent); color: var(--accent-ink); font-weight: 600; }
    .forkWolForm { display: grid; grid-template-columns: 1fr 74px; gap: 8px; }
    .forkWolForm label { display: flex; flex-direction: column; gap: 4px;
      color: var(--faint); font-size: 11px; }
    .forkWolForm .wide { grid-column: 1 / -1; }
    .forkWolForm input { background: var(--bg); color: var(--ink); border: 1px solid var(--line-strong);
      border-radius: 3px; padding: 8px; font-size: 13px; min-width: 0; }
    .forkWolError { color: #f87171; font-size: 12px; min-height: 14px; }
    .forkWolActions { display: flex; gap: 8px; justify-content: flex-end; }
    .forkWolMode { display: flex; gap: 8px; }
    .forkWolMode .forkWolBtn[aria-pressed="true"] { border-color: var(--accent);
      color: var(--accent-ink); font-weight: 600; background: var(--accent-soft); }
    .forkWolHelp { white-space: pre-line; color: var(--ink); font-size: 12px; line-height: 1.55;
      border: 1px solid var(--line); border-radius: 4px; padding: 10px 12px; background: var(--surface);
      max-height: 46vh; overflow-y: auto; }
  `;
  document.head.append(style);
}

function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  if (className) node.className = className;
  return node;
}

// Renders the manual WoL target list + add/edit form into `content`.
// `showToast(message)` is the viewer's toast helper.
export function renderWolTargets(content, showToast) {
  injectStyle();
  let targets = loadTargets();
  let editing = -1;

  const root = el('div', null, 'forkWol');
  root.append(el('div', t('wolTarget.note'), 'forkWolNote'));
  const helpBtn = el('button', t('wolTarget.help'), 'forkWolBtn');
  helpBtn.type = 'button';
  const helpBody = el('div', t('wolTarget.helpBody'), 'forkWolHelp');
  helpBody.hidden = true;
  helpBtn.onclick = () => { helpBody.hidden = !helpBody.hidden; };
  const helpRow = el('div', null, 'forkWolActions');
  helpRow.append(helpBtn);
  root.append(helpRow, helpBody);
  const list = el('div', null, 'forkWol');
  const formHost = el('div');
  root.append(list, formHost);
  content.append(root);

  function renderList() {
    list.replaceChildren();
    if (!targets.length) list.append(el('div', t('wolTarget.empty'), 'forkWolNote'));
    targets.forEach((target, index) => {
      const row = el('div', null, 'forkWolRow');
      const meta = el('div', null, 'forkWolMeta');
      meta.append(el('div', target.name, 'forkWolName'),
        el('div', target.mode === 'iptime'
          ? `${t('wolTarget.modeIptime')} · ${target.address} · ${target.mac.toUpperCase()}`
          : `${target.address}:${portsOf(target).join(', ')} · ${target.mac.toUpperCase()}`,
        'forkWolSub'));
      const wake = el('button', t('wol.wake'), 'forkWolBtn forkWolWake');
      wake.type = 'button';
      wake.onclick = async () => {
        wake.disabled = true;
        try {
          if (target.mode === 'iptime') {
            // The browser cannot log in to the router itself (CORS /
            // mixed content), so the connected host does it: it is on
            // the router's LAN. The password goes to the user's own
            // host over the authenticated session for this one login
            // and is not stored there.
            await api('/api/wake-target', 'POST', {
              mode: 'iptime', address: target.address,
              user: target.routerUser, password: target.routerPassword,
              mac: target.mac,
            });
            showToast?.(t('wolTarget.sentIptime', { name: target.name }));
          } else {
            const result = await api('/api/wake-target', 'POST', {
              address: target.address, ports: portsOf(target), port: portsOf(target)[0],
              mac: target.mac,
            });
            showToast?.(t('wolTarget.sent', {
              name: target.name,
              address: `${result.resolvedIp || target.address}:${portsOf(target).join(', ')}`,
            }));
          }
        } catch (error) {
          showToast?.(error.detail || error.message || t('wol.failed'));
        } finally {
          wake.disabled = false;
        }
      };
      const edit = el('button', t('wolTarget.edit'), 'forkWolBtn');
      edit.type = 'button';
      edit.onclick = () => { editing = index; renderForm(); };
      // No delete in the list: deletion is in the edit form below.
      row.append(meta, wake, edit);
      list.append(row);
    });
  }

  function field(labelText, value, attrs = {}) {
    const label = el('label', labelText, attrs.wide ? 'wide' : '');
    const input = document.createElement('input');
    input.value = value;
    Object.assign(input, attrs.input || {});
    label.append(input);
    return { label, input };
  }

  function renderForm() {
    formHost.replaceChildren();
    const current = editing >= 0 ? targets[editing]
      : { name: '', mode: 'direct', address: '', ports: [9], mac: '',
          routerUser: '', routerPassword: '' };
    let mode = current.mode === 'iptime' ? 'iptime' : 'direct';
    const form = el('form', null, 'forkWolForm');
    const name = field(t('wolTarget.name'), current.name, { wide: true, input: { autocomplete: 'off', maxLength: 64 } });

    // Mode choice: general WoL vs ipTIME-only (router admin page).
    const modeWrap = el('div', null, 'wide');
    const modeLabel = el('div', t('wolTarget.mode'), 'forkWolNote');
    const modeRow = el('div', null, 'forkWolMode');
    const modeDirect = el('button', t('wolTarget.modeDirect'), 'forkWolBtn');
    const modeIptime = el('button', t('wolTarget.modeIptime'), 'forkWolBtn');
    modeDirect.type = 'button';
    modeIptime.type = 'button';
    modeRow.append(modeDirect, modeIptime);
    modeWrap.append(modeLabel, modeRow);

    const address = field(t('wolTarget.address'), current.address, {
      wide: true,
      input: { autocomplete: 'off', autocapitalize: 'none', spellcheck: false, placeholder: 'example.iptime.org' },
    });
    const port = field(t('wolTarget.port'), portsOf(current).join(', '), {
      wide: true,
      input: { autocomplete: 'off', inputMode: 'numeric', placeholder: '40007, 40009' },
    });
    const routerUser = field(t('wolTarget.routerUser'), current.routerUser || '', {
      input: { autocomplete: 'off', autocapitalize: 'none', spellcheck: false },
    });
    const routerPassword = field(t('wolTarget.routerPassword'), current.routerPassword || '', {
      input: { type: 'password', autocomplete: 'off' },
    });
    const mac = field(t('wolTarget.mac'), current.mac, {
      wide: true,
      input: { autocomplete: 'off', autocapitalize: 'characters', spellcheck: false, placeholder: 'AA-BB-CC-11-22-33' },
    });
    const iptimeNote = el('div', t('wolTarget.iptimeNote'), 'forkWolNote wide');
    const error = el('div', '', 'forkWolError wide');
    const actions = el('div', null, 'forkWolActions wide');
    if (editing >= 0) {
      const remove = el('button', t('wolTarget.delete'), 'forkWolBtn');
      remove.type = 'button';
      remove.onclick = () => {
        targets.splice(editing, 1);
        editing = -1;
        saveTargets(targets);
        renderList();
        renderForm();
      };
      actions.append(remove);
      const cancel = el('button', t('wolTarget.cancel'), 'forkWolBtn');
      cancel.type = 'button';
      cancel.onclick = () => { editing = -1; renderForm(); };
      actions.append(cancel);
    }
    const submit = el('button', editing >= 0 ? t('wolTarget.save') : t('wolTarget.add'), 'forkWolBtn forkWolWake');
    submit.type = 'submit';
    actions.append(submit);

    function applyMode() {
      const iptime = mode === 'iptime';
      modeDirect.setAttribute('aria-pressed', String(!iptime));
      modeIptime.setAttribute('aria-pressed', String(iptime));
      address.label.firstChild.textContent =
        iptime ? t('wolTarget.routerAddress') : t('wolTarget.address');
      address.input.placeholder = iptime ? '192.168.0.1:88' : 'example.iptime.org';
      port.label.hidden = iptime;
      routerUser.label.hidden = !iptime;
      routerPassword.label.hidden = !iptime;
      iptimeNote.hidden = !iptime;
    }
    modeDirect.onclick = () => { mode = 'direct'; applyMode(); };
    modeIptime.onclick = () => { mode = 'iptime'; applyMode(); };
    applyMode();

    form.append(name.label, modeWrap, address.label, port.label,
      routerUser.label, routerPassword.label, mac.label, iptimeNote, error, actions);
    form.onsubmit = (event) => {
      event.preventDefault();
      let target;
      if (mode === 'iptime') {
        target = {
          name: name.input.value.trim(),
          mode: 'iptime',
          address: address.input.value.trim(),
          ports: [9],
          port: 9,
          mac: normalizeMac(mac.input.value),
          routerUser: routerUser.input.value.trim(),
          routerPassword: routerPassword.input.value,
        };
      } else {
        const parsed = parsePorts(port.input.value);
        if (parsed.error !== undefined) {
          error.textContent = t('wolTarget.errPortValue', { value: parsed.error });
          return;
        }
        target = {
          name: name.input.value.trim(),
          mode: 'direct',
          address: address.input.value.trim(),
          ports: parsed.ports,
          port: parsed.ports[0],
          mac: normalizeMac(mac.input.value),
          routerUser: '',
          routerPassword: '',
        };
      }
      const problem = validate(target);
      if (problem) {
        error.textContent = problem;
        return;
      }
      if (editing >= 0) targets[editing] = target;
      else targets.push(target);
      editing = -1;
      saveTargets(targets);
      renderList();
      renderForm();
    };
    formHost.append(form);
  }

  renderList();
  renderForm();
}
