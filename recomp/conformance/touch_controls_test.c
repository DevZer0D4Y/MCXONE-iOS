#include "touch_controls.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const float sizes[][2]={{568,300},{632,300},{700,354},{756,354},{844,369},{1024,724},{1194,748},{1366,1000}};
    unsigned cases=0;
    for(unsigned size=0;size<sizeof sizes/sizeof *sizes;++size)
    for(int play=0;play<2;++play)for(int fill=0;fill<2;++fill){
        float w=sizes[size][0],h=sizes[size][1];TcLayout l=tc_layout(w,h,play,fill);
        assert(l.count>0&&l.count<=TC_MAX_BUTTONS);
        uint32_t bits=0;int triggers=0,mode=0,zoom=0;
        for(unsigned i=0;i<l.count;++i){const TcButton *b=l.buttons+i;
            assert(b->x-b->w/2>=0&&b->y-b->h/2>=0);
            assert(b->x+b->w/2<=w&&b->y+b->h/2<=h);
            assert(b->w>=44&&b->h>=44);
            assert(tc_hit(&l,b->x,b->y)==(int)i);
            if(play)assert(b->x+b->w/2<=w*.3f||b->x-b->w/2>=w*.7f||b->y+b->h/2<=h*.72f);
            bits|=b->bit;if(b->axis>=0){assert(b->axis==4||b->axis==5);triggers|=1<<(b->axis-4);}
            mode+=b->action==TC_MODE;zoom+=b->action==TC_ZOOM;
            for(unsigned j=0;j<i;++j){const TcButton *a=l.buttons+j;
                if(!(fabsf(a->x-b->x)>=(a->w+b->w)/2||fabsf(a->y-b->y)>=(a->h+b->h)/2))
                    fprintf(stderr,"Overlap %s/%s at %.0fx%.0f mode%d\n",a->label,b->label,w,h,play);
                assert(fabsf(a->x-b->x)>=(a->w+b->w)/2||fabsf(a->y-b->y)>=(a->h+b->h)/2);
            }
        }
        assert(mode==1&&zoom==1&&triggers==3);
        uint32_t required=(1u<<2)|(1u<<3)|(15u<<4)|(15u<<12);
        assert((bits&required)==required);
        for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
            float axes[6]={0};float px=l.pad_x+x*l.unit,py=l.pad_y+y*l.unit;
            assert(tc_hit(&l,px,py)==TC_PAD);
            uint32_t b=tc_pad(&l,px,py,play,axes);
            if(play){assert(!b&&axes[0]*x>=0&&axes[1]*-y>=0);
                assert(axes[0]*axes[0]+axes[1]*axes[1]<=1.000001f);}
            else{assert(!axes[0]&&!axes[1]);
                uint32_t expected=(x<0?1u<<10:x>0?1u<<11:0)|(y<0?1u<<8:y>0?1u<<9:0);
                assert(b==expected);}
            ++cases;
        }
        assert(tc_hit(&l,w/2,h/2)==TC_LOOK);
    }
    printf("%u touch pad/layout cases passed across phone/tablet sizes and both modes\n",cases);
    return 0;
}
