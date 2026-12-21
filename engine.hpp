#pragma once
#include <atomic>
#include <cmath>
#include <iostream>
#include <thread>
#include <time.h>
using namespace std;
struct Quote {
 long t; int venue;
 double b,a,x,y;
 double mid() const {return (a+b)*.5;}
 double micro() const {return b+(a-b)*x/(x+y);}
};
inline bool valid_quote(const Quote& q){
 return q.t>0 && q.t<9000000000000000000L && unsigned(q.venue)<3 &&
  0<q.b && q.b<q.a && q.a<1e9 && q.x>0 && q.y>0 && q.x+q.y<1e12;
}
struct Engine {
 Quote book[3]{};
 long start=-1,last=0,due=0,next=0,events=0,valid=0;
 double sent_fair=0;
 double basis[2]{},cash=0,fair=0,limit=0;
 int pos=0,pending=0,fills=0;
 bool halted=false;
 bool paper=false;
 void reset(){start=-1;pending=0;}
 double equity() const {
  const auto& h=book[2];
  double px=pos>0?h.b:h.a;
  return cash+.001*px*(pos-abs(pos)*.0005);
 }
 void risk(){
  if(equity()<=-10){halted=true;reset();}
 }
 void update(Quote q){
  if(book[q.venue].t && q.t-book[q.venue].t>5000000)reset();
  events++;
  book[q.venue]=q;
  auto h=book[2];
  risk();
  if(halted){reset();return;}
  for(auto s:book)
   if(!s.t||q.t-s.t>5000000||s.a-s.b>s.b*.002){reset();return;}
  for(auto s:book)if(q.t-s.t>500000){pending=0;last=q.t;return;}
  double m=h.mid();
  if(pending && q.t-due>20000)pending=0;
  if(pending && q.venue==2 && q.t>=due){
   int d=pending;
   pending=0;
   double px=d>0?h.a:h.b;
   if(q.t-due<=20000 && d*(px-limit)<=0 && (d>0?h.y:h.x)>=.001){
    cash-=.001*px*(d+.0005);
    pos+=d; fills++;risk();
    cout<<q.t<<','<<d<<','<<px<<','<<pos<<','<<sent_fair<<','<<equity()<<endl;
    if(halted)return;
   }
  }
  if(start<0){
   start=last=q.t;
   for(int i=0;i<2;i++)basis[i]=m-book[i].mid();
  }
  double alpha=-expm1(-(q.t-last)/30000000.);
  last=q.t;
  double ref[2];
  for(int i=0;i<2;i++){
   basis[i]+=alpha*(m-book[i].mid()-basis[i]);
   ref[i]=book[i].micro()+basis[i];
  }
  if(q.t-start<5000000||abs(ref[0]-ref[1])>.0005*m){pending=0;return;}
  valid++;
  fair=.4*(ref[0]+ref[1])+.2*h.micro();
  if(!paper||pending||q.t<next)return;
  double reservation=fair-pos*.0001*m;
  int d=reservation>h.a+.0012*m?1:reservation<h.b-.0012*m?-1:0;
  if(d && abs(pos+d)<=3 && abs(pos+d)*.001*h.a<=500 && (d>0?h.y:h.x)>=.001){
   sent_fair=fair;pending=d;limit=d>0?h.a:h.b;
   due=q.t+5000;next=q.t+100000;
  }
 }
};
