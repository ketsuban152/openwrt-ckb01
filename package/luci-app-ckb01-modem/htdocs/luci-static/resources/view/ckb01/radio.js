'use strict';
'require view';
'require rpc';
'require poll';
'require ui';
'require ckb01.widgets as widgets';
var read=rpc.declare({object:'ckb01.radio',method:'read'});
var apply=rpc.declare({object:'ckb01.radio',method:'apply',params:['config','clear_cell_lock']});
var restore=rpc.declare({object:'ckb01.radio',method:'restore',params:['clear_cell_lock']});
var defaults=rpc.declare({object:'ckb01.radio',method:'defaults',params:['clear_cell_lock']});
var getJob=rpc.declare({object:'ckb01.job',method:'get',params:['id']});
var ranges={1:'Uplink 1920-1980 / Downlink 2110-2170 MHz',3:'Uplink 1710-1785 / Downlink 1805-1880 MHz',8:'Uplink 880-915 / Downlink 925-960 MHz',41:'TDD 2496–2690 MHz',42:'TDD 3400–3600 MHz',77:'TDD 3300–4200 MHz',78:'TDD 3300–3800 MHz'};
var phases={starting:'Starting job',applying:'Applying',clearing_cell_lock:'Clearing cell lock',readback:'Configuration read back',registered:'Registered on network',data_restored:'Data restored',complete:'Apply complete',rolling_back:'Restoring original configuration',rolled_back:'Original configuration restored',restore_failed:'Original configuration restore incomplete',interrupted_restored:'Restored pre-interruption configuration'};
function allSelected(value,list){return value==='all'||Array.isArray(value)&&list.length===value.length&&list.every(function(n){return value.indexOf(n)>=0;});}
return view.extend({
 load:function(){return read();},
 render:function(initial){
  widgets.styles();var readonly=!L.hasViewPermission(),state=initial,job=initial.job||{},active='',dirty=false,initialized=false,pickers={},conflictAction=null;
  var header=E('div'),progress=E('div',{role:'status'}),message=E('p'),details=E('pre',{style:'white-space:pre-wrap;max-height:22em;overflow:auto'});
  var mode=E('select',{'aria-label':'Network Mode',change:function(){dirty=true;if(mode.value==='sa'){nrMode.value='sa';order.value='nr,lte';}else if(mode.value==='auto')nrMode.value='both';else order.value='lte,nr';nrMode.disabled=readonly||mode.value!=='auto';order.disabled=readonly||mode.value!=='auto';}},[E('option',{value:'auto'},'Automatic (LTE + 5G)'),E('option',{value:'lte'},'4G LTE Only'),E('option',{value:'sa'},'5G SA Only')]);
  var nrMode=E('select',{'aria-label':'5G Networking Policy',change:function(){dirty=true;}},[E('option',{value:'both'},'SA + NSA'),E('option',{value:'sa'},'SA Only'),E('option',{value:'nsa'},'NSA Only')]);
  var order=E('select',{'aria-label':'Search Order',change:function(){dirty=true;}},[E('option',{value:'nr,lte'},'5G First → LTE'),E('option',{value:'lte,nr'},'LTE First → 5G')]);
  var cards=E('div',{'class':'air5-grid'});
  function buildPicker(key,label,list,value){
   var grid=E('div',{style:'display:grid;grid-template-columns:repeat(auto-fit,minmax(190px,1fr));gap:8px;margin:12px 0'}),boxes=[];
   var choice=E('select',{'aria-label':label+'Selection Mode',change:function(){dirty=true;refresh();}},[E('option',{value:'all'},'All Supported Bands'),E('option',{value:'custom'},'Custom Selection')]);choice.value=allSelected(value,list)?'all':'custom';
   list.forEach(function(n){var box=E('input',{type:'checkbox','data-band':n,change:function(){dirty=true;}});box.checked=value==='all'||Array.isArray(value)&&value.indexOf(n)>=0;boxes.push({n:n,box:box});grid.appendChild(E('label',{style:'display:flex;gap:9px;padding:12px;border:1px solid var(--border-color-medium,#ccc);border-radius:8px'},[box,E('span',{},[E('strong',{},(key==='lte_bands'?'B':'n')+n),E('br'),E('small',{},ranges[n]||'')])]));});
   function refresh(){boxes.forEach(function(b){b.box.disabled=readonly||choice.value==='all';if(choice.value==='all')b.box.checked=true;});}
   function collect(){return choice.value==='all'?'all':boxes.filter(function(b){return b.box.checked;}).map(function(b){return b.n;});}
   refresh();pickers[key]={choice:choice,boxes:boxes,collect:collect};return E('section',{'class':'cbi-section'},[E('h3',{},label),choice,grid]);
  }
  function initialize(s){
   var c=s.config,cap=s.capabilities||{};if(!s.ok||!c||!c.ok)return;
   mode.value=c.mode;nrMode.value=c.nr_mode;nrMode.disabled=readonly||c.mode!=='auto';order.value=(c.order||[]).length===2?c.order.join(','):'nr,lte';
   mode.disabled=readonly;order.disabled=readonly||c.mode!=='auto';cards.replaceChildren(buildPicker('lte_bands','4G LTE',cap.lte_bands||[],c.lte_bands),buildPicker('nr_sa_bands','5G NR SA',cap.nr_bands||[],c.nr_sa_bands),buildPicker('nr_nsa_bands','5G NR NSA',cap.nr_bands||[],c.nr_nsa_bands));initialized=true;dirty=false;
  }
  function collect(){var c={mode:mode.value,nr_mode:mode.value==='sa'?'sa':nrMode.value,order:order.value.split(',')};Object.keys(pickers).forEach(function(k){c[k]=pickers[k].collect();if(Array.isArray(c[k])&&!c[k].length)throw new Error('Select at least one band per group');});return c;}
  var actions=[],clearButton;
  function show(s,j){
   state=s;job=j||s.job||{};var m=s.modem||{},c=s.serving||((m.cell||{}).serving)||{},rf=m.rf||{},data=m.data_session||{},plmn=c.plmn||'',names={'46000':'China Mobile','46001':'China Unicom','46011':'China Telecom','46003':'China Telecom','46002':'China Mobile','46007':'China Mobile','46006':'China Unicom','46009':'China Unicom'};
   header.replaceChildren(E('p',{},[names[plmn]||plmn||'Reading operator',c.ok?(c.rat==='nr'?'5G SA':c.nsa?'5G NSA':'4G LTE'):'Not registered',c.band?(c.rat==='lte'?'B':'n')+c.band:'',rf.bandwidth_mhz!=null?rf.bandwidth_mhz+' MHz':'',c.rsrp!=null?'RSRP '+c.rsrp+' dBm':'',data.up?'Data connected':'Data disconnected'].filter(Boolean).join(' · ')));
   if(!initialized&&!dirty)initialize(s);
   var busy=job.state==='queued'||job.state==='running',t=s.transaction||{},result=job.result||{},steps=job.steps||result.steps||(job.id?[]:t.steps)||[];
   progress.replaceChildren(E('p',{},busy?(phases[job.phase]||'Running'):job.state==='failed'?(result.error||'Apply failed'):phases[t.phase]||''),E('p',{},steps.map(function(x){return phases[x];}).filter(function(x,i,a){return x&&a.indexOf(x)===i;}).join(' → ')));
   actions.forEach(function(b){b.disabled=readonly||busy||!initialized;});if(clearButton)clearButton.disabled=readonly||busy||!conflictAction;
   if(job.state==='failed'&&result.code==='CELL_LOCK_CONFLICT'){message.textContent='The existing cell lock conflicts with the selected RAT or bands.';clearButton.style.display='';}
   details.textContent=JSON.stringify({job:job,transaction:t},null,2);
  }
  function submit(action,clear,saved){
   var config;try{if(action==='apply')config=saved||collect();}catch(e){ui.addNotification(null,E('p',{},e.message));return Promise.resolve();}
   conflictAction={action:action,config:config};message.textContent='';clearButton.style.display='none';actions.forEach(function(b){b.disabled=true;});
   var request=action==='apply'?apply(config,!!clear):action==='restore'?restore(!!clear):defaults(!!clear);
   return request.then(function(r){if(!r.ok)throw new Error(r.error||'Operation failed');active=r.id;job={id:r.id,state:'queued',phase:'starting'};show(state,job);}).catch(function(e){ui.addNotification(null,E('p',{},e.message));show(state,job);});
  }
  actions=[['apply','Apply'],['restore','Restore Last Config'],['defaults','Restore All Supported Bands']].map(function(a){return E('button',{'class':'btn cbi-button-action',click:function(){return submit(a[0],false);}},a[1]);});
  clearButton=E('button',{'class':'btn cbi-button-negative',style:'display:none',click:function(){if(!conflictAction)return;var a=conflictAction;return submit(a.action,true,a.config);}},'Clear Cell Lock and Apply');
  var root=E('div',{},[E('h2',{},'Air 5 Mode & Bands'),header,E('section',{'class':'cbi-section'},[E('h3',{},'Network Mode'),mode,E('details',{},[E('summary',{},'Advanced Settings'),E('p',{},['5G Networking Policy ',nrMode]),E('p',{},['Search Order ',order])])]),cards,E('div',{'class':'air5-toolbar'},actions.concat([clearButton])),message,progress,E('details',{},[E('summary',{},'Job Details'),details])]);
  show(initial);poll.add(function(){return Promise.all([read(),active?getJob(active):Promise.resolve(null)]).then(function(r){var j=r[1]||r[0].job||{};if(active&&(j.state==='complete'||j.state==='failed'||j.state==='cancelled')){active='';if(j.state==='complete'){initialized=false;dirty=false;}}show(r[0],j);}).catch(function(e){message.textContent='Status refresh failed: '+e.message;});},3);return root;
 },handleSaveApply:null,handleSave:null,handleReset:null
});
