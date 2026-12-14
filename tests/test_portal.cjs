// Exercise the actual inline portal script with a minimal DOM and mock device API.
// This checks form behavior; screen layout still needs a browser/hardware check.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const test = require('node:test');

const html = fs.readFileSync(path.join(__dirname, '../web/index.html'), 'utf8');
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];

const settle = () => new Promise(setImmediate);

function element(tagName = '') {
  return { tagName: tagName.toUpperCase(), value: '', checked: false, disabled: false, hidden: false,
    textContent: '', children: [], listeners: {},
    get options() { return this.children; },
    addEventListener(type, fn) { this.listeners[type] = fn; },
    appendChild(child) { this.children.push(child); return child; },
    append(...children) { this.children.push(...children); },
    replaceChildren(...children) { this.children = children; this.value = ''; },
    setAttribute(name, value) { this[name] = value; },
    focus() { this.focused = true; } };
}

async function portal(apPasswordSet, failSave = false, postGate, options = {}) {
  const nodes = {};
  for (const [, tagName, attributes, id] of html.matchAll(/<([a-zA-Z][\w:-]*)\b([^>]*\bid="([^"]+)"[^>]*)>/g)) {
    nodes[id] = element(tagName);
    for (const attribute of ['hidden', 'disabled', 'required']) {
      nodes[id][attribute] = new RegExp('\\b' + attribute + '(?:\\s|$)').test(attributes);
    }
  }
  const config = { wifiSsid: 'Home', wifiPasswordSet: true, apPasswordSet,
    mqttHost: '', mqttUsername: '', mqttPasswordSet: false, mqttTls: false,
    mqttPort: 1883, topicPrefix: 'wake/test', wakeKey: 'SHIFT', keyHoldMs: 100, ...options.config };
  const status = options.status;
  const posts = [];
  const scanRequests = [];
  const timers = new Map();
  let timerId = 0;
  vm.runInNewContext(script, {
    document: {
      getElementById: id => { assert.ok(nodes[id], 'Unknown element: ' + id); return nodes[id]; },
      createElement: element
    },
    window: { confirm: () => true }, AbortController,
    setTimeout: (fn, delay) => { timers.set(++timerId, { fn, delay }); return timerId; },
    clearTimeout: id => timers.delete(id),
    fetch: async (url, options) => {
      let body;
      let ok = true;
      if (url === '/api/wifi/scan') {
        const scan = { method: options.method, headers: options.headers,
          body: options.body === undefined ? undefined : JSON.parse(options.body) };
        scanRequests.push(scan);
        const reply = await scanResponse(scan, scanRequests.length - 1);
        return { ok: reply.ok !== false, status: reply.status || 200,
          json: async () => reply.body || reply };
      }
      if (options.method === 'GET') {
        body = url === '/api/config' ? { config, csrfToken: 'test-token' } : {
          wifiConnected: true, ip: '192.168.1.12', apActive: true,
          apSsid: 'ESP32_Config', apIp: '192.168.4.1', apPasswordSet,
          usbMounted: true, mqttConnected: false, uptimeSeconds: 60, ...status
        };
      } else {
        posts.push({ url, body: JSON.parse(options.body), headers: options.headers });
        if (postGate) await postGate;
        ok = !failSave;
        body = !ok ? { message: 'Storage failed.' } : url === '/api/wake'
          ? { message: 'Wake command queued. Allow up to 30 seconds for the PC to wake.' } : { message: 'Restarting.', restarting: true };
      }
      return { ok, status: ok ? 200 : 507, json: async () => body };
    }
  });
  function scanResponse(request, index) {
    if (options.scanHandler) return options.scanHandler(request, index);
    const replies = options.scanResponses || [{ state: 'complete', networks: [] }];
    return replies[Math.min(index, replies.length - 1)];
  }
  await settle(); // Finish initial config/status requests and any immediate scan.
  assert.equal(nodes.configFields.disabled, false);
  return {
    nodes, posts, scanRequests, timers,
    submit: () => nodes.configForm.listeners.submit({ preventDefault() {} }),
    async tickScan() {
      const timer = [...timers.entries()].find(([, timer]) => timer.delay === 1000);
      if (!timer) return false;
      timers.delete(timer[0]);
      timer[1].fn();
      await settle();
      return true;
    },
    async choose(index) {
      nodes.wifiNetworks.value = String(index);
      await nodes.wifiNetworks.listeners.change();
    },
    async chooseSecurity(security) {
      assert.equal(nodes.wifiSecurity.disabled, false);
      nodes.wifiSecurity.value = security;
      await nodes.wifiSecurity.listeners.change();
    },
    async editSsid(ssid) {
      nodes.wifiSsid.value = ssid;
      await nodes.wifiSsid.listeners.input();
    }
  };
}

test('first save requires a valid device password before sending any request', async () => {
  const app = await portal(false);
  assert.equal(app.nodes.apPassword.required, true);
  for (const password of ['', 'short', 'x'.repeat(64), 'pass\nword', 'password\u007f', 'password\u4e2d']) {
    app.nodes.apPassword.value = password;
    await app.submit();
    assert.equal(app.posts.length, 0);
    assert.match(app.nodes.notice.textContent, /setup Wi-Fi password/i);
    assert.equal(app.nodes.apPassword.focused, true);
  }
});

