#include "present_layout.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    const uint32_t sizes[][2] = {{1920,1080},{2532,1170},{2796,1290},
        {2732,2048},{2360,1640},{2048,1536},{1170,2532},{1,1}};
    unsigned checks = 0;
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        float uv[4];
        gfx_present_fill_uv(1920,1080,sizes[i][0],sizes[i][1],uv);
        assert(uv[0] >= 0 && uv[1] >= 0 && uv[2] > 0 && uv[3] > 0);
        assert(uv[0] + uv[2] <= 1.000001f && uv[1] + uv[3] <= 1.000001f);
        assert(fabs(2*uv[0] + uv[2] - 1) < 1e-6);
        assert(fabs(2*uv[1] + uv[3] - 1) < 1e-6);
        assert(uv[2] == 1 || uv[3] == 1);
        /* A source circle must remain circular: equal horizontal/vertical scale. */
        double sx = sizes[i][0] / (1920.0 * uv[2]);
        double sy = sizes[i][1] / (1080.0 * uv[3]);
        assert(fabs(sx / sy - 1) < 1e-6);
        ++checks;
        double vp[4];
        gfx_present_layout(1920,1080,sizes[i][0],sizes[i][1],0,uv,vp);
        assert(uv[0]==0&&uv[1]==0&&uv[2]==1&&uv[3]==1);
        assert(vp[0]>=-.000001&&vp[1]>=-.000001);
        assert(vp[0]+vp[2]<=sizes[i][0]+.000001&&vp[1]+vp[3]<=sizes[i][1]+.000001);
        assert(fabs(vp[2]/vp[3]-1920.0/1080)<1e-6);
        assert(fabs(vp[2]-sizes[i][0])<1e-6||fabs(vp[3]-sizes[i][1])<1e-6);
        ++checks;
        gfx_present_layout(1920,1080,sizes[i][0],sizes[i][1],1,uv,vp);
        assert(vp[0]==0&&vp[1]==0&&vp[2]==sizes[i][0]&&vp[3]==sizes[i][1]);
        ++checks;
    }
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t s[4] = {1920,1080,2532,1170};
        s[i] = 0;
        float uv[4];
        gfx_present_fill_uv(s[0],s[1],s[2],s[3],uv);
        assert(uv[0] == 0 && uv[1] == 0 && uv[2] == 1 && uv[3] == 1);
        ++checks;
    }
    printf("%u presentation aspect/crop checks passed\n",checks);
}
