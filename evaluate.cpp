#include "engine.hpp"
#include <algorithm>
#include <deque>
#include <vector>
#include <chrono>
struct Forecast {long t; double mid,fair;};
int main(){
 Engine e;
 deque<Forecast> pending;
 vector<long> ns;
 long n=0, next=0;
 double loss=0,base=0;
 Quote q{};
 while(cin>>q.t>>q.venue>>q.b>>q.a>>q.x>>q.y){
  if(!valid_quote(q))return 1;
  auto before=e.valid;
  auto start=chrono::steady_clock::now();
  e.update(q);
  auto end=chrono::steady_clock::now();
  ns.push_back(chrono::duration_cast<chrono::nanoseconds>(end-start).count());
  if(q.venue==2){
   while(!pending.empty() && pending.front().t<=q.t){
    auto f=pending.front();pending.pop_front();
    if(q.t-f.t>100000)continue;
    n++;
    loss+=10000*abs(f.fair-q.mid())/f.mid;
    base+=10000*abs(f.mid-q.mid())/f.mid;
   }
  }
  if(e.valid>before && q.t>=next){
   pending.push_back({q.t+250000,e.book[2].mid(),e.fair});
   next=q.t+250000;
  }
 }
 if(ns.empty()||!cin.eof())return 1;
 sort(ns.begin(),ns.end());
 cerr<<"updates="<<ns.size()<<" p50_ns="<<ns[ns.size()/2]<<" p99_ns="<<ns[ns.size()*99/100]
     <<" samples="<<n;
 if(n)cerr<<" fair_mae_bp="<<loss/n<<" mid_mae_bp="<<base/n;
 cerr<<'\n';
}
