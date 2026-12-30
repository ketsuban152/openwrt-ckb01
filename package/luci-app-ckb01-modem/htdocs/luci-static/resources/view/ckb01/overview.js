'use strict';
'require view';
'require poll';
'require ckb01.api as api';
'require ckb01.widgets as widgets';
return view.extend({
 load:function(){return api.status();},
 render:function(initial){
  widgets.styles();
  var banner=E('div',{role:'status'}),grid=E('div',{'class':'air5-grid'}),tables={};
  ['Device & Control Link','SIM & Network','Serving Cell','Data Connection'].forEach(function(k){var t=tables[k]=new widgets.Table();t.setTitle(k);grid.appendChild(t.fieldset);});
  function draw(s){var c=(s.cell||{}).serving||{},sig=s.signal||{},rf=s.rf||{},data=s.data_session||{},v4=data.ipv4||{},v6=data.ipv6||{};
   banner.replaceChildren(E('p',{},s.control_ready?'SDX55 control link connected · signal sample '+widgets.age(s,sig.observed_at):'Waiting for SDX55 control link; SMS history remains available'));
   tables['Device & Control Link'].setData(widgets.rows([['Device','SoftBank Air 5 / OPPO CKB01'],['Modem',s.model||'SDX55'],['Baseband Version',s.revision],['IMEI',s.imei],['Management','Native C / libqmi / QMI14'],['Data Session Owner',s.data_owner]]));
   tables['SIM & Network'].setData(widgets.rows([['ICCID',s.iccid],['PLMN',c.plmn],['Network',c.ok&&c.sa?'5G NR SA':null],['Band',rf.band?'n'+rf.band:null],['Bandwidth',rf.bandwidth_mhz,'MHz'],['RSRP',sig.rsrp,'dBm'],['RSRQ',sig.rsrq,'dB'],['SINR',sig.sinr,'dB']]));
   tables['Serving Cell'].setData(widgets.rows([['NR-ARFCN',c.arfcn],['PCI',c.pci],['NCI',c.nci],['TAC',c.tac],['SCS',c.scs_khz,'kHz'],['Lock State',((s.cell||{}).lock||{}).lock_state],['Sample Age',widgets.age(s,(s.cell||{}).observed_at)]]));
   tables['Data Connection'].setData(widgets.rows([['Status',data.up?'Connected':'Disconnected'],['Interface',data.ifname],['IPv4',v4.address],['IPv4 Gateway',v4.gateway],['DNS',v4.dns1],['IPv6',v6.address6],['IPv6 DNS',v6.dns6_1],['MTU',v4.mtu]]));
  }
  draw(initial);poll.add(function(){return api.status().then(draw).catch(function(e){banner.replaceChildren(widgets.notice(e));});},5);
  return E('div',{},[E('h2',{},'Air 5 Cellular Overview'),banner,grid]);
 },handleSaveApply:null,handleSave:null,handleReset:null
});
