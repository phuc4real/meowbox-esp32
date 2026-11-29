'use strict';
// Pages opened less often (alarms, weather, appearance, Meow Coding, notifications, PC, system), loaded by app.js
// the first time one is opened: the first page load stays small (build.py budget). Uses app.js's globals.
async function pAlarm(){
const[c,r]=await Promise.all([api('/api/config/alarms'),api('/api/config/radio')]);const box=h('div');
const sounds=[['chime',t('chime')],...r.st.map(s=>['st'+s.id,'Radio: '+s.name])];
const addB=btn(t('addAlarm'),()=>{c.al.push({on:true,h:7,m:0,days:31,snd:'chime',st:0});draw();dirty()},'ghost');
const sv=btn(t('save'),()=>save()),dirty=()=>{sv.textContent=t('saveCh');sv.classList.add('dirty')};
const one=(a,i)=>{const hm=()=>pad(a.h)+':'+pad(a.m),tm=h('input',{class:'tm',value:hm(),inputmode:'numeric',maxLength:5,placeholder:'HH:MM',autocomplete:'off','aria-label':t('alTime')+' '+(i+1)});
// always 24 h (type=time follows the browser's locale and may show AM/PM): digits only, ":" added, kept only when valid
const dig=()=>tm.value.replace(/\D/g,'').slice(0,4),take=(x,y)=>{const ok=x<24&&y<60;if(ok){a.h=x;a.m=y}return ok};
tm.oninput=()=>{const d=dig();tm.value=d.length>2?d.slice(0,2)+':'+d.slice(2):d;tm.setCustomValidity(d.length==4&&take(+d.slice(0,2),+d.slice(2))?'':'00:00-23:59')};
tm.onblur=()=>{const d=dig();if(d.length==3)take(+d[0],+d.slice(1));tm.value=hm();tm.setCustomValidity('')};
const s={v:a.snd=='radio'&&r.st.some(x=>x.id==a.st)?'st'+a.st:'chime'},se=bind(s,'v',{tag:'select',opts:sounds});
se.addEventListener('change',()=>{if(s.v=='chime'){a.snd='chime';a.st=0}else{a.snd='radio';a.st=+s.v.slice(2)}});
const days=h('div',{class:'days'},t('days').map((d,b)=>{const e=btn(d,()=>{a.days^=1<<b;e.classList.toggle('on');dirty()},a.days>>b&1?'on':'');return e}));
return h('div',{class:'al'},row(bind(a,'on',{type:'checkbox',class:'sw','aria-label':t('alOn')+' '+(i+1)}),tm,h('span',{class:'sp'}),btn(ic('x',18),async()=>{if(await ask(t('delAl'),hm(),t('del'),1)){c.al.splice(i,1);draw();dirty()}},'ic bd',t('del'))),
grp('',days),fld(t('sound'),se))};
const draw=()=>{addB.disabled=c.al.length>=(c.max||5);box.replaceChildren(...c.al.map(one))};draw();
const save=async()=>{Object.assign(c,await put('/api/config/alarms',{snooze:c.snooze,al:c.al}));draw();sv.textContent=t('save');sv.classList.remove('dirty');toast(t('saved'))};
return h('div',{oninput:dirty,onchange:dirty},sec(t('maxAl'),h('p',{class:'muted'},t('once')),box,h('div',{class:'row',style:'margin-top:16px'},addB)),sec(t('opts'),h('div',{class:'lim'},fld(t('snooze'),bind(c,'snooze',{type:'number',min:1,max:30})))),
h('div',{class:'row savebar'},sv))}

