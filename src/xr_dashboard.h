#ifndef XR_DASHBOARD_H
#define XR_DASHBOARD_H

/* SDL GPU draws into the game's two RGBA8 eye targets. The dashboard owns
 * only its local depth, immutable mesh, and one shared instrument texture. */
#include "xr_dashboard_spv.h"

typedef struct {
    int16_t x, y, z, key, u, v;
    uint8_t r, g, b, surface;
} dash_vertex;
_Static_assert(sizeof(dash_vertex)==16,"packed cockpit vertex");
#include "xr_dashboard_mesh.h"
#include "xr_gloves_mesh.h"
#include "xr_gloves.h"

typedef struct {
    SDL_GPUBuffer *vertices, *indices;
    SDL_GPUTexture *depth, *atlas;
    SDL_GPUTransferBuffer *upload;
    SDL_GPUSampler *sampler;
    SDL_GPUGraphicsPipeline *pipeline, *hud;
    glove_draw gloves[2];
    con_picture previous;
    bool valid;
} dashboard;

static void dash_stop(SDL_GPUDevice *gpu, dashboard *d)
{
    if (d->pipeline) SDL_ReleaseGPUGraphicsPipeline(gpu,d->pipeline);
    if (d->hud) SDL_ReleaseGPUGraphicsPipeline(gpu,d->hud);
    if (d->sampler) SDL_ReleaseGPUSampler(gpu,d->sampler);
    if (d->vertices) SDL_ReleaseGPUBuffer(gpu,d->vertices);
    if (d->indices) SDL_ReleaseGPUBuffer(gpu,d->indices);
    if (d->depth) SDL_ReleaseGPUTexture(gpu,d->depth);
    if (d->atlas) SDL_ReleaseGPUTexture(gpu,d->atlas);
    if (d->upload) SDL_ReleaseGPUTransferBuffer(gpu,d->upload);
    *d=(dashboard){0};
}

static SDL_GPUGraphicsPipeline *dash_pipeline(SDL_GPUDevice *gpu, bool hud)
{
    SDL_GPUShaderCreateInfo si={
        .code=(const Uint8 *)dash_vert,.code_size=sizeof dash_vert,.entrypoint="main",
        .format=SDL_GPU_SHADERFORMAT_SPIRV,.stage=SDL_GPU_SHADERSTAGE_VERTEX,.num_uniform_buffers=1
    };
    SDL_GPUShader *vs=SDL_CreateGPUShader(gpu,&si);
    if (!vs) return NULL;
    si.code=(const Uint8 *)dash_frag;
    si.code_size=sizeof dash_frag;
    si.stage=SDL_GPU_SHADERSTAGE_FRAGMENT;
    si.num_uniform_buffers=0;
    si.num_samplers=1;
    SDL_GPUShader *fs=SDL_CreateGPUShader(gpu,&si);
    const SDL_GPUVertexBufferDescription buffer={.pitch=sizeof(dash_vertex)};
    const SDL_GPUVertexAttribute attrs[]={
        {0,0,SDL_GPU_VERTEXELEMENTFORMAT_SHORT4,0},
        {1,0,SDL_GPU_VERTEXELEMENTFORMAT_SHORT2,8},
        {2,0,SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM,12}
    };
    const SDL_GPUColorTargetDescription target={
        .format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .blend_state={.enable_blend=hud,.src_color_blendfactor=SDL_GPU_BLENDFACTOR_ONE,
            .dst_color_blendfactor=SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,.color_blend_op=SDL_GPU_BLENDOP_ADD,
            .src_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE,
            .dst_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,.alpha_blend_op=SDL_GPU_BLENDOP_ADD}
    };
    const SDL_GPUGraphicsPipelineCreateInfo pi={
        .vertex_shader=vs,.fragment_shader=fs,.primitive_type=SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .vertex_input_state={.vertex_buffer_descriptions=&buffer,.num_vertex_buffers=1,
            .vertex_attributes=attrs,.num_vertex_attributes=SDL_arraysize(attrs)},
        .rasterizer_state={.cull_mode=SDL_GPU_CULLMODE_BACK,.front_face=SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE},
        .depth_stencil_state={.enable_depth_test=true,.enable_depth_write=true,.compare_op=SDL_GPU_COMPAREOP_LESS},
        .target_info={.color_target_descriptions=&target,.num_color_targets=1,
            .has_depth_stencil_target=true,.depth_stencil_format=SDL_GPU_TEXTUREFORMAT_D16_UNORM}
    };
    SDL_GPUGraphicsPipeline *pipeline=fs ? SDL_CreateGPUGraphicsPipeline(gpu,&pi) : NULL;
    if (fs) SDL_ReleaseGPUShader(gpu,fs);
    SDL_ReleaseGPUShader(gpu,vs);
    return pipeline;
}