test('saving new device password preserves home password and gives fixed-IP reconnect instructions', async () => {
  const app = await portal(false);
  const password = 'Device wifi 123';
  app.nodes.apPassword.value = password;
  await app.submit();
  assert.equal(app.posts.length, 1);
  assert.equal(app.posts[0].url, '/api/config');
  assert.equal(app.posts[0].body.apPassword, password);
  assert.equal(app.posts[0].body.wifiPassword, '');
  assert.equal(app.posts[0].body.clearWifiPassword, false);
  assert.equal(app.posts[0].headers['X-CSRF-Token'], 'test-token');
  assert.match(app.nodes.notice.textContent, /ESP32_Config stays available/);
  assert.match(app.nodes.notice.textContent, /http:\/\/192\.168\.4\.1/);
  assert.match(app.nodes.notice.textContent, /using your setup Wi-Fi password/);
  assert.equal(app.nodes.notice.textContent.includes(password), false);
  assert.equal(app.nodes.configFields.disabled, true);
});

test('saved device password can remain blank during unrelated settings changes', async () => {
  const app = await portal(true);
  assert.equal(app.nodes.apPassword.required, false);
  assert.equal(app.nodes.apPassword.value, '');
  assert.match(app.nodes.apPasswordHint.textContent, /Leave blank to keep/);
  assert.match(app.nodes.apState.textContent, /ESP32_Config.*protected/);
  app.nodes.keyHoldMs.value = 150;
  await app.submit();
  assert.equal(app.posts[0].body.apPassword, '');
  assert.equal(app.posts[0].body.keyHoldMs, 150);
});

test('password changes retain the full 63-character value', async () => {
  const app = await portal(true);
  const password = 'x'.repeat(63);
  app.nodes.apPassword.value = password;
  await app.submit();
  assert.equal(app.posts[0].body.apPassword, password);
  assert.match(app.nodes.notice.textContent, /forget the saved network/);
});

test('failed save preserves entries and allows retry', async () => {
  const app = await portal(false, true);
  app.nodes.apPassword.value = 'retry-password';
  await app.submit();
  assert.equal(app.nodes.apPassword.value, 'retry-password');
  assert.equal(app.nodes.configFields.disabled, false);
  assert.match(app.nodes.notice.textContent, /Storage failed/);
  assert.equal(app.nodes.saveButton.textContent, 'Save & restart');
});

test('reboot before provisioning tells the user to join the still-open network', async () => {
  const app = await portal(false);
  await app.nodes.rebootButton.listeners.click();
  assert.equal(app.posts[0].url, '/api/reboot');
  assert.match(app.nodes.notice.textContent, /without a Wi-Fi password/);
});

test('an in-flight wake blocks other actions and restores the controls afterward', async () => {
  let finishRequest;
  const gate = new Promise(resolve => { finishRequest = resolve; });
  const app = await portal(true, false, gate);
  const pending = app.nodes.wakeButton.listeners.click();
  assert.equal(app.nodes.configFields.disabled, true);
  assert.equal(app.nodes.rebootButton.disabled, true);
  await app.submit();
  await app.nodes.rebootButton.listeners.click();
  assert.equal(app.posts.length, 1);
  finishRequest();
  await pending;
  assert.equal(app.posts.length, 1);
  assert.equal(app.posts[0].url, '/api/wake');
  assert.equal(app.nodes.configFields.disabled, false);
  assert.equal(app.nodes.wakeButton.disabled, false);
  assert.equal(app.nodes.wakeButton.textContent, 'Send test wake');
  assert.match(app.nodes.notice.textContent, /Wake command queued.*30 seconds for the PC to wake/);
});

test('failed wake and restart requests restore controls without stopping the page', async () => {
  for (const button of ['wakeButton', 'rebootButton']) {
    const app = await portal(true, true);
    await app.nodes[button].listeners.click();
    assert.match(app.nodes.notice.textContent, /Storage failed/);
    assert.equal(app.nodes.configFields.disabled, false);
    assert.equal(app.nodes.wakeButton.disabled, false);
    assert.equal(app.nodes.rebootButton.disabled, false);
    await app.nodes[button].listeners.click();
    assert.equal(app.posts.length, 2);
  }
});

const nearbyNetworks = [
  { ssid: 'Home', rssi: -43, open: false },
  { ssid: 'Guest', rssi: -68, open: true },
  { ssid: 'Other home', rssi: -81, open: false }
];
const completeScan = { state: 'complete', networks: nearbyNetworks };
const officeScan = { state: 'complete', networks: [
  { ssid: 'Office', rssi: -52, open: false, enterprise: true }, ...nearbyNetworks
] };
const savedOffice = { wifiSsid: 'Office', wifiEnterprise: true, wifiUsername: 'alice' };

