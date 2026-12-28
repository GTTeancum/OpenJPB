/* nxdk/pbkit backend. Shared code supplies clipped/projected triangles.
   This backend is under construction; material pass parity and HUD composition
   must be verified before it replaces the software diagnostic renderer. */
#include "gpu.h"
#include "mods_xbox.h"
#include <stdio.h>
extern FILE *jpb_XboxFopen(const char *path,const char *mode);
#include "presentation.h"
#include "jpb/level_world.h"
#include "jpb/level.h"
#include "jpb/material.h"
#include "jpb/texture.h"
#include "jpb/portable_text.h"
#include <pbkit/pbkit.h>
#include <pbkit/outer.h>
#include <hal/video.h>
#include <xboxkrnl/xboxkrnl.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <hal/debug.h>

#define JPB_XBOX_PUSHBUFFER_SIZE (512u * 1024u)
#define JPB_XBOX_PUSHBUFFER_MARGIN 40000u
#define JPB_XBOX_MODEL_BC1 1
#define JPB_XBOX_TRIANGLE_PROFILE 0
#define MASK(mask, value) (((value) << (__builtin_ffs(mask)-1)) & (mask))
typedef struct XboxTexture {
    const uint32_t *source;
    uint32_t *pixels;
    unsigned width, height, format,pitch;
    unsigned source_width,source_height;
    int linear;
    int zero_rgb;
    unsigned raw_bytes; /* counted in jpb_XboxRawTextureBytes */
} XboxTexture;
static XboxTexture textures[512];
static unsigned texture_count;
static uint32_t *frontend_texture;
static int frontend_texture_width,frontend_texture_height;
static unsigned frontend_texture_pitch;
volatile unsigned jpb_XboxTextureCount;
volatile unsigned jpb_XboxRawTextureBytes;
/* At most 512 resident textures; a 1024-slot table keeps triangle lookups
   bounded without moving the contiguous GPU allocations. Values are index+1. */
static uint16_t texture_hash[1024];
static XboxTexture *last_texture;
static const char *bc1_level_name="fed";
/* Context DMA, 2D, and border texels from the border colour. The default
   border source (texture) makes the NV2A address every texture as if a
   4-texel border were stored around the image data: sampling shifts and
   reads past the upload near the edges. That showed as garbage bands on FED
   and Core floors, and was earlier mistaken for DXT1 sampling two payload
   lengths over V. */
#define JPB_TEXTURE_FORMAT_BASE (1|(2<<4)|NV097_SET_TEXTURE_FORMAT_BORDER_SOURCE)

static float texture_v_scale(const XboxTexture *entry)
{
    return entry->linear?(float)entry->height:1.0f;
}
volatile unsigned jpb_XboxBc1WorldCalls;
volatile unsigned jpb_XboxBc1CacheHits;
volatile unsigned jpb_XboxBc1Eligible;
volatile unsigned jpb_XboxBc1OpenFailures;
volatile unsigned jpb_XboxBc1Loads;
volatile unsigned jpb_XboxBc1ModelLoads,jpb_XboxBc1ModelOpenFailures;
volatile unsigned jpb_XboxBc1LastMaterialType;
volatile unsigned jpb_XboxGpuStage;
/* Test diagnostics: which wait-for-idle loop the main thread is in (0 none). */
volatile unsigned jpb_XboxIdleWaitSite;
/* Last texture upload refusal: reason (1 shape, 2 table full, 3 out of
   contiguous memory), width, height, material type. */
volatile unsigned jpb_XboxTextureFailure[4];
volatile unsigned jpb_XboxGpuLastPass;
static uint32_t white = 0xffffffff;
static unsigned submitted_batches, submitted_vertices;
/* Level batches in the last frame: [0] in this pass, [1] rejected by the
   authored cull mesh, [2] outside the frustum, [3] submitted. */
volatile unsigned jpb_XboxLevelDrawStats[4];
/* Level draw cost in the last frame (diagnostic): [0] total us, [1] us in
   the per-triangle near/far classification, [2] us in CPU-clipped draws,
   [3] chunks drawn, [4] chunks needing the depth clip, [5] CPU-clipped
   triangles, [6] vertices sent through the arrays. */
volatile unsigned jpb_XboxLevelProfile[7];
static uint64_t level_ticks[3];
/* Diagnostic: 0 sends every triangle of a depth-crossing chunk through the
   per-triangle test (the group shortcut off), for comparing frames. */
volatile unsigned jpb_XboxLevelGroupTest=1;
static unsigned level_counts[4];
/* Diagnostic: bit n enables level pass n (poke through the monitor). */
volatile unsigned jpb_XboxLevelPassMask=7;
static int model_pass;
static float output_x_per_canvas=2.0f,output_y_per_canvas=2.0f;
static float output_top;
#define JPB_XBOX_MODEL_BATCH_VERTICES 384
#define JPB_XBOX_MODEL_ARRAY_BYTES (384u * 1024u)
typedef struct XboxModelArrayVertex {
    float position[4];
    float color[4];
    float uv[4];
} XboxModelArrayVertex;
static XboxModelArrayVertex *model_array_vertices;
static unsigned model_array_count;
static unsigned model_array_enabled;
volatile unsigned jpb_XboxModelArrayActive;
volatile unsigned jpb_XboxModelArrayWaits;
static JPBSoftwareMaterialVertex model_batch_vertices[JPB_XBOX_MODEL_BATCH_VERTICES];
static unsigned model_batch_count;
static XboxTexture *model_batch_texture;
static int model_batch_sampler,model_batch_transparency;
/* 1: model pass (VSModel encoding), 0: effects (VSImmediate encoding). */
static int model_batch_pass;
volatile unsigned jpb_XboxModelBatchFlushes;
static void flush_model_batch(void);
static uint32_t *model_command_end;
static unsigned model_command_batches;
static const XboxTexture *triangle_state_texture;
static int triangle_state_sampler,triangle_state_transparency,triangle_state_model_pass;
volatile unsigned jpb_XboxGpuStateChanges;
static const uint32_t *glow_source;
static const JPBSoftwareTexture *glow_texture;
static unsigned glow_scan_frame=~0u;
volatile unsigned jpb_XboxGlowScanCount;
volatile unsigned jpb_XboxGpuTriangleCalls;
volatile unsigned jpb_XboxModelTriangleUs,jpb_XboxEffectsTriangleUs;
static uint64_t model_triangle_ticks,effects_triangle_ticks;
volatile unsigned jpb_XboxModelBatchUs;
static uint64_t model_batch_ticks;
static unsigned glow_triangles;
static float glow_u,glow_v;
static int glow_type;
static int diagnostics_overlay;
extern volatile unsigned jpb_XboxSmokeFrame;
unsigned jpb_XboxGlowCaptureCount;
JPBSoftwareMaterialVertex jpb_XboxGlowCaptureVertices[384];
extern void jpb_XboxAudioStats(void);

/* pbkit does not wrap its 512 KiB command buffer automatically. A frame
   containing many immediate triangles can exceed it. Reset only between
   complete blocks; pb_reset waits for DMA GET to reach the buffer head and
   preserves the GPU's render state. Leave room for pbkit's internal commands. */
static uint32_t *command_base;
static unsigned command_resets;
static void bounded_end(uint32_t *end);
static uint32_t *bounded_begin(void)
{
    /* Immediate triangles keep their command block open across calls
       (model_command_end) so pbkit's per-block cache flush and DMA kick are
       not paid per triangle. Any other new block closes that one first. */
    if(model_command_end){
        uint32_t *open=model_command_end;
        model_command_end=NULL;
        model_command_batches=0;
        bounded_end(open);
    }
    uint32_t *p=pb_begin();
    if(!command_base || p<command_base)command_base=p;
    return p;
}
static void bounded_end(uint32_t *end)
{
    unsigned used=(unsigned)(end-command_base)*sizeof(uint32_t);
    pb_end(end);
    /* Same margin as the model flush: a model batch can open a block here
       and write ~23 KB before its own check, and pbkit keeps only 8 KB of
       slack past the buffer end. */
    if(used>=JPB_XBOX_PUSHBUFFER_SIZE-JPB_XBOX_PUSHBUFFER_MARGIN) {
        jpb_XboxGpuStage=90;
        pb_reset();
        jpb_XboxGpuStage=91;
        command_base=NULL;
        ++command_resets;
    }
}
#define pb_begin bounded_begin
#define pb_end bounded_end

static void commit_model_commands(void)
{
    if(model_command_end){
        pb_end(model_command_end);
        model_command_end=NULL;
        model_command_batches=0;
    }
}


/* Rectangular Morton layout interleaves only the bits present in each axis. */
static unsigned swizzle_offset(unsigned x, unsigned y, unsigned w, unsigned h)
{
    unsigned out = 0, destination_bit = 1;
    for (unsigned bit = 1; bit < w || bit < h; bit <<= 1) {
        if (bit < w) { if (x & bit) out |= destination_bit; destination_bit <<= 1; }
        if (bit < h) { if (y & bit) out |= destination_bit; destination_bit <<= 1; }
    }
    return out;
}

static int load_bc1_texture(XboxTexture *entry, const char *name, int model)
{
    const char *base=name;
    const char *slash=strrchr(name,'/');
    const char *backslash=strrchr(name,'\\');
    if(slash && slash+1>base)base=slash+1;
    if(backslash && backslash+1>base)base=backslash+1;
    const char *dot=strrchr(base,'.');
    unsigned stem=(unsigned)(dot?dot-base:strlen(base));
    if(!stem || stem>120)return 0;
    char path[192];
    if(model)snprintf(path,sizeof(path),"D:\\res\\MODEL\\tga\\%.*s.xbt",(int)stem,base);
    else snprintf(path,sizeof(path),"D:\\res\\level\\jpx\\%s\\%.*s.xbt",
        bc1_level_name,(int)stem,base);
    FILE *file=jpb_XboxFopen(path,"rb");
    if(!file){
        if(model)++jpb_XboxBc1ModelOpenFailures;
        else ++jpb_XboxBc1OpenFailures;
        return 0;
    }
    struct {char magic[4];uint32_t width,height,bytes;} header;
    int valid=fread(&header,sizeof(header),1,file)==1 &&
        memcmp(header.magic,"XBT1",4)==0 &&
        header.width>=4 && header.width<=1024 &&
        header.height>=4 && header.height<=1024 &&
        !(header.width&(header.width-1)) &&
        !(header.height&(header.height-1)) &&
        header.bytes==header.width*header.height/2;
    if(!valid){fclose(file);return 0;}
    uint32_t *pixels=MmAllocateContiguousMemoryEx(header.bytes,0,0x03ffafff,0,
        PAGE_READWRITE|PAGE_WRITECOMBINE);
    if(!pixels){fclose(file);return 0;}
    if(fread(pixels,1,header.bytes,file)!=header.bytes){
        fclose(file);MmFreeContiguousMemory(pixels);return 0;
    }
    fclose(file);
    /* The allocation is write-combined. Model textures can be submitted in
       the same frame as the file read, so drain CPU writes before NV2A sees
       the texture address in the push buffer. */
    __builtin_ia32_sfence();
    unsigned logw=0,logh=0;
    while((1u<<logw)<header.width)++logw;
    while((1u<<logh)<header.height)++logh;
    entry->pixels=pixels;
    entry->width=header.width;
    entry->height=header.height;
    entry->format=JPB_TEXTURE_FORMAT_BASE|(NV097_SET_TEXTURE_FORMAT_COLOR_L_DXT1_A1R5G5B5<<8)|
        (1<<16)|(logw<<20)|(logh<<24);
    /* Swizzled DXT1 does not use the pitch, but real NV2A rejects a zero
       SET_TEXTURE_CONTROL1 pitch with an invalid-data error (XEMU accepts
       it). Use the 64-byte-aligned size of one row of 4x4 blocks. */
    entry->pitch=((header.width/4u)*8u+63u)&~63u;
    entry->linear=0;
    entry->zero_rgb=0;
    ++jpb_XboxBc1Loads;
    if(model)++jpb_XboxBc1ModelLoads;
    return 1;
}