async function pWx(){const c=await api('/api/config/weather'),cur=h('div'),res=h('ul',{class:'list'}),f={q:''};
const drawC=()=>{const n=c.now;cur.replaceChildren(...[h('div',{class:'stn'},c.name||t('none')),c.lat!=null?h('p',{class:'muted'},c.lat.toFixed(3)+', '+c.lon.toFixed(3)):null,
n?h('p',0,wxT(n.code)+', '+n.t+'°, '+t('hilo')+' '+n.hi+'°/'+n.lo+'°'):null].filter(Boolean))};
const save=async()=>{Object.assign(c,await put('/api/config/weather',{on:c.on,name:c.name,lat:c.lat,lon:c.lon,unit:c.unit}));drawC();toast(t('saved'))};
const find=async e=>{e.preventDefault();const q=f.q.trim();if(!q)return;res.replaceChildren(h('li',{class:'muted'},t('loading')));
let j;try{j=await(await fetch(GEO+'?'+new URLSearchParams({name:q,count:8,language:lang,format:'json'}))).json()}catch(x){return res.replaceChildren(h('li',{class:'err'},t('extErr')))}
const rs=j.results||[];res.replaceChildren(...(rs.length?rs.map(x=>h('li',0,h('div',{class:'main'},h('b',0,x.name),h('small',0,[x.admin1,x.country,x.latitude.toFixed(2)+', '+x.longitude.toFixed(2)].filter(Boolean).join(', '))),
btn(t('choose'),async()=>{Object.assign(c,{name:x.name.replace(/Ð/g,'Đ').replace(/ð/g,'đ').slice(0,48),lat:+x.latitude.toFixed(4),lon:+x.longitude.toFixed(4)});await save();res.replaceChildren()},'sm ghost'))):[h('li',{class:'muted'},t('noRes'))]))};
drawC();
return[sec(t('curLoc'),cur),sec(t('findCity'),h('form',{class:'row',onsubmit:find},h('div',{class:'grow'},bind(f,'q',{type:'search',placeholder:t('cityPh'),'aria-label':t('findCity')})),h('button',0,t('search'))),res,h('p',{class:'muted',style:'margin-top:8px'},'open-meteo.com')),
sec(t('opts'),h('div',{class:'lim'},sw(c,'on',t('wxOn')),fld(t('unit'),bind(c,'unit',{tag:'select',opts:[['c','°C'],['f','°F']]})),btn(t('save'),save)))]}

