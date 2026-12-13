/* cc -std=c99 -Isrc tests/test_xr_console.c -lm -o test-console && ./test-console */
#include "xr_console_art.h"
#include <assert.h>
#include <stdlib.h>

typedef struct {
    int16_t x, y, z, key, u, v;
    uint8_t r, g, b, surface;
} dash_vertex;
#include "xr_dashboard_mesh.h"
#include "xr_gloves.h"
#include "xr_gloves_mesh.h"

/* The exported positions, printed labels and touch rectangles must agree
 * even when the Blender layout is edited independently of the game. */
static void check_mesh(const con_display *d)
{
    unsigned seen[CON_ROW1]={0};
    size_t count=sizeof dash_vertices / sizeof *dash_vertices;
    for (size_t j=0;j<sizeof dash_indices / sizeof *dash_indices;j++)
        assert(dash_indices[j] < count);
    for (size_t j=0;j<count;j++) {
        dash_vertex v=dash_vertices[j];
        assert(v.x>=dash_bounds[0][0] && v.x<=dash_bounds[1][0]);
        assert(v.y>=dash_bounds[0][1] && v.y<=dash_bounds[1][1]);
        assert(v.z>=dash_bounds[0][2] && v.z<=dash_bounds[1][2]);
        if (v.key<=0 || !v.surface) continue;
        assert(v.key<CON_ROW1);
        int panel=v.key<=CON_GOALS?CON_LEFT:v.key<=CON_EJECT?CON_MIDDLE:CON_RIGHT;
        con_vec m=con_mounts[panel].p;
        con_vec p=con_local(panel,(con_vec){v.x*.0001f-m.x,v.y*.0001f-m.y,v.z*.0001f-m.z});
        assert(fabsf(p.z-con_surface(v.key))<.0001f);
        float u=v.u/8.f-panel*CON_W, y=v.v/8.f;
        assert(fabsf(u-(.5f+p.x/CON_WIDTH)*CON_W)<.2f);
        assert(fabsf(y-(.5f-p.y/CON_HEIGHT)*CON_H)<.2f);
        con_rect box=con_box(panel,v.key-con_key(panel,0,d),d);
        assert(u>=box.x && u<=box.x+box.w && y>=box.y && y<=box.y+box.h);
        seen[v.key]++;
    }
    for (int k=1;k<CON_ROW1;k++) assert(seen[k]>=4);
}

static con_vec world(int i, float x, float y, float z)
{
    con_mount m = con_mounts[i];
    float sy = sinf(m.yaw), cy = cosf(m.yaw), st = sinf(m.tilt), ct = cosf(m.tilt);
    float w = z*ct-y*st;
    return (con_vec){x*cy+w*sy,y*ct+z*st,w*cy-x*sy};
}

