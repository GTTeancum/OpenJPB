#include "jpb/menu.h"
#include "jpb/alltext.h"
#include "jpb/input.h"
#include "jpb/resources.h"
#include "jpb/whook.h"
#include "jpb/texture.h"
#include "jpb/text.h"
#include <stdio.h>
#include "jpb/software_renderer.h"
#include "gpu.h"
#include "ui.h"
#include "save.h"
#include <xboxkrnl/xboxkrnl.h>

volatile unsigned jpb_XboxMovieRequestCount;
volatile unsigned jpb_XboxLastMovieRequest;
volatile unsigned jpb_XboxMovieQueueDrops;
volatile unsigned jpb_XboxMovieTakeCount;
enum { MOVIE_QUEUE_CAPACITY=16 };
static unsigned movie_queue[MOVIE_QUEUE_CAPACITY];
static int movie_flags[MOVIE_QUEUE_CAPACITY];
/* VideoVolume at each request (the boot warning/logo request 0, the intro
   0.45); the PC host restores it when the queued movie launches. */
static float movie_volumes[MOVIE_QUEUE_CAPACITY];
static unsigned movie_queue_count;

extern unsigned jpb_XboxControllerCount(void);

static const char *controller_name(unsigned player,void *user)
{(void)player;(void)user;return "Xbox Controller";}

/* Player one is always offered; a second connected pad enables two-player
   modes. */
static unsigned controller_count(void *user)
{
    unsigned count=jpb_XboxControllerCount();
    (void)user;
    return count?count:1;
}

static void trigger_movie(unsigned movie,int flags,void *user)
{
    (void)flags;(void)user;
    jpb_XboxLastMovieRequest=movie;
    ++jpb_XboxMovieRequestCount;
    if(movie_queue_count<MOVIE_QUEUE_CAPACITY){
        movie_queue[movie_queue_count]=movie;
        movie_flags[movie_queue_count]=flags;
        movie_volumes[movie_queue_count]=VideoVolume;
        ++movie_queue_count;
    }else ++jpb_XboxMovieQueueDrops;
}

int jpb_XboxUiTakeMovie(unsigned *movie,int *flags)
{
    if(!movie_queue_count)return 0;
    ++jpb_XboxMovieTakeCount;
    if(movie)*movie=movie_queue[0];
    if(flags)*flags=movie_flags[0];
    VideoVolume=movie_volumes[0];
    --movie_queue_count;
    for(unsigned i=0;i<movie_queue_count;++i){
        movie_queue[i]=movie_queue[i+1];
        movie_flags[i]=movie_flags[i+1];
        movie_volumes[i]=movie_volumes[i+1];
    }
    return 1;
}

int jpb_XboxUiMoviesPending(void)
{
    return movie_queue_count!=0;
}

static void save_game_data(void *user)
{(void)user;jpb_XboxSaveWriteGame();}

static void save_settings_data(const optionstruct *options,void *user)
{(void)user;jpb_XboxSaveWriteOptions(options);}

static int activate_item(uint32_t destination,void *user)
{
    (void)user;
    /* As on PC: New Game without a campaign save skips the overwrite
       confirmation and takes the recovered no-save destination 9. */
    if(destination==0x90 && !jpb_XboxSaveHasGame()){
        menu_menuExit();
        (void)menu_handleMenuTriggers(9);
    }
    return 0;
}

static void request_exit(void *user)
{
    (void)user;
    /* Main-menu Quit returns to the dashboard. Saves are already flushed. */
    HalReturnToFirmware(HalQuickRebootRoutine);
}

static void release_upload(void *texture,void *user)
{
    (void)user;
    if(texture)jpb_XboxGpuReleaseTexture(((const JPBSoftwareTexture *)texture)->pixels);
}

static void prefetch_texture(void *texture,void *user)
{
    (void)user;
    if(texture)(void)jpb_XboxUiTexturePixels((const JPBSoftwareTexture *)texture);
}

int jpb_XboxUiInit(void)
{
    JPBMenuPlatformHooks hooks={0};
    hooks.controllerCount=controller_count;
    hooks.controllerName=controller_name;
    hooks.triggerMovie=trigger_movie;
    hooks.saveGameData=save_game_data;
    hooks.saveSettingsData=save_settings_data;
    hooks.activateItem=activate_item;
    hooks.requestExit=request_exit;
    hooks.releaseUpload=release_upload;
    hooks.prefetchTexture=prefetch_texture;
    jpb_MenuSetPlatformHooks(&hooks,NULL);
    lastUsedInputType=1;
    return 1;
}

