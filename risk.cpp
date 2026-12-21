#include "engine.hpp"
#include <cassert>
int main(){
 Engine e;
 e.paper=true;
 e.cash=-10;
 e.pending=1;
 e.update({1,2,50000,50001,1,1});
 assert(e.halted && !e.pending);
 e.cash=0;
 e.update({2,2,50000,50001,1,1});
 assert(e.halted);
 Engine f;
 f.pos=-1;
 f.book[2]={1,2,49999,50000,1,1};
 assert(abs(f.equity()+50.025)<1e-8);
}