/* tile: the caller samples with wrap addressing (level geometry). NV2A
   linear textures cannot wrap, so a power-of-two translucent texture is then
   uploaded swizzled; the linear layout stays for effects, where it fixed the
   translucent card artifacts. */
volatile unsigned jpb_XboxResolveFailures;
/* Times the texture cache was emptied because an upload found no room. */
volatile unsigned jpb_XboxTextureEvictions;
/* SET_TEXTURE_CONTROL1 pitch. Real NV2A validates the value even for
   swizzled and DXT1 layouts that ignore it (zero halts with an invalid-data
   error); keep it non-zero and 64-byte aligned. Storage pitch is unchanged. */
static uint32_t texture_control1(const XboxTexture *entry)
{
    uint32_t pitch=(entry->pitch+63u)&~63u;
    return (pitch?pitch:64u)<<16;
}
static unsigned texture_bucket(const uint32_t *source,unsigned width,
    unsigned height)
{
    uintptr_t key=(uintptr_t)source>>4;
    return (unsigned)(key^(key>>11)^width*2654435761u^
        height*2246822519u)&1023u;
}

static XboxTexture *resolve_once(const JPBSoftwareTexture *texture,
    const char *world_name,int tile)
{
    /* Front-end images may still be undecoded; this decodes them on first
       use and records the use for main.c's image budget. */
    const uint32_t *source = texture ? jpb_XboxUiTexturePixels(texture) : &white;
    unsigned width = texture ? texture->width : 1;
    unsigned height = texture ? texture->height : 1;
    unsigned stride = texture ? texture->stridePixels : 1;
    unsigned logw = 0, logh = 0;
    if(world_name){
        ++jpb_XboxBc1WorldCalls;
        jpb_XboxBc1LastMaterialType=texture?texture->materialType:~0u;
        if(texture && texture->materialType==0)++jpb_XboxBc1Eligible;
    }
    int power_of_two=!(width&(width-1)) && !(height&(height-1));
    int linear=width<4 || height<4 ||
        (texture && texture->materialType!=0 && !(tile && power_of_two));
    if (last_texture && last_texture->source == source &&
        last_texture->source_width == width &&
        last_texture->source_height == height &&
        last_texture->linear == linear) {
        if (world_name) ++jpb_XboxBc1CacheHits;
        return last_texture;
    }
    unsigned bucket=texture_bucket(source,width,height);
    while(texture_hash[bucket]){
        XboxTexture *cached=&textures[texture_hash[bucket]-1];
        if (cached->source == source && cached->source_width == width &&
            cached->source_height == height && cached->linear == linear){
            if(world_name)++jpb_XboxBc1CacheHits;
            last_texture=cached;
            return cached;
        }
        bucket=(bucket+1)&1023u;
    }
    if (!source || !width || !height || width>2048 || height>2048 ||
        (!linear && ((width & (width-1)) || (height & (height-1)))) ||
        texture_count == 512){
        jpb_XboxTextureFailure[0]=texture_count==512?2:1;
        jpb_XboxTextureFailure[1]=width;jpb_XboxTextureFailure[2]=height;
        jpb_XboxTextureFailure[3]=texture?texture->materialType:~0u;
        ++jpb_XboxResolveFailures;
        return NULL;
    }
    XboxTexture *entry = &textures[texture_count];
    const char *bc1_name=NULL;
    int bc1_model=0;
    if(world_name && texture && texture->materialType==0)bc1_name=world_name;
    else if(JPB_XBOX_MODEL_BC1 && model_pass && texture && texture->materialType==0 &&
            texture->sourceName){
        bc1_name=texture->sourceName;
        bc1_model=1;
    }
    if(bc1_name && load_bc1_texture(entry,bc1_name,bc1_model)) {
        entry->source=source;
        entry->source_width=width;
        entry->source_height=height;
        texture_hash[bucket]=(uint16_t)(texture_count+1);
        ++texture_count;
        jpb_XboxTextureCount=texture_count;
        last_texture=entry;
        return entry;
    }
    /* Translucent cards expose incorrect alpha sampling through the
       swizzled path in XEMU; linear A8R8G8B8 reproduces authored falloff.
       It uses pixel-space UVs below, unlike the swizzled normalized path. */
    entry->linear=linear;
    entry->pitch=entry->linear?((width*4+63)&~63u):width*4;
    entry->pixels = MmAllocateContiguousMemoryEx(entry->pitch * height, 0, 0x03ffafff, 0,
        PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!entry->pixels){
        jpb_XboxTextureFailure[0]=3;
        jpb_XboxTextureFailure[1]=width;jpb_XboxTextureFailure[2]=height;
        jpb_XboxTextureFailure[3]=texture?texture->materialType:~0u;
        ++jpb_XboxResolveFailures;
        return NULL;
    }
    entry->raw_bytes=entry->pitch*height;
    jpb_XboxRawTextureBytes+=entry->raw_bytes;
    entry->zero_rgb=1;
    /* Opaque model and effect textures: the PC PixelShader.hlsl ignores
       texture alpha and discards black RGB. Carry that as alpha (black 0,
       else opaque) for the model/effect alpha test. Level draws (tile) keep
       their own rules. */
    int color_key=!tile && texture && texture->materialType==0;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            uint32_t texel=source[y * stride + x];
            if(color_key)texel=(texel&0xffffff)?(texel|0xff000000u):0;
            entry->pixels[entry->linear?y*(entry->pitch/4)+x:swizzle_offset(x, y, width, height)] = texel;
            if(texel&0xffffff)entry->zero_rgb=0;
        }
    while ((1u << logw) < width) ++logw;
    while ((1u << logh) < height) ++logh;
    entry->format = JPB_TEXTURE_FORMAT_BASE | (NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8R8G8B8 << 8) |
        (1 << 16) | (logw << 20) | (logh << 24);
    if(entry->linear)entry->format=JPB_TEXTURE_FORMAT_BASE|(NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8R8G8B8<<8)|(1<<16);
    entry->source = source; entry->width = width; entry->height = height;
    entry->source_width=width;entry->source_height=height;
    texture_hash[bucket]=(uint16_t)(texture_count+1);
    ++texture_count;
    jpb_XboxTextureCount=texture_count;
    last_texture=entry;
    return entry;
}

/* Uploads stay resident until the next level load or menu change. Browsing
   the character roster loads every portrait it passes, which on 64 MB could
   leave no contiguous memory for the next menu image and stop the front end
   with "HUD quad failed". When an upload finds no room (or the cache is
   full), finish everything already queued, empty the cache and try once
   more; the textures still in use upload again as they are drawn. */
static XboxTexture *resolve(const JPBSoftwareTexture *texture,const char *world_name,
    int tile)
{
    XboxTexture *entry=resolve_once(texture,world_name,tile);
    if(!entry && texture_count &&
       (jpb_XboxTextureFailure[0]==2 || jpb_XboxTextureFailure[0]==3)){
        flush_model_batch();
        jpb_XboxGpuGarbageCollect();
        ++jpb_XboxTextureEvictions;
        entry=resolve_once(texture,world_name,tile);
    }
    return entry;
}

/* Uploads freed because the game released their source picture. */
volatile unsigned jpb_XboxTextureReleased;

/* The game is about to free the pixels behind one or more uploads (a menu
   picture going out of use, _FreeTexture). Drop those uploads now: the cache
   is keyed by the source address, so a later picture allocated at the same
   address would otherwise draw with the old image. Waits for the GPU only
   when an upload of these pixels exists. */
void jpb_XboxGpuReleaseTexture(const void *pixels)
{
    unsigned found=0;
    if(!pixels)return;
    for(unsigned i=0;i<texture_count;++i)
        if(textures[i].source==pixels)++found;
    if(!found)return;
    flush_model_batch();
    jpb_XboxIdleWaitSite=1;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
    unsigned kept=0;
    for(unsigned i=0;i<texture_count;++i){
        if(textures[i].source==pixels){
            if(textures[i].pixels)MmFreeContiguousMemory(textures[i].pixels);
            jpb_XboxRawTextureBytes-=textures[i].raw_bytes;
            ++jpb_XboxTextureReleased;
            continue;
        }
        if(kept!=i)textures[kept]=textures[i];
        ++kept;
    }
    memset(&textures[kept],0,(texture_count-kept)*sizeof(textures[0]));
    texture_count=kept;
    jpb_XboxTextureCount=kept;
    memset(texture_hash,0,sizeof(texture_hash));
    for(unsigned i=0;i<kept;++i){
        unsigned bucket=texture_bucket(textures[i].source,
            textures[i].source_width,textures[i].source_height);
        while(texture_hash[bucket])bucket=(bucket+1)&1023u;
        texture_hash[bucket]=(uint16_t)(i+1);
    }
    last_texture=NULL;
    triangle_state_texture=NULL;
    model_batch_texture=NULL;
}

void jpb_XboxGpuFaultInit(void);

int jpb_XboxGpuInit(void)
{
    jpb_XboxGpuFaultInit();
    memset(texture_hash,0,sizeof(texture_hash));
    texture_count=0;
    jpb_XboxTextureCount=0;
    jpb_XboxRawTextureBytes=0;
    last_texture=NULL;
    FILE *model_array_flag=fopen("D:\\xbox-model-vertex-array.txt","rb");
    model_array_enabled=0;
    if(model_array_flag){
        char option[16]={0};
        if(fgets(option,sizeof(option),model_array_flag) &&
           strncmp(option,"enable",6)==0)model_array_enabled=1;
        fclose(model_array_flag);
    }
    if(model_array_enabled){
        model_array_vertices=MmAllocateContiguousMemoryEx(
            JPB_XBOX_MODEL_ARRAY_BYTES,0,0x03ffafff,0,
            PAGE_READWRITE | PAGE_WRITECOMBINE);
        if(!model_array_vertices)model_array_enabled=0;
    }
    jpb_XboxModelArrayActive=model_array_enabled;
    FILE *diagnostics=fopen("D:\\openjpb-diagnostics.flag","rb");
    diagnostics_overlay=diagnostics!=NULL;
    if(diagnostics)fclose(diagnostics);
    uint32_t shader[] = {
#include "gpu.inl"
    };
    pb_size(JPB_XBOX_PUSHBUFFER_SIZE);
    int result = pb_init();
    if (result) return result;
    uint32_t *p = pb_begin();
    /* Every vertex attribute starts disabled as float, size 0 (the XDK and
       nxdk samples do the same); pbkit leaves the zeroed context's UB_D3D. */
    for (unsigned i = 0; i < 16; ++i)
        p = pb_push1(p, NV097_SET_VERTEX_DATA_ARRAY_FORMAT + i * 4,
            NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F);
    p = pb_push1(p, NV097_SET_TRANSFORM_PROGRAM_START, 0);
    p = pb_push1(p, NV097_SET_TRANSFORM_EXECUTION_MODE,
        MASK(NV097_SET_TRANSFORM_EXECUTION_MODE_MODE, NV097_SET_TRANSFORM_EXECUTION_MODE_MODE_PROGRAM) |
        MASK(NV097_SET_TRANSFORM_EXECUTION_MODE_RANGE_MODE, NV097_SET_TRANSFORM_EXECUTION_MODE_RANGE_MODE_PRIV));
    p = pb_push1(p, NV097_SET_TRANSFORM_PROGRAM_CXT_WRITE_EN, 0);
    p = pb_push1(p, NV097_SET_TRANSFORM_PROGRAM_LOAD, 0);
    pb_end(p);
    for (unsigned i = 0; i < sizeof(shader)/sizeof(shader[0]); i += 4) {
        p = pb_begin();
        pb_push(p++, NV097_SET_TRANSFORM_PROGRAM, 4);
        memcpy(p, shader+i, 16); p += 4;
        pb_end(p);
    }
    {
        uint32_t level_shader[] = {
#include "level.inl"
        };
        p = pb_begin();
        p = pb_push1(p, NV097_SET_TRANSFORM_PROGRAM_LOAD, 32);
        pb_end(p);
        for (unsigned i = 0; i < sizeof(level_shader)/4; i += 4) {
            p = pb_begin();
            pb_push(p++, NV097_SET_TRANSFORM_PROGRAM, 4);
            memcpy(p, level_shader+i,16); p += 4;
            pb_end(p);
        }
    }
    p = pb_begin();
#include "fragment.inl"
    p = pb_push1(p, NV097_SET_CULL_FACE_ENABLE, 0);
    p = pb_push1(p, NV097_SET_DEPTH_TEST_ENABLE, 1);
    p = pb_push1(p, NV097_SET_DEPTH_MASK, 1);
    p = pb_push1(p, NV097_SET_DEPTH_FUNC, NV097_SET_DEPTH_FUNC_V_LEQUAL);
    pb_end(p);
    pb_show_front_screen();
    return 0;
}

