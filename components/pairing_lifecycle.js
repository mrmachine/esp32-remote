(function(global){
'use strict';

const STEADY=new Set(['connected','disconnected','unpaired']);
const OPERATIONS={
  searching:'Searching',
  connecting:'Connecting',
  connection_failed:'Connection failed',
  pairing:'Pairing',
  unpairing:'Unpairing',
  pairing_failed:'Pairing failed',
  unpair_failed:'Unpair failed'
};
const STATUS={connected:'Connected',disconnected:'Disconnected',unpaired:'Unpaired'};

function identity(value={}){
  return{
    name:String(value.name||'').trim(),
    address:String(value.address||'').toUpperCase(),
    transport:String(value.transport||'')
  };
}

function contract(state={},role,selectedPeer=null){
  const relationship=state.relationships?.[role]||{};
  const operation=state.pairing_operation||{};
  const busy=operation.state==='pairing'||operation.state==='unpairing';
  return{
    relationship,
    operation:operation.role===role?operation:{},
    busy,
    blockedBy:busy&&operation.role!==role?operation:null,
    selectedPeer:selectedPeer||relationship.selected_peer||null,
    pairAvailable:relationship.pair_available
  };
}

// Both pages consume the firmware contract; Configure supplies only its picker
// selection, never inferred relationship or operation state.
const bridgeContract=contract;
function configureContract(state={},role,selectedPeer=null){
  const result=contract(state,role,selectedPeer);
  if(!result.selectedPeer?.address)result.pairAvailable=false;
  return result;
}

function view(contract={}){
  const relationship=contract.relationship||{};
  const relationshipState=STEADY.has(relationship.state)?relationship.state:'unpaired';
  const operation=String(contract.operation?.state||'').toLowerCase();
  const busy=!!contract.busy||operation==='pairing'||operation==='unpairing';
  const ownStatus=OPERATIONS[operation]||STATUS[relationshipState];
  const other=contract.blockedBy;
  const roleName=other?.role==='target_device'?'Target device':other?.role==='original_remote'?'Original remote':'Universal remote';
  const status=other?ownStatus+' · '+roleName+' '+other.state:ownStatus;
  const selected=identity(contract.selectedPeer||{});
  return{
    identity:identity(relationship.peer),
    relationshipState,
    operation,
    status,
    error:String(contract.operation?.error||''),
    pairEnabled:!busy&&relationshipState==='unpaired'&&(contract.pairAvailable??!!selected.address),
    unpairEnabled:!busy&&(relationshipState==='connected'||relationshipState==='disconnected')
  };
}

function render(elements,contract,options={}){
  const state=view(contract),statusClass=options.statusClass||'status';
  if(elements.name)elements.name.textContent=state.identity.name||(state.relationshipState==='unpaired'?'Not configured':'Unnamed');
  if(elements.metadata)elements.metadata.textContent=options.metadata?options.metadata(state.identity):[state.identity.address,state.identity.transport].filter(Boolean).join(' · ');
  if(elements.status){
    elements.status.textContent=state.status;
    elements.status.className=statusClass+(state.relationshipState==='connected'?' '+(options.connectedClass||'connected'):state.relationshipState==='disconnected'?' '+(options.disconnectedClass||'disconnected'):' '+(options.unpairedClass||'unpaired'));
    elements.status.setAttribute('role','status');
    elements.status.setAttribute('aria-live','polite');
    elements.status.setAttribute('aria-atomic','true');
  }
  if(elements.pair){elements.pair.hidden=false;elements.pair.disabled=!state.pairEnabled;elements.pair.textContent=state.operation==='pairing'?'Pairing…':state.operation==='connecting'?'Connecting…':'Pair';}
  if(elements.unpair){elements.unpair.hidden=false;elements.unpair.disabled=!state.unpairEnabled;elements.unpair.textContent=state.operation==='unpairing'?'Unpairing…':'Unpair';}
  if(elements.error){elements.error.hidden=!state.error;elements.error.textContent=state.error;}
  return state;
}

global.PairingLifecycle=Object.freeze({contract,bridgeContract,configureContract,view,render});
})(typeof globalThis==='undefined'?this:globalThis);