static void check_hands(const con_display *d)
{
    con_control s={0};
    glove_pose hand={0};
    assert(!glove_place(hand,0,glove_cuffs[0],&s,false,0).visible);
    assert(glove_curl((con_vec){0},false)==1);
    assert(glove_curl((con_vec){0},true)==0);
    bool pad=false;
    size_t n=sizeof glove_indices/sizeof *glove_indices;
    assert(GLOVE_RIGHT_START%3==0 && GLOVE_RIGHT_START<n && n%3==0);
    for (size_t i=0;i<n;i++) {
        assert(glove_indices[i]<sizeof glove_vertices/sizeof *glove_vertices);
        dash_vertex v=glove_vertices[glove_indices[i]];
        if (i>=GLOVE_RIGHT_START && v.x==0 && v.y==1000 && v.z==0 && !v.surface) {
            pad=true;
            assert(v.u<0);
        }
    }
    assert(pad);
    for (int panel=0;panel<3;panel++) {
        hand.tracked=true;
        hand.forward=world(panel,0,0,-1);
        hand.right=world(panel,1,0,0);
        hand.up=world(panel,0,1,0);
        for (int i=0;i<con_count(panel,d);i++) {
            con_rect r=con_box(panel,i,d);
            con_action k=con_key(panel,i,d);
            con_vec center=world(panel,((r.x+r.w*.5f)/CON_W-.5f)*CON_WIDTH,
                                (.5f-(r.y+r.h*.5f)/CON_H)*CON_HEIGHT,con_surface(k));
            center=glove_add(center,con_mounts[panel].p,1);
            hand.origin=glove_add(center,hand.forward,.007f-CON_TIP);
            s.hit=con_pick(d,hand.origin,hand.forward,false);
            assert(s.hit.key==k);
            s.active=k;
            glove_draw g=glove_place(hand,1,glove_cuffs[1],&s,false,.0045f);
            assert(g.visible && g.curl==0);
            con_vec p={g.palm[0][3],g.palm[1][3],g.palm[2][3]};
            /* The Mission Menu touch area is glass and has no moving cap. */
            float travel=k==CON_MISSION ? 0.f : .0045f;
            con_vec delta=glove_add(glove_add(p,hand.forward,CON_TIP-travel),center,-1);
            assert(fabsf(delta.x)+fabsf(delta.y)+fabsf(delta.z)<.00001f);
            for (int j=0;j<3;j++) for (int a=0;a<4;a++) assert(isfinite(g.sleeve[j][a]));
            g=glove_place(hand,1,glove_cuffs[1],&s,true,.0045f);
            assert(g.palm[0][3]==hand.origin.x && g.palm[1][3]==hand.origin.y && g.palm[2][3]==hand.origin.z);
        }
    }
}


static con_hit touch(const con_display *d, int panel, int i, float gap, bool ray)
{
    con_rect r = con_box(panel,i,d);
    con_vec v = world(panel,0,0,-1);
    con_vec a = world(panel,((r.x+r.w*.5f)/CON_W-.5f)*CON_WIDTH,
                     (.5f-(r.y+r.h*.5f)/CON_H)*CON_HEIGHT,.1f+gap+con_surface(con_key(panel,i,d)));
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
    assert(h.key==key && fabsf(h.gap+.001f)<.00001f);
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
    check_mesh(&d);
    check_hands(&d);
    con_display busy={0};
    for (int i=0;i<CON_BLIPS+10;i++) con_plot(&busy,0,0,CON_NEUTRAL,false);
    con_plot(&busy,3,0,CON_WAYPOINT,true);
    assert(busy.count==CON_BLIPS && busy.contacts==CON_BLIPS-1);
    assert(busy.blips[CON_BLIPS-1].selected && busy.blips[CON_BLIPS-1].x==57);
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
    con_display close={0};
    con_plot(&close,.001f,0,CON_FRIEND,false);
    con_plot(&close,0,.002f,CON_FOE,false);
    assert(close.blips[0].x==15 && close.blips[1].y==-15);
    d.radar=true;
    con_plot(&d, .45f,.45f,CON_FOE,true);
    con_plot(&d,-.52f,.24f,CON_FRIEND,false);
    con_plot(&d,.36f,-.57f,CON_NEUTRAL,false);
    con_plot(&d,-1,2,CON_WAYPOINT,false);
    assert(d.count==4 && d.contacts==3 && d.blips[0].x==30 && d.blips[0].y==-30);
    assert(d.blips[3].x==-25 && d.blips[3].y==-51);
    static uint32_t pixels[CON_STRIDE * CON_H];
    con_picture view={.display=d,.panel=0,.x=211,.y=228,.hover=CON_MAP};
    for(int i=0;i<3;i++) con_draw((con_canvas){pixels+i*CON_W},i,&view);
    for(int i=0;i<CON_STRIDE*CON_H;i++) assert((pixels[i]>>24)==255);
    con_picture corner=view;
    corner.x=2; corner.y=2;
    con_draw((con_canvas){pixels},CON_LEFT,&corner);
    assert(pixels[CON_STRIDE+1]==0xffffffffu);
    con_draw((con_canvas){pixels},CON_LEFT,&view);
    if (argc==2) {
        FILE *file=fopen(argv[1],"wb");
        assert(file && fwrite(pixels,1,sizeof pixels,file)==sizeof pixels);
        fclose(file);
    }
}
