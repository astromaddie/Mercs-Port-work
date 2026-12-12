/* cc -std=c99 -Isrc tests/test_xr_console.c -lm -o test-console && ./test-console */
#include "xr_console_art.h"
#include <assert.h>
#include <stdlib.h>

static con_vec world(int i, float x, float y, float z)
{
    con_mount m = con_mounts[i];
    float sy = sinf(m.yaw), cy = cosf(m.yaw), st = sinf(m.tilt), ct = cosf(m.tilt);
    float w = z*ct-y*st;
    return (con_vec){x*cy+w*sy,y*ct+z*st,w*cy-x*sy};
}

static con_hit touch(const con_display *d, int panel, int i, float gap, bool ray)
{
    con_rect r = con_box(panel,i,d);
    con_vec v = world(panel,0,0,-1);
    con_vec a = world(panel,((r.x+r.w*.5f)/CON_W-.5f)*CON_WIDTH,
                     (.5f-(r.y+r.h*.5f)/CON_H)*CON_HEIGHT,.1f+gap);
    con_vec p = con_mounts[panel].p;
    a.x+=p.x; a.y+=p.y; a.z+=p.z;
    return con_pick(d,a,v,ray);
}

static void press_test(con_display *d, int panel, int i, int hz)
{
    con_action key=con_key(panel,i,d);
    con_hit h=touch(d,panel,i,.17f,true);
    assert(h.panel==panel && h.key==key);
    con_control s={0};
    int fires=0;
    float dt=1.f/hz;
    for(int n=0;n<hz*2;++n) {
        con_action k=con_step(&s,h,true,true,n==0,dt);
        if(k) {
            assert(k==key && n+1 >= hz*con_delay(key)-.01f);
            ++fires;
        }
    }
    assert(fires==1);
    con_step(&s,h,true,false,false,dt);
    s=(con_control){0};
    h=touch(d,panel,i,-.001f,false);
    assert(h.key==key);
    assert(!con_step(&s,h,false,false,false,dt)); /* Appearing behind a key isn't a tap. */
    assert(!con_step(&s,touch(d,panel,i,.035f,false),false,false,false,dt));
    fires=0;
    for(int n=0;n<hz*2;++n)
        if(con_step(&s,h,false,false,false,dt)) ++fires;
    assert(fires==1);
}

int main(int argc, char **argv)
{
    con_display d={.page=-1,.heading=246,.nav=2,.distance=1840,.range=2000,
        .bearing=27,.heat=63,.group=0,.linked=true,.weapon={"ER Laser","PPC","LRM 10","Gauss"}};
    for(int hz=60;hz<=120;hz+=30) {
        for(int p=0;p<CON_PANELS;++p)
            for(int i=0;i<con_count(p,&d);++i) press_test(&d,p,i,hz);
        for(int n=0;n<=9;n++) {
            con_display m={.page=1,.rows=n};
            for(int i=0;i<=n;i++) press_test(&m,CON_MIDDLE,i,hz);
        }
        con_control s={0};
        for(int i=0;i<2*hz;i++) {
            con_hit h=touch(&d,1,i<hz?4:3,.16f,true);
            assert(!con_step(&s,h,true,true,i==0,1.f/hz)); /* slide off Eject */
        }
        printf("%d Hz passed\n",hz);
    }
    static uint32_t pixels[CON_STRIDE * CON_H];
    con_picture view={.display=d,.panel=0,.x=211,.y=228,.hover=CON_MAP};
    for(int i=0;i<3;i++) con_draw((con_canvas){pixels+i*CON_W},i,&view);
    for(int i=0;i<CON_STRIDE*CON_H;i++) assert((pixels[i]>>24)==255);
    if (argc==2) {
        FILE *file=fopen(argv[1],"wb");
        assert(file && fwrite(pixels,1,sizeof pixels,file)==sizeof pixels);
        fclose(file);
    }
}