void jpb_XboxGpuBegin(void)
{
    VIDEO_MODE output_mode=XVideoGetMode();
    JPBXboxPresentation presentation=jpb_XboxPresentation(output_mode);
    output_x_per_canvas=(float)output_mode.width/JPB_XBOX_CANVAS_WIDTH;
    output_y_per_canvas=(float)presentation.height/JPB_XBOX_CANVAS_HEIGHT;
    output_top=(float)presentation.top;
    flush_model_batch();
    commit_model_commands();
    jpb_XboxGpuStage=10;
    submitted_batches=submitted_vertices=0;
    memset((void *)jpb_XboxLevelDrawStats,0,sizeof(jpb_XboxLevelDrawStats));
    {
        uint64_t frequency=KeQueryPerformanceFrequency();
        if(frequency)for(unsigned k=0;k<3;++k)
            jpb_XboxLevelProfile[k]=(unsigned)(level_ticks[k]*1000000u/frequency);
        memset(level_ticks,0,sizeof(level_ticks));
        for(unsigned k=0;k<4;++k)jpb_XboxLevelProfile[3+k]=level_counts[k];
        memset(level_counts,0,sizeof(level_counts));
    }
    glow_triangles=0;
    model_triangle_ticks=effects_triangle_ticks=model_batch_ticks=0;
    command_resets=0;
    model_array_count=0;
    jpb_XboxModelArrayWaits=0;
    triangle_state_texture=NULL;
    /* pb_finished() queues a VBlank swap and manages its three back buffers.
       Waiting for another VBlank here adds a full refresh after slow frames. */
    pb_reset();
    command_base=NULL;
    pb_target_back_buffer();
    pb_erase_depth_stencil_buffer(0, 0, output_mode.width, output_mode.height);
    pb_fill(0, 0, output_mode.width, output_mode.height, 0);
    uint32_t *p=pb_begin();
    /* pb_target_back_buffer enables perspective depth (W buffering). Our
       vertices already contain projected Z, matching the PC depth buffer;
       interpolating it with W again breaks world/model occlusion. */
    p=pb_push1(p,NV097_SET_CONTROL0,
        NV097_SET_CONTROL0_TEXTURE_PERSPECTIVE_ENABLE |
        NV097_SET_CONTROL0_STENCIL_WRITE_ENABLE);
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,1);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,1);
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,0);
    pb_end(p);
}

void jpb_XboxGpuSetCanvas(int width, int height)
{
    VIDEO_MODE output_mode=XVideoGetMode();
    JPBXboxPresentation presentation=jpb_XboxPresentation(output_mode);
    output_x_per_canvas=(float)output_mode.width/(float)width;
    output_y_per_canvas=(float)presentation.height/(float)height;
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,0);
    p=pb_push1(p,NV097_SET_BLEND_ENABLE,1);
    p=pb_push1(p,NV097_SET_BLEND_FUNC_SFACTOR,NV097_SET_BLEND_FUNC_SFACTOR_V_SRC_ALPHA);
    p=pb_push1(p,NV097_SET_BLEND_FUNC_DFACTOR,NV097_SET_BLEND_FUNC_DFACTOR_V_ONE_MINUS_SRC_ALPHA);
    pb_end(p);
}

int jpb_XboxGpuModelBegin(void *user, JPBSoftwareFramebuffer *fb, JPBSoftwareDepthBuffer *depth)
{
    flush_model_batch();
    commit_model_commands();
    jpb_XboxGpuStage=20;
    (void)user; (void)fb; (void)depth;
    model_pass=1;
    triangle_state_texture=NULL;
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,1);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,1);
    /* Discard color-keyed texels: black in opaque model/effect textures
       (alpha 0 after upload, transparent in model BC1). Fully transparent
       fragments of blended effects add nothing, so the test is safe there. */
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,1);
    p=pb_push1(p,NV097_SET_ALPHA_FUNC,NV097_SET_ALPHA_FUNC_V_GREATER);
    p=pb_push1(p,NV097_SET_ALPHA_REF,0);
    p=pb_push1(p,NV097_SET_BLEND_ENABLE,1);
    p=pb_push1(p,NV097_SET_BLEND_FUNC_SFACTOR,NV097_SET_BLEND_FUNC_SFACTOR_V_SRC_ALPHA);
    p=pb_push1(p,NV097_SET_BLEND_FUNC_DFACTOR,NV097_SET_BLEND_FUNC_DFACTOR_V_ONE_MINUS_SRC_ALPHA);
    pb_end(p);
    return 1;
}

int jpb_XboxGpuEffectsBegin(void *user, JPBSoftwareFramebuffer *fb, JPBSoftwareDepthBuffer *depth)
{
    jpb_XboxGpuStage=30;
    jpb_XboxGpuModelBegin(user,fb,depth);
    model_pass=0;
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_DEPTH_MASK,0);
    pb_end(p);
    return 1;
}

/* Flash probe: after the GPU finishes a frame, sample a 16x12 grid of the
   finished back buffer (4 pixels per cell) and compare with the previous two
   frames. A cell that jumps for exactly one frame and returns (A-B-A) is a
   flash; camera motion changes cells progressively and does not match.
   jpb_XboxFlashLog rows: frame, blipped cells, first blipped cell,
   texture-resolve failures that frame. */
#define FLASH_CELLS_X 16
#define FLASH_CELLS_Y 12
volatile unsigned jpb_XboxFlashProbe=1;
volatile unsigned jpb_XboxFlashFrames,jpb_XboxFlashEvents,jpb_XboxFlashCellsTotal;
volatile unsigned jpb_XboxFlashLog[64][4];
static uint8_t flash_signature[3][FLASH_CELLS_X*FLASH_CELLS_Y];
static unsigned flash_history,flash_last_failures;
static void probe_flash(void)
{
    if(!jpb_XboxFlashProbe)return;
    const volatile uint32_t *buffer=(const volatile uint32_t *)pb_back_buffer();
    unsigned pitch=pb_back_buffer_pitch()/4;
    unsigned width=pb_back_buffer_width(),height=pb_back_buffer_height();
    if(!buffer || !pitch || width<FLASH_CELLS_X*2 || height<FLASH_CELLS_Y*2)return;
    uint8_t *now=flash_signature[jpb_XboxFlashFrames%3];
    for(unsigned cy=0;cy<FLASH_CELLS_Y;++cy)
        for(unsigned cx=0;cx<FLASH_CELLS_X;++cx){
            unsigned sum=0;
            for(unsigned k=0;k<4;++k){
                unsigned x=(cx*4+(k&1)*2+1)*width/(FLASH_CELLS_X*4);
                unsigned y=(cy*4+(k>>1)*2+1)*height/(FLASH_CELLS_Y*4);
                uint32_t c=buffer[y*pitch+x];
                sum+=((c>>16)&255)*77+((c>>8)&255)*150+(c&255)*29;
            }
            now[cy*FLASH_CELLS_X+cx]=(uint8_t)(sum>>10);
        }
    unsigned failures=jpb_XboxResolveFailures-flash_last_failures;
    flash_last_failures=jpb_XboxResolveFailures;
    if(++flash_history>=3){
        const uint8_t *middle=flash_signature[(jpb_XboxFlashFrames+2)%3];
        const uint8_t *before=flash_signature[(jpb_XboxFlashFrames+1)%3];
        unsigned blips=0,first=~0u;
        for(unsigned i=0;i<FLASH_CELLS_X*FLASH_CELLS_Y;++i){
            int jump=(int)middle[i]-(int)before[i];
            int back=(int)now[i]-(int)before[i];
            if((jump>40 || jump<-40) && back<=12 && back>=-12){
                if(first==~0u)first=i;
                ++blips;
            }
        }
        if(blips>=2 || failures){
            unsigned n=jpb_XboxFlashEvents++;
            jpb_XboxFlashLog[n&63][0]=jpb_XboxSmokeFrame-1;
            jpb_XboxFlashLog[n&63][1]=blips;
            jpb_XboxFlashLog[n&63][2]=first;
            jpb_XboxFlashLog[n&63][3]=failures;
            jpb_XboxFlashCellsTotal+=blips;
        }
    }
    ++jpb_XboxFlashFrames;
}

/* Flicker log. The display shows the buffer at PCRTC_START. A frame drawn
   into that buffer shows half-drawn: whatever is drawn last (HUD, blended
   plants) missing, or the whole screen just after its clear. pbkit's ISR
   writes PCRTC_START only if the next slot is ready when VBlank fires, but
   its DPC consumes a slot that PB_FINISHED marked ready in between: that
   frame is never shown and the display stays on an older buffer, which
   pbkit later hands back as the draw target. Count every time the next
   target is the shown buffer; with the guard on, wait a few VBlanks for a
   pending swap, then show the last finished frame directly. */
volatile unsigned jpb_XboxShownBufferGuard=1;
volatile unsigned jpb_XboxShownBufferHazards,jpb_XboxShownBufferForced;
volatile unsigned jpb_XboxShownBufferWaitVbls;
volatile unsigned jpb_XboxShownBufferLog[16][2];
static uint32_t last_finished_buffer;
extern volatile unsigned jpb_XboxPbkitDeferredSwaps;
static void guard_shown_buffer(void)
{
    uint32_t target=(uint32_t)(uintptr_t)pb_back_buffer()&0x03ffffff;
    if((VIDEOREG(PCRTC_START)&0x03ffffff)!=target)return;
    unsigned n=jpb_XboxShownBufferHazards++;
    jpb_XboxShownBufferLog[n&15][0]=jpb_XboxSmokeFrame;
    jpb_XboxShownBufferLog[n&15][1]=pb_get_vbl_counter();
    if(!jpb_XboxShownBufferGuard)return;
    for(unsigned i=0;i<3 && (VIDEOREG(PCRTC_START)&0x03ffffff)==target;++i){
        pb_wait_for_vbl();
        ++jpb_XboxShownBufferWaitVbls;
    }
    if((VIDEOREG(PCRTC_START)&0x03ffffff)==target && last_finished_buffer &&
       last_finished_buffer!=target){
        VIDEOREG(PCRTC_START)=last_finished_buffer;
        ++jpb_XboxShownBufferForced;
        pb_wait_for_vbl();
        ++jpb_XboxShownBufferWaitVbls;
    }
}

/* Hardware copy of the flicker logs: rewrite OpenJPB-flicker.txt when
   new events arrived, at most every 300 presented frames. */
