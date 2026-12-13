/* cc -std=c99 -Isrc tests/test_xr_sight.c -lm -o test-sight && ./test-sight */
#include "xr_sight.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    const float f[]={-1.4f,1.2f,-1.1f,1.3f}, q[]={0,0,0,1};
    const float left[]={.2f-.032f,.04f,0}, right[]={.2f+.032f,.04f,0};
    float a[2],b[2],last=1;
    const float metres[]={20,100,800,1500};
    for (int n=0;n<4;n++) {
        const float d=metres[n];
        const xr_sight s=xr_sight_make(0,0,d*100,0), z=xr_sight_make(0,0,d*100,1);
        assert(s.diameter/d<last && s.diameter/d>=.020f);
        assert(z.diameter<s.diameter && z.point[2]==s.point[2]);
        last=s.diameter/d;
        assert(xr_sight_project(&s,left,q,f,0,0,a));
        assert(xr_sight_project(&s,right,q,f,0,0,b));
        const float disparity=(a[0]-b[0])*(f[1]-f[0])*.5f;
        const float lean=((a[0]+b[0])*(f[1]-f[0])*.5f+f[0]+f[1])*.5f;
        assert(fabsf(.064f/disparity-d)<.001f*d);
        assert(fabsf(lean+.2f/d)<.000001f);
        printf("%.0f m, stereo %.6f, lateral %.6f\n",d,disparity,lean);
    }
    const float roll[]={0,0,.70710678f,.70710678f};
    xr_sight s=xr_sight_make(0,0,0,0);
    assert(s.point[2]==-1500.f);
    assert(xr_sight_project(&s,left,roll,f,0,0,a));
    assert(xr_sight_project(&s,left,roll,f,.5f,0,b));
    assert(fabsf(a[0]-b[0])<.000001f && b[1]<a[1]);
    s=xr_sight_make(180,0,1000,0);
    assert(!xr_sight_project(&s,left,q,f,0,0,a));
    return 0;
}