static bool dash_start(SDL_GPUDevice *gpu, dashboard *d, unsigned w, unsigned h)
{
    SDL_GPUTextureCreateInfo t={
        .type=SDL_GPU_TEXTURETYPE_2D,.format=SDL_GPU_TEXTUREFORMAT_D16_UNORM,
        .usage=SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,.width=w,.height=h,
        .num_levels=1,.layer_count_or_depth=1
    };
    d->depth=SDL_CreateGPUTexture(gpu,&t);
    t.width=CON_STRIDE;
    t.height=CON_H;
    t.format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    t.usage=SDL_GPU_TEXTUREUSAGE_SAMPLER|SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    d->atlas=SDL_CreateGPUTexture(gpu,&t);
    const SDL_GPUSamplerCreateInfo sampler={
        .min_filter=SDL_GPU_FILTER_LINEAR,.mag_filter=SDL_GPU_FILTER_LINEAR,
        .address_mode_u=SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v=SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
    };
    d->sampler=SDL_CreateGPUSampler(gpu,&sampler);
    const SDL_GPUBufferCreateInfo vb={.usage=SDL_GPU_BUFFERUSAGE_VERTEX,.size=sizeof dash_vertices+sizeof glove_vertices};
    const SDL_GPUBufferCreateInfo ib={.usage=SDL_GPU_BUFFERUSAGE_INDEX,.size=sizeof dash_indices+sizeof glove_indices};
    d->vertices=SDL_CreateGPUBuffer(gpu,&vb);
    d->indices=SDL_CreateGPUBuffer(gpu,&ib);
    const SDL_GPUTransferBufferCreateInfo transfer={
        .usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,.size=CON_STRIDE*CON_H*4
    };
    d->upload=SDL_CreateGPUTransferBuffer(gpu,&transfer);
    d->pipeline=dash_pipeline(gpu,false);
    d->hud=dash_pipeline(gpu,true);
    if (!d->atlas || !d->depth || !d->sampler || !d->upload ||
        !d->hud || !d->vertices || !d->indices || !d->pipeline) goto fail;
    _Static_assert(sizeof dash_vertices+sizeof glove_vertices+sizeof dash_indices+sizeof glove_indices<=CON_STRIDE*CON_H*4,"initial transfer");
    Uint8 *p=SDL_MapGPUTransferBuffer(gpu,d->upload,false);
    if (!p) goto fail;
    memcpy(p,dash_vertices,sizeof dash_vertices);
    memcpy(p+sizeof dash_vertices,glove_vertices,sizeof glove_vertices);
    memcpy(p+vb.size,dash_indices,sizeof dash_indices);
    memcpy(p+vb.size+sizeof dash_indices,glove_indices,sizeof glove_indices);
    SDL_UnmapGPUTransferBuffer(gpu,d->upload);
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(gpu);
    if (!cmd) goto fail;
    SDL_GPUCopyPass *pass=SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src={.transfer_buffer=d->upload};
    SDL_GPUBufferRegion dst={.buffer=d->vertices,.size=vb.size};
    SDL_UploadToGPUBuffer(pass,&src,&dst,false);
    src.offset=vb.size;
    dst.buffer=d->indices;
    dst.size=ib.size;
    SDL_UploadToGPUBuffer(pass,&src,&dst,false);
    SDL_EndGPUCopyPass(pass);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) goto fail;
    fprintf(stderr,"[openxr] mounted cockpit %zu triangles, %u x %u\n",SDL_arraysize(dash_indices)/3,w,h);
    return true;
fail:
    fprintf(stderr,"[openxr] cockpit disabled: %s\n",SDL_GetError());
    dash_stop(gpu,d);
    return false;
}

static bool dash_update(SDL_GPUDevice *gpu, dashboard *d, SDL_GPUCommandBuffer *cmd,
                        const con_control *s)
{
    con_picture pic={.display=con_live,.panel=s->hit.panel,.x=s->hit.x,.y=s->hit.y,
                     .hover=s->hit.key,.down=s->active};
    if (s->active && con_delay(s->active)>0)
        pic.progress=(int)fminf(100,100*s->held/con_delay(s->active));
    /* Zoom reads from the eye directly. Head movement never dirties the panel art. */
    pic.display.zoom_center[0]=pic.display.zoom_center[1]=0;
    if (d->valid && !memcmp(&pic,&d->previous,sizeof pic)) return true;
    uint32_t *pixels=SDL_MapGPUTransferBuffer(gpu,d->upload,true);
    if (!pixels) return false;
    for (int i=0;i<CON_PANELS;++i) con_draw((con_canvas){pixels+i*CON_W},i,&pic);
    SDL_UnmapGPUTransferBuffer(gpu,d->upload);
    SDL_GPUCopyPass *pass=SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTextureTransferInfo src={.transfer_buffer=d->upload,
        .pixels_per_row=CON_STRIDE,.rows_per_layer=CON_H};
    const SDL_GPUTextureRegion dst={.texture=d->atlas,.w=CON_STRIDE,.h=CON_H,.d=1};
    SDL_UploadToGPUTexture(pass,&src,&dst,false);
    SDL_EndGPUCopyPass(pass);
    d->previous=pic;
    d->valid=true;
    return true;
}

/* Sample the unadorned world before drawing either cockpit. Keep the scope
 * mono like a physical video monitor. It cannot recursively film itself. */