// Settings > Appearance: theme cards (apply at once + undo), screen, night mode, effects, web-only option
async function pLook(){const[c,l]=await Promise.all([api('/api/config/display'),api('/api/themes')]);
THS=l.themes||[];c.theme=c.theme||l.current||'swiss';c.night_mode=c.night_mode||(c.night===false?'off':'auto');c.fx=c.fx||'full';
const grid=h('div',{class:'themes',role:'radiogroup','aria-label':t('theme')}),bad=new Set(),nm=x=>x.name[lang]||x.name.vi;
const ph=id=>{const e=h('div',{class:'pv ph','aria-hidden':'true'},h('b',0,'07:30'),h('i'),h('s')),st=tvars(id);
if(st)for(const k of['--bg','--surface','--text','--dim','--line','--accent','--accent2','--font-display','--display-stretch'])e.style.setProperty(k,st.getPropertyValue(k));return e};
const fxSec=h('div',{'data-audit':'theme'}); // shown only for themes with effects (audit.mjs skips it)
const draw=()=>{const cur=THS.find(x=>x.id==c.theme);fxSec.hidden=!!cur&&cur.fx===false;
grid.replaceChildren(...THS.map(x=>{const on=x.id==c.theme;let pv;
if(bad.has(x.id))pv=ph(x.id);else{pv=h('img',{class:'pv',src:x.preview,alt:'',loading:'lazy'});pv.onerror=()=>{bad.add(x.id);pv.replaceWith(ph(x.id))}}
return h('label',{class:'tc'+(on?' on':'')},h('input',{type:'radio',name:'th',value:x.id,checked:on,class:'vh',onchange:()=>pick(x.id)}),pv,
h('span',{class:'nm'},nm(x),x.default?h('em',0,t('defT')):null),h('small',0,x.desc[lang]||x.desc.vi))}))};
const pick=async(id,undo)=>{const prev=c.theme;if(id==prev)return;
try{Object.assign(c,await put('/api/config/display',{theme:id}))}catch(e){draw();return}
setTheme(c.theme,(THS.find(x=>x.id==c.theme)||{}).fonts);draw();
const x=THS.find(y=>y.id==c.theme);if(!undo)toast(t('themeOk')+(x?nm(x):c.theme),0,[t('undo'),()=>pick(prev,1)])};
const save=async()=>{const{tz,night,...b}=c;Object.assign(c,await put('/api/config/display',b));html.dataset.fx=c.fx;toast(t('saved'))};
const fx=bind(c,'fx',{tag:'select',opts:opt('fxs')});fx.addEventListener('change',save);
const w={v:ls('webT')=='swiss'?'swiss':'device'},ws=bind(w,'v',{tag:'select',opts:opt('webs')});ws.addEventListener('change',()=>{ls('webT',w.v);setTheme()});
fxSec.append(fld(t('fx'),fx,t('fxHint')));
draw();
return[sec(t('theme'),grid,h('a',{class:'btn ghost',href:SHOT,target:'_blank',rel:'noopener'},t('shot'))),
sec(t('screen'),h('div',{class:'lim'},rng(c,'bri',t('bri')),rng(c,'idle_bri',t('idleBri')),fld(t('idleS'),bind(c,'idle_s',{type:'number',min:0,max:3600})),fld(t('sleepS'),bind(c,'sleep_s',{type:'number',min:0,max:3600}),t('sleepHint')),sw(c,'h24',t('h24')),
fld(t('devLang'),bind(c,'lang',{tag:'select',opts:[['vi','Tiếng Việt'],['en','English']]})),fld(t('tz'),h('input',{value:t('tzV'),readOnly:true})),btn(t('save'),save))),
sec(t('night'),h('div',{class:'lim'},fld(t('night'),bind(c,'night_mode',{tag:'select',opts:opt('nm')})),h('div',{class:'two'},fld(t('from'),bind(c,'n_from',{tag:'select',opts:hours()})),fld(t('to'),bind(c,'n_to',{tag:'select',opts:hours()}))),
rng(c,'n_bri',t('nBri')),btn(t('save'),save))),
sec(t('fx'),h('div',{class:'lim'},fxSec,fld(t('web'),ws,t('webHint'))))]}

const FUR={tabby:'repeating-linear-gradient(135deg,#8a8070 0 5px,#4e463c 5px 9px)',orange:'repeating-linear-gradient(135deg,#f0a04b 0 5px,#c8742a 5px 9px)',black:'#222',white:'#f7f4ee',calico:'conic-gradient(#f7f4ee 0 35%,#e08a3c 0 68%,#2a2a2a 0)',gray:'#8e9198'};
// Meow Coding: the agent sessions the PC agent reports (refreshed every 3 s) + the cat's options
const fTok=n=>n>=1e9?(n/1e9).toFixed(1)+'B':n>=1e6?(n/1e6).toFixed(1)+'M':n>=1e3?(n/1e3).toFixed(1)+'K':String(n|0);
async function pCat(){let c=await api('/api/config/cat');const sbox=h('div'),fb=h('div',{class:'furs'});
const bar=(l,v,x)=>v==null?h('span'):h('div',{class:'stat'},h('span',0,l),h('div',{class:'bar'+(v>=80?' low':'')},h('div',{style:'width:'+Math.min(100,v)+'%'})),h('small',0,v+'%'),x);
const one=x=>h('div',{class:'cs'},h('div',{class:'stn'},x.name||x.dir),h('p',{class:'muted'},[x.model,x.dir,x.br,x.tok&&fTok(x.tok)+' tok'].filter(Boolean).join(' · ')),
h('p',{class:x.st=='wait'||x.st=='err'?'err':''},[t('cst')[x.st],fMS(x.for|0),x.act&&(t('acts')[x.act]||t('acts').tool)].filter(Boolean).join(' · ')),bar('Context',x.ctx));
const lim=k=>{const L=(c.st||{}).lim||{},r=L[k+'r'];return bar(t(k),L[k],r&&h('small',{class:'muted'},t('limAt',{t:new Date(r*1e3).toLocaleString(lang,{weekday:k=='d7'?'short':void 0,hour:'2-digit',minute:'2-digit'})})))};
const drawS=()=>{const st=c.st||{},ss=st.s||[];sbox.replaceChildren(lim('h5'),lim('d7'),...(ss.length?ss.map(one):[h('p',{class:'muted'},t(st.pc?'codeNone':'codeOff'))]))};
const drawF=()=>fb.replaceChildren(...Object.entries(t('furs')).map(([k,l])=>h('label',{class:c.fur==k?'on':''},h('input',{type:'radio',name:'fur',value:k,checked:c.fur==k,onchange:()=>{c.fur=k;drawF()}}),h('span',{class:'swatch',style:'background:'+FUR[k]}),l)));
drawS();drawF();every(async()=>{try{c.st=(await api('/api/config/cat',{quiet:1})).st;drawS()}catch(e){}},3000);
return[sec(t('codeSt'),h('div',{class:'lim'},sbox)),sec(t('opts'),h('div',{class:'lim'},fld(t('catName'),bind(c,'name',{bytes:16})),grp(t('fur'),fb),sw(c,'show',t('catShow')),sw(c,'snd',t('catSnd')),sw(c,'clap',t('clap')),
btn(t('save'),async()=>{const st=c.st;c=Object.assign(c,await put('/api/config/cat',{name:c.name,fur:c.fur,clap:c.clap,show:c.show,snd:c.snd}));c.st=c.st||st;drawS();toast(t('saved'))})))]}

