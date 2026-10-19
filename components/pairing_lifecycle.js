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

function contract(state={},role){
  const relationship=state.relationships?.[role]||{};
  const operation=state.pairing_operation||{};
  return{
    relationship,
    operation:operation.role===role?operation:{},
    selectedPeer:relationship.selected_peer||null,
    pairAvailable:typeof relationship.pair_available==='boolean'?relationship.pair_available:undefined
  };
}

function bridgeContract(remoteState={},role){
  if(remoteState.relationships?.[role])return contract(remoteState,role);
  if(role==='target_device'){
    const paired=!!(remoteState.target_paired||remoteState.target_connected),pending=remoteState.pending||'none';
    return{relationship:{state:remoteState.target_connected?'connected':paired?'disconnected':'unpaired',peer:paired?{name:remoteState.target_name,address:remoteState.target_address,transport:remoteState.target_transport}:{}},operation:{state:pending==='delete_bonds'?'unpairing':pending==='pairing'?'pairing':''},selectedPeer:null,pairAvailable:!paired&&pending==='none'};
  }
  const universalRemote=remoteState.controller||{},paired=!!(universalRemote.known||universalRemote.connected||universalRemote.address),operation=universalRemote.connected?'':universalRemote.error?(paired?'connection_failed':'pairing_failed'):universalRemote.connecting?(paired?'connecting':'pairing'):universalRemote.searching?'searching':'';
  return{relationship:{state:universalRemote.connected?'connected':paired?'disconnected':'unpaired',peer:paired?{name:universalRemote.name,address:universalRemote.address,transport:universalRemote.transport}:{}},operation:{state:operation,error:universalRemote.connected?'':universalRemote.error||''},selectedPeer:null,pairAvailable:!paired&&operation!=='searching'&&operation!=='pairing'&&operation!=='unpairing'};
}

function configureContract(configureState={},role,selectedPeer=null){
  if(configureState.relationships?.[role])return contract(configureState,role);
  if(role==='target_device'){
    const address=String(configureState.target_device_address||'').toUpperCase(),paired=!!configureState.target_device_bonded&&!!address;
    return{relationship:{state:paired?'disconnected':'unpaired',peer:{name:String(configureState.target_device_name||'').trim(),address:paired?address:'',transport:paired?'ble_hid':''}},operation:{},selectedPeer,pairAvailable:!!selectedPeer?.address};
  }
  const savedAddress=String(configureState.saved_controller_address||'').toUpperCase(),savedName=String(configureState.saved_controller_name||'').trim(),savedTransport=configureState.saved_controller_transport,liveAddress=String(configureState.hid_address||'').toUpperCase(),liveMatches=!!liveAddress&&(!savedAddress||liveAddress===savedAddress),peer={name:liveMatches?String(configureState.hid_name||savedName).trim():savedName,address:liveMatches?liveAddress:savedAddress,transport:liveMatches?configureState.hid_transport||savedTransport||'':savedTransport||''},connected=!!configureState.hid_connected&&liveMatches,paired=!!savedAddress||!!configureState.hid_pair_complete&&liveMatches,backendOperation=configureState.pairing_operation||{},operation=backendOperation.role&&backendOperation.role!==role?{}:backendOperation.state?backendOperation:{state:configureState.pair_forget_pending?'unpairing':configureState.hid_pairing&&liveMatches?'pairing':configureState.pair_error?'pairing_failed':configureState.device_refreshing?'searching':'',error:configureState.pair_error||''};
  return{relationship:{state:connected?'connected':paired?'disconnected':'unpaired',peer},operation,selectedPeer,pairAvailable:!!selectedPeer?.address};
}

function view(contract={}){
  const relationship=contract.relationship||{};
  const relationshipState=STEADY.has(relationship.state)?relationship.state:'unpaired';
  const operation=String(contract.operation?.state||'').toLowerCase();
  const busy=operation==='pairing'||operation==='unpairing';
  const status=OPERATIONS[operation]||STATUS[relationshipState];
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