int jpb_XboxUiLoadGameplay(void)
{
    /* Gameplay keeps only the controller bank, the pause/options panels and
       the slider art (166-168, menu_slideco) of the pause menu.
       The complete front-end bank is released before level construction. */
    for(unsigned i=0;i<9;++i) {
        const char *name=i<8?jpb_AllTextUtf8(0,controlTextList[i]):"controller";
        const char *path=resource_getPathWithExtension(
            name,JPB_RESOURCE_CONTROLLER_SECONDARY,"png");
        controlTextures[i]=_LoadTexture((char *)path,TT_FRONT,0);
        if(!controlTextures[i])return 0;
    }
    for(unsigned i=0;i<JPB_MENU_TEXTURE_ENTRY_COUNT;++i) {
        const JPBMenuTextureEntry *entry=&menuTextureList[i];
        if((entry->textureIndex<236 || entry->textureIndex>244) &&
           (entry->textureIndex<166 || entry->textureIndex>168))continue;
        menuTextures[entry->textureIndex]=_LoadTexture(
            (char *)resource_getPath(entry->filename,JPB_RESOURCE_FRONT),
            TT_FRONT,0);
        if(!menuTextures[entry->textureIndex])return 0;
    }
    /* Sprites, glows and text shadows draw with whitemat during play; the
       front-end bank that set it is released above (menu_winLoadTextures
       loads it the same way). */
    {
        const char *path=resource_getPath("white.png",JPB_RESOURCE_DEFAULT);
        whitemat=_LoadTexture((char *)path,TT_SPRITE,1);
        whitematAdd=_LoadTexture((char *)path,TT_SPRITE,2);
        if(!whitemat || !whitematAdd)return 0;
    }
    return 1;
}

/* Loading screen. Retail keeps the whole front-end bank through a level
   load (menu_loadFrontEndArt is empty); the Xbox releases that bank first
   for memory, so it reloads only what menu_redrawLoadscreen draws:
   menuTextures 164-168 and the level preview menuTextures[
   fontSpec[409+level].clut] (whitemat is loaded with the gameplay panels).
   All are TT_FRONT, which the loader's texture_Flush masks keep, and they
   are released once the constructor has finished (menu_killLoadScreen). */
enum { LOAD_SCREEN_FIRST=164, LOAD_SCREEN_LAST=168,
       LOAD_SCREEN_COUNT=LOAD_SCREEN_LAST-LOAD_SCREEN_FIRST+2 };
static unsigned load_screen_preview;           /* menuTextures index */
static char load_screen_preview_path[256];     /* _Material filename */
static _Material *load_screen[LOAD_SCREEN_COUNT];
static unsigned load_screen_index[LOAD_SCREEN_COUNT];

/* Call while the front-end bank is still loaded. */
void jpb_XboxUiRememberLoadScreen(int level)
{
    const unsigned count=sizeof(menuTextures)/sizeof(menuTextures[0]);
    unsigned clut;
    load_screen_preview=0;
    load_screen_preview_path[0]='\0';
    if(level<1)return;
    if(level>15)level=15;               /* menu_redrawLoadscreen's cap */
    clut=fontSpec[409+level].clut;
    if(clut>=count || !menuTextures[clut] ||
       (clut>=LOAD_SCREEN_FIRST && clut<=LOAD_SCREEN_LAST))return;
    snprintf(load_screen_preview_path,sizeof(load_screen_preview_path),"%s",
        menuTextures[clut]->filename);
    load_screen_preview=clut;
}

int jpb_XboxUiLoadLoadScreen(void)
{
    unsigned n=0;
    jpb_XboxUiFreeLoadScreen();
    for(unsigned i=0;i<JPB_MENU_TEXTURE_ENTRY_COUNT;++i) {
        const JPBMenuTextureEntry *entry=&menuTextureList[i];
        if(entry->textureIndex<LOAD_SCREEN_FIRST ||
           entry->textureIndex>LOAD_SCREEN_LAST || n>=LOAD_SCREEN_COUNT)continue;
        load_screen_index[n]=entry->textureIndex;
        if(menuTextures[entry->textureIndex]) {++n;continue;} /* front end's own */
        load_screen[n]=_LoadTexture(
            (char *)resource_getPath(entry->filename,JPB_RESOURCE_FRONT),TT_FRONT,0);
        menuTextures[entry->textureIndex]=load_screen[n];
        if(!load_screen[n++])return 0;
    }
    /* Before the front end is released its own preview is still loaded. */
    if(load_screen_preview && n<LOAD_SCREEN_COUNT && !menuTextures[load_screen_preview]) {
        load_screen[n]=_LoadTexture(load_screen_preview_path,TT_FRONT,0);
        load_screen_index[n]=load_screen_preview;
        menuTextures[load_screen_preview]=load_screen[n];
        if(!load_screen[n])return 0;
    }
    return 1;
}

void jpb_XboxUiFreeLoadScreen(void)
{
    for(unsigned i=0;i<LOAD_SCREEN_COUNT;++i) {
        if(!load_screen[i])continue;
        if(menuTextures[load_screen_index[i]]==load_screen[i])
            menuTextures[load_screen_index[i]]=NULL;
        _FreeTexture(load_screen[i]);
        load_screen[i]=NULL;
    }
}
