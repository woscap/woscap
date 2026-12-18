// Runs in the TV app's page before its own script (see run.py). It answers as
// the TV's service would, then uses the app the way a viewer does. It has to run
// in Chromium 38, so: no let, arrow functions, fetch or promises.
(function () {
  'use strict';
  var problems = [];
  var paired = false;
  var DEVICE = new Array(65).join('a');
  var BROWSER = new Array(65).join('b');

  window.onerror = function (message, file, line) {
    problems.push('script error: ' + message + ' (line ' + line + ')');
  };

  var answers = {
    'setup': function () { return {}; },
    'info': function () { return {app: '1.2.3', controller: '1.2.2'}; },
    'computers': function () { return answer(DEVICE, {name: 'Desk PC'}); },
    'browsers': function () { return paired ? answer(BROWSER, {name: 'Chrome on Linux', origin: 'https://example.org'}) : {}; },
    'pair': function () {
      return {words: 'amber violin river', links: [
        {host: 'http://tv-eth0.local', address: 'http://192.0.2.10', label: 'Wired', interface: 'eth0'},
        {host: 'http://tv-wlan0.local', address: 'http://192.0.2.11', label: 'Wi-Fi', interface: 'wlan0'}]};
    },
    'pair-cancel': function () { return {}; },
    'client-url': function () { return ['https://woscap.github.io']; },
    'forget': function () { return {}; },
    'browser-forget': function () { paired = false; return {}; }
  };
  function answer(key, value) { var o = {}; o[key] = value; return o; }

  window.PalmServiceBridge = function () {};
  window.PalmServiceBridge.prototype.call = function (uri, payload) {
    var bridge = this;
    var action = JSON.parse(payload).command.split(' ')[1];
    setTimeout(function () {
      bridge.onservicecallback(JSON.stringify({returnValue: true, stdoutString: JSON.stringify(answers[action]())}));
    }, 10);
  };

  function $(id) { return document.getElementById(id); }
  function post(path, body) {
    var r = new XMLHttpRequest();
    r.open('POST', path, false);
    r.send(body || '');
  }
  function check(ok, what) { if (!ok) problems.push(what); }
  function box(node) { return node.getBoundingClientRect(); }
  function seen(node) { return node.getClientRects().length > 0; }
  function within(node, what) {
    var b = box(node);
    check(b.width > 0 && b.left >= 0 && b.top >= 0 && b.right <= innerWidth && b.bottom <= innerHeight,
          what + ' is not fully on the screen');
  }
  function apart(first, second, gap, what) {
    var a = box(first), b = box(second);
    var space = Math.max(b.left - a.right, b.top - a.bottom);
    check(space >= gap, what + ' are ' + Math.round(space) + ' px apart instead of at least ' + gap);
  }
  function key(name, done) { post('/key?' + name); setTimeout(done, 300); }

  var steps = [
    function home() {
      check(!$('pair').disabled, 'Pair a device is disabled');
      check(document.activeElement === $('pair'), 'Pair a device has no focus');
      check(/1\.2\.3 \(running 1\.2\.2/.test($('version').textContent), 'the version is missing');
      check(document.querySelectorAll('.device').length === 1, 'the paired computer is not listed');
      var row = document.querySelector('.device');
      if (row) {
        check(/Desk PC/.test(row.textContent) && /Computer/.test(row.textContent), 'the paired computer has no name');
        apart(row.children[0], row.children[1], 20, 'a device and its Forget button');
      }
      apart(document.querySelector('#brand img'), document.querySelector('#brand h1'), 12, 'the logo and the name');
      apart(document.querySelector('#brand h1'), $('version'), 12, 'the name and the version');
      post('/shot?home');
    },
    function arrows(done) {
      key('Down', function () {
        check(document.activeElement.textContent === 'Forget', 'the Down key did not move to Forget');
        key('Up', function () {
          check(document.activeElement === $('pair'), 'the Up key did not move back to Pair a device');
          done();
        });
      });
    },
    function openPairing(done) { key('Return', function () { setTimeout(done, 600); }); },
    function pairing() {
      check(seen($('pair-details')), 'the pairing steps are not shown');
      check($('words').textContent === 'amber violin river', 'the words are missing');
      check(/^These words work for [12]:\d\d more\.$/.test($('expires').textContent), 'the time left is wrong: ' + $('expires').textContent);
      var rows = document.querySelectorAll('#addresses tbody tr');
      check(rows.length === 2 && /tv-eth0\.local/.test(rows[0].textContent) && /192\.0\.2\.10/.test(rows[0].textContent) &&
            /Wired \(eth0\)/.test(rows[0].textContent), 'the addresses are missing');
      if (seen($('pair-details'))) {
        var numbers = document.querySelectorAll('.num');
        var left = box($('open-text')).left;
        check(box(numbers[0]).width === 64 && box(numbers[0]).height === 64, 'the step number is not a circle');
        apart(numbers[0], $('open-text'), 20, 'a step number and its text');
        [$('addresses'), $('address-hint'), $('words'), $('expires')].forEach(function (node) {
          check(Math.abs(box(node).left - left) < 2, '#' + node.id + ' is not lined up with the step text');
          within(node, '#' + node.id);
        });
        apart(numbers[0], numbers[1], 40, 'the two steps');
        within($('cancel'), 'Cancel');
      }
      post('/shot?pairing');
      paired = true; // the next poll ends pairing
    },
    function waitForPairing(done) { setTimeout(done, 2600); },
    function finished() {
      check(seen($('home')) && /Chrome on Linux is paired\./.test($('status').textContent), 'pairing did not finish');
      var rows = document.querySelectorAll('.device');
      check(rows.length === 2, 'the new browser is not listed');
      if (rows.length === 2) apart(rows[0], rows[1], 12, 'two devices');
      post('/shot?paired');
      $('settings-open').click();
    },
    function settings() {
      var rows = document.querySelectorAll('.choice');
      check(seen($('advanced')), 'the settings are not shown');
      check(rows[0].getAttribute('aria-checked') === 'true' && !rows[0].disabled, 'the client URL is not read');
      check(document.activeElement === rows[0], 'the chosen client has no focus');
      apart(rows[0], rows[1], 12, 'two choices');
      apart($('settings-close'), $('advanced-title'), 16, 'Back and the title');
      [].forEach.call(rows, function (row) {
        apart(row.querySelector('.dot'), row.querySelector('.choice-title'), 16, 'a choice and its text');
        apart(row.querySelector('.choice-title'), row.querySelector('.choice-info'), 0, 'a choice and its description');
        within(row, 'a choice');
      });
      post('/shot?settings');
      $('settings-close').click();
    },
    function closed() { check(seen($('home')) && !seen($('advanced')), 'Back does not close the settings'); }
  ];

  function next() {
    var step = steps.shift();
    if (!step) {
      post('/done', JSON.stringify({agent: navigator.userAgent, problems: problems}));
      return;
    }
    var proceed = function () { setTimeout(next, 400); };
    try {
      step(proceed);
    } catch (error) {
      problems.push(step.name + ': ' + error.message);
      proceed();
      return;
    }
    if (!step.length) proceed();
  }
  window.addEventListener('load', function () { setTimeout(next, 800); });
})();