async function pNotify(){const c=await api('/api/config/notify'),hl=h('ol',{class:'log'}),ex=h('pre'),tk={v:c.token};
const ti=bind(tk,'v',{type:'password',readOnly:true,style:'font-family:var(--font-data)','aria-label':t('token')});
const drawEx=()=>{const H=location.host||'meowbox-xxxx.local',T=c.token;tk.v=ti.value=T;ex.textContent=
`curl -X POST http://${H}/api/notify -H "Authorization: Bearer <token>" -H "Content-Type: application/json" -d '{"title":"Build xong","text":"esp32 OK","sound":"chime","priority":"normal","duration":10}'\n\ncurl -X POST http://${H}/api/notify/audio -H "Authorization: Bearer <token>" -H "Content-Type: audio/mpeg" --data-binary @tieng.mp3\n\n# PowerShell\nInvoke-RestMethod -Method Post -Uri http://${H}/api/notify -Headers @{Authorization="Bearer <token>"} -ContentType "application/json; charset=utf-8" -Body '{"text":"Xong"}'`};
const loadH=async()=>{const r=await api('/api/notify/history',{tok:c.token});hl.replaceChildren(...(r.items.length?r.items.map(n=>h('li',{class:n.priority=='high'?'hi':''},h('time',0,fHr(n.ts)),h('span',0,h('b',0,(n.title?n.title+': ':'')+n.text),h('br'),h('small',{class:'muted'},[fT(n.ts),t('pr')[n.priority]||n.priority,t('snd')[n.sound]||n.sound,n.src].join(', '))))):[h('li',{class:'muted'},t('none'))]))};
const m={title:t('testT'),text:t('testX'),sound:'chime',priority:'normal',duration:c.dur};
drawEx();loadH();
return[sec(t('token'),h('div',{class:'lim'},row(h('div',{class:'grow'},ti),btn(t('show'),()=>ti.type=ti.type=='password'?'text':'password','sm ghost'),btn(t('copy'),()=>copy(c.token),'sm ghost')),
h('p',{style:'margin-top:12px'},btn(t('regen'),async()=>{if(await ask(t('regen'),t('regenQ'),t('regen'),1)){Object.assign(c,await put('/api/config/notify',{regen:true}));drawEx();toast(t('saved'))}},'sm danger')))),
sec(t('test'),h('form',{class:'lim',onsubmit:async e=>{e.preventDefault();const B=s=>new TextEncoder().encode(s||'').length;if(B(m.title)>48||B(m.text)>200)return toast(t('tooLong',{t:48,n:200}),1);await api('/api/notify',{b:m,tok:c.token});toast(t('sent'));setTimeout(loadH,500)}},
fld(t('title'),bind(m,'title',{bytes:48})),fld(t('text'),bind(m,'text',{required:true,bytes:200})),
h('div',{class:'two'},fld(t('sound'),bind(m,'sound',{tag:'select',opts:opt('snd')})),fld(t('prio_'),bind(m,'priority',{tag:'select',opts:opt('pr')}))),
fld(t('dur'),bind(m,'duration',{type:'number',min:1,max:300})),h('button',0,t('test')))),
sec(t('nset'),h('div',{class:'lim'},fld(t('durDef'),bind(c,'dur',{type:'number',min:1,max:300})),rng(c,'vol',t('nVol')),sw(c,'quiet_low',t('quiet')),
btn(t('save'),async()=>{Object.assign(c,await put('/api/config/notify',{dur:c.dur,vol:c.vol,quiet_low:c.quiet_low}));toast(t('saved'))}))),
sec(t('hist'),hl,btn(t('refresh'),loadH,'lk')),sec(t('ex'),ex)]}

