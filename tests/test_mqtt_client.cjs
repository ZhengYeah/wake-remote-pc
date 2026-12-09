// Exercise the actual browser client script without a broker or ESP32.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const test = require('node:test');

const html = fs.readFileSync(path.join(__dirname, '../docs/wake-mqtt-client.html'), 'utf8');
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];
const deviceResult = { ok: true, code: 'sent', message: 'USB key press sent.' };

function browserClient() {
  const nodes = {};
  for (const [, tagName, attributes, id] of html.matchAll(/<([a-zA-Z][\w:-]*)\b([^>]*\bid="([^"]+)"[^>]*)>/g)) {
    nodes[id] = {
      tagName: tagName.toUpperCase(), value: '', textContent: '', dataset: {},
      lastElementChild: { textContent: '' }, listeners: {},
      checked: /\bchecked(?:\s|$)/.test(attributes),
      disabled: /\bdisabled(?:\s|$)/.test(attributes),
      addEventListener(type, fn) { this.listeners[type] = fn; },
      setAttribute(name, value) { this[name] = value; },
      focus() { this.focused = true; }
    };
  }
  const storage = new Map();
  const timers = new Map();
  const connections = [];
  let now = 100000, timerId = 0;
  class Clock extends Date {
    constructor(...args) { super(...(args.length ? args : [now])); }
    static now() { return now; }
  }
  function addTimer(fn, delay, interval = false) {
    timers.set(++timerId, { fn, at: now + delay, delay, interval });
    return timerId;
  }
  const mqtt = {
    connect(url, options) {
      const connection = {
        url, options, connected: false, listeners: {}, subscriptions: [], publishes: [],
        on(type, fn) { this.listeners[type] = fn; return this; },
        emit(type, ...args) { this.listeners[type](...args); },
        subscribe(topics, options, callback) { this.subscriptions.push({ topics, options, callback }); },
        publish(topic, payload, options, callback) { this.publishes.push({ topic, payload, options, callback }); },
        end() { this.connected = false; }
      };
      connections.push(connection);
      return connection;
    }
  };
  vm.runInNewContext(script, {
    document: { getElementById(id) { assert.ok(nodes[id], 'Unknown element: ' + id); return nodes[id]; } },
    window: { mqtt }, URL, Date: Clock,
    localStorage: {
      getItem: key => storage.get(key) ?? null,
      setItem: (key, value) => storage.set(key, value),
      removeItem: key => storage.delete(key)
    },
    setTimeout: (fn, delay) => addTimer(fn, delay), clearTimeout: id => timers.delete(id),
    setInterval: (fn, delay) => addTimer(fn, delay, true), clearInterval: id => timers.delete(id)
  });
  nodes.url.value = 'broker.example';
  nodes.prefix.value = 'wake/test';
  function connect({ feedback = true, status = feedback, subscriptionError = null, suback = true } = {}) {
    nodes.form.listeners.submit({ preventDefault() {} });
    const connection = connections.at(-1);
    assert.ok(connection, 'Submitting valid settings creates an MQTT connection');
    connection.connected = true;
    connection.emit('connect');
    for (const subscription of connection.subscriptions) {
      const grants = subscription.topics.map(topic => (topic.endsWith('/status') ? status : feedback) ? 0 : 128);
      const error = subscriptionError || (grants.includes(128) ? new Error('Subscription rejected') : null);
      // MQTT.js 5.10.4 leaves the requested QoS values in argument two when any
      // subscription is rejected. The SUBACK packet contains the actual grants.
      subscription.callback(error, subscription.topics.map(topic => ({ topic, qos: subscription.options.qos })),
        suback ? { cmd: 'suback', granted: grants } : undefined);
    }
    return connection;
  }
  return {
    nodes, connections, connect,
    wake: () => nodes.wake.listeners.click(),
    disconnect: () => nodes.disconnect.listeners.click(),
    message(connection, suffix, payload, retain = false) {
      connection.emit('message', 'wake/test/' + suffix,
        Buffer.from(typeof payload === 'string' ? payload : JSON.stringify(payload)), { retain });
    },
    advance(milliseconds) {
      const end = now + milliseconds;
      let iterations = 0;
      while (true) {
        const next = [...timers.entries()].filter(([, timer]) => timer.at <= end)
          .sort((a, b) => a[1].at - b[1].at)[0];
        if (!next) break;
        assert.ok(++iterations < 1000, 'Timers should not loop indefinitely');
        const [id, timer] = next;
        now = timer.at;
        if (timer.interval) timer.at += timer.delay;
        else timers.delete(id);
        timer.fn();
      }
      now = end;
    }
  };
}

