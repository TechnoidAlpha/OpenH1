/* stick_dead_zone.inc: STICK TEST (-2), its fallbacks, the other values
kept, and the Stick Test's suggestion (test_stick_dead_zone.py) */
#include "harness.h"
#include "constants.inc"
#include "under_test.inc"
int main(int argc,char **argv){CHECK(argc==2,"case");char const *case_name=argv[1];
 CASE("tested") {CHECK(stick_dead_zone_resolve(-2,10,0)==10,"left tested");CHECK(stick_dead_zone_resolve(-2,0,1)==0,"a tested 0 lost");CHECK(stick_dead_zone_resolve(-2,50,1)==50,"right tested");}
 else CASE("untested") {CHECK(stick_dead_zone_resolve(-2,-1,0)==24,"left fallback 24");CHECK(stick_dead_zone_resolve(-2,-1,1)==27,"right fallback 27");CHECK(stick_dead_zone_resolve(-2,51,0)==24,"out of range tested taken");}
 else CASE("retail") {CHECK(stick_dead_zone_resolve(-1,15,0)==-1,"the game's own not kept");CHECK(stick_dead_zone_resolve(20,15,1)==20,"a percent not kept");CHECK(stick_dead_zone_resolve(0,15,1)==0,"0 not kept");}
 else CASE("suggestion") {CHECK(stick_dead_zone_suggestion(0)==5,"no drift");CHECK(stick_dead_zone_suggestion(1310)==5,"4 percent");CHECK(stick_dead_zone_suggestion(1639)==10,"5 percent drift not above");CHECK(stick_dead_zone_suggestion(9830)==30,"just under 30 percent");CHECK(stick_dead_zone_suggestion(9831)==35,"30 percent drift");CHECK(stick_dead_zone_suggestion(32767)==STICK_DEAD_ZONE_MAXIMUM,"capped");CHECK(stick_dead_zone_suggestion(-5)==5,"negative");}
 else return 2;return 0;
}