async function pPc(){const c=await api('/api/config/pc'),g=h('div');
const rl=h('p',{class:'muted'}),rb=btn(t('relayTest'),async()=>{rb.disabled=true;rl.className='muted';rl.textContent=t('relayTesting');
try{const r=await api('/api/pc/relay_test',{b:{},quiet:1});rl.className=r.ok?'okc':'err';rl.textContent=r.ok?t('relayOk',{ms:r.ms}):t('relayFail',{e:t('relayE')[r.err]||r.err})}
catch(e){rl.className='err';rl.textContent=t('err')+': '+e.message}rb.disabled=false},'ghost sm');
// agent version vs the protocol this firmware speaks (docs/firmware_v0.2.0.md, 2.6)
const old=s=>s.proto>=0&&s.proto<(s.proto_need||1);
const draw=()=>{const s=c.st||{};g.replaceChildren(kv([[t('pcSt'),s.on?t('pcOn'):t('pcOff'),null,s.on?'okc':''],['PC',s.name||'—',s.ip],['Agent',s.ver||(s.proto==0?t('agentOld'):'—'),old(s)?t('agentUpd'):null,'err'],[t('seen'),s.on?s.seen+' '+t('ago'):'—']]),
h('p',0,rb),rl,h('p',0,h('a',{href:'https://github.com/phuc4real/meowbox-esp32/releases',target:'_blank',rel:'noopener',class:'lk'},t('agentGet')+' ↗')))};
draw();every(async()=>{try{c.st=(await api('/api/config/pc',{quiet:1})).st;draw()}catch(e){}},5000);
return[sec(t('pcSt'),g),sec(t('opts'),h('div',{class:'lim'},h('p',{class:'muted'},t('pcHint')),sw(c,'auto',t('auto')),h('div',{class:'two'},fld(t('pcHost'),bind(c,'host',{placeholder:'192.168.1.10'})),fld(t('port'),bind(c,'port',{type:'number',min:1,max:65535}))),
btn(t('save'),async()=>{Object.assign(c,await put('/api/config/pc',{host:c.host.trim(),port:c.port,auto:c.auto}));draw();toast(t('saved'))})))]}