function assertNoBrokerAcknowledgment(app) {
  assert.doesNotMatch(app.nodes.resultText.textContent, /broker acknowledged/i);
  assert.doesNotMatch(app.nodes.log.textContent, /broker acknowledged/i);
}

test('wake sends exactly one non-retained QoS 0 command and waits for device feedback', () => {
  const app = browserClient();
  const connection = app.connect();
  assert.equal(connection.options.queueQoSZero, false);
  assert.equal(connection.options.reconnectPeriod, 0);
  app.wake();
  const publish = connection.publishes[0];
  assert.equal(publish.topic, 'wake/test/command');
  assert.equal(publish.payload, 'wake');
  assert.equal(publish.options.qos, 0);
  assert.equal(publish.options.retain, false);
  publish.callback(null);
  assertNoBrokerAcknowledgment(app);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assert.match(app.nodes.resultText.textContent, /30 seconds for the PC to wake/i);
  assert.match(app.nodes.hint.textContent, /waiting.*ESP32/i);
  assert.equal(app.nodes.wake.disabled, true);
  app.wake();
  assert.equal(connection.publishes.length, 1);
  app.message(connection, 'result', deviceResult);
  assert.equal(app.nodes.result.dataset.state, 'good');
  assert.match(app.nodes.resultText.textContent, /USB key press sent/i);
  app.advance(29999);
  assert.equal(app.nodes.wake.disabled, true);
  app.wake();
  assert.equal(connection.publishes.length, 1);
  app.advance(1);
  assert.equal(app.nodes.wake.disabled, false);
  assert.equal(connection.publishes.length, 1);
});

test('fast device feedback survives a later local publish callback', () => {
  const app = browserClient();
  const connection = app.connect();
  app.wake();
  app.message(connection, 'result', deviceResult);
  const received = app.nodes.resultText.textContent;
  connection.publishes[0].callback(null);
  assert.equal(app.nodes.resultText.textContent, received);
  assert.equal(app.nodes.result.dataset.state, 'good');
  app.advance(40000);
  assert.equal(app.nodes.resultText.textContent, received);
});

test('unavailable feedback leaves a QoS 0 send explicitly unconfirmed', () => {
  const app = browserClient();
  const connection = app.connect({ feedback: false });
  assert.equal(app.nodes.wake.disabled, false);
  app.wake();
  connection.publishes[0].callback(null);
  assertNoBrokerAcknowledgment(app);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assert.match(app.nodes.resultText.textContent, /unconfirmed|cannot.*confirm|not confirmed|cannot.*verif|unavailable/i);
  assert.match(app.nodes.resultText.textContent, /30 seconds for the PC to wake/i);
  const sent = app.nodes.resultText.textContent;
  app.advance(40000);
  assert.equal(app.nodes.resultText.textContent, sent);
  assert.equal(app.nodes.wake.disabled, false);
  assert.equal(connection.publishes.length, 1);
});

test('partial subscription grants keep device status and wake feedback independent', () => {
  for (const feedback of [true, false]) {
    const app = browserClient();
    const connection = app.connect({ feedback, status: !feedback });
    assert.equal(app.nodes.wake.disabled, false);
    assert.equal(app.nodes.connectionText.dataset.state, 'bad');
    app.wake();
    connection.publishes[0].callback(null);
    assertNoBrokerAcknowledgment(app);
    if (feedback) {
      assert.match(app.nodes.hint.textContent, /waiting.*ESP32/i);
      app.message(connection, 'result', deviceResult);
      assert.equal(app.nodes.result.dataset.state, 'good');
    } else {
      assert.match(app.nodes.resultText.textContent, /unconfirmed|unavailable/i);
      assert.notEqual(app.nodes.result.dataset.state, 'good');
    }
  }
});

test('subscription error without a SUBACK cannot imply feedback is available', () => {
  const app = browserClient();
  const connection = app.connect({ subscriptionError: new Error('Subscription failed'), suback: false });
  assert.equal(app.nodes.connectionText.dataset.state, 'bad');
  app.wake();
  connection.publishes[0].callback(null);
  assert.match(app.nodes.resultText.textContent, /unconfirmed|unavailable/i);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assertNoBrokerAcknowledgment(app);
});

