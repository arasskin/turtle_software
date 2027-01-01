#include "drawdo_ui_text_geometry.h"
#include <assert.h>
#include <math.h>
#include <string.h>

static void checkGeometry(float scale) {
  const char *s = "Hello café 👩🏽‍💻 world";
  DrawdoUiTextLayout line = {s,strlen(s),16,scale,400,0};
  DrawdoUiTextHit hit;
  DrawdoUiRect start,end,rects[8];
  assert(drawdo_ui_get_text_hit(&line,10,7,&hit) && !hit.word.start && hit.word.end==5);
  assert(hit.paragraph.end==line.length);
  assert(drawdo_ui_get_text_hit(&line,-10,7,&hit) && !hit.offset);
  assert(drawdo_ui_get_text_hit(&line,399,7,&hit) && hit.offset==line.length);
  unsigned a=strlen("Hello café "), b=strlen("Hello café 👩🏽‍💻");
  assert(drawdo_ui_get_text_caret(&line,a,&start) && drawdo_ui_get_text_caret(&line,b,&end));
  assert(start.x<end.x && start.w==1/scale);
  assert(drawdo_ui_get_text_rects(&line,a,b,rects,8)==1);
  assert(fabs(rects[0].x-start.x)<1 && fabs(rects[0].w-(end.x-start.x))<1);
  for (float x=start.x;x<=end.x;x+=.5f) {
    assert(drawdo_ui_get_text_hit(&line,x,7,&hit));
    assert(hit.offset==a || hit.offset==b);
  }
  assert(drawdo_ui_get_text_rects(&line,b,a,rects,8)==0);
  line.width=70;
  line.height=200;
  unsigned count=drawdo_ui_get_text_rects(&line,0,line.length,NULL,0);
  assert(count>=2 && count<=8 && count==drawdo_ui_get_text_rects(&line,0,line.length,rects,8));
  assert(rects[0].y<rects[1].y);
  assert(drawdo_ui_get_text_hit(&line,2,rects[1].y+5,&hit) && hit.offset>=5);
  assert(drawdo_ui_get_text_caret(&line,line.length,&end) && end.y>=rects[1].y);
  line.length=0;
  assert(!drawdo_ui_get_text_hit(&line,0,0,&hit));
}

int main(void) {
  checkGeometry(1);
  checkGeometry(2);
  return 0;
}