static void write_flicker_log(void)
{
    static unsigned written_events=~0u,written_hazards=~0u,presents,last_write;
    ++presents;
    if((jpb_XboxFlashEvents==written_events &&
        jpb_XboxShownBufferHazards==written_hazards) ||
       presents-last_write<300)return;
    /* Beside the XBE when writable (fetchable over the debug monitor),
       else the root of E:. */
    FILE *log=fopen("D:\\OpenJPB-flicker.txt","wb");
    if(!log)log=fopen("E:\\OpenJPB-flicker.txt","wb");
    if(!log)return;
    last_write=presents;
    written_events=jpb_XboxFlashEvents;
    written_hazards=jpb_XboxShownBufferHazards;
    fprintf(log,"presents %u probed %u\r\n",presents,jpb_XboxFlashFrames);
    fprintf(log,"shown-buffer hazards %u waited-vbls %u forced %u guard %u pbkit-deferred %u\r\n",
        jpb_XboxShownBufferHazards,jpb_XboxShownBufferWaitVbls,
        jpb_XboxShownBufferForced,jpb_XboxShownBufferGuard,
        jpb_XboxPbkitDeferredSwaps);
    fprintf(log,"flash events %u cells %u resolve-failures %u\r\n",
        jpb_XboxFlashEvents,jpb_XboxFlashCellsTotal,jpb_XboxResolveFailures);
    unsigned rows=jpb_XboxFlashEvents<64?jpb_XboxFlashEvents:64;
    for(unsigned i=0;i<rows;++i){
        unsigned n=(jpb_XboxFlashEvents-rows+i)&63;
        fprintf(log,"flash frame %u cells %u first-cell %u,%u texfail %u\r\n",
            jpb_XboxFlashLog[n][0],jpb_XboxFlashLog[n][1],
            jpb_XboxFlashLog[n][2]%FLASH_CELLS_X,jpb_XboxFlashLog[n][2]/FLASH_CELLS_X,
            jpb_XboxFlashLog[n][3]);
    }
    rows=jpb_XboxShownBufferHazards<16?jpb_XboxShownBufferHazards:16;
    for(unsigned i=0;i<rows;++i){
        unsigned n=(jpb_XboxShownBufferHazards-rows+i)&15;
        fprintf(log,"shown-buffer frame %u vbl %u\r\n",
            jpb_XboxShownBufferLog[n][0],jpb_XboxShownBufferLog[n][1]);
    }
    fclose(log);
}

/* Diagnostic: [frame&255] = {frame, presented us, first scanned out us,
   buffer}. Scan-out is polled from the AC97 service thread every ~2 ms. */
volatile unsigned jpb_XboxFrameTiming[256][4];
extern unsigned jpb_XboxMicroseconds(void);
static volatile unsigned scanout_last;
void jpb_XboxGpuPollScanout(unsigned now)
{
    unsigned shown=VIDEOREG(PCRTC_START)&0x03ffffff;
    if(shown==scanout_last)return;
    scanout_last=shown;
    unsigned frame=jpb_XboxSmokeFrame;
    for(unsigned back=0;back<4;++back) {
        volatile unsigned *t=jpb_XboxFrameTiming[(frame-back)&255];
        if(t[0]==frame-back && t[3]==shown && t[1] && !t[2]) {t[2]=now;break;}
    }
}
void jpb_XboxGpuPresent(void)
{
    flush_model_batch();
    commit_model_commands();
    VIDEO_MODE mode=XVideoGetMode();
    JPBXboxPresentation presentation=jpb_XboxPresentation(mode);
    if(presentation.top){
        pb_fill(0,0,mode.width,presentation.top,0);
        pb_fill(0,presentation.top+presentation.height,mode.width,
            mode.height-presentation.top-presentation.height,0);
    }
    uint64_t frequency=KeQueryPerformanceFrequency();
    if(frequency){
        jpb_XboxModelTriangleUs=(unsigned)(model_triangle_ticks*1000000u/frequency);
        jpb_XboxEffectsTriangleUs=(unsigned)(effects_triangle_ticks*1000000u/frequency);
        jpb_XboxModelBatchUs=(unsigned)(model_batch_ticks*1000000u/frequency);
    }
    while (pb_busy()) {}
    /* pb_finished() queues the swap; the frame is only marked ready when
       the GPU's PB_FINISHED interrupt reaches the DPC, which can land after
       the next VBlank. Counting VBlanks therefore cannot tell whether the
       previous swap happened, and with two frames pending pbkit's next back
       buffer is the one on screen. Check the scan-out address instead. */
    probe_flash();
    last_finished_buffer=(uint32_t)(uintptr_t)pb_back_buffer()&0x03ffffff;
    {
        volatile unsigned *t=jpb_XboxFrameTiming[jpb_XboxSmokeFrame&255];
        t[2]=0;t[0]=jpb_XboxSmokeFrame;t[3]=last_finished_buffer;t[1]=jpb_XboxMicroseconds();
    }
    while (pb_finished()) {}
    guard_shown_buffer();
    write_flicker_log();
}

void jpb_XboxGpuStats(unsigned frame, unsigned elapsed, unsigned pad, int motion)
{
    if(!diagnostics_overlay)return;
    pb_erase_text_screen();
    pb_print("OpenJPB nxdk GPU diagnostic\nF %u T %u ms pad %04x motion %d\n",
        frame, elapsed, pad, motion);
}

void jpb_XboxGpuProfile(const JPBGameRuntime *runtime)
{
    if(!diagnostics_overlay)return;
    MM_STATISTICS memory={0};
    memory.Length=sizeof(memory);
    MmQueryStatistics(&memory);
    pb_print("ms frame %u world %u models %u effects %u hud %u\n",
        (unsigned)(runtime->profileLastFrameSeconds*1000),
        (unsigned)(runtime->profileLastWorldSeconds*1000),
        (unsigned)(runtime->profileLastModelsSeconds*1000),
        (unsigned)(runtime->profileLastEffectsSeconds*1000),
        (unsigned)(runtime->profileLastHudSeconds*1000));
    pb_print("level batches %u vertices %u command wraps %u\n",submitted_batches,submitted_vertices,command_resets);
    pb_print("HUD upload %u finish %u replay %u\n",
        (unsigned)(runtime->profileLastCompositeUploadSeconds*1000),
        (unsigned)(runtime->profileLastCompositeFinishSeconds*1000),
        (unsigned)(runtime->profileLastHudReplaySeconds*1000));
    pb_print("RAM free %lu KiB textures %u damage events %u\n",
        memory.AvailablePages*4,texture_count,runtime->enemyDamageProcessedCount);
    jpb_XboxAudioStats();
    pb_print("Glow triangles %u type %d UV %d/%d\n",glow_triangles,glow_type,(int)(glow_u*1000),(int)(glow_v*1000));
    /* Text submission is internal to pbkit; give it a fresh buffer. */
    pb_reset();
    command_base=NULL;
    pb_draw_text_screen();
}

static void flush_model_batch(void)
{
    if(!model_batch_count){
        commit_model_commands();
        return;
    }
    uint64_t batch_started=KeQueryPerformanceCounter();
    if(model_array_enabled &&
       model_array_count+model_batch_count>
           JPB_XBOX_MODEL_ARRAY_BYTES/sizeof(XboxModelArrayVertex)){
        commit_model_commands();
        jpb_XboxIdleWaitSite=2;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
        ++jpb_XboxModelArrayWaits;
        model_array_count=0;
    }
    XboxTexture *entry=model_batch_texture;
    int sampler=model_batch_sampler;
    int transparency=model_batch_transparency;
    const int pass=model_batch_pass;
    int state_changed=entry!=triangle_state_texture ||
        sampler!=triangle_state_sampler ||
        transparency!=triangle_state_transparency ||
        triangle_state_model_pass!=pass;
    uint32_t *p=model_command_end?model_command_end:pb_begin();
    if(state_changed){
        ++jpb_XboxGpuStateChanges;
        triangle_state_texture=entry;
        triangle_state_sampler=sampler;
        triangle_state_transparency=transparency;
        triangle_state_model_pass=pass;
        p=pb_push1(p,NV097_SET_TRANSFORM_PROGRAM_START,0);
        p=pb_push2(p,NV097_SET_TEXTURE_OFFSET,
            (uint32_t)entry->pixels&0x03ffffff,entry->format);
        p=pb_push1(p,NV097_SET_TEXTURE_CONTROL1,texture_control1(entry));
        p=pb_push1(p,NV097_SET_TEXTURE_IMAGE_RECT,
            (entry->width<<16)|entry->height);
        p=pb_push1(p,NV097_SET_TEXTURE_ADDRESS,
            (entry->linear || sampler==TEXTURESAMPLER_LINEARCLAMP ||
             sampler==TEXTURSAMPLER_POINTCLAMP)?0x00050505:0x00010101);
        p=pb_push1(p,NV097_SET_TEXTURE_CONTROL0,0x4003ffc0);
        p=pb_push1(p,NV097_SET_TEXTURE_FILTER,
            sampler==TEXTURSAMPLER_POINTCLAMP?0x01012000:0x02022000);
        /* PC el_chavo::EndPoly routes material classes 1 and 2 through the
           transparency pass: no depth write, class 1 additive (SrcAlpha/One),
           class 2 SrcAlpha/InvSrcAlpha. Writing depth from translucent model
           texels hid whatever was drawn behind them afterwards. */
        p=pb_push1(p,NV097_SET_DEPTH_MASK,transparency==0);
        if(!pass){
            p=pb_push1(p,NV097_SET_BLEND_ENABLE,transparency!=0);
            p=pb_push1(p,NV097_SET_BLEND_FUNC_SFACTOR,
                NV097_SET_BLEND_FUNC_SFACTOR_V_SRC_ALPHA);
        }
        p=pb_push1(p,NV097_SET_BLEND_FUNC_DFACTOR,transparency==1?
            NV097_SET_BLEND_FUNC_DFACTOR_V_ONE:
            NV097_SET_BLEND_FUNC_DFACTOR_V_ONE_MINUS_SRC_ALPHA);
    }
    const float u_scale=entry->linear?(float)entry->width:1.0f;
    const float v_scale=texture_v_scale(entry);
    if(model_array_enabled && pass){
        XboxModelArrayVertex *base=model_array_vertices+model_array_count;
        for(unsigned i=0;i<model_batch_count;++i){
            const JPBSoftwareMaterialVertex *v=&model_batch_vertices[i];
            XboxModelArrayVertex *out=base+i;
            float inverse=v->inverseDepth>0?v->inverseDepth:1;
            float z=1.00010001f-1.00010001f*(inverse/10240.0f);
            int tint=v->red>0 && v->green>0 && v->blue>0 && v->alpha>0;
            out->position[0]=v->x*output_x_per_canvas;
            out->position[1]=output_top+v->y*output_y_per_canvas;
            out->position[2]=z*16777215;
            out->position[3]=1;
            out->color[0]=tint?v->red/255.0f:1;
            out->color[1]=tint?v->green/255.0f:1;
            out->color[2]=tint?v->blue/255.0f:1;
            out->color[3]=1;
            out->uv[0]=v->u*inverse*u_scale;
            out->uv[1]=v->v*inverse*v_scale;
            out->uv[2]=0;
            out->uv[3]=inverse;
        }
        model_array_count+=model_batch_count;
        const uintptr_t address=(uintptr_t)base;
        static const unsigned attributes[3]={0,3,9};
        static const unsigned offsets[3]={0,16,32};
        for(unsigned i=0;i<3;++i){
            p=pb_push1(p,NV097_SET_VERTEX_DATA_ARRAY_FORMAT+attributes[i]*4,
                NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F |
                (4<<4) | (sizeof(XboxModelArrayVertex)<<8));
            p=pb_push1(p,NV097_SET_VERTEX_DATA_ARRAY_OFFSET+attributes[i]*4,
                (address+offsets[i])&0x03ffffff);
        }
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLES);
        /* DRAW_ARRAYS carries count-1 in 8 bits: at most 255 vertices per
           call (a multiple of 3 keeps triangles whole). */
        for(unsigned start=0;start<model_batch_count;start+=255){
            unsigned n=model_batch_count-start; if(n>255)n=255;
            p=pb_push1(p,0x40000000|NV097_DRAW_ARRAYS,((n-1)<<24)|start);
        }
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
    }else{
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLES);
        for(unsigned i=0;i<model_batch_count;++i){
            const JPBSoftwareMaterialVertex *v=&model_batch_vertices[i];
            float inverse,z,r,g,blue,alpha;
            if(pass){
                inverse=v->inverseDepth>0?v->inverseDepth:1;
                z=1.00010001f-1.00010001f*(inverse/10240.0f);
                int tint=v->red>0 && v->green>0 && v->blue>0 && v->alpha>0;
                r=tint?v->red*(1.0f/255.0f):1;
                g=tint?v->green*(1.0f/255.0f):1;
                blue=tint?v->blue*(1.0f/255.0f):1;
                alpha=1;
            }else{
                /* PC VSImmediate emits W=1, so screen-space effects
                   interpolate UVs affinely, and already supplies clip depth;
                   re-projecting it would misplace effects against actors and
                   the world. Opaque effects keep a 0.1 colour floor. */
                inverse=1;
                z=v->clipDepth;
                r=v->red*(1.0f/255.0f);
                g=v->green*(1.0f/255.0f);
                blue=v->blue*(1.0f/255.0f);
                alpha=v->alpha*(1.0f/255.0f);
                if(transparency==0){
                    /* PC PSImmediateOpaque draws with blending off, so
                       vertex alpha never removes texels; only all-zero
                       samples discard. Here the alpha test (texel alpha
                       x vertex alpha > 0) carries that colour key, so a
                       zero vertex alpha (Mini2's cube world) must not
                       reach it. */
                    alpha=1;
                    r=fmaxf(r,0.1f); g=fmaxf(g,0.1f); blue=fmaxf(blue,0.1f);
                }
            }
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+3*16,r,g,blue,alpha);
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+9*16,
                v->u*inverse*u_scale,
                v->v*inverse*v_scale,0,inverse);
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M,
                v->x*output_x_per_canvas,
                output_top+v->y*output_y_per_canvas,z*16777215,1);
        }
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
    }
    model_command_end=p;
    ++model_command_batches;
    if(model_command_batches>=8 ||
       (unsigned)(p-command_base)*sizeof(uint32_t)>=
           JPB_XBOX_PUSHBUFFER_SIZE-JPB_XBOX_PUSHBUFFER_MARGIN){
        pb_end(p);
        model_command_end=NULL;
        model_command_batches=0;
        if((unsigned)(p-command_base)*sizeof(uint32_t)>=
           JPB_XBOX_PUSHBUFFER_SIZE-JPB_XBOX_PUSHBUFFER_MARGIN){
            pb_reset();
            command_base=NULL;
            ++command_resets;
        }
    }
    model_batch_count=0;
    ++jpb_XboxModelBatchFlushes;
    model_batch_ticks+=KeQueryPerformanceCounter()-batch_started;
}

