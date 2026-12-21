#include "flow.hpp"
#include <sstream>
int main(){
 Engine e;
 Flow f;
 long prev=0,next=0;
 cout.precision(17);
 string row;
 while(getline(cin,row)){
  istringstream s(row);
  Quote q{};
  if(!(s>>q.t>>q.venue>>q.b>>q.a>>q.x>>q.y)||!(s>>ws).eof()||
     !valid_quote(q)||q.t<prev)return 1;
  prev=q.t;
  f.add(q);
  auto n=e.valid;
  e.update(q);
  if(n==e.valid||q.t<next)continue;
  next=q.t+250000;
  auto h=e.book[2];
  cout<<q.t<<' '<<h.mid()<<' '<<e.fair;
  for(double x:f.features(q.t))cout<<' '<<x;
  cout<<'\n';
 }
 return !prev||cin.bad();
}