test('selecting enterprise Wi-Fi opens the credentials directly and folding keeps credentials and the trust warning', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [officeScan] });
  const { nodes } = app;
  assert.doesNotMatch(html, /PEAP|MSCHAPv2/i);
  assert.equal(nodes.wifiEnterprise, undefined);
  assert.equal(nodes.enterpriseSetup.hidden, true);
  assert.equal(nodes.enterpriseSetup.open, false);
  assert.equal(nodes.enterpriseFields.disabled, true);
  assert.equal(nodes.enterpriseWarning.hidden, true);
  assert.equal(nodes.wifiCaFile, undefined);
  assert.match(nodes.wifiNetworks.options[1].textContent, /Enterprise/);
  nodes.wifiPassword.value = 'personal-password';
  await app.choose(0);
  assert.equal(nodes.enterpriseSetup.hidden, false);
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.manualWifiField.hidden, true);
  assert.equal(nodes.wifiSecurity.disabled, true);
  assert.equal(nodes.wifiPasswordField.hidden, true);
  assert.equal(nodes.wifiPassword.value, '');
  assert.equal(nodes.enterpriseFields.disabled, false);
  assert.equal(nodes.enterpriseFields.hidden, false);
  assert.equal(nodes.enterprisePassword.placeholder, 'Enter Wi-Fi password');
  assert.equal(nodes.enterpriseWarning.hidden, false);
  assert.equal(nodes.serverChangedNotice.hidden, true);
  assert.equal(nodes.forgetWifiServer.disabled, true);
  nodes.wifiUsername.value = 'alice';
  nodes.enterprisePassword.value = 'short';
  nodes.enterpriseSetup.open = false;
  await nodes.scanWifiButton.listeners.click();
  assert.equal(nodes.enterpriseSetup.open, false);
  assert.equal(nodes.enterpriseSetup.hidden, false);
  assert.equal(nodes.enterpriseWarning.hidden, false);
  await app.submit();
  const { body } = app.posts[0];
  assert.equal(body.wifiSsid, 'Office');
  assert.equal(body.wifiEnterprise, true);
  assert.equal(body.wifiUsername, 'alice');
  assert.equal(body.wifiPassword, 'short');
  assert.equal(body.clearWifiPassword, false);
  assert.equal(body.wifiCa, undefined);
  assert.equal(body.forgetWifiServer, undefined);
  assert.equal(body.mqttCa, '');
});

test('manual enterprise setup requires a username and password and accepts them without a certificate', async () => {
  const app = await portal(true);
  const { nodes } = app;
  await app.choose('__manual');
  await app.editSsid('Hidden campus');
  await app.chooseSecurity('open');
  assert.equal(nodes.enterpriseSetup.hidden, true);
  await app.chooseSecurity('enterprise');
  assert.equal(nodes.enterpriseSetup.hidden, false);
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.wifiOpenNotice.hidden, true);
  assert.equal(nodes.wifiPasswordField.hidden, true);
  assert.equal(nodes.enterpriseWarning.hidden, false);
  nodes.enterpriseSetup.open = false;
  await app.submit();
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.wifiUsername.focused, true);
  nodes.wifiUsername.value = 'alice';
  await app.submit();
  assert.equal(nodes.enterprisePassword.focused, true);
  assert.equal(app.posts.length, 0);
  nodes.enterprisePassword.value = 'password';
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Hidden campus');
  assert.equal(app.posts[0].body.wifiEnterprise, true);
  assert.equal(app.posts[0].body.clearWifiPassword, false);
  assert.equal(app.posts[0].body.wifiUsername, 'alice');
  assert.equal(app.posts[0].body.wifiPassword, 'password');
  assert.equal(app.posts[0].body.wifiCa, undefined);
});

test('returning to an unlisted enterprise network opens its fields and switching to open clears them', async () => {
  const app = await portal(true, false, undefined, { config: savedOffice, scanResponses: [completeScan] });
  const { nodes } = app;
  await app.choose(1);
  await app.choose('__saved');
  assert.equal(nodes.enterpriseSetup.hidden, false);
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.wifiUsername.value, 'alice');
  await app.choose('__manual');
  nodes.enterprisePassword.value = 'replacement';
  nodes.enterpriseSetup.open = false;
  await app.choose('__current');
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.enterprisePassword.value, 'replacement');
  await app.choose(1);
  assert.equal(nodes.enterpriseSetup.hidden, true);
  assert.equal(nodes.enterprisePassword.value, '');
  assert.equal(nodes.wifiUsername.value, '');
  await app.submit();
  assert.equal(app.posts[0].body.wifiEnterprise, false);
  assert.equal(app.posts[0].body.wifiPassword, '');
  assert.equal(app.posts[0].body.wifiUsername, '');
});

