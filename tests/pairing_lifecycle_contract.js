'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');

const root = process.argv[2] || '.';
const shared = fs.readFileSync(root + '/components/pairing_lifecycle.js', 'utf8');
eval(shared);
const bridgePairingContract = PairingLifecycle.bridgeContract;
const configurePairingContract = PairingLifecycle.configureContract;

function element() {
  return {
    hidden: false,
    disabled: false,
    textContent: '',
    className: '',
    attributes: {},
    setAttribute(name, value) {
      this.attributes[name] = value;
    },
  };
}

function rendered(contract) {
  const elements = {
    name: element(),
    metadata: element(),
    status: element(),
    pair: element(),
    unpair: element(),
    error: element(),
  };
  const state = PairingLifecycle.render(elements, contract);
  return {state, elements};
}

function compare(bridgeState, configureState, expected) {
  for (const contract of [bridgeState, configureState]) {
    const {state, elements} = rendered(contract);
    assert.equal(state.status, expected.status);
    assert.equal(elements.pair.disabled, !expected.pair);
    assert.equal(elements.unpair.disabled, !expected.unpair);
    assert.equal(elements.pair.hidden, false);
    assert.equal(elements.unpair.hidden, false);
    assert.equal(elements.status.attributes['aria-live'], 'polite');
    assert.equal(elements.status.attributes['aria-atomic'], 'true');
  }
}

compare(
  bridgePairingContract(
    {controller: {name: 'Remote 3', address: 'AA:BB', transport: 'ble_hid', connected: true}},
    'universal_remote'
  ),
  configurePairingContract(
    {hid_connected: true, hid_address: 'AA:BB', hid_name: 'Remote 3', hid_transport: 'ble_hid'},
    'universal_remote'
  ),
  {status: 'Connected', pair: false, unpair: true}
);
assert.equal(
  rendered(bridgePairingContract({controller: {}}, 'universal_remote')).state.pairEnabled,
  true,
  'the prefactor retains the existing web Pair action until backend selection is available'
);
compare(
  bridgePairingContract(
    {controller: {searching: true}},
    'universal_remote'
  ),
  configurePairingContract(
    {device_refreshing: true},
    'universal_remote'
  ),
  {status: 'Searching', pair: false, unpair: false}
);
compare(
  bridgePairingContract(
    {controller: {name: 'Remote 3', address: 'AA:BB', transport: 'ble_hid', known: true}},
    'universal_remote'
  ),
  configurePairingContract(
    {saved_controller_address: 'AA:BB', saved_controller_name: 'Remote 3', saved_controller_transport: 'ble_hid'},
    'universal_remote'
  ),
  {status: 'Disconnected', pair: false, unpair: true}
);
compare(
  bridgePairingContract(
    {relationships: {universal_remote: {state: 'unpaired', peer: {}, selected_peer: {address: 'AA:BB'}}}},
    'universal_remote'
  ),
  configurePairingContract(
    {relationships: {universal_remote: {state: 'unpaired', peer: {}, selected_peer: {address: 'AA:BB'}}}},
    'universal_remote'
  ),
  {status: 'Unpaired', pair: true, unpair: false}
);
compare(
  bridgePairingContract({controller: {connecting: true}}, 'universal_remote'),
  configurePairingContract(
    {hid_pairing: true, hid_address: 'AA:BB'},
    'universal_remote',
    {address: 'AA:BB'}
  ),
  {status: 'Pairing', pair: false, unpair: false}
);
assert.equal(
  rendered(bridgePairingContract({controller: {error: 'Try again'}}, 'universal_remote')).state.pairEnabled,
  true,
  'a legacy pairing failure must leave Pair available for recovery'
);

