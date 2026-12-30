'use strict';
'require view';
'require poll';
'require ui';
'require ckb01.api as api';
'require ckb01.widgets as widgets';
/* Conversation/inbox layout follows QModem Next; native Air 5 RPC only.
 * Unlike the reference's fixed 500-message list, both sides paginate in SQLite.
 * PDU SCTS already includes its timezone; do not apply a second UTC+8 shift. */
return view.extend({
 load:function(){return Promise.all([api.smsStatus(),api.conversations('','',0,50)]);},
 render:function(data){
  widgets.styles();var readonly=!L.hasViewPermission(),status=data[0],iccid=status.iccid||((status.sims||[])[0]||{}).iccid||'',contact='',offset=0,messageOffset=0,total=0,messageTotal=0,generation=0,jobId='',submitting=false,request=null;
  var banner=E('p',{role:'status'}),sim=E('select',{'aria-label':'SMS SIM History'}),search=E('input',{type:'search',placeholder:'Search number or all message history'}),contacts=E('div',{'class':'air5-contacts'}),thread=E('div',{'class':'air5-thread'}),title=E('h3',{},'Select a conversation'),task=E('p',{role:'status'}),page=E('span'),messagePage=E('span');
  var recipient=E('input',{type:'tel',placeholder:'Recipient number, e.g. +1555... or 10086','aria-label':'Recipient number'}),text=E('textarea',{placeholder:'Enter message text; long multipart SMS supported','aria-label':'Message text'}),hint=E('small');
  function note(e){ui.addNotification(null,E('p',{},e.message||String(e)));}
  function allowed(){return !readonly&&status.control_ready&&iccid===status.iccid;}
  function selectOptions(){var current=iccid;sim.replaceChildren();(status.sims||[]).forEach(function(s){sim.appendChild(E('option',{value:s.iccid},s.iccid+(s.iccid===status.iccid?' (current)':' (history)')+' · '+s.total+' messages / '+s.unread));});if(status.iccid&&!(status.sims||[]).some(function(s){return s.iccid===status.iccid;}))sim.appendChild(E('option',{value:status.iccid},status.iccid+' (current)'));sim.value=current;}
  function drawStatus(){selectOptions();banner.textContent=(status.control_ready?'WMS control link connected':'Modem offline; persistent history is still available')+(status.history_mode==='volatile'?' · In-memory history (not kept after reboot)':' · Persistent history')+' · Current history '+(iccid||'No SIM')+(status.transport&&status.transport.storage_errors?' · Some modem storage cannot be read; error evidence retained':'');send.disabled=!allowed()||submitting;sync.disabled=!allowed()||status.busy;}
  function drawContacts(r){total=r.total||0;contacts.replaceChildren();(r.conversations||[]).forEach(function(c){contacts.appendChild(E('button',{'class':'air5-contact'+(contact===c.contact?' active':''),'data-contact':c.contact,click:function(){contact=c.contact;recipient.value=contact;messageOffset=0;return loadMessages(true).catch(note);}},[E('strong',{},c.contact),E('small',{style:'display:block'},c.count+' messages'+(c.unread?' · '+c.unread:'')+' · '+widgets.time(c.timestamp))]));});page.textContent=total?(offset+1)+'–'+Math.min(total,offset+50)+' / '+total+' conversations':'No conversations';prev.disabled=offset===0;next.disabled=offset+50>=total;}
  function removeMessage(m,sources){
   var execute=function(){return api.remove(iccid,m.id,sources).then(function(r){if(r.id)jobId=r.id;return refresh();}).catch(note).finally(function(){if(ui.hideModal)ui.hideModal();});};
   if(ui.showModal)ui.showModal(sources?'Delete Modem Originals and Local Records':'Delete Local Records',[E('p',{},sources?'The SIM, storage index, and original PDU will be rechecked before deleting the modem original, then the local record will be hidden.':'Only local history is hidden; the modem original is kept, and later sync will not automatically restore this record.'),E('button',{'class':'btn',click:ui.hideModal},'Cancel'),E('button',{'class':'btn cbi-button-negative',click:execute},'Confirm Delete')]);
  }
  function drawMessages(r,mark){
   messageTotal=r.total||0;title.textContent=contact+' · '+messageTotal+' messages';thread.replaceChildren();
   (r.messages||[]).slice().reverse().forEach(function(m){var incoming=m.direction!=='sent';
    var meta=widgets.time(m.timestamp)+(incoming?(m.is_read?' · Read':' · Unread'):(' · '+({sent:'Accepted by modem',sending:'Submitting',queued:'Queued',failed:'Send failed',partial:'Some parts submitted',unknown:'Result unknown; not resent automatically'}[m.state]||m.state)))+(m.parts>1?' · '+m.parts+' parts':'')+(!m.complete?' · Incomplete parts':'');
    var actions=[];if(!readonly){if(incoming)actions.push(E('button',{'class':'btn',click:function(){return api.markRead(iccid,m.id,!m.is_read).then(function(){return loadMessages(false);}).catch(note);}},m.is_read?'Mark Unread':'Mark Read'));actions.push(E('button',{'class':'btn',click:function(){removeMessage(m,false);}},'Delete Local'));if(allowed()&&incoming)actions.push(E('button',{'class':'btn',click:function(){removeMessage(m,true);}},'Delete Modem Original'));}
    thread.appendChild(E('article',{'class':'air5-bubble'+(incoming?'':' sent')},[E('div',{},m.text),E('small',{},meta),m.error?E('small',{},m.error):'',E('div',{},actions)]));
   });
   messagePage.textContent=messageTotal?(messageOffset+1)+'–'+Math.min(messageTotal,messageOffset+50)+' / '+messageTotal+' messages':'';
   older.disabled=messageOffset+50>=messageTotal;newer.disabled=messageOffset===0;
   /* Opening a conversation marks only displayed received records, never all history. */
   if(mark&&!readonly)return Promise.all((r.messages||[]).filter(function(m){return m.direction==='received'&&!m.is_read;}).map(function(m){return api.markRead(iccid,m.id,true);}));
  }
  function loadMessages(mark){if(!contact)return Promise.resolve();var g=generation,c=contact;return api.messages(iccid,'',contact,messageOffset,50).then(function(r){if(g!==generation||c!==contact)return;return drawMessages(r,mark);});}
  function refresh(){var g=generation;return Promise.all([api.smsStatus(),api.conversations(iccid,search.value,offset,50),jobId?api.job(jobId):Promise.resolve(null)]).then(function(r){if(g!==generation)return;status=r[0];drawStatus();drawContacts(r[1]);if(r[2]){var j=r[2];task.textContent=({queued:'Queued',running:'Running',complete:'Complete',failed:'Failed',cancelled:'Cancelled'}[j.state]||j.state)+' · '+(j.phase||'')+((j.result||{}).error?' · '+j.result.error:'');if(j.state!=='running'&&j.state!=='queued')jobId='';}return loadMessages(false);}).catch(note);}
  function sendMessage(){
   if(!recipient.value.trim()||!text.value.trim()){note(new Error('Enter recipient and message text'));return Promise.resolve();}
   if(!allowed()||submitting)return Promise.resolve();
   var signature=iccid+'\n'+recipient.value+'\n'+text.value;
   if(!request||request.signature!==signature)request={signature:signature,id:api.requestId()};
   submitting=true;send.disabled=true;
   return api.send(iccid,recipient.value,text.value,request.id).then(function(r){if(r.id&&r.new!==false){jobId=r.id;text.value='';request=null;task.textContent='SMS job submitted; modem acceptance does not mean delivery to the recipient.';}else task.textContent='This request already has a record: '+(r.state||'see history')+'; not sent again.';contact=recipient.value.replace(/[ \t()\-]/g,'');messageOffset=0;return refresh();}).catch(note).finally(function(){submitting=false;send.disabled=!allowed();});
  }
  var send=E('button',{id:'air5-send','class':'btn cbi-button-action',disabled:readonly,click:sendMessage},'Send SMS');
  var sync=E('button',{'class':'btn',disabled:readonly,click:function(){return api.sync(iccid).then(function(r){jobId=r.id;task.textContent='Sync submitted';return refresh();}).catch(note);}},'Sync Modem SMS');
  var prev=E('button',{'class':'btn',click:function(){offset=Math.max(0,offset-50);return refresh();}},'Previous'),next=E('button',{'class':'btn',click:function(){offset+=50;return refresh();}},'Next');
  var older=E('button',{'class':'btn',disabled:true,click:function(){messageOffset+=50;return loadMessages(true).catch(note);}},'Older'),newer=E('button',{'class':'btn',disabled:true,click:function(){messageOffset=Math.max(0,messageOffset-50);return loadMessages(true).catch(note);}},'Newer');
  sim.onchange=function(){iccid=sim.value;contact='';generation++;offset=0;messageOffset=0;thread.replaceChildren();title.textContent='Select a conversation';return refresh();};
  text.oninput=function(){hint.textContent='Entered '+Array.from(text.value).length+' characters; actual parts depend on GSM7 / UTF-16 encoding.';};
  drawStatus();drawContacts(data[1]);poll.add(refresh,5);
  return E('div',{},[E('h2',{},'Air 5 SMS Inbox'),banner,E('div',{'class':'air5-toolbar'},[sim,search,E('button',{'class':'btn',click:function(){generation++;offset=0;return refresh();}},'Search'),sync]),task,
   E('div',{'class':'air5-inbox'},[E('section',{},[contacts,E('div',{'class':'air5-toolbar'},[prev,page,next])]),E('section',{},[title,thread,E('div',{'class':'air5-toolbar'},[older,messagePage,newer]),E('div',{'class':'air5-compose'},[E('h3',{},'Send / Reply'),recipient,text,hint,E('div',{},[send])])])]),
   E('p',{},'History is isolated by ICCID and stored on the USB root filesystem. Unknown or partially submitted results are not resent automatically. Successful sending means the modem accepted the message; it is not a delivery receipt.')]);
 },handleSaveApply:null,handleSave:null,handleReset:null
});