void jpb_XboxGpuGarbageCollect(void)
{
    jpb_XboxIdleWaitSite=3;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
    for(unsigned i=0;i<texture_count;++i){
        if(textures[i].pixels)MmFreeContiguousMemory(textures[i].pixels);
    }
    memset(textures,0,sizeof(textures));
    memset(texture_hash,0,sizeof(texture_hash));
    texture_count=0;
    jpb_XboxTextureCount=0;
    jpb_XboxRawTextureBytes=0;
    last_texture=NULL;
    triangle_state_texture=NULL;
    model_batch_texture=NULL;
    jpb_XboxGpuReleaseFrontendTexture();
}

/* The movie/software-frame upload texture is only needed while a movie
   plays; at 512x288 it is as large as the biggest menu image, so keeping it
   resident after the boot movies starved later menu uploads. */
void jpb_XboxGpuReleaseFrontendTexture(void)
{
    if(frontend_texture){
        jpb_XboxIdleWaitSite=4;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
        MmFreeContiguousMemory(frontend_texture);
        frontend_texture=NULL;
    }
    frontend_texture_width=frontend_texture_height=0;
    frontend_texture_pitch=0;
}

void jpb_XboxGpuShutdown(void)
{
    jpb_XboxGpuGarbageCollect();
    if(model_array_vertices){
        MmFreeContiguousMemory(model_array_vertices);
        model_array_vertices=NULL;
    }
    model_array_enabled=0;
    jpb_XboxModelArrayActive=0;
    pb_kill();
}

int jpb_XboxGpuTriangle(void *unused, const JPBSoftwareMaterialVertex *a,
    const JPBSoftwareMaterialVertex *b, const JPBSoftwareMaterialVertex *c,
    const JPBSoftwareTexture *texture)
{
    jpb_XboxGpuStage=40;
    ++jpb_XboxGpuTriangleCalls;
#if JPB_XBOX_TRIANGLE_PROFILE
    uint64_t sink_started=KeQueryPerformanceCounter();
#define JPB_TRIANGLE_END() do { \
    uint64_t ticks=KeQueryPerformanceCounter()-sink_started; \
    if(model_pass)model_triangle_ticks+=ticks; \
    else effects_triangle_ticks+=ticks; \
} while(0)
#else
#define JPB_TRIANGLE_END() ((void)0)
#endif
    (void)unused;
    if(!glow_source && glow_scan_frame!=jpb_XboxSmokeFrame){
        glow_scan_frame=jpb_XboxSmokeFrame;
        ++jpb_XboxGlowScanCount;
        for(unsigned i=0;i<JPB_TEXTURE_MATERIAL_CAPACITY;++i)
            if(g_material[i].texture && strstr(g_material[i].filename,"a_glow")) {
                glow_texture=(JPBSoftwareTexture *)g_material[i].texture;
                glow_source=glow_texture->pixels;
                break;
            }
    }
    XboxTexture *entry = resolve(texture,NULL,0);
    if (!entry) {
        JPB_TRIANGLE_END();
        return 0;
    }
    if(texture && texture->pixels==glow_source) {
        ++glow_triangles;glow_type=texture->materialType;glow_u=a->u;glow_v=a->v;
        if(jpb_XboxSmokeFrame==650 && jpb_XboxGlowCaptureCount+3<=384) {
            jpb_XboxGlowCaptureVertices[jpb_XboxGlowCaptureCount++]=*a;
            jpb_XboxGlowCaptureVertices[jpb_XboxGlowCaptureCount++]=*b;
            jpb_XboxGlowCaptureVertices[jpb_XboxGlowCaptureCount++]=*c;
        }
    }
    /* PSModel discards sampled RGB==0. Entirely black masks (transabr)
       therefore emit no fragments, including no depth writes. */
    if(model_pass && entry->zero_rgb){
        JPB_TRIANGLE_END();
        return 1;
    }
    int transparency=texture?texture->materialType:0;
    int sampler=texture?texture->samplerType:0;
    /* Models and effects batch consecutive same-state triangles into one
       begin/end block, in submission order. */
    if(model_batch_count &&
       (entry!=model_batch_texture || sampler!=model_batch_sampler ||
        transparency!=model_batch_transparency || model_batch_pass!=model_pass))
        flush_model_batch();
    if(!model_batch_count){
        model_batch_texture=entry;
        model_batch_sampler=sampler;
        model_batch_transparency=transparency;
        model_batch_pass=model_pass;
    }
    model_batch_vertices[model_batch_count++]=*a;
    model_batch_vertices[model_batch_count++]=*b;
    model_batch_vertices[model_batch_count++]=*c;
    if(model_batch_count==JPB_XBOX_MODEL_BATCH_VERTICES)flush_model_batch();
    JPB_TRIANGLE_END();
    return 1;
#undef JPB_TRIANGLE_END
}

/* The NV2A vertex program emits screen coordinates, after division by W.
   Clip triangles before that division, as the PC's D3D clip stage does.
   Otherwise triangles crossing/behind the eye create stretched polygons. */
static float level_depth(const JPBSoftwareLevelVertex *v,const MATRIX *view)
{
    return v->position.vx*view->m[2][0]+v->position.vy*view->m[2][1]+
        v->position.vz*view->m[2][2]+view->t[2];
}

static unsigned clip_level_plane(const JPBSoftwareLevelVertex *in,unsigned n,
    JPBSoftwareLevelVertex *out,const MATRIX *view,float plane,int far_plane)
{
    unsigned written=0;
    for(unsigned i=0;i<n;++i) {
        const JPBSoftwareLevelVertex *a=&in[(i+n-1)%n],*b=&in[i];
        float da=level_depth(a,view)-plane,db=level_depth(b,view)-plane;
        if(far_plane) {da=-da;db=-db;}
        if((da>=0)!=(db>=0)) {
            float t=da/(da-db);
            float av[11],bv[11],result[11];
            memcpy(av,a,sizeof(av));memcpy(bv,b,sizeof(bv));
            for(unsigned k=0;k<11;++k)result[k]=av[k]+t*(bv[k]-av[k]);
            memcpy(&out[written++],result,sizeof(result));
        }
        if(db>=0)out[written++]=*b;
    }
    return written;
}

static void draw_clipped_level(const JPBSoftwareLevelBatch *batch,const uint16_t *indices,
    unsigned first,unsigned count,const MATRIX *view)
{
    for(unsigned i=0;i<count;i+=3) {
        JPBSoftwareLevelVertex source[3],near_poly[6],poly[6];
        for(unsigned j=0;j<3;++j)
            jpb_XboxLevelDecodeVertex(batch,
                indices?indices[first+i+j]:first+i+j,&source[j]);
        unsigned n=clip_level_plane(source,3,near_poly,view,1,0);
        n=clip_level_plane(near_poly,n,poly,view,10000,1);
        /* Decoded colors are 0..255. The level shader scales vertex color
           by c8.x, set for the vertex arrays: 1 for packed unsigned-byte
           colors (already 0..1), 1/255 for float colors. Match the packed
           arrays here; unscaled, clipped triangles drew at full brightness
           (FED's near floor was lighter than on PC). */
        const float color_scale=jpb_XboxLevelUsesPackedVertices()?1.0f/255.0f:1.0f;
        for(unsigned j=1;j+1<n;++j) {
            const JPBSoftwareLevelVertex *tri[3]={&poly[0],&poly[j],&poly[j+1]};
            uint32_t *p=pb_begin();
            p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLES);
            for(unsigned k=0;k<3;++k) {
                const JPBSoftwareLevelVertex *v=tri[k];
                p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+3*16,v->red*color_scale,
                    v->green*color_scale,v->blue*color_scale,v->alpha*color_scale);
                p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+9*16,v->u,v->v,0,1);
                p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+10*16,v->uvScrollU,v->uvScrollV,0,1);
                p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M,v->position.vx,v->position.vy,v->position.vz,1);
            }
            p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
            pb_end(p);
            submitted_vertices+=3;
        }
    }
}

void jpb_XboxGpuTransparencyProbe(void)
{
    /* Show the loaded glow texture over dark gray when available; otherwise
       use the four-color upload probe. Opt-in diagnostic only. */
    static uint32_t probe_pixels[2*2],backdrop_pixels[2*2];
    static int initialized;
    if(!initialized) {
        static const uint32_t colors[4]={0,0xff0000ff,0x80ff0000,0xff00ff00};
        for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x) {
            probe_pixels[y*2+x]=colors[x+2*y];
            backdrop_pixels[y*2+x]=0xff202020;
        }
        initialized=1;
    }
    JPBSoftwareTexture backdrop={0},probe={0};
    backdrop.pixels=backdrop_pixels;backdrop.width=backdrop.height=backdrop.stridePixels=2;
    probe.pixels=probe_pixels;probe.width=probe.height=probe.stridePixels=2;
    if(glow_texture)probe=*glow_texture;
    probe.materialType=2;probe.samplerType=TEXTURSAMPLER_POINTCLAMP;
    JPBSoftwareMaterialVertex v[4]={0};
    for(unsigned i=0;i<4;++i) {
        v[i].x=220+(i&1)*80;v[i].y=150+(i>>1)*80;
        v[i].inverseDepth=1;v[i].u=i&1;v[i].v=i>>1;
        v[i].red=v[i].green=v[i].blue=v[i].alpha=255;
    }
    jpb_XboxGpuEffectsBegin(NULL,NULL,NULL);
    jpb_XboxGpuTriangle(NULL,&v[0],&v[1],&v[2],&backdrop);
    jpb_XboxGpuTriangle(NULL,&v[2],&v[1],&v[3],&backdrop);
    jpb_XboxGpuTriangle(NULL,&v[0],&v[1],&v[2],&probe);
    jpb_XboxGpuTriangle(NULL,&v[2],&v[1],&v[3],&probe);
}

