const $=s=>document.getElementById(s), q=s=>document.querySelector(s);
const frame=$('frame'), video=q('video'), mobile=matchMedia('(max-width:900px)');
const all=groups.flatMap(g=>g.shots);
// Imports are per subject and independent of render revisions and read badges.
const filter=$('hideImported');
const importKey=g=>'studyImported:'+g.collection+'/'+g.name;
function storeFlag(key,on){try{localStorage.setItem(key,String(on))}catch{}}
function readImports(){
 for(const g of groups){
  g.done=!!g.imported;
  try{g.done=(localStorage.getItem(importKey(g))??String(g.done))==='true'}catch{}
 }
 try{filter.checked=localStorage.getItem('studyHideImported')==='true'}catch{}
}
readImports();
const visible=g=>!filter.checked||!g.done;
function refreshFilter(){
 if(!visible(group)&&groups.some(visible)){
  const closed=document.body.classList.contains('hide');
  step(1,true);
  hide(closed);
 }else library();
}
filter.onchange=()=>{
 storeFlag('studyHideImported',filter.checked);
 refreshFilter();
};
let shot,group,mode='compare',split=50,hold=false,scale=1,x=0,y=0,drag,serial=0;
const hide=value=>document.body.classList.toggle('hide',value);
hide(mobile.matches);
$('toggle').onclick=()=>document.body.classList.toggle('hide');
$('close').onclick=()=>hide(true);
q('main').addEventListener('click',e=>{if(mobile.matches&&!e.target.closest('#toggle'))hide(true)});
// The first visit establishes a baseline. Later renders stay unread until
// their images decode, even if a reload happens while a different view is open.
const keyFor=id=>'studySeen:'+id;
const seen=new Map();
let pendingVersions={};
try{
 const first=localStorage.getItem('studySeenVersion')!=='1';
 for(const s of all){
  if(first)localStorage.setItem(keyFor(s.id),s.render);
  seen.set(s.id,localStorage.getItem(keyFor(s.id)));
 }
 localStorage.setItem('studySeenVersion','1');
}catch{for(const s of all)seen.set(s.id,s.render)}
function unread(s){return s.render!==seen.get(s.id)}
function remember(id,version){
 if(seen.get(id)===version)return;
 seen.set(id,version);
 try{localStorage.setItem(keyFor(id),version)}catch{}
}
// Include filtered-out subjects and versions announced before a reload.
function* latestRenders(){
 for(const g of groups)if(!pendingVersions[g.name]){
  for(const s of g.shots)yield [s.id,s.render];
 }
 for(const versions of Object.values(pendingVersions))yield* Object.entries(versions);
}
$('dismiss').onclick=()=>{
 for(const [id,version] of latestRenders())remember(id,version);
 badges();
};
function badge(b,n){
 let tag=b.querySelector('.fresh');
 if(!n){tag?.remove();return}
 if(!tag){
  tag=document.createElement('span');tag.className='fresh';tag.textContent='New';
  b.append(tag);
 }
 tag.title=n===1?'New render':n+' new renders';
 tag.setAttribute('aria-label',tag.title);
}
function badges(){
 $('dismiss').hidden=true;
 for(const [id,version] of latestRenders()){
  if(seen.get(id)!==version){$('dismiss').hidden=false;break}
 }
 for(const b of $('library').querySelectorAll('button')){
  if(!b.subject)continue;
  const g=b.subject;
  const versions=pendingVersions[g.name];
  const count=versions?Object.entries(versions).filter(([id,v])=>seen.get(id)!==v).length:g.shots.filter(unread).length;
  badge(b,count);
 }
 for(const b of $('shots').children){
  const s=b.view;
  badge(b,Number((pendingVersions[group.name]?.[s.id]??s.render)!==seen.get(s.id)));
 }
}
function markSeen(){
 if(document.hidden||frame.style.visibility!=='visible'||!shot||!unread(shot))return;
 if(pendingVersions[group.name]?.[shot.id] && pendingVersions[group.name][shot.id]!==shot.render)return;
 remember(shot.id,shot.render);
 badges();
}
document.addEventListener('visibilitychange',markSeen);
window.addEventListener('storage',e=>{
 if(e.key==='studyHideImported'||e.key?.startsWith('studyImported:')){
  readImports();library();return;
 }
 if(!e.key?.startsWith('studySeen:'))return;
 seen.set(e.key.slice('studySeen:'.length),e.newValue);badges();
});
function button(parent,thumb,title,active,fn){
 const b=document.createElement('button'),img=new Image();
 img.src=thumb;img.alt='';b.append(img,title);
 b.onclick=fn;b.setAttribute('aria-current',active);$(parent).append(b);return b;
}
function library(){
 const find=$('query').value.toLowerCase().trim();
 $('importCount').textContent=groups.filter(g=>g.done).length;
 $('library').replaceChildren();
 let heading='';
 for(const g of groups){
  if(!visible(g))continue;
  const match=g.shots.find(s=>(g.collection+' '+g.name+' '+s.label).toLowerCase().includes(find));
  if(!match)continue;
  if(heading!==g.collection){
   const h=document.createElement('h2');h.textContent=heading=g.collection;$('library').append(h);
  }
  const b=button('library',match.thumb,g.name,g===group,()=>openShot(match));
  b.subject=g;
  const count=document.createElement('small');count.textContent=g.shots.length;b.append(count);
  const row=document.createElement('div'),check=document.createElement('input');
  row.className='subject';
  check.type='checkbox';check.checked=g.done;
  check.title=(g.done?'Unmark':'Mark')+' '+g.name+' as imported';
  check.setAttribute('aria-label',g.name+' imported');
  check.onchange=()=>{
   g.done=check.checked;
   storeFlag(importKey(g),g.done);
   refreshFilter();
  };
  b.replaceWith(row);row.append(b,check);
 }
 badges();
 if(!$('library').children.length)$('library').textContent=filter.checked?'No matches. Try showing imported studies.':'No matches';
}
$('query').oninput=library;
function layout(){
 const [w,h]=shot.size,stage=$('stage');
 const k=Math.min(stage.clientWidth/w,stage.clientHeight/h);
 frame.style.width=w*k+'px';frame.style.height=h*k+'px';
}
new ResizeObserver(layout).observe($('stage'));
const clamp=(v,a,b)=>Math.min(b,Math.max(a,v));
// Persist the magnification, never an absolute pixel offset from a different image.
try{scale=clamp(Number(sessionStorage.getItem('studyZoom'))||1,1,10)}catch{}
function zoom(z=1,u=.5,v=.5){
 if(z!==scale)try{sessionStorage.setItem('studyZoom',clamp(z,1,10))}catch{}
 z=clamp(z,1,10); x=clamp(u-(u-x)*z/scale,1-z,0);y=clamp(v-(v-y)*z/scale,1-z,0);scale=z;
 frame.style.setProperty('--x',100*x+'%');frame.style.setProperty('--y',100*y+'%');frame.style.setProperty('--z',scale);
 $('fit').textContent=scale===1?'2×':'Fit';
}
function paint(){
 const active=hold?'before':shot.original?mode:'after';
 const revision=shot.revision?' · '+shot.revision:'';
 $('label').textContent=shot.label+(active==='before'?'':revision);
 const p=active==='compare'?split:active==='before'?100:0;
 for(const b of $('modes').children)b.setAttribute('aria-pressed',b.id===active);
 $('line').hidden=p===0||p===100;$('left').hidden=p<16;$('right').hidden=p>84;
 frame.style.setProperty('--wipe',p+'%');frame.style.cursor=active==='compare'?'ew-resize':'zoom-in';
}
for(const b of $('modes').children)b.onclick=()=>{mode=b.id;paint()};
function play(on){
 $('motion').setAttribute('aria-pressed',on);
 $('motion').textContent=on?'Still':'▷ Motion';
 video.hidden=!on;
 $('modes').hidden=on||!shot.original;$('fit').hidden=on;$('detail').hidden=on||!shot.crop;$('refs').hidden=on||$('refs').options.length<2;
 if(on){video.src=shot.clip;video.play().catch(()=>{})}else video.pause();
}
$('motion').onclick=()=>play(video.hidden);
async function load(){
 const ticket=++serial;
 const ref=$('refs').selectedOptions[0];
 $('left').textContent=ref?.textContent||'';
 const link=$('referenceImage');
 link.hidden=!ref;
 if(ref){
  link.href=ref.value;
  link.title='Open '+ref.textContent+' at full resolution';
 }else{
  link.removeAttribute('href');
  link.removeAttribute('title');
 }
 const paths=[ref?.value,shot.study,shot.layer];
 const images=paths.map(src=>{if(src){const im=new Image();im.src=src;im.alt=shot.label;return im}});
 const msg=q('output');msg.hidden=false;msg.textContent='Loading…';frame.style.visibility='hidden';
 try{
  await Promise.all(images.map(i=>i?.decode()));
  if(ticket!==serial)return;
  $('base').replaceChildren(...images.slice(0,1).filter(Boolean));
  $('new').replaceChildren(...images.slice(1).filter(Boolean));
  frame.style.visibility='visible';msg.hidden=true;markSeen();
 }catch{if(ticket===serial)msg.textContent='Capture unavailable'}
}
function openShot(s){
 shot=s;group=groups.find(g=>g.shots.includes(s));hold=false;drag=null;
 history.replaceState(null,'','#'+s.id);
 if(mobile.matches)hide(true);
 q('h1').textContent=group.name;document.title=group.name+' · GOAT H1 Studies';
 $('right').textContent=s.revision?'Study · '+s.revision:'Study';
 $('size').textContent=s.size.join(' × ');
 $('source').href=s.fullStudy||s.study;
 const extra=$('extraViews'),page=s.page||group.page;
 extra.hidden=!page||page===s.study;
 extra.href=page;
 extra.textContent=group.collection==='Vegetation'?'Orbit in 3D ↗':'More views ↗';
 $('playtest').hidden=!s.playtest;
 if(s.playtest)$('playtest').href=s.playtest;
 else $('playtest').removeAttribute('href');
 $('tip').hidden=!s.original||!!s.playtest;
 $('motion').hidden=!s.clip;
 $('refs').replaceChildren();
 if(s.original)$('refs').add(new Option(s.ref,s.original));
 if(s.stock)$('refs').add(new Option('Stock PT',s.stock));
 if(s.relit)$('refs').add(new Option('Study · Low side light',s.relit));
 if(s.clay)$('refs').add(new Option('Study · Neutral clay',s.clay));
 if(s.flatPigment)$('refs').add(new Option('Study · Flat body pigment',s.flatPigment));
 if(s.materialRegions)$('refs').add(new Option('Study · Material regions',s.materialRegions));
 if(s.prior)$('refs').add(new Option(s.priorLabel||'Previous finish',s.prior));
 $('refs').onchange=()=>{if(mode==='after')mode='compare';paint();load();$('refs').blur()};
 play(false);
 $('shots').replaceChildren();
 for(const other of group.shots)button('shots',other.thumb,other.label,s===other,()=>openShot(other)).view=other;
 $('rail').hidden=group.shots.length===1;
 library();
 for(const b of document.querySelectorAll('[aria-current=true]'))b.scrollIntoView({block:'nearest',inline:'nearest'});
 layout();
 $('detail').hidden=!s.crop;
 centerShot(scale);
 paint();load();
}
function centerShot(z){
 const [W,H]=shot.size,[a,b,w,h]=shot.crop||[0,0,W,H];
 zoom(z);
 x=.5-scale*(a+w/2)/W;y=.5-scale*(b+h/2)/H;
 zoom(scale);
}
$('detail').onclick=()=>centerShot(Math.min(shot.size[0]/shot.crop[2],shot.size[1]/shot.crop[3]));
function step(d,byGroup=false){
 const list=byGroup?groups:all;
 const start=list.indexOf(byGroup?group:shot);
 for(let i=1;i<=list.length;i++){
  const item=list[(start+i*d+list.length)%list.length];
  const owner=byGroup?item:groups.find(g=>g.shots.includes(item));
  if(visible(owner))return openShot(byGroup?item.shots[0]:item);
 }
}
$('prev').onclick=()=>step(-1);$('next').onclick=()=>step(1);
$('fit').onclick=()=>zoom(scale>1?1:2);
$('mono').onclick=()=>$('mono').setAttribute('aria-pressed',frame.classList.toggle('mono'));
$('full').onclick=()=>document.fullscreenElement?document.exitFullscreen():q('main').requestFullscreen();
function point(e){const r=frame.getBoundingClientRect();return [(e.clientX-r.left)/r.width,(e.clientY-r.top)/r.height]}
frame.ondblclick=e=>{if(video.hidden)zoom(scale>1?1:2,...point(e))};
frame.onwheel=e=>{if(video.hidden){e.preventDefault();zoom(scale*Math.exp(-e.deltaY*.0016),...point(e))}};
frame.onpointerdown=e=>{
 if(!video.hidden||e.button!==0)return;
 frame.setPointerCapture(e.pointerId);
 drag={start:point(e),x,y,wipe:shot.original&&mode==='compare'&&!e.shiftKey};
 frame.onpointermove(e);
};
frame.onpointermove=e=>{
 if(!drag)return;
 const [u,v]=point(e);
 if(drag.wipe){split=clamp(u*100,1,99);paint()}
 else{x=drag.x+u-drag.start[0];y=drag.y+v-drag.start[1];zoom(scale)}
};
frame.onlostpointercapture=()=>drag=null;
window.onkeydown=e=>{
 if(e.ctrlKey||e.altKey||e.metaKey)return;
 if(e.target===$('query')){
  if(e.key==='Escape'){$('query').value='';library();$('query').blur()}
  if(e.key==='Enter'){q('#library button')?.click();$('query').blur()}return;
 }
 if(e.target.tagName==='SELECT'||(e.target.type==='checkbox'&&e.code==='Space'))return;
 if(e.code==='Space'){
  e.preventDefault();if(e.repeat)return;
  if(!video.hidden){if(video.paused)video.play();else video.pause()}
  else if(shot.original){hold=true;paint()}
 }else if(e.key==='ArrowRight'||e.key==='ArrowLeft'){e.preventDefault();step(e.key==='ArrowRight'?1:-1)}
 else if(e.key==='ArrowUp'||e.key==='ArrowDown'){
  e.preventDefault();step(e.key==='ArrowDown'?1:-1,true)
 }else if(e.key==='/'){e.preventDefault();hide(false);$('query').focus()}
 else if(e.key==='f')$('full').click();
 else if(e.key==='g'&&!e.repeat)$('mono').click();
 else if(e.key==='l')$('toggle').click();
 else if(e.key==='w'){mode=mode==='compare'?'after':'compare';paint()}
};
function release(){hold=false;paint()}
window.onkeyup=e=>{if(e.code==='Space')release()};window.onblur=release;
window.onhashchange=()=>openShot(all.find(s=>s.id===location.hash.slice(1))||groups.find(visible)?.shots[0]||all[0]);
window.onhashchange();

// Local file tabs keep their original catalog until reload. Let the reviewer
// keep the current comparison and zoom until they choose to refresh.
function checkRevision(revision,versions={}){
 $('update').hidden=revision===document.body.dataset.revision;
 pendingVersions=$('update').hidden?{}:versions;badges();
}
function checkLibrary(){
 if(document.hidden||$('revisionCheck'))return;
 const tag=document.createElement('script');
 tag.id='revisionCheck';tag.src='revision.js?t='+Date.now();
 tag.onload=tag.onerror=()=>tag.remove();
 document.head.append(tag);
}
$('update').onclick=()=>location.reload();
window.addEventListener('focus',checkLibrary);
setInterval(checkLibrary,15000);
