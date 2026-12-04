// Exercise the actual inline portal script with a minimal DOM and mock device API.
// This checks form behavior; screen layout still needs a browser/hardware check.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const test = require('node:test');

const html = fs.readFileSync(path.join(__dirname, '../web/index.html'), 'utf8');
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];

async function portal(apPasswordSet, failSave = false) {
  const nodes = {};
  for (const [, id] of html.matchAll(/\bid="([^"]+)"/g)) {
    nodes[id] = { value: '', checked: false, disabled: false, hidden: false,
      textContent: '', listeners: {}, addEventListener(type, fn) { this.listeners[type] = fn; },
      focus() { this.focused = true; } };
  }
  const config = { wifiSsid: 'Home', wifiPasswordSet: true, apPasswordSet,
    mqttHost: '', mqttUsername: '', mqttPasswordSet: false, mqttTls: false,
    mqttPort: 1883, topicPrefix: 'wake/test', wakeKey: 'SHIFT', keyHoldMs: 100 };
  const posts = [];
  vm.runInNewContext(script, {
    document: { getElementById: id => { assert.ok(nodes[id], 'Unknown element: ' + id); return nodes[id]; } },
    window: { confirm: () => true }, AbortController,
    setTimeout: () => 1, clearTimeout: () => {},
    fetch: async (url, options) => {
      let body;
      let ok = true;
      if (options.method === 'GET') {
        body = url === '/api/config' ? { config, csrfToken: 'test-token' } : {
          wifiConnected: true, ip: '192.168.1.12', apActive: true,
          apSsid: 'ESP32_Config', apIp: '192.168.4.1', apPasswordSet,
          usbMounted: true, mqttConnected: false, uptimeSeconds: 60
        };
      } else {
        posts.push({ url, body: JSON.parse(options.body), headers: options.headers });
        ok = !failSave;
        body = ok ? { message: 'Restarting.', restarting: true } : { message: 'Storage failed.' };
      }
      return { ok, status: ok ? 200 : 507, json: async () => body };
    }
  });
  await new Promise(setImmediate); // Finish initial config/status requests.
  assert.equal(nodes.configFields.disabled, false);
  return { nodes, posts, submit: () => nodes.configForm.listeners.submit({ preventDefault() {} }) };
}

test('first save requires a valid device password before sending any request', async () => {
  const app = await portal(false);
  assert.equal(app.nodes.apPassword.required, true);
  for (const password of ['', 'short', 'x'.repeat(64), 'pass\nword', 'password\u007f', 'password\u4e2d']) {
    app.nodes.apPassword.value = password;
    await app.submit();
    assert.equal(app.posts.length, 0);
    assert.match(app.nodes.notice.textContent, /device Wi-Fi password/);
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
  assert.match(app.nodes.notice.textContent, /using your device Wi-Fi password/);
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
});

test('reboot before provisioning tells the user to join the still-open network', async () => {
  const app = await portal(false);
  await app.nodes.rebootButton.listeners.click();
  assert.equal(app.posts[0].url, '/api/reboot');
  assert.match(app.nodes.notice.textContent, /without a Wi-Fi password/);
});