test('a saved enterprise password is only reused for the same network and username', async () => {
  const app = await portal(true, false, undefined, { config: savedOffice, scanResponses: [officeScan] });
  const { nodes } = app;
  assert.equal(nodes.wifiNetworks.value, '0');
  assert.equal(nodes.enterpriseSetup.hidden, false);
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.wifiUsername.value, 'alice');
  assert.equal(nodes.enterprisePassword.value, '');
  assert.equal(nodes.enterpriseWarning.hidden, false);
  assert.equal(nodes.enterprisePasswordHint, undefined);
  assert.equal(nodes.enterprisePassword.placeholder, 'Saved · leave blank to keep');
  assert.equal(nodes.enterprisePassword.placeholder, nodes.apPassword.placeholder);
  nodes.wifiUsername.value = 'bob';
  await nodes.wifiUsername.listeners.input();
  assert.equal(nodes.enterprisePassword.placeholder, 'Enter Wi-Fi password');
  await app.submit();
  assert.equal(app.posts.length, 0);
  await app.choose(1);
  assert.equal(nodes.enterpriseSetup.hidden, true);
  assert.equal(nodes.enterpriseFields.disabled, true);
  assert.equal(nodes.wifiUsername.value, '');
  assert.equal(nodes.enterpriseWarning.hidden, true);
  await app.choose(0);
  assert.equal(nodes.wifiUsername.value, 'alice');
  assert.equal(nodes.enterprisePassword.placeholder, 'Saved · leave blank to keep');
  await app.submit();
  assert.equal(app.posts[0].body.wifiPassword, '');
  assert.equal(app.posts[0].body.wifiCa, undefined);
});

test('a previously saved CA suppresses the trust warning only on its own enterprise network', async () => {
  const app = await portal(true, false, undefined, { config: { ...savedOffice, wifiCaSet: true } });
  assert.equal(app.nodes.enterpriseWarning.hidden, true);
  await app.choose('__manual');
  await app.editSsid('Other office');
  assert.equal(app.nodes.enterpriseWarning.hidden, false);
  await app.editSsid('Office');
  assert.equal(app.nodes.enterpriseWarning.hidden, true);
  await app.submit();
  assert.equal(app.posts[0].body.wifiCa, undefined);
  assert.equal(app.posts[0].body.wifiPassword, '');
});

test('a changed server blocks reconnection and forgetting it requires a new password entry', async () => {
  const status = { wifiConnected: false, wifiServerSaved: true, wifiServerChanged: true };
  const app = await portal(true, false, undefined, { config: savedOffice, status });
  const { nodes } = app;
  assert.match(nodes.wifiStatus.textContent, /blocked/);
  assert.match(nodes.wifiDetail.textContent, /certificate changed/);
  assert.equal(nodes.serverChangedNotice.hidden, false);
  assert.equal(nodes.forgetWifiServer.disabled, false);
  assert.equal(nodes.forgetWifiServer.checked, false);
  assert.equal(nodes.enterpriseWarning.hidden, true);
  nodes.enterpriseSetup.open = false;
  nodes.forgetWifiServer.checked = true;
  await nodes.forgetWifiServer.listeners.change();
  assert.equal(nodes.enterpriseSetup.open, true);
  assert.equal(nodes.enterpriseWarning.hidden, false);
  assert.equal(nodes.enterprisePassword.placeholder, 'Enter Wi-Fi password');
  await app.submit();
  assert.equal(app.posts.length, 0);
  assert.equal(nodes.enterprisePassword.focused, true);
  nodes.enterprisePassword.value = 're-entered';
  await app.submit();
  assert.equal(app.posts[0].body.forgetWifiServer, true);
  assert.equal(app.posts[0].body.wifiPassword, 're-entered');
});

test('the saved server stays trusted on unrelated saves and switching networks cancels a reset', async () => {
  const status = { wifiConnected: false, wifiServerSaved: true, wifiServerChanged: true };
  const app = await portal(true, false, undefined, { config: savedOffice, status, scanResponses: [officeScan] });
  const { nodes } = app;
  nodes.forgetWifiServer.checked = true;
  await nodes.forgetWifiServer.listeners.change();
  await app.choose(1);
  assert.equal(nodes.forgetWifiServer.checked, false);
  assert.equal(nodes.serverChangedNotice.hidden, true);
  await app.choose(0);
  assert.equal(nodes.serverChangedNotice.hidden, false);
  assert.equal(nodes.enterpriseWarning.hidden, true);
  nodes.keyHoldMs.value = 150;
  await app.submit();
  assert.equal(app.posts[0].body.forgetWifiServer, undefined);
  assert.equal(app.posts[0].body.wifiPassword, '');
});

test('status updates reflect saved certificates and suppress obsolete recovery controls', async () => {
  const status = { wifiConnected: false, wifiServerSaved: false, wifiServerChanged: false };
  const app = await portal(true, false, undefined, { config: savedOffice, status });
  const { nodes } = app;
  const poll = [...app.timers.values()].find(timer => timer.delay === 4000).fn;
  assert.equal(nodes.enterpriseWarning.hidden, false);
  status.wifiServerSaved = true;
  await poll();
  assert.equal(nodes.enterpriseWarning.hidden, true);
  assert.equal(nodes.serverChangedNotice.hidden, true);
  status.wifiServerChanged = true;
  await poll();
  assert.equal(nodes.serverChangedNotice.hidden, false);
  nodes.forgetWifiServer.checked = true;
  await nodes.forgetWifiServer.listeners.change();
  status.wifiServerChanged = false;
  await poll();
  assert.equal(nodes.forgetWifiServer.checked, false);
  assert.equal(nodes.serverChangedNotice.hidden, true);
  assert.equal(nodes.enterpriseWarning.hidden, true);
  await app.submit();
  assert.equal(app.posts[0].body.forgetWifiServer, undefined);
});