static void dash_zoom(dashboard *d, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *world,
                      int w, int h, const float *f)
{
    float sx=w/(f[1]-f[0]), sy=h/(f[3]-f[2]);
    int x=(int)((con_live.zoom_center[0]+1.f)*.5f*w);
    int y=(int)((1.f-con_live.zoom_center[1])*.5f*h);
    int dx=(int)(sx*.11f), dy=(int)(sy*.052f);
    if (dx<1 || dy<1 || 2*dx>w || 2*dy>h) return;
    x=SDL_clamp(x,dx,w-dx);
    y=SDL_clamp(y,dy,h-dy);
    const SDL_GPUBlitInfo blit={
        .source={.texture=world,.x=x-dx,.y=y-dy,.w=2*dx,.h=2*dy},
        .destination={.texture=d->atlas,.x=808,.y=63,.w=304,.h=146},
        .load_op=SDL_GPU_LOADOP_LOAD,.filter=SDL_GPU_FILTER_LINEAR
    };
    SDL_BlitGPUTexture(cmd,&blit);
}

static void dash_eye(const dashboard *d, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *eye,
                     SDL_GPUTexture *hud, const float *pos, const float *q, const float *f,
                     bool blank, con_action key, float travel)
{
    /* Cull only when even the furthest corner lies behind the near
     * plane. The bound includes the HUD, extended keys and 5 mm travel. */
    const float forward[]={-2*(q[0]*q[2]+q[3]*q[1]),2*(q[3]*q[0]-q[1]*q[2]),
                           2*(q[0]*q[0]+q[1]*q[1])-1};
    float farthest=.005f;
    for (int i=0;i<3;++i) {
        float edge=dash_bounds[forward[i]>0][i]*.0001f;
        farthest+=forward[i]*(edge-pos[i]);
    }
    if (!blank && farthest<.025f && !d->gloves[0].visible && !d->gloves[1].visible) return;

    const SDL_GPUColorTargetInfo color={.texture=eye,
        .load_op=blank?SDL_GPU_LOADOP_CLEAR:SDL_GPU_LOADOP_LOAD,
        .clear_color={0,0,0,1},.store_op=SDL_GPU_STOREOP_STORE};
    const SDL_GPUDepthStencilTargetInfo depth={.texture=d->depth,.clear_depth=1,
        .load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_DONT_CARE};
    const int panel=key<=CON_GOALS?CON_LEFT:key<=CON_EJECT?CON_MIDDLE:CON_RIGHT;
    const con_mount m=con_mounts[panel];
    float z=cosf(m.tilt)*travel;
    float eye_data[40]={
        pos[0],pos[1],pos[2],0, -q[0],-q[1],-q[2],q[3],
        2/(f[1]-f[0]),2/(f[3]-f[2]),(f[1]+f[0])/(f[1]-f[0]),(f[3]+f[2])/(f[3]-f[2]),
        sinf(m.yaw)*z,sinf(m.tilt)*travel,cosf(m.yaw)*z,(float)key
    };
    SDL_PushGPUVertexUniformData(cmd,0,eye_data,sizeof eye_data);
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,&color,1,&depth);
    SDL_BindGPUGraphicsPipeline(pass,d->pipeline);
    const SDL_GPUBufferBinding vb={.buffer=d->vertices}, ib={.buffer=d->indices};
    SDL_BindGPUVertexBuffers(pass,0,&vb,1);
    SDL_BindGPUIndexBuffer(pass,&ib,SDL_GPU_INDEXELEMENTSIZE_16BIT);
    SDL_GPUTextureSamplerBinding texture={.texture=d->atlas,.sampler=d->sampler};
    SDL_BindGPUFragmentSamplers(pass,0,&texture,1);
    const unsigned count=SDL_arraysize(dash_indices);
    SDL_DrawGPUIndexedPrimitives(pass,count-6-(con_live.page<0?12:0),1,0,0,0);
    for (int side=0;side<2;side++) {
        const glove_draw *g=&d->gloves[side];
        if (!g->visible) continue;
        eye_data[3]=1;
        eye_data[12]=g->curl;
        memcpy(eye_data+16,g->palm,sizeof g->palm);
        memcpy(eye_data+28,g->sleeve,sizeof g->sleeve);
        SDL_PushGPUVertexUniformData(cmd,0,eye_data,sizeof eye_data);
        unsigned first=side ? GLOVE_RIGHT_START : 0;
        unsigned end=side ? SDL_arraysize(glove_indices) : GLOVE_RIGHT_START;
        SDL_DrawGPUIndexedPrimitives(pass,end-first,1,count+first,SDL_arraysize(dash_vertices),0);
    }
    eye_data[3]=0;
    SDL_PushGPUVertexUniformData(cmd,0,eye_data,sizeof eye_data);
    SDL_BindGPUGraphicsPipeline(pass,d->hud);
    texture.texture=hud;
    SDL_BindGPUFragmentSamplers(pass,0,&texture,1);
    SDL_DrawGPUIndexedPrimitives(pass,6,1,count-6,0,0);
    SDL_EndGPURenderPass(pass);
}
#endif