int jpb_XboxGpuLevel(void *user, const JPBSoftwareLevelMesh *mesh, JPBLevelFbxMeshPass pass,
    const JPBSoftwareJpxScene *world, MATRIX *view, JPBSoftwareFramebuffer *fb, uint32_t clear,
    JPBSoftwareTextureResolver resolver, void *textures_user, JPBSoftwareDepthBuffer *depth,
    JPBSoftwareRenderStats *stats)
{
    flush_model_batch();
    commit_model_commands();
    jpb_XboxGpuStage=50+(unsigned)pass;
    /* Transparent and glass level passes are deferred until after the
       models. Leaving the model state set made world textures resolve to
       same-named MODEL BC1 files (Palace leaf1 drew as the yellow model
       leaf). */
    model_pass=0;
    triangle_state_texture=NULL;
    jpb_XboxGpuLastPass=(unsigned)pass;
    (void)user;
    if (mesh) {
        const uint64_t level_started=KeQueryPerformanceCounter();
        const int packed=jpb_XboxLevelUsesPackedVertices();
        if(mesh->levelIndex>=0 && mesh->levelIndex<JPB_LEVEL_NAME_COUNT)
            bc1_level_name=sLevelNames[mesh->levelIndex];
        uint32_t *p = pb_begin();
        float constants[28];
        for (unsigned row=0; row<3; ++row) {
            for (unsigned col=0; col<3; ++col) constants[row*4+col]=view->m[row][col];
            constants[row*4+3]=(float)view->t[row];
        }
        constants[13]=1.0f/tanf(0.9250245094299316f*0.5f);
        constants[12]=constants[13]*(float)fb->height/(float)fb->width;
        constants[14]=10000.0f/9999.0f; constants[15]=-constants[14];
        constants[16]=g_levelUVScroll.vx; constants[17]=g_levelUVScroll.vy;
        constants[18]=constants[19]=0;
        /* cgc literal constants emitted in level.inl, c5/c6. */
        constants[20]=0; constants[21]=1;
        constants[22]=(float)XVideoGetMode().width*0.5f;
        constants[23]=(float)XVideoGetMode().height*0.5f;
        constants[24]=16777215; constants[25]=0.1f;
        constants[26]=constants[27]=0;
        jpb_XboxLevelSetFrustum(view,constants[12],constants[13]);
        /* Preserve the authored frustum and shader bytecode. Only compress
           projected Y around the existing framebuffer center for 4:3. */
        VIDEO_MODE output_mode=XVideoGetMode();
        JPBXboxPresentation presentation=jpb_XboxPresentation(output_mode);
        constants[13]*=(float)presentation.height/(float)output_mode.height;
        p=pb_push1(p,NV097_SET_TRANSFORM_PROGRAM_START,32);
        p=pb_push1(p,NV097_SET_TRANSFORM_CONSTANT_LOAD,96);
        pb_push(p++,NV097_SET_TRANSFORM_CONSTANT,28); memcpy(p,constants,sizeof(constants)); p+=28;
        p=pb_push1(p,NV097_SET_TRANSFORM_CONSTANT_LOAD,104);
        p=pb_push4f(p,NV097_SET_TRANSFORM_CONSTANT,
            packed?1.0f:1.0f/255.0f,0,0,0);
        p=pb_push1(p,NV097_SET_DEPTH_MASK,pass!=JPB_LEVEL_FBX_PASS_GLASS);
        p=pb_push1(p,NV097_SET_BLEND_ENABLE,pass!=JPB_LEVEL_FBX_PASS_OPAQUE);
        /* PC PSWorld discards transparent-pass fragments below 0.1 alpha. */
        p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,pass==JPB_LEVEL_FBX_PASS_TRANSPARENT);
        p=pb_push1(p,NV097_SET_ALPHA_FUNC,NV097_SET_ALPHA_FUNC_V_GEQUAL);
        p=pb_push1(p,NV097_SET_ALPHA_REF,26);
        p=pb_push1(p,NV097_SET_BLEND_FUNC_SFACTOR,NV097_SET_BLEND_FUNC_SFACTOR_V_SRC_ALPHA);
        p=pb_push1(p,NV097_SET_BLEND_FUNC_DFACTOR,NV097_SET_BLEND_FUNC_DFACTOR_V_ONE_MINUS_SRC_ALPHA);
        pb_end(p);
        /* The transparent pass writes depth, like PC PSWorld. With the
           reduced Xbox textures a cut-out's soft alpha edge spans several
           screen pixels instead of under one; written to depth, it hid the
           translucent surfaces drawn after it and left dark outlines (Gungan
           arena railings). Draw solid texels (alpha >= 0.5) with depth
           writes, then the softer remainder blended without them. */
        const unsigned splits=pass==JPB_LEVEL_FBX_PASS_TRANSPARENT?2:1;
        for (unsigned split=0;split<splits;++split) {
        if(splits==2){
            p=pb_begin();
            p=pb_push1(p,NV097_SET_DEPTH_MASK,split==0);
            p=pb_push1(p,NV097_SET_ALPHA_FUNC,split==0?
                NV097_SET_ALPHA_FUNC_V_GEQUAL:NV097_SET_ALPHA_FUNC_V_LESS);
            p=pb_push1(p,NV097_SET_ALPHA_REF,128);
            pb_end(p);
        }
        for (unsigned i=0;i<mesh->batchCount;++i) {
            const JPBSoftwareLevelBatch *batch=&mesh->batches[i];
            if (batch->pass!=pass || !(jpb_XboxLevelPassMask&(1u<<pass))) continue;
            ++jpb_XboxLevelDrawStats[0];
            if (!jpb_ShouldDrawFbxMesh(mesh->levelIndex,pass,batch->meshCount,batch->meshIndex,batch->meshName)) {
                ++jpb_XboxLevelDrawStats[1];
                continue;
            }
            /* Do not decode/upload materials for an entirely invisible batch. */
            int visible=0;
            for(unsigned first=0;first<batch->vertexCount;first+=252)
                if(jpb_XboxLevelChunkVisible(i,first)) { visible=1; break; }
            if(!visible){++jpb_XboxLevelDrawStats[2];continue;}
            ++jpb_XboxLevelDrawStats[3];
            JPBSoftwareTexture texture={0};
            if (batch->textureName[0] && !resolver(textures_user,batch->textureName,&texture)) {
                debugPrint("GPU texture lookup failed: %s\n",batch->textureName);
                return JPB_SOFTWARE_RENDER_INVALID_ARGUMENT;
            }
            XboxTexture *entry=resolve(batch->textureName[0] ? &texture : NULL,
                pass==JPB_LEVEL_FBX_PASS_OPAQUE?batch->textureName:NULL,1);
            if (!entry) {
                debugPrint("GPU upload failed: %s %ux%u cache=%u\n",batch->textureName,
                    (unsigned)texture.width,(unsigned)texture.height,texture_count);
                return JPB_SOFTWARE_RENDER_INVALID_ARGUMENT;
            }
            ++submitted_batches;
            p=pb_begin();
            p=pb_push2(p,NV097_SET_TEXTURE_OFFSET,(uint32_t)entry->pixels&0x03ffffff,entry->format);
            p=pb_push1(p,NV097_SET_TEXTURE_CONTROL1,texture_control1(entry));
            p=pb_push1(p,NV097_SET_TRANSFORM_CONSTANT_LOAD,103);
            p=pb_push4f(p,NV097_SET_TRANSFORM_CONSTANT,
                entry->linear?entry->width:1,texture_v_scale(entry),0,0);
            p=pb_push1(p,NV097_SET_TEXTURE_IMAGE_RECT,(entry->width<<16)|entry->height);
            /* Linear (non-swizzled) textures only support clamp addressing on
               real NV2A; wrap on one raises "object state invalid" at the
               first draw (Palace's untextured batches use the linear 1x1
               white texture). XEMU accepts it. */
            p=pb_push1(p,NV097_SET_TEXTURE_ADDRESS,entry->linear?0x00050505:0x00010101);
            p=pb_push1(p,NV097_SET_TEXTURE_CONTROL0,0x4003ffc0);
            p=pb_push1(p,NV097_SET_TEXTURE_FILTER,0x02022000);
            pb_end(p);
            /* Offset each draw's base, avoiding the hardware's 16-bit index limit. */
            for (unsigned first=0;first<batch->vertexCount;) {
                unsigned count=batch->vertexCount-first; if(count>252)count=252;
                if(!jpb_XboxLevelChunkVisible(i,first)) {
                    first+=count;
                    continue;
                }
                const uint16_t *indices=jpb_XboxLevelIndices(i);
                const uint16_t *draw_indices=indices;
                unsigned draw_first=first,draw_count=count;
                uint16_t kept[252];
                ++level_counts[0];
                if(jpb_XboxLevelChunkNeedsDepthClip(i,first)) {
                    const uint64_t classify_started=KeQueryPerformanceCounter();
                    uint64_t clipped_ticks=0;
                    ++level_counts[1];
                    if(!indices) {
                        draw_clipped_level(batch,indices,first,count,view);
                        first+=count;
                        continue;
                    }
                    /* The chunk's bounds cross the near or far plane, but
                       most of its triangles usually do not. Clip only the
                       crossing ones on the CPU, drop those wholly outside,
                       and draw the rest through the vertex arrays (Palace
                       sent ~10k triangles a frame through the CPU path). */
                    unsigned kept_count=0;
                    int group_class=1;
                    for(unsigned t=0;t<count;t+=3) {
                        /* Whole 12-triangle groups inside or outside the
                           depth range skip the per-triangle reads of the
                           write-combined vertices (level.c). */
                        if(t%36==0)group_class=jpb_XboxLevelGroupTest?
                            jpb_XboxLevelGroupDepthClass(i,first,t/36):1;
                        if(group_class==0) {
                            kept[kept_count++]=indices[first+t];
                            kept[kept_count++]=indices[first+t+1];
                            kept[kept_count++]=indices[first+t+2];
                            continue;
                        }
                        if(group_class==2)continue;
                        int inside=0,before=0,beyond=0;
                        for(unsigned k=0;k<3;++k) {
                            const float *position=
                                jpb_XboxLevelVertexPosition(batch,indices[first+t+k]);
                            float d=position[0]*view->m[2][0]+position[1]*view->m[2][1]+
                                position[2]*view->m[2][2]+view->t[2];
                            if(d<1.0f)++before;
                            else if(d>10000.0f)++beyond;
                            else ++inside;
                        }
                        if(inside==3) {
                            kept[kept_count++]=indices[first+t];
                            kept[kept_count++]=indices[first+t+1];
                            kept[kept_count++]=indices[first+t+2];
                        } else if(before!=3 && beyond!=3) {
                            const uint64_t clip_started=KeQueryPerformanceCounter();
                            draw_clipped_level(batch,indices,first+t,3,view);
                            clipped_ticks+=KeQueryPerformanceCounter()-clip_started;
                            ++level_counts[2];
                        }
                    }
                    level_ticks[2]+=clipped_ticks;
                    level_ticks[1]+=KeQueryPerformanceCounter()-classify_started-clipped_ticks;
                    if(!kept_count) {
                        first+=count;
                        continue;
                    }
                    draw_indices=kept;draw_first=0;draw_count=kept_count;
                }
                submitted_vertices+=draw_count;
                level_counts[3]+=draw_count;
                unsigned stride=packed?32:44;
                uintptr_t base=(uintptr_t)batch->vertices+(indices?0:first)*stride;
                static const unsigned attributes[4]={0,3,9,10};
                static const unsigned sizes[4]={3,4,2,2};
                static const unsigned offsets[4]={0,20,12,36};
                p=pb_begin();
                for(unsigned a=0;a<4;++a) {
                    unsigned format_type=packed && a==1
                        ?NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_UB_OGL
                        :NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F;
                    unsigned offset=packed && a==3?24:offsets[a];
                    p=pb_push1(p,NV097_SET_VERTEX_DATA_ARRAY_FORMAT+attributes[a]*4,
                        format_type | (sizes[a]<<4) | (stride<<8));
                    p=pb_push1(p,NV097_SET_VERTEX_DATA_ARRAY_OFFSET+attributes[a]*4,(base+offset)&0x03ffffff);
                }
                pb_end(p);
                /* pbkit limits each begin/end block to 128 DWORDs. Keep
                   vertex bindings separate and index draws at <=240 indices
                   (125 DWORDs including primitive begin/end). */
                if(indices) {
                    for(unsigned start=0;start<draw_count;) {
                        unsigned n=draw_count-start; if(n>240)n=240;
                        unsigned j=0;
                        p=pb_begin();
                        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLES);
                        if(n>=2) {
                            pb_push(p++,0x40000000|NV097_ARRAY_ELEMENT16,n/2);
                            for(;j+1<n;j+=2)
                                *p++=draw_indices[draw_first+start+j]|
                                    ((uint32_t)draw_indices[draw_first+start+j+1]<<16);
                        }
                        if(j<n)p=pb_push1(p,NV097_ARRAY_ELEMENT32,draw_indices[draw_first+start+j]);
                        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
                        pb_end(p);
                        start+=n;
                    }
                } else {
                    p=pb_begin();
                    p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLES);
                    p=pb_push1(p,0x40000000|NV097_DRAW_ARRAYS,(count-1)<<24);
                    p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
                    pb_end(p);
                }
                first+=count;
            }
        }
        }
        jpb_XboxGpuStage=59;
        level_ticks[0]+=KeQueryPerformanceCounter()-level_started;
        return JPB_SOFTWARE_RENDER_OK;
    }
    return jpb_SoftwareRenderJpxMaterializedToSink(world, view, fb, clear, resolver,
        textures_user, depth, jpb_XboxGpuTriangle, NULL, stats);
}

