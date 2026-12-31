'use strict';
'require view';
'require poll';
'require ckb01.api as api';
'require ckb01.widgets as widgets';
return view.extend({
 load:function(){return Promise.all([api.status(),api.simStatus()]);},
 render:function(initial){
  widgets.styles();
  var banner=E('div',{role:'status'}),grid=E('div',{'class':'air5-grid'}),tables={};
  ['Device & Control Link','SIM & Network','Serving Cell','Data Connection'].forEach(function(k){var t=tables[k]=new widgets.Table();t.setTitle(k);grid.appendChild(t.fieldset);});
  var slotSel=E('select',{'aria-label':'SIM slot'}),profSel=E('select',{'aria-label':'USIM profile'}),modeSel=E('select',{'aria-label':'SIM mode'},[E('option',{value:'manual'},'Manual'),E('option',{value:'auto'},'Auto')]);
  var slotBtn=E('button',{'class':'btn cbi-button-action'},'Switch Slot'),profBtn=E('button',{'class':'btn cbi-button-action'},'Switch USIM'),modeBtn=E('button',{'class':'btn'},'Apply Mode');
  var simNote=E('p',{role:'status'}),simTable=E('table',{'class':'table'}),simSeen='';
  grid.appendChild(E('fieldset',{'class':'cbi-section air5-card'},[E('h2',{'class':'panel-title'},'SIM'),simTable,E('div',{'class':'air5-toolbar'},[slotSel,slotBtn,profSel,profBtn,modeSel,modeBtn]),simNote]));
  function simRow(k,v){return E('tr',{'class':'tr'},[E('td',{'class':'td left',width:'33%'},k),E('td',{'class':'td'},v==null||v===''?'—':String(v))]);}
  function drawSim(s){
   s=s||{};
   var slots=s.slots||[],profiles=s.profiles||[],job=s.job||{},busy=job.state==='queued'||job.state==='running';
   var cur=profiles.filter(function(p){return p.active;})[0],rows=[simRow('Active Slot',s.active_slot?'Slot '+s.active_slot:''),simRow('Mode',s.mode==='auto'?'Auto (this boot)':'Manual')];
   slots.forEach(function(x){rows.push(simRow('Slot '+x.physical,(x.card_present?'Card present':'No card')+(x.active?' · Active':'')));});
   rows.push(simRow('Active USIM',cur?(cur.label||'USIM')+' · '+cur.state_name:''));
   simTable.replaceChildren(E('tbody',{},rows));
   var key=JSON.stringify([slots.map(function(x){return [x.physical,x.card_present,x.active];}),profiles.map(function(p){return [p.slot,p.aid,p.label,p.state_name,p.active];})]);
   if(key!==simSeen){
    simSeen=key;
    slotSel.replaceChildren.apply(slotSel,slots.filter(function(x){return x.card_present;}).map(function(x){return E('option',{value:String(x.physical)},'Slot '+x.physical+(x.active?' (Active)':''));}));
    if(s.active_slot)slotSel.value=String(s.active_slot);
    profSel.replaceChildren.apply(profSel,profiles.filter(function(p){return p.aid;}).map(function(p){return E('option',{value:p.slot+'|'+p.aid},'Slot '+p.slot+' · '+(p.label||p.aid.slice(0,8))+' · '+p.state_name+(p.active?' (Active)':''));}));
    if(cur)profSel.value=cur.slot+'|'+cur.aid;
   }
   modeSel.value=s.mode==='auto'?'auto':'manual';
   simNote.textContent=busy?'SIM operation running'+(job.phase&&job.phase!=='running'?' ('+job.phase+')':''):job.state==='failed'?'SIM operation failed: '+(((job.result||{}).error)||'See details'):job.state==='complete'?'SIM operation complete':'';
   var ro=!L.hasViewPermission();
   slotBtn.disabled=ro||busy||!s.control_ready||!slotSel.value;
   profBtn.disabled=ro||busy||!s.control_ready||!profSel.value;
   modeBtn.disabled=ro||busy;
  }
  function simRefresh(){return api.simStatus().then(drawSim).catch(function(e){simNote.textContent=e.message||String(e);});}
  function simRun(p){simNote.textContent='Starting SIM operation';return p.then(simRefresh).catch(function(e){simNote.textContent=e.message||String(e);simRefresh();});}
  slotBtn.onclick=function(){simRun(api.simSlot(slotSel.value));};
  profBtn.onclick=function(){var v=String(profSel.value||'').split('|');simRun(api.simProfile(v[0],v[1]||''));};
  modeBtn.onclick=function(){simRun(api.simMode(modeSel.value));};
  function draw(s){var c=(s.cell||{}).serving||{},sig=s.signal||{},rf=s.rf||{},data=s.data_session||{},v4=data.ipv4||{},v6=data.ipv6||{};
   banner.replaceChildren(E('p',{},s.control_ready?'SDX55 control link connected · signal sample '+widgets.age(s,sig.observed_at):'Waiting for SDX55 control link'));
   tables['Device & Control Link'].setData(widgets.rows([['Device','SoftBank Air 5 / OPPO CKB01'],['Modem',s.model||'SDX55'],['Baseband Version',s.revision],['IMEI',s.imei],['Management','Native C / libqmi / QMI14'],['Data Session Owner',s.data_owner]]));
   tables['SIM & Network'].setData(widgets.rows([['ICCID',s.iccid],['PLMN',c.plmn],['Network',c.ok&&c.sa?'5G NR SA':null],['Band',rf.band?'n'+rf.band:null],['Bandwidth',rf.bandwidth_mhz,'MHz'],['RSRP',sig.rsrp,'dBm'],['RSRQ',sig.rsrq,'dB'],['SINR',sig.sinr,'dB']]));
   tables['Serving Cell'].setData(widgets.rows([['NR-ARFCN',c.arfcn],['PCI',c.pci],['NCI',c.nci],['TAC',c.tac],['SCS',c.scs_khz,'kHz'],['Lock State',((s.cell||{}).lock||{}).lock_state],['Sample Age',widgets.age(s,(s.cell||{}).observed_at)]]));
   tables['Data Connection'].setData(widgets.rows([['Status',data.up?'Connected':'Disconnected'],['Interface',data.ifname],['IPv4',v4.address],['IPv4 Gateway',v4.gateway],['DNS',v4.dns1],['IPv6',v6.address6],['IPv6 DNS',v6.dns6_1],['MTU',v4.mtu]]));
  }
  draw(initial[0]);drawSim(initial[1]);poll.add(function(){return Promise.all([api.status(),api.simStatus()]).then(function(d){draw(d[0]);drawSim(d[1]);}).catch(function(e){banner.replaceChildren(widgets.notice(e));});},5);
  return E('div',{},[E('h2',{},'Air 5 Cellular Overview'),banner,grid]);
 },handleSaveApply:null,handleSave:null,handleReset:null
});