test('connection notices and unrelated feedback preserve the last completed wake result', () => {
  const app = browserClient();
  const first = app.connect();
  app.wake();
  app.message(first, 'result', deviceResult);
  const completed = app.nodes.resultText.textContent;
  app.disconnect();
  assert.equal(app.nodes.resultText.textContent, completed);
  app.nodes.url.value = 'wss://broker.example:8084/mqtt';
  app.nodes.prefix.value = ' wake/test/ ';
  const next = app.connect();
  assert.equal(app.nodes.resultText.textContent, completed);
  app.message(next, 'result', { ok: false, code: 'busy', message: 'Another request is pending.' });
  assert.equal(app.nodes.resultText.textContent, completed);
  next.emit('error', new Error('connection lost'));
  assert.match(app.nodes.connectionText.textContent, /connection lost/);
  assert.equal(app.nodes.resultText.textContent, completed);
  assert.equal(app.nodes.result.dataset.state, 'good');
});

test('connecting to another broker or device clears the previous target wake result', () => {
  for (const [field, value] of [['url', 'other-broker.example'], ['prefix', 'wake/other']]) {
    const app = browserClient();
    const first = app.connect();
    app.wake();
    app.message(first, 'result', deviceResult);
    const completed = app.nodes.resultText.textContent;
    app.disconnect();
    app.nodes[field].value = value;
    app.connect();
    assert.notEqual(app.nodes.resultText.textContent, completed);
    assert.notEqual(app.nodes.result.dataset.state, 'good');
  }
});

test('publish failure stays a failure after the feedback deadline', () => {
  const app = browserClient();
  const connection = app.connect();
  app.wake();
  connection.publishes[0].callback(new Error('socket write failed'));
  assert.equal(app.nodes.result.dataset.state, 'bad');
  assert.match(app.nodes.resultText.textContent, /socket write failed/);
  const failure = app.nodes.resultText.textContent;
  app.advance(40000);
  assert.equal(app.nodes.resultText.textContent, failure);
  assert.equal(connection.publishes.length, 1);
});

test('feedback timeout cannot be overwritten by a late callback or trigger another send', () => {
  const app = browserClient();
  const connection = app.connect();
  app.wake();
  app.advance(39999);
  assert.equal(app.nodes.wake.disabled, true);
  app.advance(1);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assert.match(app.nodes.resultText.textContent, /no.*ESP32|unconfirmed|not confirmed|timed out/i);
  const timeout = app.nodes.resultText.textContent;
  connection.publishes[0].callback(null);
  assert.equal(app.nodes.resultText.textContent, timeout);
  assert.equal(connection.publishes.length, 1);
  assertNoBrokerAcknowledgment(app);
});

test('disconnect invalidates callbacks from the previous connection', () => {
  const app = browserClient();
  const old = app.connect();
  app.wake();
  app.disconnect();
  const disconnected = app.nodes.resultText.textContent;
  old.publishes[0].callback(null);
  app.message(old, 'result', deviceResult);
  assert.equal(app.nodes.resultText.textContent, disconnected);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assert.equal(app.nodes.wake.disabled, true);
  assert.equal(app.nodes.connect.disabled, false);
});

test('offline device blocks wake and retained or malformed results cannot complete an attempt', () => {
  const app = browserClient();
  const connection = app.connect();
  app.message(connection, 'status', 'offline', true);
  assert.equal(app.nodes.wake.disabled, true);
  app.wake();
  assert.equal(connection.publishes.length, 0);
  app.message(connection, 'status', 'online', true);
  assert.equal(app.nodes.wake.disabled, false);
  app.wake();
  connection.publishes[0].callback(null);
  const waiting = app.nodes.resultText.textContent;
  app.message(connection, 'result', deviceResult, true);
  for (const invalid of ['not JSON', null, { ok: true }, { ok: 'true', message: 'Invalid result.' }]) {
    app.message(connection, 'result', invalid);
    assert.equal(app.nodes.resultText.textContent, waiting);
  }
  assert.equal(app.nodes.resultText.textContent, waiting);
  assert.notEqual(app.nodes.result.dataset.state, 'good');
  assert.equal(app.nodes.wake.disabled, true);
  app.message(connection, 'result', deviceResult);
  assert.equal(app.nodes.result.dataset.state, 'good');
});
