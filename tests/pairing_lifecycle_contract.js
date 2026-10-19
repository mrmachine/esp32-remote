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

// A busy operation disables both roles without changing the other relationship.
for(const role of ['target_device','universal_remote']){
  for(const state of ['pairing','unpairing']){
    const other=role==='target_device'?'universal_remote':'target_device';
    const source={relationships:{[role]:{state:'unpaired',pair_available:true},
      [other]:{state:'connected',peer:{address:'AA:BB'}}},
      pairing_operation:{role,state}};
    for(const adapter of [bridgePairingContract,configurePairingContract]){
      for(const panel of [role,other]){
        const result=rendered(adapter(source,panel,{address:'CC:DD'}));
        assert.equal(result.elements.pair.disabled,true);
        assert.equal(result.elements.unpair.disabled,true);
      }
    }
  }
}
// Picker selection never overrides backend admission.
const denied={relationships:{universal_remote:{state:'unpaired',pair_available:false}}};
assert.equal(rendered(configurePairingContract(denied,'universal_remote',{address:'AA:BB'})).state.pairEnabled,false);
// Legacy display fields cannot create a relationship in either page.
for(const adapter of [bridgePairingContract,configurePairingContract]){
  assert.equal(adapter({controller:{known:true,address:'AA:BB'},saved_controller_address:'AA:BB'},
    'universal_remote').relationship.state,undefined);
}
