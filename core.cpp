#include "engine.hpp"
#include <sstream>
#include <cstring>
struct Ring {
 Quote data[65536];
 alignas(64) atomic<unsigned> head{};
 alignas(64) atomic<unsigned> tail{};
 void push(Quote q){
  unsigned h=head.load(memory_order_relaxed);
  while(h-tail.load(memory_order_acquire)==65536)this_thread::yield();
  data[h%65536]=q;
  head.store(h+1,memory_order_release);
 }
 Quote pop(){
  unsigned t=tail.load(memory_order_relaxed);
  while(head.load(memory_order_acquire)==t)this_thread::yield();
  auto q=data[t%65536];
  tail.store(t+1,memory_order_release);
  return q;
 }
} ring;
int main(int argc,char** argv){
 bool live=false,paper=false;
 for(int i=1;i<argc;i++){
  if(!strcmp(argv[i],"--live"))live=true;
  else if(!strcmp(argv[i],"--paper"))paper=true;
  else return 2;
 }
 atomic<bool> fault=false;
 ios::sync_with_stdio(false);cin.tie(nullptr);
 thread consumer([&]{
  Engine e;e.paper=paper;
  cout.precision(12);
  cout<<"us,side,price,position_lots,fair,liquidation_equity_usd\n";
  for(;;){
   Quote q=ring.pop();
   if(q.venue<0)break;
   if(fault)continue;
   if(live){
    timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    long age=ts.tv_sec*1000000+ts.tv_nsec/1000-q.t;
    if(age<0||age>50000){fault=true;continue;}
   }
   e.update(q);
   if(!cout){fault=true;continue;}
  }
  cerr.precision(15);cerr<<"events="<<e.events<<" eligible="<<e.valid<<" fills="<<e.fills<<" lots="<<e.pos<<" halted="<<e.halted<<" equity="<<e.equity()<<'\n';
 });
 long prev=0;int status=0;
 string line;
 while(!fault && getline(cin,line)){
  Quote q{};
  istringstream in(line);
  if(line.size()>256 || !(in>>q.t>>q.venue>>q.b>>q.a>>q.x>>q.y)||
     !(in>>ws).eof() || q.t<prev || !valid_quote(q)){
   cerr<<"invalid input\n";status=1;break;
  }
  prev=q.t;ring.push(q);
 }
 ring.push({0,-1,0,0,0,0});consumer.join();return status||fault||cin.bad()||!prev;
}
