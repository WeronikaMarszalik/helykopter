'use strict';

// Runs ui/app.js with a fake DOM, clock and server.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const FlightKeys = require('../ui/flight-keys.js');

const root = path.join(__dirname, '..');
const html = fs.readFileSync(path.join(root, 'ui/index.html'), 'utf8');
const app = fs.readFileSync(path.join(root, 'ui/app.js'), 'utf8');

async function flush() {
  for (let i = 0; i < 30; i++) await Promise.resolve();
}

function jsonResponse(body) {
  return { ok: true, json: async () => body };
}

class Element {
  constructor(id, tag = 'DIV', type = '') {
    const classes = new Set();
    this.id = id;
    this.tagName = tag.toUpperCase();
    this.type = type;
    this.value = '';
    this.checked = false;
    this.disabled = false;
    this.textContent = '';
    this.dataset = {};
    this.style = {};
    this.options = [];
    this.listeners = {};
    this.classList = {
      add: name => classes.add(name),
      remove: name => classes.delete(name),
      toggle: (name, on) => (on ? classes.add(name) : classes.delete(name)),
    };
  }

  addEventListener(type, listener) {
    (this.listeners[type] ??= []).push(listener);
  }

  dispatch(type, event = {}) {
    for (const listener of this.listeners[type] ?? []) {
      listener({ target: this, ...event });
    }
  }

  replaceChildren() {
    this.options = [];
  }

  append(option) {
    this.options.push(option);
    if (!this.value) this.value = option.value;
  }

  focus() {
    Element.focused = this;
  }

  setPointerCapture() {}
}

function parseElements() {
  const elements = {};
  const tags = html.matchAll(/<([a-z][a-z0-9]*)\b([^>]*\bid="([^"]+)"[^>]*)>/g);
  for (const [, tag, attributes, id] of tags) {
    const type = attributes.match(/type="([^"]+)"/)?.[1] || '';
    const element = new Element(id, tag, type);
    element.value = attributes.match(/value="([^"]+)"/)?.[1] || '';
    element.disabled = /\bdisabled\b/.test(attributes);
    elements[id] = element;
  }
  elements.channel.value = '1';
  return elements;
}

function parseKeyBadges() {
  return [...html.matchAll(/data-key="([^"]+)"/g)].map(([, key]) => {
    const badge = new Element('');
    badge.dataset.key = key;
    return badge;
  });
}

class Panel {
  constructor() {
    this.now = 10000;
    this.timers = new Map();
    this.nextTimer = 1;
    this.requests = [];
    this.connected = true;
    this.mode = 'idle';
    this.delayArm = false;
    this.finishArm = null;
    this.elements = parseElements();
    this.window = new Element('window');
    this.document = this.createDocument();
    Element.focused = null;
    vm.runInContext(app, vm.createContext(this.createGlobals()));
  }

  createDocument() {
    const badges = parseKeyBadges();
    const document = new Element('document');
    document.hidden = false;
    document.getElementById = id => {
      assert.ok(this.elements[id], id);
      return this.elements[id];
    };
    document.querySelectorAll = () => badges;
    document.createElement = tag => new Element('', tag);
    return document;
  }

  createGlobals() {
    const clock = () => this.now;
    return {
      document: this.document,
      window: this.window,
      FlightKeys,
      console,
      crypto: { randomUUID: () => 'test-client-id' },
      performance: { now: clock },
      Date: class extends Date {
        static now() {
          return clock();
        }
      },
      AbortSignal: { timeout: () => ({}) },
      setTimeout: (callback, ms) => this.schedule(callback, ms, false),
      setInterval: (callback, ms) => this.schedule(callback, ms, true),
      fetch: (url, options) => this.fetch(url, options),
    };
  }

  schedule(callback, ms, interval) {
    const id = this.nextTimer++;
    this.timers.set(id, { callback, at: this.now + ms, ms, interval });
    return id;
  }

  async fetch(url, options) {
    if (url === '/api/config') {
      const ports = [{ port: 'COM_FAKE', usb: true, name: 'fake' }];
      return jsonResponse({ token: 'fake', ports });
    }
    if (url === '/api/state') {
      return jsonResponse({
        connected: this.connected,
        port: 'COM_FAKE',
        device: { mode: this.mode, throttle: 0, reason: 'boot' },
        events: [],
      });
    }
    this.requests.push({ name: url.slice(5), data: JSON.parse(options.body) });
    if (url === '/api/arm') {
      if (this.delayArm) {
        await new Promise(resolve => {
          this.finishArm = resolve;
        });
      }
      this.mode = 'armed';
      return jsonResponse({ session: 7 });
    }
    if (url === '/api/stop') this.mode = 'idle';
    if (url === '/api/control') this.mode = 'control';
    return jsonResponse({ ok: true });
  }

  async enableControls() {
    await flush();
    this.elements.controlsEnabled.checked = true;
    this.elements.controlsEnabled.dispatch('change');
  }

  keyDown(code, repeat = false) {
    this.sendKey('keydown', code, repeat);
  }

  keyUp(code) {
    this.sendKey('keyup', code, false);
  }

