#ifndef OPENJPB_XBOX_GPU_H
#define OPENJPB_XBOX_GPU_H
#include "jpb/game_runtime.h"
/* 426:240 approximates 16:9 to within 0.2%; the Xbox 480p scanout is
   anamorphic 720x480, and 720p uses square pixels at 1280x720. */
#define JPB_XBOX_CANVAS_WIDTH 426
#define JPB_XBOX_CANVAS_HEIGHT 240
int jpb_XboxGpuInit(void);
/* Release transient uploaded textures after a front-end/runtime owner ends.
 * Shutdown also releases pbkit so the Xbox video mode can be changed safely. */
void jpb_XboxGpuGarbageCollect(void);
void jpb_XboxGpuReleaseTexture(const void *pixels);
/* main.c: decoded pixels of a texture, decoding a deferred front-end
   image on first use (see JPB_XBOX_UI_IMAGE_BUDGET). */
const uint32_t *jpb_XboxUiTexturePixels(const JPBSoftwareTexture *texture);
void jpb_XboxGpuShutdown(void);
const JPBSoftwareLevelMesh *jpb_XboxLoadLevel(const char *path);
void jpb_XboxUnloadLevel(void);
const JPBSoftwareLevelMesh *jpb_XboxLoadLevelFromMesh(const JPBSoftwareLevelMesh *source);
int jpb_XboxAuthoredImageSize(const char *filename, int16_t *width, int16_t *height);
void jpb_XboxLevelSetFrustum(const MATRIX *, float, float);
int jpb_XboxLevelChunkVisible(unsigned batch, unsigned first);
const uint16_t *jpb_XboxLevelIndices(unsigned batch);
int jpb_XboxLevelUsesPackedVertices(void);
void jpb_XboxLevelDecodeVertex(const JPBSoftwareLevelBatch *, unsigned,
    JPBSoftwareLevelVertex *);
int jpb_XboxLevelChunkNeedsDepthClip(unsigned batch, unsigned first);
/* Depth class of 12-triangle group `group` (0..6) of a chunk: 0 all
   vertices between the near and far planes, 2 wholly before the near or
   beyond the far plane, 1 crossing or unknown (test per triangle). */
/* Position (x, y, z floats) of a resident level vertex, without decoding
   the rest of it (the vertices are write-combined: CPU reads are slow). */
const float *jpb_XboxLevelVertexPosition(const JPBSoftwareLevelBatch *batch, unsigned index);
int jpb_XboxLevelGroupDepthClass(unsigned batch, unsigned first, unsigned group);
void jpb_XboxGpuBegin(void);
/* After jpb_XboxGpuBegin: map screen/text draws from a width x height logical
 * canvas (the front end's 640x360) and select alpha-blended 2D state. */
void jpb_XboxGpuSetCanvas(int width, int height);
void jpb_XboxGpuPresent(void);
void jpb_XboxGpuTransparencyProbe(void);
void jpb_XboxGpuStats(unsigned frame, unsigned elapsed, unsigned pad, int motion);
void jpb_XboxGpuProfile(const JPBGameRuntime *runtime);
int jpb_XboxGpuModelBegin(void *, JPBSoftwareFramebuffer *, JPBSoftwareDepthBuffer *);
int jpb_XboxGpuEffectsBegin(void *, JPBSoftwareFramebuffer *, JPBSoftwareDepthBuffer *);
int jpb_XboxGpuComposite(void *, enum JPBGameRuntimeGameplayCompositeStage,
    const JPBSoftwareFramebuffer *, JPBSoftwareRenderStats *);
/* Upload a complete software frame and draw it as a centered 4:3 image.
 * The output backbuffer remains black outside that image. */
int jpb_XboxGpuPresentFrontend(const JPBSoftwareFramebuffer *);
void jpb_XboxGpuReleaseFrontendTexture(void);
int jpb_XboxGpuHudScreenDraws(void *, const JPBGameRuntimeScreenDraw *,
    size_t, JPBSoftwareFramebuffer *);
int jpb_XboxGpuHudTextDraws(void *, const JPBGameRuntimeTextDraw *,
    size_t, JPBSoftwareFramebuffer *);
int jpb_XboxGpuTriangle(void *, const JPBSoftwareMaterialVertex *,
    const JPBSoftwareMaterialVertex *, const JPBSoftwareMaterialVertex *,
    const JPBSoftwareTexture *);
int jpb_XboxGpuLevel(void *, const JPBSoftwareLevelMesh *, JPBLevelFbxMeshPass,
    const JPBSoftwareJpxScene *, MATRIX *, JPBSoftwareFramebuffer *, uint32_t,
    JPBSoftwareTextureResolver, void *, JPBSoftwareDepthBuffer *, JPBSoftwareRenderStats *);
#endif
