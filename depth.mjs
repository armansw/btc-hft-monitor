import fs from 'node:fs'
const seconds=Number(process.argv[3]??120)
if(!Number.isInteger(seconds)||seconds<1||seconds>86400)throw Error('duration')
const out=fs.openSync(process.argv[2],'wx')
const clock=()=>Number(process.hrtime.bigint()/1000n)
let last=[clock(),clock()],id=0,bookTime=0
const seen=new Set()
function record(...fields){
 const line=[clock(),...fields].join(' ')+'\n'
 if(fs.writeSync(out,line)!==line.length)throw Error('short write')
}
function listen(url,i,handle){
 const ws=new WebSocket(url)
 ws.onopen=()=>{if(i)for(const type of [i===1?'l2Book':i===2?'trades':'bbo'])
  ws.send(JSON.stringify({method:'subscribe',subscription:{type,coin:'BTC'}}))}
 ws.onmessage=e=>handle(JSON.parse(e.data))
 ws.onerror=ws.onclose=()=>{throw Error('lost feed '+i)}
}
listen('wss://stream.binance.com:9443/ws/btcusdt@bookTicker',0,d=>{
 if(d.s!=='BTCUSDT'||!(d.u>id))throw Error('bad ticker')
 id=d.u;last[0]=clock()
 record('B',d.b,d.a,d.B,d.A)
})
for(const stream of [1,2,3])listen('wss://api.hyperliquid.xyz/ws',stream,d=>{
 if(!['trades','l2Book','bbo'].includes(d.channel))console.error(d.channel)
 if(d.channel==='error')throw Error(JSON.stringify(d))
 if(d.channel==='bbo'){
  const q=d.data
  if(q.time<=bookTime)return
  if(q.coin!=='BTC')throw Error('coin')
  bookTime=q.time;last[1]=clock()
  record('L',q.time,...q.bbo.flatMap(x=>[1,x.px,x.sz]))
 }
 if(d.channel==='l2Book'){
  const q=d.data
  if(q.time<bookTime)return
  if(q.coin!=='BTC')throw Error('book')
  bookTime=q.time;last[1]=clock()
  record('L',q.time,...q.levels.flatMap(side=>[side.length,...side.flatMap(x=>[x.px,x.sz])]))
 }
 if(d.channel==='trades')for(const t of d.data){
  if(!bookTime||t.time<=bookTime||seen.has(t.tid))continue
  if(t.coin!=='BTC'||!['A','B'].includes(t.side))throw Error('trade')
  seen.add(t.tid)
  record('T',t.time,t.side,t.px,t.sz,t.tid)
 }
})
setInterval(()=>{if(last.some(t=>clock()-t>15000000))throw Error('stale')},1000)
setTimeout(()=>{fs.fsyncSync(out);fs.closeSync(out);process.exit(0)},seconds*1000)