  sendKey(type, code, repeat) {
    const target = Element.focused || this.elements.hold;
    this.window.dispatch(type, { code, repeat, target, preventDefault() {} });
  }

  async advance(ms) {
    await flush();
    const end = this.now + ms;
    while (true) {
      const [next] = [...this.timers]
        .filter(([, timer]) => timer.at <= end)
        .sort(([, a], [, b]) => a.at - b.at);
      if (!next) break;
      const [id, timer] = next;
      this.now = timer.at;
      if (timer.interval) timer.at += timer.ms;
      else this.timers.delete(id);
      timer.callback();
      await flush();
    }
    this.now = end;
    await flush();
  }

  slider(id) {
    return Number(this.elements[id].value);
  }

  controls() {
    return this.requests.filter(request => request.name === 'control');
  }

  lastControl() {
    return this.controls().at(-1).data;
  }

  lastRequest() {
    return this.requests.at(-1).name;
  }
}

async function startPanel() {
  const panel = new Panel();
  await panel.enableControls();
  return panel;
}

function testFlightKeys() {
  const keys = new FlightKeys();
  keys.press('ArrowLeft');
  assert.equal(keys.sample(0, { strength: 64 }).yaw, 127);
  keys.release('ArrowLeft');
  assert.equal(keys.sample(0).yaw, 63);
  keys.press('ArrowRight');
  assert.equal(keys.sample(0, { strength: 64, invertYaw: true }).yaw, 127);
  keys.reset();
  keys.press('KeyW');
  keys.press('KeyS');
  assert.equal(keys.sample(50).throttle, 50);
}

async function testFlight() {
  const panel = await startPanel();

  panel.keyDown('KeyW');
  await panel.advance(400);
  assert.equal(panel.controls().length, 0);

  // A session always starts from zero, whatever the slider showed before.
  panel.elements.throttle.value = '127';
  panel.keyDown('Space');
  await panel.advance(1);
  assert.ok(panel.controls().length > 0);
  assert.equal(panel.controls()[0].data.throttle, 0);

  panel.keyDown('KeyW');
  await panel.advance(6600);
  assert.equal(panel.slider('throttle'), 127);
  assert.equal(panel.lastControl().throttle, 127);
  panel.keyUp('KeyW');
  await panel.advance(500);
  assert.equal(panel.slider('throttle'), 127);

  panel.keyDown('ArrowLeft');
  panel.keyDown('ArrowUp');
  await panel.advance(150);
  assert.equal(panel.lastControl().yaw, 95);
  assert.equal(panel.lastControl().pitch, 31);
  panel.keyUp('ArrowLeft');
  panel.keyUp('ArrowUp');
  await panel.advance(150);
  assert.equal(panel.lastControl().yaw, 63);
  assert.equal(panel.lastControl().pitch, 63);

  await panel.advance(4000);
  assert.equal(panel.lastControl().throttle, 127);
  panel.keyDown('KeyS');
  await panel.advance(6600);
  assert.equal(panel.slider('throttle'), 0);

  panel.keyUp('KeyS');
  panel.keyUp('Space');
  await flush();
  const sent = panel.controls().length;
  await panel.advance(500);
  assert.equal(panel.controls().length, sent);
  assert.equal(panel.lastRequest(), 'stop');

  panel.keyDown('Space', true);
  await panel.advance(200);
  assert.equal(panel.controls().length, sent);
  assert.ok(
    panel.controls().every(({ data }) => data.throttle >= 0 && data.throttle <= 127),
  );
}

async function testStopsWhen(interrupt) {
  const panel = await startPanel();
  panel.keyDown('Space');
  await panel.advance(1);
  panel.keyDown('KeyW');
  panel.keyDown('ArrowRight');
  await panel.advance(300);

  interrupt(panel);
  await panel.advance(300);
  assert.equal(panel.slider('throttle'), 0);
  assert.equal(panel.slider('yaw'), 63);
  assert.equal(panel.lastRequest(), 'stop');

  const sent = panel.controls().length;
  await panel.advance(700);
  assert.equal(panel.controls().length, sent);
}

async function testEscapeStops() {
  const panel = await startPanel();
  panel.keyDown('Space');
  await panel.advance(300);
  panel.keyDown('Escape');
  await panel.advance(500);
  assert.equal(panel.lastRequest(), 'stop');
}

async function testReleaseBeforeArmCompletes() {
  const panel = await startPanel();
  panel.delayArm = true;
  panel.keyDown('Space');
  await flush();
  panel.keyUp('Space');
  await flush();
  panel.finishArm();
  await panel.advance(500);
  assert.equal(panel.controls().length, 0);
}

async function main() {
  testFlightKeys();
  await testFlight();
  await testStopsWhen(panel => panel.window.dispatch('blur'));
  await testStopsWhen(panel => {
    panel.document.hidden = true;
    panel.document.dispatch('visibilitychange');
  });
  await testStopsWhen(panel => {
    panel.connected = false;
  });
  await testEscapeStops();
  await testReleaseBeforeArmCompletes();
  console.log('All keyboard tests passed.');
}

main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