test('a security change on the saved SSID requires an explicit selection and fresh password', async () => {
  const app = await portal(true, false, undefined, {
    config: { ...savedOffice, wifiSsid: 'Home' }, scanResponses: [completeScan]
  });
  assert.equal(app.nodes.wifiNetworks.value, '__current');
  assert.equal(app.nodes.enterpriseSetup.hidden, false);
  await app.choose(0);
  assert.equal(app.nodes.enterpriseSetup.hidden, true);
  assert.equal(app.nodes.wifiPasswordField.hidden, false);
  await app.submit();
  assert.equal(app.posts.length, 0);
  app.nodes.wifiPassword.value = 'personal-password';
  await app.submit();
  assert.equal(app.posts[0].body.wifiEnterprise, false);
  assert.equal(app.posts[0].body.wifiCa, undefined);
  assert.equal(app.posts[0].body.wifiUsername, '');
});

test('loading settings scans with CSRF and leaves the saved network unmodified', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  assert.equal(app.scanRequests.length, 1);
  assert.equal(app.scanRequests[0].method, 'POST');
  assert.equal(app.scanRequests[0].headers['X-CSRF-Token'], 'test-token');
  assert.deepEqual(app.scanRequests[0].body, {});
  assert.equal(app.nodes.wifiNetworks.options.length, 5);
  assert.equal(app.nodes.wifiNetworks.value, '0');
  assert.equal(app.nodes.wifiSsid.value, 'Home');
  assert.equal(app.nodes.manualWifiField.hidden, true);
  assert.equal(app.nodes.wifiSsid.disabled, true);
  assert.equal(app.nodes.wifiSsid.required, false);
  assert.equal(app.nodes.wifiPassword.value, '');
  assert.equal(app.nodes.wifiSecurity.value, 'personal');
  assert.equal(app.nodes.scanWifiButton.disabled, false);
  assert.equal(app.posts.length, 0);
});

test('an asynchronous scan polls without blocking other controls or replacing edits', async () => {
  const app = await portal(true, false, undefined, {
    scanResponses: [{ state: 'scanning' }, { state: 'scanning' }, completeScan]
  });
  assert.equal(app.nodes.scanWifiButton.disabled, true);
  assert.equal(app.nodes.configFields.disabled, false);
  assert.equal(app.nodes.wakeButton.disabled, false);
  assert.equal(app.nodes.wifiNetworks.disabled, false);
  await app.nodes.scanWifiButton.listeners.click();
  assert.equal(app.scanRequests.length, 1, 'Repeated clicks must not start another scan.');
  await app.choose('__manual');
  assert.equal(app.nodes.manualWifiField.hidden, false);
  assert.equal(app.nodes.wifiSsid.disabled, false);
  await app.editSsid('Unsaved hidden network');
  app.nodes.wifiPassword.value = 'unsaved-password';
  assert.equal(await app.tickScan(), true);
  assert.equal(app.nodes.scanWifiButton.disabled, true);
  assert.equal(await app.tickScan(), true);
  assert.deepEqual(app.scanRequests.map(request => request.method), ['POST', 'GET', 'GET']);
  assert.equal(app.nodes.wifiSsid.value, 'Unsaved hidden network');
  assert.equal(app.nodes.wifiPassword.value, 'unsaved-password');
  assert.equal(app.nodes.wifiNetworks.disabled, false);
  assert.equal(app.nodes.wifiNetworks.value, '__manual');
  assert.equal(app.nodes.manualWifiField.hidden, false);
  assert.equal(app.nodes.scanWifiButton.disabled, false);
  assert.equal(await app.tickScan(), false);
});

test('selecting an open network clears the previous password and saves the chosen SSID', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  app.nodes.wifiPassword.value = 'password-for-home';
  await app.choose(1);
  assert.equal(app.nodes.wifiSsid.value, 'Guest');
  assert.equal(app.nodes.wifiPassword.value, '');
  assert.equal(app.nodes.wifiSecurity.value, 'open');
  assert.equal(app.nodes.wifiPassword.disabled, true);
  assert.equal(app.nodes.wifiPasswordField.hidden, true);
  assert.equal(app.nodes.enterpriseSetup.hidden, true);
  assert.equal(app.nodes.wifiSecurity.disabled, true);
  assert.equal(app.nodes.wifiOpenNotice.hidden, false);
  assert.equal(app.nodes.wifiClearNotice.hidden, false);
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Guest');
  assert.equal(app.posts[0].body.wifiPassword, '');
  assert.equal(app.posts[0].body.clearWifiPassword, true);
});

test('selecting a different protected network requires its password and clears open-network state', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  await app.choose(1);
  await app.choose(2);
  assert.equal(app.nodes.wifiSsid.value, 'Other home');
  assert.equal(app.nodes.wifiSecurity.value, 'personal');
  assert.equal(app.nodes.wifiPassword.disabled, false);
  assert.equal(app.nodes.wifiPasswordField.hidden, false);
  assert.equal(app.nodes.wifiOpenNotice.hidden, true);
  assert.equal(app.nodes.wifiSecurity.disabled, true);
  assert.doesNotMatch(app.nodes.wifiPasswordHint.textContent, /password is saved/);
  await app.submit();
  assert.equal(app.posts.length, 0);
  assert.equal(app.nodes.wifiPassword.focused, true);
  app.nodes.wifiPassword.value = 'other-network-password';
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Other home');
  assert.equal(app.posts[0].body.wifiPassword, 'other-network-password');
  assert.equal(app.posts[0].body.clearWifiPassword, false);
});

