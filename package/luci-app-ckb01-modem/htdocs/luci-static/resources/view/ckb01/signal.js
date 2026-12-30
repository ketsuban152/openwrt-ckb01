'use strict';
'require view';
'require poll';
'require ckb01.api as api';
'require ckb01.widgets as widgets';
return view.extend({
 load:function(){return api.metrics();},
 render:function(initial){
  widgets.styles();var grid=E('div',{'class':'air5-grid'}),banner=E('p',{role:'status'}),tables={},history=[],chart=E('div');
  function table(k){if(!tables[k]){tables[k]=new widgets.Table();tables[k].setTitle(k);grid.appendChild(tables[k].fieldset);}return tables[k];}
  function svg(){
   chart.replaceChildren();
   function el(tag,attrs,text){var n=document.createElementNS('http://www.w3.org/2000/svg',tag);Object.keys(attrs||{}).forEach(function(k){n.setAttribute(k,String(attrs[k]));});if(text!=null)n.textContent=String(text);return n;}
   var latest=history.length?history[history.length-1].t:0;
   [['RSRP','rsrp',-140,-40,'dBm'],['RSRQ','rsrq',-30,0,'dB'],['SINR','sinr',-20,40,'dB']].forEach(function(p){
    var node=el('svg',{viewBox:'0 0 660 250',width:'100%',height:250,role:'img','aria-label':p[0]+' history graph, X-axis time, Y-axis '+p[4],style:'display:block;min-height:250px;overflow:visible'});
    var left=65,right=630,top=20,bottom=205;
    function y(v){return bottom-(bottom-top)*Math.max(0,Math.min(1,(v-p[2])/(p[3]-p[2])));}
    for(var k=0;k<=4;k++){
     var v=p[2]+(p[3]-p[2])*k/4,yy=y(v);
     node.appendChild(el('line',{x1:left,y1:yy,x2:right,y2:yy,stroke:'#888',opacity:.25}));
     node.appendChild(el('text',{x:left-10,y:yy+4,'text-anchor':'end',fill:'currentColor','font-size':12},v));
    }
    [600,450,300,150,0].forEach(function(seconds){var x=right-seconds/600*(right-left);
     node.appendChild(el('line',{x1:x,y1:top,x2:x,y2:bottom,stroke:'#888',opacity:.15}));
     node.appendChild(el('text',{x:x,y:bottom+20,'text-anchor':'middle',fill:'currentColor','font-size':11},seconds===0?'Now':seconds/60+' min ago'));
    });
    node.appendChild(el('path',{d:'M'+left+','+top+' V'+bottom+' H'+right,stroke:'currentColor',fill:'none','stroke-width':1}));
    node.appendChild(el('text',{x:10,y:14,fill:'currentColor','font-size':12},p[4]));
    node.appendChild(el('text',{x:(left+right)/2,y:245,'text-anchor':'middle',fill:'currentColor','font-size':12},'Time (last 10 minutes)'));
    var lines=[],points=[],valid=0;
    history.forEach(function(h){var v=h[p[1]];if(v==null||!Number.isFinite(v)){if(points.length)lines.push(points.join(' '));points=[];return;}
     var x=right-Math.max(0,Math.min(600,latest-h.t))/600*(right-left),yy=y(v);
     points.push(x.toFixed(2)+','+yy.toFixed(2));valid++;
     node.appendChild(el('circle',{cx:x,cy:yy,r:3,fill:'#168ac2'}));
    });
    if(points.length)lines.push(points.join(' '));
    lines.forEach(function(points){node.appendChild(el('polyline',{points:points,stroke:'#168ac2',fill:'none','stroke-width':2}));});
    if(!valid)node.appendChild(el('text',{x:330,y:110,'text-anchor':'middle',fill:'currentColor'},'Modem did not report this metric'));
    var last=history.length?history[history.length-1][p[1]]:null;
    chart.appendChild(E('section',{'class':'air5-card'},[E('h3',{},p[0]+' · Current '+widgets.value(last,p[4])),node,E('small',{},valid+' measured samples; sampled every 5 seconds, history resets on page reload.')]));
   });
  }
  function draw(s){var a=s.antenna||{},sig=s.signal||{},rf=s.rf||{};
   banner.textContent='Refreshes every 5 seconds · sample '+widgets.age(s,a.observed_at)+' · Receive chain numbers come from NAS; mapping to external antennas/connectors has not been measured. Missing metrics show "Not reported".';
   table('Radio Signal').setData(widgets.rows([['Band',rf.band?'n'+rf.band:null],['ARFCN',rf.arfcn],['Bandwidth',rf.bandwidth_mhz,'MHz'],['RSRP',sig.rsrp,'dBm'],['RSRQ',sig.rsrq,'dB'],['SINR',sig.sinr,'dB'],['RSSI',sig.rssi,'dBm']]));
   var present={};(a.rx||[]).forEach(function(r){var name='RX'+r.index;present[name]=true;table(name).setData(widgets.rows([['Tuned',r.tuned==null?null:r.tuned?'Yes':'No'],['Receive Power',r.power_dbm,'dBm'],['RSRP',r.rsrp_dbm,'dBm'],['Ec/Io',r.ecio_db,'dB'],['Phase',r.phase_degrees,'°']]));});
   Object.keys(tables).filter(function(k){return /^RX/.test(k)&&!present[k];}).forEach(function(k){tables[k].setData(widgets.rows([['Status','Not reported in this sample']]));});
   var tx=a.tx||{};table('TX').setData(widgets.rows([['Transmitting Traffic',tx.in_traffic==null?null:tx.in_traffic?'Yes':'No'],['TX Power',tx.power_dbm,'dBm'],['MIMO/Physical Antenna Mapping',null],['CQI / MCS / BLER',null]]));
   if(!history.length||history[history.length-1].t!==sig.observed_at){history.push({t:sig.observed_at,rsrp:sig.rsrp,rsrq:sig.rsrq,sinr:sig.sinr});if(history.length>120)history.shift();svg();}
  }
  draw(initial);poll.add(function(){return api.metrics().then(draw).catch(function(e){banner.textContent=e.message;});},5);
  return E('div',{},[E('h2',{},'Air 5 Signal & RX/TX Chains'),banner,grid,E('h3',{},'Last 10 Minutes (current browser session only)'),chart]);
 },handleSaveApply:null,handleSave:null,handleReset:null
});
