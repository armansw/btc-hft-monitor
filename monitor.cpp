#include "engine.hpp"
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <nlohmann/json.hpp>
#include <mutex>
#include <iomanip>
#include <cstdio>
#include <charconv>
namespace net=boost::asio;
namespace beast=boost::beast;
namespace ssl=net::ssl;
using Json=nlohmann::json;
using Tcp=net::ip::tcp;
struct Venue {const char *host,*port,*path,*sub;};
constexpr Venue venues[]={
 {"stream.binance.com","9443","/ws/btcusdt@bookTicker",""},
 {"ws.kraken.com","443","/v2",R"({"method":"subscribe","params":{"channel":"ticker","symbol":["BTC/USD"],"event_trigger":"bbo"}})"},
 {"api.hyperliquid.xyz","443","/ws",R"({"method":"subscribe","subscription":{"type":"bbo","coin":"BTC"}})"}
};
long now_us(){
 return chrono::duration_cast<chrono::microseconds>(chrono::steady_clock::now().time_since_epoch()).count();
}
double number(const Json& d){
 if(d.is_number())return d.get<double>();
 auto& s=d.get_ref<const string&>();
 double v;
 auto end=s.data()+s.size();
 auto r=from_chars(s.data(),end,v);
 if(r.ec!=errc{}||r.ptr!=end)throw runtime_error("bad decimal");
 return v;
}
struct Monitor {
 mutex gate;
 Engine engine;
 atomic<long> seen[3]{};
 long count[3]{};
 FILE* log=nullptr;
 void submit(Quote q,long received){
  lock_guard lock(gate);
  q.t=now_us();
  if(!valid_quote(q)||q.t-received>50000)throw runtime_error("invalid or delayed BBO");
  if(log && fprintf(log,"%ld %d %.17g %.17g %.17g %.17g\n",q.t,q.venue,q.b,q.a,q.x,q.y)<0)
   throw runtime_error("capture failed");
  engine.update(q);
  ++count[q.venue];
  seen[q.venue]=q.t;
 }
};
void feed(Monitor& m,int i)try{
 auto v=venues[i];
 net::io_context io;
 ssl::context ctx(ssl::context::tls_client);
 ctx.set_default_verify_paths();
 ctx.set_verify_mode(ssl::verify_peer);
 ctx.set_verify_callback(ssl::host_name_verification(v.host));
 beast::websocket::stream<ssl::stream<Tcp::socket>> ws(io,ctx);
 if(!SSL_set_tlsext_host_name(ws.next_layer().native_handle(),v.host))throw runtime_error("SNI");
 Tcp::resolver resolver(io);
 auto& sock=beast::get_lowest_layer(ws);
 net::connect(sock,resolver.resolve(v.host,v.port));
 sock.set_option(Tcp::no_delay(true));
 ws.next_layer().handshake(ssl::stream_base::client);
 ws.read_message_max(65536);
 ws.handshake(string(v.host)+":"+v.port,v.path);
 if(*v.sub)ws.write(net::buffer(string_view(v.sub)));
 beast::flat_buffer buf;
 long previous=0;
 for(;;){
  buf.consume(buf.size());
  ws.read(buf);
  long received=now_us();
  auto p=static_cast<const char*>(buf.data().data());
  const auto d=Json::parse(p,p+buf.size());
  if(d.contains("error")||!d.value("success",true)||d.value("channel","")=="error")
   throw runtime_error("subscription rejected");
  if(i==0){
   if(d.at("s")!="BTCUSDT")throw runtime_error("symbol");
   long id=d.at("u");
   if(id<=previous)throw runtime_error("update order");
   previous=id;
   m.submit({0,i,number(d.at("b")),number(d.at("a")),number(d.at("B")),number(d.at("A"))},received);
  }else if(i==1 && d.value("channel","")=="ticker"){
   auto& q=d.at("data").at(0);
   if(q.at("symbol")!="BTC/USD")throw runtime_error("symbol");
   m.submit({0,i,number(q.at("bid")),number(q.at("ask")),number(q.at("bid_qty")),number(q.at("ask_qty"))},received);
  }else if(i==2 && d.value("channel","")=="bbo"){
   auto& q=d.at("data");
   long t=q.at("time");
   if(q.at("coin")!="BTC"||t<previous)throw runtime_error("symbol or time");
   previous=t;
   auto& b=q.at("bbo").at(0);
   auto& a=q.at("bbo").at(1);
   m.submit({0,i,number(b.at("px")),number(a.at("px")),number(b.at("sz")),number(a.at("sz"))},received);
  }
 }
}catch(const exception& ex){
 fprintf(stderr,"venue %d stopped: %s\n",i,ex.what());
 _Exit(2);
}
int main(int argc,char** argv){
 if(argc>2)return 1;
 Monitor m;
 if(argc==2 && !(m.log=fopen(argv[1],"wx"))){perror("capture");return 1;}
 long start=now_us();
 for(int i=0;i<3;i++)thread(feed,ref(m),i).detach();
 for(int ticks=1;;ticks++){
  this_thread::sleep_for(chrono::milliseconds(100));
  for(auto& last:m.seen){
   long t=last.load();
   if(now_us()-(t?t:start)>15000000){fprintf(stderr,"feed timeout\n");_Exit(3);}
  }
  if(ticks%10==0){
   lock_guard lock(m.gate);
   if(m.log && fflush(m.log))_Exit(4);
   cerr<<"counts "<<m.count[0]<<' '<<m.count[1]<<' '<<m.count[2]<<" eligible "<<m.engine.valid<<'\n';
  }
 }
}