test('choosing the saved network keeps its saved password and any same-network edit', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  app.nodes.wifiPassword.value = 'replacement-password';
  await app.choose(0);
  assert.equal(app.nodes.wifiPassword.value, 'replacement-password');
  app.nodes.wifiPassword.value = '';
  await app.choose(0);
  assert.match(app.nodes.wifiPasswordHint.textContent, /password is saved/);
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Home');
  assert.equal(app.posts[0].body.wifiPassword, '');
  assert.equal(app.posts[0].body.clearWifiPassword, false);
});

test('a saved open SSID now listed as protected requires a password before saving', async () => {
  const app = await portal(true, false, undefined, {
    config: { wifiPasswordSet: false }, scanResponses: [completeScan]
  });
  assert.equal(app.nodes.wifiSecurity.value, 'open');
  assert.equal(app.nodes.wifiNetworks.value, '__current', 'Changed security must require an explicit choice of the scanned option.');
  await app.choose(0);
  assert.equal(app.nodes.wifiSsid.value, 'Home');
  assert.equal(app.nodes.wifiSecurity.value, 'personal');
  assert.equal(app.nodes.wifiPassword.disabled, false);
  await app.submit();
  assert.equal(app.posts.length, 0);
  assert.match(app.nodes.notice.textContent, /Enter the password for this network/);
  assert.equal(app.nodes.wifiPassword.focused, true);
  app.nodes.wifiPassword.value = 'newly-protected-password';
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Home');
  assert.equal(app.posts[0].body.wifiPassword, 'newly-protected-password');
  assert.equal(app.posts[0].body.clearWifiPassword, false);
});

test('hidden network entry remains available after selecting an open network', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  await app.choose(1);
  await app.choose('__manual');
  await app.editSsid('Hidden Wi-Fi');
  assert.equal(app.nodes.wifiNetworks.value, '__manual');
  assert.equal(app.nodes.manualWifiField.hidden, false);
  assert.equal(app.nodes.wifiSecurity.disabled, false);
  assert.equal(app.nodes.wifiSecurity.value, 'personal');
  assert.equal(app.nodes.wifiPassword.disabled, false);
  app.nodes.wifiPassword.value = 'hidden-network-password';
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Hidden Wi-Fi');
  assert.equal(app.posts[0].body.wifiPassword, 'hidden-network-password');
});

test('discovering an open network with the saved SSID does not silently clear saved credentials', async () => {
  const app = await portal(true, false, undefined, {
    scanResponses: [{ state: 'complete', networks: [{ ssid: 'Home', rssi: -40, open: true }] }]
  });
  assert.equal(app.nodes.wifiNetworks.value, '__current');
  assert.equal(app.nodes.wifiSecurity.value, 'personal');
  assert.equal(app.nodes.wifiPasswordField.hidden, false);
  assert.equal(app.nodes.wifiOpenNotice.hidden, true);
  await app.choose(0);
  assert.equal(app.nodes.wifiSecurity.value, 'open');
  assert.equal(app.nodes.wifiPasswordField.hidden, true);
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Home');
  assert.equal(app.posts[0].body.clearWifiPassword, true);
});

test('network names are rendered as text and selected without trimming or HTML interpretation', async () => {
  const ssid = ' <img onerror=x> & "网络" ';
  const app = await portal(true, false, undefined, {
    scanResponses: [{ state: 'complete', networks: [{ ssid, rssi: -55, open: true }] }]
  });
  const option = app.nodes.wifiNetworks.options.find(option => option.value === '0');
  assert.ok(option.textContent.startsWith(ssid + ' · '));
  assert.equal(option.children.length, 0);
  await app.choose(0);
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, ssid);
});

test('empty, failed, and invalid scans allow retry while retaining the saved settings', async () => {
  for (const response of [
    { state: 'complete', networks: [] },
    { ok: false, status: 503, body: { message: 'Wi-Fi scan failed.' } },
    { state: 'idle' }
  ]) {
    const app = await portal(true, false, undefined, { scanResponses: [response, completeScan] });
    assert.equal(app.nodes.scanWifiButton.disabled, false);
    assert.match(app.nodes.wifiScanStatus.textContent, /[Ss]can again/);
    assert.match(app.nodes.wifiScanStatus.textContent, /manually/);
    assert.equal(app.nodes.wifiSsid.value, 'Home');
    assert.equal(app.nodes.wifiNetworks.value, '__current');
    assert.equal(app.nodes.wifiNetworks.disabled, false);
    assert.ok(app.nodes.wifiNetworks.options.some(option => option.value === '__manual'));
    assert.equal(app.nodes.manualWifiField.hidden, true);
    assert.equal(app.nodes.wifiSecurity.value, 'personal');
    await app.nodes.scanWifiButton.listeners.click();
    assert.equal(app.nodes.wifiNetworks.options.length, 5);
    assert.equal(app.nodes.wifiNetworks.value, '0');
    assert.equal(app.scanRequests.length, 2);
    assert.equal(app.scanRequests[1].method, 'POST');
    assert.equal(app.nodes.configFields.disabled, false);
  }
});