/* Match PC PSGameplayComposite exactly: black + world*(white-black).
   Two fixed-function blend passes avoid a world framebuffer readback. */
int jpb_XboxGpuComposite(void *user, enum JPBGameRuntimeGameplayCompositeStage stage,
    const JPBSoftwareFramebuffer *fb, JPBSoftwareRenderStats *stats)
{
    flush_model_batch();
    commit_model_commands();
    jpb_XboxGpuStage=70+(unsigned)stage;
    static uint32_t *black, *gain;
    static uint32_t *black_cpu;
    static int canvas_width,canvas_height;
    static unsigned canvas_pitch;
    VIDEO_MODE output_mode=XVideoGetMode();
    (void)user; (void)stats;
    if (!fb || fb->width<=0 || fb->height<=0 ||
        fb->width>1024 || fb->height>768 ||
        output_mode.width<=0 || output_mode.height<=0)return 0;
    if(canvas_width!=fb->width || canvas_height!=fb->height){
        jpb_XboxIdleWaitSite=5;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
        if(black)MmFreeContiguousMemory(black);
        if(gain)MmFreeContiguousMemory(gain);
        free(black_cpu);
        black=gain=black_cpu=NULL;
        canvas_width=fb->width;
        canvas_height=fb->height;
        canvas_pitch=((unsigned)fb->width*4+63u)&~63u;
        black_cpu=malloc((size_t)fb->width*fb->height*sizeof(uint32_t));
        black=MmAllocateContiguousMemoryEx(canvas_pitch*fb->height,0,
            0x03ffafff,0,PAGE_READWRITE|PAGE_WRITECOMBINE);
        gain=MmAllocateContiguousMemoryEx(canvas_pitch*fb->height,0,
            0x03ffafff,0,PAGE_READWRITE|PAGE_WRITECOMBINE);
    }
    if (!black || !gain || !black_cpu) return 0;
    if (stage!=JPB_GAMEPLAY_COMPOSITE_FINISH) {
        jpb_XboxGpuStage=80+(unsigned)stage;
        jpb_XboxIdleWaitSite=6;while(pb_busy()){}jpb_XboxIdleWaitSite=0;
        jpb_XboxGpuStage=85+(unsigned)stage;
        for (unsigned y=0;y<(unsigned)fb->height;++y)
            for(unsigned x=0;x<(unsigned)fb->width;++x) {
            unsigned offset=y*(unsigned)fb->width+x;
            unsigned gpu_offset=y*(canvas_pitch/4)+x;
            uint32_t color=fb->pixels[y*fb->stridePixels+x];
            if(stage==JPB_GAMEPLAY_COMPOSITE_HUD_BLACK) {
                black_cpu[offset]=color;
                black[gpu_offset]=color|0xff000000;
            }
            else {
                uint32_t value=0xff000000;
                for(unsigned shift=0;shift<24;shift+=8) {
                    int difference=((color>>shift)&255)-((black_cpu[offset]>>shift)&255);
                    value|=(unsigned)(difference>0?difference:0)<<shift;
                }
                gain[gpu_offset]=value;
            }
        }
        return 1;
    }
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_TRANSFORM_PROGRAM_START,0);
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,0);
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_BLEND_ENABLE,1);
    p=pb_push1(p,NV097_SET_TEXTURE_ADDRESS,0x00050505);
    p=pb_push1(p,NV097_SET_TEXTURE_CONTROL0,0x4003ffc0);
    p=pb_push1(p,NV097_SET_TEXTURE_FILTER,0x02022000);
    p=pb_push1(p,NV097_SET_TEXTURE_CONTROL1,canvas_pitch<<16);
    p=pb_push1(p,NV097_SET_TEXTURE_IMAGE_RECT,
        ((unsigned)fb->width<<16)|(unsigned)fb->height);
    pb_end(p);
    for(unsigned pass=0;pass<2;++pass) {
        p=pb_begin();
        p=pb_push2(p,NV097_SET_TEXTURE_OFFSET,(uint32_t)(pass?black:gain)&0x03ffffff,
            JPB_TEXTURE_FORMAT_BASE|(NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8R8G8B8<<8)|(1<<16));
        p=pb_push1(p,NV097_SET_BLEND_FUNC_SFACTOR,pass?NV097_SET_BLEND_FUNC_SFACTOR_V_ONE:NV097_SET_BLEND_FUNC_SFACTOR_V_ZERO);
        p=pb_push1(p,NV097_SET_BLEND_FUNC_DFACTOR,pass?NV097_SET_BLEND_FUNC_DFACTOR_V_ONE:NV097_SET_BLEND_FUNC_DFACTOR_V_SRC_COLOR);
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_TRIANGLE_STRIP);
        for(unsigned i=0;i<4;++i) {
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+3*16,1,1,1,1);
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M+9*16,
                (i&1)?(float)fb->width:0,
                (i&2)?(float)fb->height:0,0,1);
            p=pb_push4f(p,NV097_SET_VERTEX_DATA4F_M,
                (i&1)?(float)output_mode.width:0,
                output_top+((i&2)?output_y_per_canvas*JPB_XBOX_CANVAS_HEIGHT:0),0,1);
        }
        p=pb_push1(p,NV097_SET_BEGIN_END,NV097_SET_BEGIN_END_OP_END);
        pb_end(p);
    }
    return 1;
}

int jpb_XboxGpuPresentFrontend(const JPBSoftwareFramebuffer *fb)
{
    VIDEO_MODE output_mode = XVideoGetMode();
    JPBXboxPresentation area=jpb_XboxPresentation(output_mode);
    uint32_t *p;

    if (fb == NULL || fb->pixels == NULL || fb->width <= 0 ||
        fb->height <= 0 || fb->stridePixels < fb->width ||
        output_mode.width <= 0 || output_mode.height <= 0) {
        return 0;
    }
    if (frontend_texture_width != fb->width ||
        frontend_texture_height != fb->height) {
        while (pb_busy()) {}
        if (frontend_texture != NULL)
            MmFreeContiguousMemory(frontend_texture);
        frontend_texture_width = fb->width;
        frontend_texture_height = fb->height;
        frontend_texture_pitch = ((unsigned)fb->width * 4u + 63u) & ~63u;
        frontend_texture = MmAllocateContiguousMemoryEx(
            frontend_texture_pitch * (unsigned)fb->height,
            0, 0x03ffafff, 0, PAGE_READWRITE | PAGE_WRITECOMBINE);
    }
    if (frontend_texture == NULL) return 0;

    while (pb_busy()) {}
    for (int y = 0; y < fb->height; ++y) {
        memcpy(
            frontend_texture +
                (size_t)y * (frontend_texture_pitch / 4u),
            fb->pixels + (size_t)y * (size_t)fb->stridePixels,
            (size_t)fb->width * sizeof(uint32_t));
    }

    flush_model_batch();
    commit_model_commands();
    p = pb_begin();
    p = pb_push1(p, NV097_SET_TRANSFORM_PROGRAM_START, 0);
    p = pb_push1(p, NV097_SET_DEPTH_TEST_ENABLE, 0);
    p = pb_push1(p, NV097_SET_DEPTH_MASK, 0);
    p = pb_push1(p, NV097_SET_ALPHA_TEST_ENABLE, 0);
    p = pb_push1(p, NV097_SET_BLEND_ENABLE, 0);
    p = pb_push1(p, NV097_SET_TEXTURE_ADDRESS, 0x00050505);
    p = pb_push1(p, NV097_SET_TEXTURE_CONTROL0, 0x4003ffc0);
    p = pb_push1(p, NV097_SET_TEXTURE_FILTER, 0x02022000);
    p = pb_push1(p, NV097_SET_TEXTURE_CONTROL1,
        frontend_texture_pitch << 16);
    p = pb_push1(p, NV097_SET_TEXTURE_IMAGE_RECT,
        ((unsigned)fb->width << 16) | (unsigned)fb->height);
    p = pb_push2(p, NV097_SET_TEXTURE_OFFSET,
        (uint32_t)frontend_texture & 0x03ffffff,
        JPB_TEXTURE_FORMAT_BASE |
            (NV097_SET_TEXTURE_FORMAT_COLOR_LU_IMAGE_A8R8G8B8 << 8) |
            (1 << 16));
    p = pb_push1(p, NV097_SET_BEGIN_END,
        NV097_SET_BEGIN_END_OP_TRIANGLE_STRIP);
    for (unsigned i = 0; i < 4; ++i) {
        p = pb_push4f(p, NV097_SET_VERTEX_DATA4F_M + 3 * 16,
            1, 1, 1, 1);
        p = pb_push4f(p, NV097_SET_VERTEX_DATA4F_M + 9 * 16,
            (i & 1) ? (float)fb->width : 0,
            (i & 2) ? (float)fb->height : 0, 0, 1);
        p = pb_push4f(p, NV097_SET_VERTEX_DATA4F_M,
            (i & 1) ? (float)area.width : 0,
            (float)area.top + ((i & 2) ? (float)area.height : 0), 0, 1);
    }
    p = pb_push1(p, NV097_SET_BEGIN_END,
        NV097_SET_BEGIN_END_OP_END);
    pb_end(p);
    return 1;
}

/* Authored sizes of 2D images that staging reduced (tools/write_image_sizes.py).
   Menu and HUD code cut sub-images in authored pixel coordinates. */
typedef struct XboxImageSize {
    char path[60];
    uint16_t width, height;
} XboxImageSize;
static XboxImageSize *image_sizes;
static unsigned image_size_count;
static int image_sizes_loaded;

static unsigned image_size_capacity;

static void read_image_sizes(const char *path)
{
    FILE *file;
    char line[128];
    unsigned capacity=image_size_capacity;
    file=fopen(path,"rb");
    if(!file)return;
    while(fgets(line,sizeof(line),file)){
        XboxImageSize entry;
        unsigned width,height;
        if(sscanf(line,"%59s %u %u",entry.path,&width,&height)!=3)continue;
        entry.width=(uint16_t)width;
        entry.height=(uint16_t)height;
        if(image_size_count==capacity){
            unsigned grown=capacity?capacity*2:256;
            XboxImageSize *resized=realloc(image_sizes,grown*sizeof(*resized));
            if(!resized)break;
            image_sizes=resized;
            capacity=grown;
        }
        image_sizes[image_size_count++]=entry;
    }
    image_size_capacity=capacity;
    fclose(file);
}

/* Converted mod packages carry the authored sizes of the screen images that
   conversion reduced, keyed by the same res-relative paths. They are read
   first: the first exact match wins and a package overlays the stock image. */
static void read_package_image_sizes(const char *directory,void *user)
{
    char path[260];
    (void)user;
    snprintf(path,sizeof(path),"%s\\xbox-image-sizes.txt",directory);
    read_image_sizes(path);
}

static void load_image_sizes(void)
{
    image_sizes_loaded=1;
    jpb_XboxModsForEachPackage(read_package_image_sizes,NULL);
    read_image_sizes("D:\\res\\xbox-image-sizes.txt");
}

