#ifndef XR_CONSOLE_ART_H
#define XR_CONSOLE_ART_H
#include "xr_console.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A cockpit face is drawn only when its instruments or contact change.
 * Both eyes sample the same GPU texture between updates. */
typedef struct { uint32_t *pixels; } con_canvas;
typedef struct {
    con_display display;
    int panel, x, y, progress;
    con_action hover, down;
} con_picture;

#define C_BLACK 0x091216
#define C_SEAM 0x162328
#define C_FRAME 0x344448
#define C_EDGE 0x63767a
#define C_WHITE 0xe1e6d6
#define C_GREEN 0x86ffb2
#define C_DIM 0x397e63
#define C_GOLD 0xffba4e

static void con_pixel(con_canvas a, int x, int y, unsigned c)
{
    if ((unsigned)x < CON_W && (unsigned)y < CON_H)
        a.pixels[y*CON_STRIDE+x] = 0xff000000u | ((c & 255) << 16) | (c & 0xff00) | (c >> 16);
}
static void con_fill(con_canvas a, int x, int y, int w, int h, unsigned c)
{
    for (int j=y; j<y+h; ++j)
        for (int i=x; i<x+w; ++i) con_pixel(a,i,j,c);
}
static void con_bevel(con_canvas a, con_rect r, unsigned c, unsigned light, unsigned shadow)
{
    for (int i=0; i<r.h; ++i) {
        int j = r.h-1-i, trim = i<5 ? 5-i : j<5 ? 5-j : 0;
        int x = r.x + trim, w = r.w - trim*2;
        con_fill(a,x,r.y+i,w,1,i<3 ? light : j<4 ? shadow : c);
        con_fill(a,x,r.y+i,3,1,light);
        con_fill(a,x+w-3,r.y+i,3,1,shadow);
    }
}
static void con_ring(con_canvas a, int x, int y, int r, unsigned color)
{
    for (int i=-r; i<=r; ++i) {
        int k=(int)roundf(sqrtf((float)(r*r-i*i)));
        con_pixel(a,x+i,y+k,color); con_pixel(a,x+i,y-k,color);
        con_pixel(a,x+k,y+i,color); con_pixel(a,x-k,y+i,color);
    }
}