test('a scan that never completes stops polling and permits retry', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [{ state: 'scanning' }] });
  let ticks = 0;
  while (ticks < 25 && await app.tickScan()) ticks++;
  assert.ok(ticks > 0 && ticks < 25, 'Scanning must finish within a bounded number of polls.');
  assert.match(app.nodes.wifiScanStatus.textContent, /timed out/);
  assert.match(app.nodes.wifiScanStatus.textContent, /[Ss]can again/);
  assert.equal(app.nodes.scanWifiButton.disabled, false);
  assert.equal(app.nodes.configFields.disabled, false);
});

test('restarting cancels scheduled scan polls and keeps all scan controls disabled', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [{ state: 'scanning' }] });
  await app.nodes.rebootButton.listeners.click();
  assert.equal(await app.tickScan(), false);
  assert.equal(app.scanRequests.length, 1);
  assert.equal(app.nodes.scanWifiButton.disabled, true);
  assert.equal(app.nodes.wifiNetworks.disabled, true);
});

test('a scan reply arriving after restart cannot change the form or enable controls', async () => {
  let finishScan;
  const gate = new Promise(resolve => { finishScan = resolve; });
  const app = await portal(true, false, undefined, { scanHandler: () => gate });
  await app.nodes.rebootButton.listeners.click();
  const previousOptions = app.nodes.wifiNetworks.options.length;
  finishScan(completeScan);
  await settle();
  assert.equal(app.nodes.wifiNetworks.options.length, previousOptions);
  assert.equal(app.nodes.wifiSsid.value, 'Home');
  assert.equal(app.nodes.configFields.disabled, true);
  assert.equal(app.nodes.scanWifiButton.disabled, true);
  assert.equal(app.nodes.wifiNetworks.disabled, true);
  assert.equal(await app.tickScan(), false);
});

test('first setup requires an explicit network choice without validating a hidden SSID field', async () => {
  const app = await portal(true, false, undefined, {
    config: { wifiSsid: '', wifiPasswordSet: false }, scanResponses: [completeScan]
  });
  assert.equal(app.nodes.wifiNetworks.value, '', 'The strongest network must not be chosen automatically.');
  assert.equal(app.nodes.wifiNetworks.required, true);
  assert.equal(app.nodes.wifiNetworks.options.find(option => option.value === '').disabled, true);
  assert.equal(app.nodes.manualWifiField.hidden, true);
  assert.equal(app.nodes.wifiSsid.required, false);
  assert.equal(app.nodes.wifiSsid.disabled, true);
  assert.equal(app.nodes.wifiPasswordField.hidden, true);
  assert.equal(app.nodes.enterpriseSetup.hidden, true);
  await app.submit();
  assert.equal(app.posts.length, 0);
  assert.equal(app.nodes.wifiNetworks.focused, true);
  await app.choose('__manual');
  assert.equal(app.nodes.manualWifiField.hidden, false);
  assert.equal(app.nodes.wifiSsid.disabled, false);
  assert.equal(app.nodes.wifiSsid.required, true);
  assert.equal(app.nodes.wifiSsid.focused, true);
  await app.submit();
  assert.equal(app.posts.length, 0);
  assert.match(app.nodes.notice.textContent, /network/i);
});

test('switching between manual entry and a discovered network keeps the password only for the same SSID', async () => {
  const app = await portal(true, false, undefined, { scanResponses: [completeScan] });
  app.nodes.wifiPassword.value = 'replacement-home-password';
  await app.choose('__manual');
  assert.equal(app.nodes.wifiSsid.value, 'Home');
  assert.equal(app.nodes.wifiPassword.value, 'replacement-home-password');
  await app.choose(0);
  assert.equal(app.nodes.manualWifiField.hidden, true);
  assert.equal(app.nodes.wifiSsid.disabled, true);
  assert.equal(app.nodes.wifiSsid.required, false);
  assert.equal(app.nodes.wifiPassword.value, 'replacement-home-password');
  await app.choose('__manual');
  await app.editSsid('Other home');
  app.nodes.wifiPassword.value = 'other-home-password';
  await app.choose(0);
  assert.equal(app.nodes.wifiSsid.value, 'Home');
  assert.equal(app.nodes.wifiPassword.value, '');
  assert.equal(app.nodes.manualWifiField.hidden, true);
});

test('refresh keeps a chosen network and its unsaved password when it disappears from results', async () => {
  const app = await portal(true, false, undefined, {
    scanResponses: [completeScan, { state: 'complete', networks: [nearbyNetworks[0]] }, completeScan]
  });
  await app.choose(2);
  app.nodes.wifiPassword.value = 'other-home-password';
  await app.nodes.scanWifiButton.listeners.click();
  assert.equal(app.nodes.wifiNetworks.value, '__current');
  assert.ok(app.nodes.wifiNetworks.options.some(option =>
    option.value === '__current' && option.textContent.includes('Other home')));
  assert.equal(app.nodes.wifiSsid.value, 'Other home');
  assert.equal(app.nodes.wifiPassword.value, 'other-home-password');
  assert.equal(app.nodes.manualWifiField.hidden, true);
  await app.nodes.scanWifiButton.listeners.click();
  assert.equal(app.nodes.wifiNetworks.value, '2');
  assert.equal(app.nodes.wifiPassword.value, 'other-home-password');
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Other home');
  assert.equal(app.posts[0].body.wifiPassword, 'other-home-password');
});

