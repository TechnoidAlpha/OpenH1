// Run one offline gallery through a private Chromium debugging pipe.
// node tools/scenery/review.mjs build/scenery/index.html build/scenery/report
import {spawn} from 'node:child_process'
import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join, resolve} from 'node:path'
import {pathToFileURL} from 'node:url'
import {once} from 'node:events'

const [page, out] = process.argv.slice(2)
if (!page || !out) throw Error('Provide a gallery HTML path and a report directory')
mkdirSync(out, {recursive:true})
const profile = mkdtempSync(join(tmpdir(), 'scenery-review-'))
const browser = spawn(process.env.CHROMIUM || 'chromium', [
  '--headless','--ozone-platform=headless','--remote-debugging-pipe','--no-first-run',
  '--disable-background-networking','--password-store=basic','--disable-extensions',
  '--use-gl=angle','--use-angle=vulkan','--enable-features=Vulkan','--disable-vulkan-surface',
  '--ignore-gpu-blocklist','--user-data-dir='+profile,'about:blank'
], {stdio:['ignore','ignore','inherit','pipe','pipe']})
const closed = once(browser,'close')
let serial=0, buffer='', sessionId
const pending=new Map()
browser.stdio[4].setEncoding('utf8')
browser.stdio[4].on('data',chunk=>{
  const records=(buffer+chunk).split('\0')
  buffer=records.pop()
  for (const msg of records) {
    const r=JSON.parse(msg)
    if (pending.has(r.id)) pending.get(r.id)(r)
  }
})
function send(method,params={},session=sessionId){
  return new Promise((ok,fail)=>{
    const id=++serial
    const timer=setTimeout(()=>{pending.delete(id);fail(Error(method+' timed out'))},30000)
    pending.set(id,r=>{
      clearTimeout(timer)
      pending.delete(id)
      if (r.error) fail(Error(r.error.message))
      else ok(r.result)
    })
    browser.stdio[3].write(JSON.stringify({id,method,params,sessionId:session})+'\0')
  })
}
async function evaluate(expression){
  const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true})
  if(r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description||r.exceptionDetails.text)
  return r.result.value
}

// Executed in the gallery. Time only warmed draw calls, excluding readback.
async function inspect(i, tier, pass){
  select(i)
  mode=pass
  $('tier').value=tier
  render()
  const ext=gl.getExtension('EXT_disjoint_timer_query_webgl2')
  let ms=null
  if(ext){
    const q=gl.createQuery()
    gl.beginQuery(ext.TIME_ELAPSED_EXT,q)
    for(let j=0;j<8;j++) render()
    gl.endQuery(ext.TIME_ELAPSED_EXT)
    gl.flush()
    for(let k=0;k<80&&!gl.getQueryParameter(q,gl.QUERY_RESULT_AVAILABLE);k++)
      await new Promise(r=>setTimeout(r,15))
    if(gl.getQueryParameter(q,gl.QUERY_RESULT_AVAILABLE)&&!gl.getParameter(ext.GPU_DISJOINT_EXT))
      ms=gl.getQueryParameter(q,gl.QUERY_RESULT)/8e6
    gl.deleteQuery(q)
  }
  const px=new Uint8Array(canvas.width*canvas.height*4)
  gl.readPixels(0,0,canvas.width,canvas.height,gl.RGBA,gl.UNSIGNED_BYTE,px)
  let visible=0
  for(let j=3;j<px.length;j+=4) visible+=Number(px[j]>0)
  if(!visible||gl.getError()||$('err').textContent) throw Error('Draw failed for '+key(s))
  const record={map:s.map,tag:s.tag,path:s.path,visible,ms}
  if(tier===2) record.image=canvas.toDataURL('image/png').split(',')[1]
  return record
}
try {
  const {targetId:pageId}=await send('Target.createTarget',{url:'about:blank'})
  sessionId=(await send('Target.attachToTarget',{targetId:pageId,flatten:true})).sessionId
  await send('Emulation.setDeviceMetricsOverride',{width:1320,height:900,deviceScaleFactor:1,mobile:false})
  await send('Page.navigate',{url:pathToFileURL(resolve(page)).href})
  for(let j=0;j<250;j++){
    await new Promise(r=>setTimeout(r,40))
    if(await evaluate("!!document.getElementById('view') && document.readyState==='complete'")) break
  }
  const error=await evaluate("document.getElementById('err').textContent")
  if(error) throw Error(error)
  const report=await evaluate(`({renderer:gl.getParameter(gl.getExtension('WEBGL_debug_renderer_info').UNMASKED_RENDERER_WEBGL),
    width:canvas.width,height:canvas.height,count:cases.length})`)
  if(process.env.EXPECT_GPU && !report.renderer.includes(process.env.EXPECT_GPU))
    throw Error('Unexpected device '+report.renderer)
  report.draws=[]
  for(let i=0;i<report.count;i++){
    for(const [tier,pass,label] of [[2,0,'source'],[2,2,'near'],[1,2,'mid'],[0,2,'far']]){
      const row=await evaluate('('+inspect.toString()+')('+[i,tier,pass].join(',')+')')
      if(row.image){
        const image=Buffer.from(row.image,'base64')
        delete row.image
        row.file=i+'-'+label+'.png'
        writeFileSync(join(out,row.file),image)
      }
      report.draws.push({...row,label})
    }
  }
  writeFileSync(join(out,'review.json'),JSON.stringify(report,null,2)+'\n')
  console.log(report.renderer,report.draws.length,'draws checked')
} finally {
  browser.kill()
  await closed
  rmSync(profile,{recursive:true,force:true,maxRetries:3})
}