/* Five columns per glyph. Fixed-width labels keep changing numbers still. */
static void con_text(con_canvas a, int x, int y, int k, const char *str, unsigned color)
{
    static const char symbols[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-+./:%<> ";
    static const uint8_t glyph[][5] = {
        {62,81,73,69,62},{0,66,127,64,0},{98,81,73,73,70},{34,65,73,73,54},{24,20,18,127,16},
        {39,69,69,69,57},{62,73,73,73,50},{1,113,9,5,3},{54,73,73,73,54},{38,73,73,73,62},
        {126,9,9,9,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,65,62},{127,73,73,73,65},
        {127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},{0,65,127,65,0},{32,64,65,63,1},
        {127,8,20,34,65},{127,64,64,64,64},{127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},
        {127,9,9,9,6},{62,65,81,33,94},{127,9,25,41,70},{38,73,73,73,50},{1,1,127,1,1},
        {63,64,64,64,63},{31,32,64,32,31},{127,32,24,32,127},{99,20,8,20,99},{3,4,120,4,3},{97,81,73,69,67},
        {32,84,84,84,120},{127,72,68,68,56},{56,68,68,68,40},{56,68,68,72,127},{56,84,84,84,24},
        {8,126,9,1,2},{12,82,82,82,62},{127,8,4,4,120},{0,68,125,64,0},{32,64,68,61,0},
        {127,16,40,68,0},{0,65,127,64,0},{124,4,24,4,120},{124,8,4,4,120},{56,68,68,68,56},
        {124,20,20,20,8},{8,20,20,24,124},{124,8,4,4,8},{72,84,84,84,36},{4,63,68,64,32},
        {60,64,64,32,124},{28,32,64,32,28},{60,64,48,64,60},{68,40,16,40,68},{12,80,80,80,60},{68,100,84,76,68},
        {8,8,8,8,8},{8,8,62,8,8},{0,96,96,0,0},{64,32,16,8,4},{0,54,54,0,0},
        {67,35,16,100,98},{8,20,34,65,0},{0,65,34,20,8},{0}
    };
    x -= (int)strlen(str)*3*k;
    for (; *str; ++str,x+=6*k) {
        const char *p=strchr(symbols,*str);
        if (!p) continue;
        for (int col=0; col<5; ++col)
            for (int row=0; row<7; ++row)
                if (glyph[p-symbols][col] & (1<<row)) con_fill(a,x+col*k,y+row*k,k,k,color);
    }
}

static void con_scope(con_canvas a, const con_display *d)
{
    for (int r=29;r<=57;r+=14) con_ring(a,111,135,r,C_DIM);
    con_fill(a,51,135,121,1,C_DIM);
    con_fill(a,111,75,1,121,C_DIM);
    // Preserve the independent waypoint when the HUD is hidden or the
    // satellite map draws its navigation markers outside the contact loop.
    if (d->nav>=0) {
        float angle=(d->bearing+(d->map?d->heading:0))*.01745329f;
        float r=fminf(57,15.f+42.f*d->distance/fmaxf(1,d->range));
        con_ring(a,111+(int)lrintf(r*sinf(angle)),135-(int)lrintf(r*cosf(angle)),6,C_GOLD);
    }
    for (int i=0;i<d->count;i++) {
        con_blip b=d->blips[i];
        int x=111+b.x, y=135+b.y;
        con_fill(a,x-4,y-4,9,9,C_BLACK);
        switch (b.kind) {
        case CON_FRIEND:
            con_fill(a,x-2,y-4,5,9,C_GREEN);
            con_fill(a,x-4,y-2,9,5,C_GREEN);
            break;
        case CON_FOE:
            for (int j=0;j<5;j++) con_fill(a,x-j,y-5+j*2,1+2*j,2,0xff6752);
            break;
        case CON_WAYPOINT:
            for (int j=-4;j<=4;j++) {
                int width=4-abs(j);
                con_fill(a,x-width,y+j,2*width+1,1,C_GOLD);
            }
            break;
        default:
            con_fill(a,x-3,y-3,7,7,C_WHITE);
        }
    }
    // The map is north-up, the normal radar faces along the legs.
    float angle=d->map?d->heading*.01745329f:0;
    float ca=cosf(angle), sa=sinf(angle);
    for (int i=-6;i<=6;i++) {
        int y=abs(i)*2-6;
        con_fill(a,110+(int)lrintf(i*ca-y*sa),134+(int)lrintf(i*sa+y*ca),3,3,C_GREEN);
    }
    for (int i=0;i<d->count;i++) {
        con_blip b=d->blips[i];
        if (!b.selected) continue;
        for (int side=-1;side<=1;side+=2) {
            int x=111+b.x+side*8, y=135+b.y;
            con_fill(a,x-1,y-7,2,15,C_WHITE);
            con_fill(a,x-(side>0?4:0),y-7,5,2,C_WHITE);
            con_fill(a,x-(side>0?4:0),y+6,5,2,C_WHITE);
        }
    }
}

static void con_draw(con_canvas a, int panel, const con_picture *pic)
{
    const con_display *d=&pic->display;
    static const char *titles[]={"Navigation","Systems","Fire Control"};
    static const char *names[]={"","Range -","Map","Range +","Nav","Auto","Goals",
        "Status","Comms","Power","Override","Eject","Group 1","Group 2","Group 3","Cycle","Link","Zoom"};
    char str[40];
    for (int y=0;y<CON_H;y++) {
        unsigned shade=(unsigned)((CON_H-y)*16/CON_H);
        con_fill(a,0,y,CON_W,1,0x2c4048+shade*0x010101);
    }
    con_fill(a,35,15,48,25,C_GOLD);
    snprintf(str,sizeof str,"0%d",panel+1);
    con_text(a,59,21,2,str,C_BLACK);
    con_text(a,panel==CON_RIGHT?195:202,18,3,panel==CON_MIDDLE && d->page>=0 ? (d->status ? "Status" : "Command") : titles[panel],C_WHITE);
    if (panel != CON_MIDDLE || d->page<0) {
        int height=panel==CON_MIDDLE ? 60 : 146;
        con_fill(a,30,59,324,height+6,0x09251e);
        for(int i=64;i<59+height;i+=5) con_fill(a,40,i,304,1,0x0b3025);
    }
    if (panel==CON_LEFT) {
        con_scope(a,d);
        if (d->nav>=0) {
            snprintf(str,sizeof str,"NAV %02d",d->nav+1);
            con_text(a,257,77,3,str,C_GREEN);
            snprintf(str,sizeof str,"%d m",d->distance);
        } else {
            con_text(a,257,77,3,"RADAR",C_GREEN);
            if (d->radar) snprintf(str,sizeof str,"%d %s",d->contacts,d->contacts==1?"contact":"contacts");
            else strcpy(str,"Standby");
        }
        con_text(a,257,105,2,str,C_GREEN);
        snprintf(str,sizeof str,"RNG %d m",d->range);
        con_text(a,257,137,2,str,C_GREEN);
        snprintf(str,sizeof str,"HDG %03d",d->heading);
        con_text(a,257,166,2,str,C_GREEN);
    } else if (panel==CON_MIDDLE && d->page<0) {
        for (int i=0;i<20;i++)
            con_fill(a,40+i*9,68,7,18,i*5>=d->heat ? C_FRAME : i<12 ? C_GREEN : i<16 ? C_GOLD : 0xf34b31);
        snprintf(str,sizeof str,"HEAT %03d %s",d->heat,d->shutdown?"OFFLINE":d->startup?"STARTUP":"ONLINE");
        con_text(a,129,94,2,str,d->shutdown ? C_GOLD : C_GREEN);
    } else if (panel==CON_MIDDLE && !d->rows) {
        con_text(a,192,143,3,"No wingmates",C_GOLD);
    } else if (panel==CON_RIGHT) {
        for(int i=0;i<4;i++) {
            int y=76+32*i;
            unsigned c=i==0 ? C_GREEN : 0x60b58b;
            if (!d->weapon[i][0]) continue;
            snprintf(str,sizeof str,"%02d",d->selected+i+1);
            con_text(a,57,y,2,str,c);
            con_text(a,181,y,2,d->weapon[i],c);
            if (!i && d->group>=0) {
                snprintf(str,sizeof str,"G%d",d->group+1);
                con_text(a,317,y,2,str,C_GOLD);
            }
        }
    }
    for (int i=0; i<con_count(panel,d); ++i) {
        con_rect r=con_box(panel,i,d);
        con_action k=con_key(panel,i,d);
        bool lit=(k>=CON_ROW1 && k<CON_BACK && d->lit[i]) || (k==CON_MAP && d->map) || (k==CON_AUTO && d->autopilot) || (k==CON_GOALS && d->goals) ||
            (k==CON_ZOOM && d->zoom) || (k==CON_OVERRIDE && d->override) || (k==CON_LINK && d->linked) ||
            (k>=CON_GROUP1 && k<=CON_GROUP3 && (int)k-CON_GROUP1==d->group);
        bool hot=pic->hover==k, push=pic->down==k;
        if (k==CON_MISSION) {
            con_bevel(a,r,hot?0x976227:0x23594d,push?C_SEAM:C_GREEN,push?C_EDGE:C_SEAM);
            con_text(a,r.x+r.w/2,r.y+6,2,"Mission",C_WHITE);
            con_text(a,r.x+r.w/2,r.y+25,2,"Menu",C_WHITE);
            continue;
        }
        bool guard=k==CON_OVERRIDE || k==CON_EJECT;
        unsigned base=k==CON_EJECT ? 0xb42d20 : hot ? 0x916630 : lit ? 0x335a51 : 0x53656c;
        const char *label=k==CON_BACK ? "Back" : k>=CON_ROW1 ? d->row[i] : names[k];
        if (k==CON_POWER && d->shutdown) label="Start";
        int x=r.x+r.w/2, y=r.y+r.h/2;
        if (k>=CON_ROW1) {
            con_bevel(a,r,base,push?C_SEAM:0x94a39f,push?C_EDGE:C_SEAM);
        } else {
            con_fill(a,r.x-1,r.y-1,r.w+2,r.h+2,base);
            con_fill(a,x-19,y-(guard?19:11),38,3,lit ? C_GREEN : C_SEAM);
        }
        con_text(a,x,y-7+(k>=CON_ROW1?(push?3:0):2),2,label,lit ? C_GREEN : C_WHITE);
        if (hot && pic->progress) con_fill(a,x-38,y+(guard?15:8),76*pic->progress/100,4,C_GOLD);
    }
    if (pic->panel==panel) {
        con_ring(a,pic->x,pic->y,10,C_BLACK); con_ring(a,pic->x,pic->y,9,C_GOLD);
        con_ring(a,pic->x,pic->y,8,C_GOLD); con_fill(a,pic->x-1,pic->y-1,3,3,C_WHITE);
    }
    if (!panel) con_fill(a,0,0,4,4,0xffffff);
}
#endif