test('discovered choices replace the current option and allow returning to the saved network', async () => {
  const app = await portal(true, false, undefined, {
    scanResponses: [{ state: 'complete', networks: [nearbyNetworks[1]] }]
  });
  assert.equal(app.nodes.wifiNetworks.value, '__current');
  assert.ok(app.nodes.wifiNetworks.options.some(option =>
    option.value === '__current' && option.textContent.includes('Home')));
  await app.choose(0);
  assert.equal(app.nodes.wifiSsid.value, 'Guest');
  assert.equal(app.nodes.wifiNetworks.value, '0');
  assert.equal(app.nodes.wifiNetworks.options.some(option => option.value === '__current'), false);
  assert.ok(app.nodes.wifiNetworks.options.some(option =>
    option.value === '__saved' && option.textContent.includes('Home')));
  await app.submit();
  assert.equal(app.posts[0].body.wifiSsid, 'Guest');
  assert.equal(app.posts[0].body.clearWifiPassword, true);

  const restored = await portal(true, false, undefined, {
    scanResponses: [{ state: 'complete', networks: [{ ...nearbyNetworks[1], open: false }] }]
  });
  await restored.choose(0);
  restored.nodes.wifiPassword.value = 'guest-network-password';
  await restored.choose('__saved');
  assert.equal(restored.nodes.wifiSsid.value, 'Home');
  assert.equal(restored.nodes.wifiNetworks.value, '__current');
  assert.equal(restored.nodes.wifiSecurity.value, 'personal');
  assert.equal(restored.nodes.wifiPassword.value, '');
  assert.equal(restored.nodes.manualWifiField.hidden, true);
  assert.match(restored.nodes.wifiPasswordHint.textContent, /Leave blank to keep/);
  await restored.submit();
  assert.equal(restored.posts[0].body.wifiSsid, 'Home');
  assert.equal(restored.posts[0].body.wifiPassword, '');
  assert.equal(restored.posts[0].body.clearWifiPassword, false);
});

test('manual entry remains usable with no saved network after empty results or a scan failure', async () => {
  for (const response of [
    { state: 'complete', networks: [] },
    { ok: false, status: 503, body: { message: 'Wi-Fi scan failed.' } }
  ]) {
    const app = await portal(true, false, undefined, {
      config: { wifiSsid: '', wifiPasswordSet: false }, scanResponses: [response]
    });
    assert.equal(app.nodes.wifiNetworks.disabled, false);
    assert.ok(app.nodes.wifiNetworks.options.some(option => option.value === '__manual'));
    await app.choose('__manual');
    await app.chooseSecurity('open');
    await app.editSsid('Hidden open network');
    assert.equal(app.nodes.wifiPasswordField.hidden, true);
    assert.equal(app.nodes.wifiClearNotice.hidden, true);
    await app.submit();
    assert.equal(app.posts[0].body.wifiSsid, 'Hidden open network');
    assert.equal(app.posts[0].body.clearWifiPassword, true);
    assert.equal(app.posts[0].body.wifiPassword, '');
  }
});

test('unconfigured MQTT is neutral and only saved broker passwords offer a clear control', async () => {
  const fresh = await portal(true);
  assert.equal(fresh.nodes.mqttStatus.textContent, 'Not configured');
  assert.doesNotMatch(fresh.nodes.mqttDot.className, /warn/);
  assert.equal(fresh.nodes.clearMqttPasswordField.hidden, true);
  const configured = await portal(true, false, undefined, {
    config: { mqttHost: 'broker.example', mqttUsername: 'mqtt-user', mqttPasswordSet: true }
  });
  assert.equal(configured.nodes.mqttStatus.textContent, 'Not connected');
  assert.equal(configured.nodes.clearMqttPasswordField.hidden, false);
  configured.nodes.mqttPassword.value = 'replacement-broker-password';
  configured.nodes.clearMqttPassword.checked = true;
  await configured.nodes.clearMqttPassword.listeners.change();
  assert.equal(configured.nodes.mqttPassword.disabled, true);
  assert.match(configured.nodes.mqttPasswordHint.textContent, /will be removed/);
  configured.nodes.clearMqttPassword.checked = false;
  await configured.nodes.clearMqttPassword.listeners.change();
  assert.equal(configured.nodes.mqttPassword.disabled, false);
  assert.match(configured.nodes.mqttPasswordHint.textContent, /Leave blank to keep/);
  assert.equal(configured.nodes.mqttPassword.value, 'replacement-broker-password');
  configured.nodes.clearMqttPassword.checked = true;
  await configured.nodes.clearMqttPassword.listeners.change();
  await configured.submit();
  assert.equal(configured.posts[0].body.clearMqttPassword, true);
  assert.equal(configured.posts[0].body.mqttPassword, '');
});