async function waitBack(msg){const p=h('p',{role:'status'},msg+' '+t('waiting')),tm=h('p',{class:'muted'});main.replaceChildren(p,tm);const t0=Date.now(),tk=setInterval(()=>tm.textContent=fMS((Date.now()-t0)/1e3|0),1000);await new Promise(r=>setTimeout(r,4000));
while(Date.now()-t0<120000){try{const r=await fetch('/api/session',{cache:'no-store'});if(r.status<500){clearInterval(tk);toast(t('back'));return location.reload()}}catch(e){}await new Promise(r=>setTimeout(r,2000))}
clearInterval(tk);p.className='err';p.textContent=t('backFail');tm.replaceChildren(btn(t('retry'),()=>location.reload()))}
// ---------- firmware update from GitHub Releases (docs/firmware_v0.2.0.md, 3.5; API.md "Update") ----------
const updErr=e=>t('updE')[e]||e;
async function updSec(){let u=await api('/api/update');const cfg={auto:!!u.auto};
const box=h('div'),stat=h('p',{class:'muted'}),pr=h('progress',{max:100,value:0,hidden:true}),pt=h('small',{class:'muted'});
const chk=btn(t('updCheck'),async()=>{chk.disabled=true;try{u=await api('/api/update/check',{b:{},quiet:1});draw();poll()}catch(e){chk.disabled=false;if(e.message!='auth')toast(updErr(e.message),1)}},'ghost sm');
const go=async()=>{if(!await ask(t('updGo'),t('updQ',{v:u.new}),t('updGo')))return;
try{u=await api('/api/update',{b:{ver:u.new},quiet:1});poll()}catch(e){toast(updErr(e.message),1);if(e.message=='stale')chk.click()}};
let pt_=null;const poll=()=>{if(pt_)return;pt_=setInterval(async()=>{try{u=await api('/api/update',{quiet:1})}catch(e){return}
draw();if(u.state=='reboot'){clearInterval(pt_);pt_=null;waitBack(t('updReboot'))}else if(!['check','download','verify'].includes(u.state)){clearInterval(pt_);pt_=null}},1000);timers.push(pt_)};
const draw=()=>{const busy=['check','download','verify','reboot'].includes(u.state);chk.disabled=busy;
stat.textContent=t('updCur',{v:u.cur})+' · '+(u.state=='check'?t('updChecking'):u.checked?t('updChecked',{t:fT(u.checked)}):t('updNever'));
pr.hidden=!['download','verify'].includes(u.state);pr.value=u.pct||0;
pt.textContent=u.state=='download'?t('updDl',{p:u.pct||0}):u.state=='verify'?t('updVerify'):u.state=='reboot'?t('updReboot'):'';
const k=[];
if(u.last&&u.last.ver)k.push(h('p',{class:u.last.err?'err':'okc'},u.last.err?t('updRb',{v:u.last.ver,c:u.cur}):t('updOk',{v:u.last.ver})));
if(u.state=='error'&&u.err)k.push(h('p',{class:'err'},updErr(u.err)));
if(u.new){updAvail=u.new;const n=(u.notes&&(u.notes[lang]||u.notes.vi))||[];
k.push(h('div',{class:'upd'},h('b',0,t('updNew',{v:u.new})+(u.date?' ('+u.date+')':'')),n.length?h('ul',0,n.map(x=>h('li',0,x))):null,
/^https:\/\//.test(u.page||'')?h('a',{href:u.page,target:'_blank',rel:'noopener',class:'lk'},t('updMore')+' ↗'):null,
u.usb_only?h('p',{class:'err'},t('updUsb')):busy?null:h('p',0,btn(t('updGo'),go,'',t('updGo')))))}
else if(u.checked&&u.state!='check'){updAvail=null;k.push(h('p',{class:'muted'},t('updNone')))}
box.replaceChildren(...k);drawNav()};
const au=sw(cfg,'auto',t('updAuto'));au.querySelector('input').addEventListener('change',async()=>{try{await put('/api/config/update',{auto:cfg.auto});toast(t('saved'))}catch(e){}});
draw();if(['check','download','verify'].includes(u.state))poll();
return[h('div',{class:'row'},stat,chk),pr,pt,box,fld('',au,t('updAutoHint'))]}
async function pSys(){const s=await api('/api/status'),fi=h('input',{type:'file',accept:'.bin,application/octet-stream'}),pr=h('progress',{max:100,value:0,hidden:true}),pt=h('small',{class:'muted'});
const up=btn(t('upload'),async()=>{const f=fi.files[0];if(!f)return;
if(f.size>MAXFW)return toast(t('otaBig'),1);if(new Uint8Array(await f.slice(0,1).arrayBuffer())[0]!=0xE9)return toast(t('otaBad'),1);
up.disabled=true;pr.hidden=false;const x=new XMLHttpRequest();x.open('POST','/api/ota');x.setRequestHeader('Content-Type','application/octet-stream');
x.upload.onprogress=e=>{if(e.lengthComputable){pr.value=e.loaded/e.total*100;pt.textContent=Math.round(pr.value)+'%, '+fB(e.loaded)+' / '+fB(e.total)}};
x.onload=()=>{up.disabled=false;if(x.status==200){toast(t('otaOk'));waitBack(t('otaOk'))}else{let e;try{e=JSON.parse(x.responseText).err}catch(_){e=x.status}if(x.status==401)return showLogin();toast(t('err')+': '+e,1)}};
x.onerror=()=>{up.disabled=false;toast(t('netErr'),1)};x.send(f)});
let lg=null;try{lg=await api('/api/log',{quiet:1})}catch(_){}
const lines=a=>a.length?h('pre',0,a.join('\n')):h('p',{class:'muted'},t('logNone'));
const logSec=lg&&sec(t('logT'),kv([[t('logReason'),t('rs')[lg.reason]||lg.reason,'#'+lg.boot],lg.prev&&[t('logPrev'),fUp(lg.prev.up_s),t('minL')+' '+fB(lg.prev.int_min)]]),h('details',{class:'ota',open:lg.prev_log.length>0},h('summary',0,t('logPrevL')+' ('+lg.prev_log.length+')'),lines(lg.prev_log)),h('details',{class:'ota'},h('summary',0,t('logNowL')+' ('+lg.log.length+')'),lines(lg.log)),h('details',{class:'ota'},h('summary',0,t('logBoots')),h('pre',0,lg.boots.map(b=>'#'+b.n+'  '+(t('rs')[b.reason]||b.reason)+(b.up_s?'  ('+t('logRan')+' '+fUp(b.up_s)+')':'')).join('\n'))));
return[sec(t('dev'),kv([[t('ver'),s.ver,s.build],[t('up'),fUp(s.up)],[t('ip'),s.ip,s.mode=='ap'?t('apMode'):s.ssid],[t('heap'),fB(s.heap),t('minL')+' '+fB(s.heap_min)],[t('psram'),fB(s.psram),t('tot')+' '+fB(s.psram_tot)],[t('time'),fT(s.time),'ICT (UTC+7)']])),logSec,
sec(t('ota'),h('div',{class:'lim'},...await updSec(),h('details',{class:'ota'},h('summary',0,t('updFile')),h('p',0,t('otaHint')),fld(t('ota'),fi),pr,pt,h('p',{style:'margin-top:12px'},up)))),
sec(t('chpw'),pwForm(()=>0)),
sec(t('nSys'),row(btn(t('reboot'),async()=>{if(await ask(t('reboot'),t('rebootQ'),t('reboot'))){await api('/api/reboot',{b:{}});waitBack(t('reboot'))}},'ghost'),btn(t('logout'),logout,'ghost'))),
sec(t('danger'),h('div',{class:'lim'},h('div',{class:'dz'},h('p',{class:'muted'},t('dataQ')),btn(t('dataReset'),async()=>{if(await ask(t('dataReset'),t('dataQ'),t('dataReset'),1)){await api('/api/factory_reset',{b:{confirm:true,scope:'data'}});waitBack(t('dataOk'))}},'danger')),
h('div',{class:'dz'},h('p',{class:'muted'},t('factoryQ')),btn(t('factory'),async()=>{if(await ask(t('factory'),t('factoryQ'),t('factory'),1)){await api('/api/factory_reset',{b:{confirm:true,scope:'all'}});main.replaceChildren(h('p',0,t('factoryOk')))}},'danger'))))]}