for (const operation of [
  {state: 'unpairing', status: 'Unpairing', pair: false, unpair: false, relationship: 'connected'},
  {state: 'pairing_failed', status: 'Pairing failed', pair: true, unpair: false, relationship: 'unpaired'},
  {state: 'unpair_failed', status: 'Unpair failed', pair: false, unpair: true, relationship: 'disconnected'},
]) {
  const source = {
    relationships: {
      universal_remote: {
        state: operation.relationship,
        peer: {
          name: 'Remote 3',
          address: operation.relationship === 'unpaired' ? '' : 'AA:BB',
          transport: 'ble_hid',
        },
        selected_peer: {address: 'AA:BB'},
      },
    },
    pairing_operation: {
      role: 'universal_remote',
      state: operation.state,
      error: operation.state.endsWith('failed') ? 'Try again' : '',
    },
  };
  compare(
    bridgePairingContract(source, 'universal_remote'),
    configurePairingContract(source, 'universal_remote', {address: 'AA:BB'}),
    operation
  );
}

const backendIdentity = configurePairingContract(
  {
    saved_controller_address: 'AA:BB',
    saved_controller_name: 'Backend remote',
    saved_controller_transport: 'ble_hid',
  },
  'universal_remote'
);
assert.deepEqual(backendIdentity.relationship.peer, {
  name: 'Backend remote',
  address: 'AA:BB',
  transport: 'ble_hid',
});
const target = configurePairingContract(
  {target_device_bonded: true, target_device_address: '11:22'},
  'target_device'
);
assert.equal(target.relationship.state, 'disconnected');
assert.equal(target.relationship.peer.address, '11:22');
const originalCapture = configurePairingContract(
  {hid_connected: true, hid_address: '33:44'},
  'target_device'
);
assert.equal(
  originalCapture.relationship.state,
  'unpaired',
  'original-remote capture must not become the target-device relationship'
);

for (const role of ['universal_remote', 'target_device']) {
  for (const scenario of [
    {relationship: 'connected', operation: '', status: 'Connected', pair: false, unpair: true},
    {relationship: 'disconnected', operation: '', status: 'Disconnected', pair: false, unpair: true},
    {relationship: 'unpaired', operation: '', status: 'Unpaired', pair: true, unpair: false},
    {relationship: 'unpaired', operation: 'searching', status: 'Searching', pair: true, unpair: false},
    {relationship: 'unpaired', operation: 'pairing', status: 'Pairing', pair: false, unpair: false},
    {relationship: 'connected', operation: 'unpairing', status: 'Unpairing', pair: false, unpair: false},
    {relationship: 'unpaired', operation: 'pairing_failed', status: 'Pairing failed', pair: true, unpair: false},
    {relationship: 'disconnected', operation: 'unpair_failed', status: 'Unpair failed', pair: false, unpair: true},
  ]) {
    const peer = {name: 'Current peer', address: '11:22', transport: 'ble_hid'};
    const source = {
      relationships: {
        [role]: {
          state: scenario.relationship,
          peer: scenario.relationship === 'unpaired' ? {} : peer,
          selected_peer: peer,
        },
      },
      pairing_operation: {
        role,
        state: scenario.operation,
        error: scenario.operation.endsWith('failed') ? 'Try again' : '',
      },
    };
    compare(
      bridgePairingContract(source, role),
      configurePairingContract(source, role),
      scenario
    );
  }
}

for (const state of ['connected', 'disconnected', 'unpaired']) {
  const result = rendered({relationship: {state, peer: {address: state === 'unpaired' ? '' : '11:22'}}});
  assert.equal(result.elements.name.textContent, state === 'unpaired' ? 'Not configured' : 'Unnamed');
}

// An existing bond reconnects without entering pairing or blocking Unpair.
const reconnecting = rendered(bridgePairingContract({controller: {
  name: 'Harmony Keyboard', known: true, connecting: true,
}}, 'universal_remote'));
assert.equal(reconnecting.state.status, 'Connecting');
assert.equal(reconnecting.elements.unpair.disabled, false);
assert.equal(reconnecting.elements.pair.textContent, 'Connecting…');
const connectionFailure = rendered(bridgePairingContract({controller: {
  known: true, error: 'Connection unavailable',
}}, 'universal_remote'));
assert.equal(connectionFailure.state.status, 'Connection failed');
const recoveredConnection = rendered(bridgePairingContract({controller: {
  known: true, connected: true, error: 'Old connection error',
}}, 'universal_remote'));
assert.equal(recoveredConnection.state.status, 'Connected');
assert.equal(recoveredConnection.elements.error.hidden, true);
