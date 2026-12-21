#pragma once
#include "engine.hpp"
#include <array>
#include <algorithm>
struct Flow {
 Quote last[3]{};
 double pressure[3]{},move[3]{};
 void add(const Quote& q){
  int i=q.venue;
  auto p=last[i];
  last[i]=q;
  if(!p.t || q.t-p.t>500000){
   pressure[i]=move[i]=0;
   return;
  }
  // Signed additions/removals at the best prices, normalized by displayed size.
  double bid=(q.b>=p.b?q.x:0)-(q.b<=p.b?p.x:0);
  double ask=(q.a<=p.a?q.y:0)-(q.a>=p.a?p.y:0);
  double decay=exp((p.t-q.t)/100000.);
  pressure[i]=pressure[i]*decay+(bid-ask)/(q.x+q.y+p.x+p.y);
  move[i]=move[i]*decay+10000*(q.mid()-p.mid())/p.mid();
 }
 array<double,9> features(long t)const{
  array<double,9> x{};
  for(int i=0;i<3;i++){
   auto q=last[i];
   if(!q.t||q.t>t||t-q.t>500000)throw logic_error("stale input");
   double decay=exp((q.t-t)/100000.);
   x[i*3]=(q.x-q.y)/(q.x+q.y);
   x[i*3+1]=clamp(pressure[i]*decay,-2.,2.);
   x[i*3+2]=clamp(move[i]*decay,-5.,5.);
  }
  return x;
 }
};
