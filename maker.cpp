#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <set>
#include <vector>
using namespace std;
void check(bool ok){if(!ok)throw runtime_error("invalid data");}
struct Level {double px=0,sz=0;};
Level readLevel(istream& in){
 Level x;
 check(bool(in>>x.px>>x.sz)&&x.px>0&&x.px<1e9&&x.sz>0&&x.sz<1e8);
 return x;
}
struct Order {
 double px=0,ahead=0,left=0;
 long active=0,cancel=0,id=0;
};
struct Maker {
 static constexpr double lot=.001;
 long t=0,book=0,spot=0,stamp=0,hedgeDue=0;
 int quotes=0,fills=0,hedges=0,books=0,trades=0,blocked=0;
 double pos=0,hedged=0,cash=0,basis=0;
 bool stress=false,halt=false,journal=false;
 void emit(const char* event,long id,double qty,double price){
  if(!journal)return;
  cerr.precision(15);
  cerr<<t<<" "<<event<<" "<<id<<" "<<qty<<" "<<price<<"\n";
  check(bool(cerr));
 }
 void cancel(Order& o){
  o.cancel=t+10000;
  emit("CANCEL",o.id,0,o.px);
 }
 array<Level,2> ref{},top{};
 array<Order,2> orders{};
 set<long> ids;
 bool fresh()const{return spot&&book&&t-spot<=500000&&t-book<=1000000;}
 double equity()const{
  auto close=[](double p,auto& b,double fee){
   return (p-abs(p)*fee)*b[p<0].px;
  };
  return cash+close(pos,top,.00045)+close(hedged,ref,.001);
 }
 void advance(){
  if(hedgeDue&&t-hedgeDue>500000)halt=true;
  if(equity()<=-10||abs(pos)>.003000001||filesystem::exists("STOP"))halt=true;
  for(auto& o:orders){
   if(o.cancel&&o.cancel<=t){emit("CANCELED",o.id,o.left,o.px);o={};}
   if(o.left&&!o.cancel&&(!fresh()||halt))cancel(o);
  }
 }
 void ticker(istream& in){
  double b,a,x,y;
  check(bool(in>>b>>a>>x>>y)&&b>0&&a>b&&a<1e9&&x>0&&y>0&&x+y<1e8);
  ref={Level{b,x},Level{a,y}};spot=t;
  if(!hedgeDue||t<hedgeDue)return;
  double delta=-pos-hedged;
  auto& q=ref[delta>0];
  if(abs(delta)>q.sz||t-hedgeDue>500000){halt=true;return;}
  emit("HEDGE",hedges+1,delta,q.px);
  cash-=(delta+abs(delta)*.001)*q.px;
  hedged+=delta;hedgeDue=0;++hedges;
 }
 void depth(istream& in){
  long time;
  check(bool(in>>time)&&time>0&&time>=stamp);
  stamp=time;book=t;books++;
  double mass[2]{};
  for(int i=0;i<2;i++){
   int n;check(bool(in>>n)&&n>0&&n<=100);
   double last=0;
   for(int j=0;j<n;j++){
    auto l=readLevel(in);
    if(!j)top[i]=l;
    else check(i?l.px>last:l.px<last);
    mass[i]+=l.sz/(1+j);
    last=l.px;
   }
  }
  check(top[0].px<top[1].px);
  advance();
  if(!fresh()||halt)return;
  double mid=(top[0].px+top[1].px)/2;
  double spread=top[1].px-top[0].px;
  double diff=mid-(ref[0].px+ref[1].px)/2;
  if(!quotes&&books<3)basis=diff;
  basis+=.05*(diff-basis);
  double imbalance=(mass[0]-mass[1])/(mass[0]+mass[1]);
  double fair=mid+clamp(basis-diff,-spread,spread)+.5*spread*imbalance-pos/lot*mid*.0001;
  for(int i=0;i<2;i++){
   int d=i?-1:1;
   auto& o=orders[i];
   double edge=d*(fair-top[i].px)/mid*10000;
   // Maker entry, spot hedge, taker unwind on both venues and a buffer.
   bool allow=(stress||edge>27)&&abs(pos+d*lot)<=.003000001&&
     abs(pos+d*lot)*mid<=500&&!hedgeDue;
   if(!allow)blocked++;
   if(o.left){
    if(!o.cancel&&(!allow||o.px!=top[i].px))cancel(o);
   }else if(allow){
    o={top[i].px,top[i].sz,lot,t+10000,0,quotes+1};
    emit("NEW",o.id,d*lot,o.px);
    quotes++;
   }
  }
 }
 void trade(istream& in){
  long time,id;char side;
  check(bool(in>>time>>side)&&(side=='A'||side=='B'));
  auto q=readLevel(in);
  check(bool(in>>id)&&id>0&&ids.insert(id).second&&time>stamp&&stamp>0);
  trades++;
  int i=side=='B',d=i?-1:1;
  auto& o=orders[i];
  if(!o.left||t<o.active||d*(q.px-o.px)>0)return;
  if(q.px!=o.px)o.ahead=0;
  double taken=min(o.ahead,q.sz);
  o.ahead-=taken;
  double fill=min(o.left,q.sz-taken);
  if(fill<1e-10)return;
  emit("FILL",o.id,d*fill,o.px);
  if(!journal)cerr<<t<<" "<<d<<" "<<o.px<<" "<<fill<<"\n";
  pos+=d*fill;cash-=fill*o.px*(d+.00015);
  o.left-=fill;
  if(o.left<1e-10)o={};
  ++fills;
  if(!hedgeDue)hedgeDue=t+10000;
 }
 void process(string line){
  istringstream in(line);
  long ts;char type;
  check(bool(in>>ts>>type)&&ts>0&&ts>=t&&ts<9000000000000000000L);
  t=ts;advance();
  if(type=='B')ticker(in);
  else if(type=='L')depth(in);
  else if(type=='T')trade(in);
  else check(false);
  check((in>>ws).eof());
  advance();
 }
};
int main(int argc,char**argv)try{
 Maker m;
 for(int i=1;i<argc;i++){
  if(string(argv[i])=="--stress")m.stress=true;
  else if(string(argv[i])=="--journal")m.journal=true;
  else return 2;
 }
 string row;
 while(getline(cin,row))m.process(row);
 check(m.books&&m.spot&&!cin.bad());
 cout.precision(12);
 cout<<"books="<<m.books<<" trades="<<m.trades<<" quotes="<<m.quotes<<" blocked="<<m.blocked
     <<" fills="<<m.fills<<" hedges="<<m.hedges<<" position="<<m.pos<<" spot="<<m.hedged
     <<" net="<<m.pos+m.hedged<<" equity="<<m.equity()<<" halted="<<m.halt<<" pending="<<bool(m.hedgeDue)<<'\n';
 return m.halt||m.hedgeDue?3:0;
}catch(exception& e){cerr<<e.what()<<'\n';return 1;}