/* Authored size for a material path such as D:\res\front\x.png, or for a
   bare file name when it is unique in the table. Registered with the shared
   runtime as its authored-size hook. */
int jpb_XboxAuthoredImageSize(const char *filename,int16_t *width,int16_t *height)
{
    char key[60];
    const char *rel,*base;
    size_t length=0;
    int found=-1;
    if(!image_sizes_loaded)load_image_sizes();
    if(!filename || !image_size_count)return 0;
    rel=NULL;
    base=filename;
    for(const char *at=filename;*at;++at){
        if(*at=='\\'||*at=='/')base=at+1;
        if((at[0]=='r'||at[0]=='R')&&(at[1]=='e'||at[1]=='E')&&
           (at[2]=='s'||at[2]=='S')&&(at[3]=='\\'||at[3]=='/')&&
           (at==filename||at[-1]=='\\'||at[-1]=='/'))rel=at+4;
    }
    if(!rel)rel=base;
    for(;rel[length]&&length+1<sizeof(key);++length){
        char c=rel[length];
        key[length]=c=='\\'?'/':(c>='A'&&c<='Z'?(char)(c+32):c);
    }
    key[length]=0;
    for(unsigned i=0;i<image_size_count;++i){
        const char *path=image_sizes[i].path;
        const char *slash=strrchr(path,'/');
        if(strcmp(path,key)==0){found=(int)i;break;}
        if(rel==base && strcmp(slash?slash+1:path,key)==0){
            if(found>=0)return 0; /* ambiguous bare name */
            found=(int)i;
        }
    }
    if(found<0)return 0;
    *width=(int16_t)image_sizes[found].width;
    *height=(int16_t)image_sizes[found].height;
    return 1;
}

/* Draw HUD source textures at the active output viewport. The software
   composite still handles text; card coordinates come from the logical
   canvas, which can be widened independently for a future 16:9 mode. */
int jpb_XboxGpuHudScreenDraws(void *user,
    const JPBGameRuntimeScreenDraw *draws, size_t draw_count,
    JPBSoftwareFramebuffer *framebuffer)
{
    size_t order[JPB_GAME_RUNTIME_SCREEN_DRAW_CAPACITY];
    VIDEO_MODE output_mode=XVideoGetMode();
    (void)user;
    if(draw_count>JPB_GAME_RUNTIME_SCREEN_DRAW_CAPACITY ||
       framebuffer==NULL || framebuffer->width<=0 ||
       framebuffer->height<=0 || output_mode.width<=0 ||
       output_mode.height<=0)return 0;
    flush_model_batch();
    commit_model_commands();
    model_pass=0;
    triangle_state_texture=NULL;
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,0);
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_BLEND_ENABLE,1);
    pb_end(p);
    for(size_t i=0;i<draw_count;++i){
        size_t at=i;
        order[at]=i;
        while(at>0 && draws[order[at-1]].layerDepth<
            draws[order[at]].layerDepth){
            size_t swap=order[at-1];
            order[at-1]=order[at];
            order[at]=swap;
            --at;
        }
    }
    for(size_t item=0;item<draw_count;++item){
        const JPBGameRuntimeScreenDraw *draw=&draws[order[item]];
        JPBSoftwareTexture white_texture={0};
        const JPBSoftwareTexture *source=NULL;
        JPBSoftwareTexture texture;
        float left=(float)draw->destination.left;
        float top=(float)draw->destination.top;
        float right=(float)draw->destination.right;
        float bottom=(float)draw->destination.bottom;
        if(right<=left || bottom<=top)continue;
        if(draw->texture && draw->texture->texture)
            source=(const JPBSoftwareTexture *)draw->texture->texture;
        if(!source){
            white_texture.pixels=&white;
            white_texture.width=white_texture.height=
                white_texture.stridePixels=1;
            white_texture.samplerType=TEXTURESAMPLER_LINEARCLAMP;
            source=&white_texture;
        }
        {
            const uint32_t *pixels=source==&white_texture?source->pixels:
                jpb_XboxUiTexturePixels(source);
            if(!pixels || !source->width || !source->height)continue;
            texture=*source;
            texture.pixels=pixels;
        }
        texture.materialType=2;
        if(left<0)left=0;
        if(top<0)top=0;
        if(right>framebuffer->width)right=framebuffer->width;
        if(bottom>framebuffer->height)bottom=framebuffer->height;
        if(draw->hasScissor){
            if(left<draw->scissor.left)left=draw->scissor.left;
            if(top<draw->scissor.top)top=draw->scissor.top;
            if(right>draw->scissor.right)right=draw->scissor.right;
            if(bottom>draw->scissor.bottom)bottom=draw->scissor.bottom;
        }
        if(left>=right || top>=bottom)continue;
        float src_left=draw->hasSource?draw->source.left:0;
        float src_top=draw->hasSource?draw->source.top:0;
        float src_right=draw->hasSource?draw->source.right:(float)source->width;
        float src_bottom=draw->hasSource?draw->source.bottom:(float)source->height;
        /* Source rectangles are in the material's authored size; staged
           2D images may be smaller (jpb_XboxAuthoredImageSize). */
        if(draw->hasSource && draw->textureWidth>0 && draw->textureHeight>0){
            float sx=(float)source->width/(float)draw->textureWidth;
            float sy=(float)source->height/(float)draw->textureHeight;
            src_left*=sx;src_right*=sx;
            src_top*=sy;src_bottom*=sy;
        }
        float width=(float)(draw->destination.right-draw->destination.left);
        float height=(float)(draw->destination.bottom-draw->destination.top);
        float u0=(src_left+(src_right-src_left)*
            (left-draw->destination.left)/width)/(float)source->width;
        float u1=(src_left+(src_right-src_left)*
            (right-draw->destination.left)/width)/(float)source->width;
        float v0=(src_top+(src_bottom-src_top)*
            (top-draw->destination.top)/height)/(float)source->height;
        float v1=(src_top+(src_bottom-src_top)*
            (bottom-draw->destination.top)/height)/(float)source->height;
        float red=draw->color.r,green=draw->color.g,
            blue=draw->color.b,alpha=draw->color.cd;
        if(draw->texture && (!red || !green || !blue || !alpha))
            red=green=blue=alpha=255;
        JPBSoftwareMaterialVertex vertices[4]={0};
        vertices[0].x=vertices[2].x=left;
        vertices[1].x=vertices[3].x=right;
        vertices[0].y=vertices[1].y=top;
        vertices[2].y=vertices[3].y=bottom;
        vertices[0].u=vertices[2].u=u0;
        vertices[1].u=vertices[3].u=u1;
        vertices[0].v=vertices[1].v=v0;
        vertices[2].v=vertices[3].v=v1;
        for(unsigned i=0;i<4;++i){
            vertices[i].red=red;
            vertices[i].green=green;
            vertices[i].blue=blue;
            vertices[i].alpha=alpha;
        }
        if(!jpb_XboxGpuTriangle(NULL,&vertices[0],&vertices[1],
            &vertices[2],&texture) ||
           !jpb_XboxGpuTriangle(NULL,&vertices[2],&vertices[1],
            &vertices[3],&texture)){
            debugPrint("HUD quad failed %s %ux%u\n",
                draw->texture?draw->texture->filename:"solid",
                (unsigned)source->width,(unsigned)source->height);
            return 0;
        }
    }
    return 1;
}

typedef struct XboxHudTextContext {
    int viewport_width;
    int viewport_height;
    float horizontal_scale;
} XboxHudTextContext;

static int xbox_hud_glyph(void *user, const JPBSoftwareTexture *texture,
    float left, float top, float right, float bottom,
    float u0, float v0, float u1, float v1, uint32_t color)
{
    XboxHudTextContext *context=(XboxHudTextContext *)user;
    JPBSoftwareMaterialVertex vertices[4]={0};
    JPBSoftwareTexture material=*texture;
    left*=context->horizontal_scale;
    right*=context->horizontal_scale;
    /* SDL_ttf has already rasterized antialiased coverage at the output
       pixel size. Bilinear sampling a second time softens every edge. */
    material.samplerType=TEXTURSAMPLER_POINTCLAMP;
    if(left<0){u0+=(u1-u0)*(-left)/(right-left);left=0;}
    if(top<0){v0+=(v1-v0)*(-top)/(bottom-top);top=0;}
    if(right>context->viewport_width){
        u1-=(u1-u0)*(right-context->viewport_width)/(right-left);
        right=(float)context->viewport_width;
    }
    if(bottom>context->viewport_height){
        v1-=(v1-v0)*(bottom-context->viewport_height)/(bottom-top);
        bottom=(float)context->viewport_height;
    }
    if(left>=right || top>=bottom)return 1;
    material.materialType=2;
    vertices[0].x=vertices[2].x=left/output_x_per_canvas;
    vertices[1].x=vertices[3].x=right/output_x_per_canvas;
    vertices[0].y=vertices[1].y=top/output_y_per_canvas;
    vertices[2].y=vertices[3].y=bottom/output_y_per_canvas;
    vertices[0].u=vertices[2].u=u0;
    vertices[1].u=vertices[3].u=u1;
    vertices[0].v=vertices[1].v=v0;
    vertices[2].v=vertices[3].v=v1;
    for(unsigned i=0;i<4;++i){
        vertices[i].red=color&255u;
        vertices[i].green=(color>>8)&255u;
        vertices[i].blue=(color>>16)&255u;
        vertices[i].alpha=(color>>24)&255u;
    }
    return jpb_XboxGpuTriangle(NULL,&vertices[0],&vertices[1],
        &vertices[2],&material) &&
        jpb_XboxGpuTriangle(NULL,&vertices[2],&vertices[1],
        &vertices[3],&material);
}

int jpb_XboxGpuHudTextDraws(void *user,
    const JPBGameRuntimeTextDraw *draws, size_t draw_count,
    JPBSoftwareFramebuffer *framebuffer)
{
    VIDEO_MODE output_mode=XVideoGetMode();
    XboxHudTextContext context;
    (void)user;
    if(!framebuffer || framebuffer->width<=0 || framebuffer->height<=0 ||
       output_mode.width<=0 || output_mode.height<=0 ||
       draw_count>JPB_GAME_RUNTIME_TEXT_DRAW_CAPACITY)return 0;
    context.viewport_width=output_mode.width;
    JPBXboxPresentation presentation=jpb_XboxPresentation(output_mode);
    context.viewport_height=presentation.height;
    /* 720x480 widescreen uses non-square display pixels. Glyph bitmaps are
       rasterized at the vertical output density, then narrowed in raw pixels
       so they regain square proportions when displayed as 16:9. At 720p the
       ratio is one and no correction is applied. */
    context.horizontal_scale=
        ((float)output_mode.width/(float)presentation.height)/(16.0f/9.0f);
    float sx=(float)output_mode.width/(float)framebuffer->width;
    float sy=(float)presentation.height/(float)framebuffer->height;
    triangle_state_texture=NULL;
    model_pass=0;
    uint32_t *p=pb_begin();
    p=pb_push1(p,NV097_SET_DEPTH_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_DEPTH_MASK,0);
    p=pb_push1(p,NV097_SET_ALPHA_TEST_ENABLE,0);
    p=pb_push1(p,NV097_SET_BLEND_ENABLE,1);
    pb_end(p);
    for(size_t i=0;i<draw_count;++i){
        const JPBGameRuntimeTextDraw *draw=&draws[i];
        int size=(int)lroundf((float)draw->pointSize*sy);
        if(size<1)size=1;
        if(!jpb_PortableTextEmitUiPointSize(draw->text,draw->color,
            draw->mode,(int)lroundf(draw->x*sx/context.horizontal_scale),
            (int)lroundf(draw->y*sy),size,draw->fontStyle,
            OptionStruct.Language,draw->clipEnabled,
            (int)lroundf(draw->clipLeft*sx/context.horizontal_scale),
            (int)lroundf(draw->clipTop*sy),
            (int)lroundf(draw->clipRight*sx/context.horizontal_scale),
            (int)lroundf(draw->clipBottom*sy),
            xbox_hud_glyph,&context))return 0;
    }
    return 1;
}
