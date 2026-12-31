'use strict';
'require baseclass';
'require rpc';
/* Air 5 only. No AT, QModem backend or ModemManager dependency. */
var status=rpc.declare({object:'ckb01.modem',method:'status'});
var metrics=rpc.declare({object:'ckb01.modem',method:'metrics'});
var cell=rpc.declare({object:'ckb01.cell',method:'start',params:['action','pci','arfcn','scs','band','rat']});
var job=rpc.declare({object:'ckb01.job',method:'get',params:['id']});
var cancel=rpc.declare({object:'ckb01.job',method:'cancel',params:['id']});
var simStatus=rpc.declare({object:'ckb01.sim',method:'status'});
var simSlot=rpc.declare({object:'ckb01.sim',method:'slot',params:['slot']});
var simProfile=rpc.declare({object:'ckb01.sim',method:'profile',params:['slot','aid']});
var simMode=rpc.declare({object:'ckb01.sim',method:'mode',params:['mode']});
function check(r){if(r.ok===false)throw new Error((r.code?r.code+': ':'')+(r.error||'Request failed'));return r;}
return baseclass.extend({
 status:function(){return status();},metrics:function(){return metrics();},
 startCell:function(action,t){t=t||{};if(t.rat&&t.rat!=='nr'&&t.rat!=='lte')return Promise.reject(new Error('Invalid network type'));return cell(action,t.pci||0,t.arfcn||0,t.scs||0,t.band||0,t.rat||'').then(check);},
 job:function(id){return job(id).then(check);},cancel:function(id){return cancel(id).then(check);},
 simStatus:function(){return simStatus().then(check);},
 simSlot:function(slot){return simSlot(Number(slot)).then(check);},
 simProfile:function(slot,aid){return simProfile(Number(slot),String(aid)).then(check);},
 simMode:function(mode){if(mode!=='manual'&&mode!=='auto')return Promise.reject(new Error('Invalid mode'));return simMode(mode).then(check);}
});
