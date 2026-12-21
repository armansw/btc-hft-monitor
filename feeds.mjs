import {Worker,isMainThread,parentPort,workerData as i} from 'node:worker_threads'
const venues=[
 ['wss://stream.binance.com:9443/ws/btcusdt@bookTicker',null,
 d=>d.s==='BTCUSDT'&&[d.b,d.a,d.B,d.A]],
 ['wss://ws.kraken.com/v2',{method:'subscribe',params:{channel:'ticker',symbol:['BTC/USD'],event_trigger:'bbo'}},
 d=>{const q=d.data?.[0];return d.channel==='ticker'&&q.symbol==='BTC/USD'&&[q.bid,q.ask,q.bid_qty,q.ask_qty]}],
 ['wss://api.hyperliquid.xyz/ws',{method:'subscribe',subscription:{type:'bbo',coin:'BTC'}},
 d=>{if(d.channel==='bbo'&&d.data.coin==='BTC'){const [b,a]=d.data.bbo;return [b?.px,a?.px,b?.sz,a?.sz]}}]
]
if(isMainThread){
 for(let j=0;j<3;j++){
  const w=new Worker(new URL(import.meta.url),{workerData:j})
  w.on('message',([t,...q])=>{
   const now=process.hrtime.bigint()
   if(now-t>50000000n||process.stdout.writableLength>16384)throw Error('feed backlog')
   process.stdout.write([now/1000n,j,...q].join(' ')+'\n')
  })
 }
}else{
 const [url,sub,decode]=venues[i]
 function connect(){
  const ws=new WebSocket(url)
  let last=Date.now()
  const timer=setInterval(()=>{if(Date.now()-last>15000)ws.close()},2000)
  ws.onopen=()=>{if(sub)ws.send(JSON.stringify(sub))}
  ws.onmessage=e=>{
   const d=JSON.parse(e.data)
   if(d.error||d.success===false)console.error(d)
   const q=decode(d)
   if(q){last=Date.now();parentPort.postMessage([process.hrtime.bigint(),...q.map(Number)])}
  }
  ws.onerror=e=>console.error(i,e.message)
  ws.onclose=()=>{clearInterval(timer);setTimeout(connect,2000)}
 }
 connect()
}
