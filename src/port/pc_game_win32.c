#include "jpb/mods.h"
/*
 * Thin Win32 host for the portable gameplay/software-render loop.
 *
 * Win32 owns only key polling, timing, a window, and pixel presentation.
 * Gameplay-facing pad state and all rendering inputs remain platform neutral.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>

#include "jpb/ai.h"
#include "jpb/achievement.h"
#include "jpb/anim.h"
#include "jpb/bmd.h"
#include "jpb/brain.h"
#include "jpb/brainutl.h"
#include "jpb/bullet.h"
#include "jpb/camera.h"
#include "jpb/collision.h"
#include "jpb/combo.h"
#include "jpb/braindmg.h"
#include "jpb/enemy.h"
#include "jpb/fmath.h"
#include "jpb/force.h"
#include "jpb/game.h"
#include "jpb/game_test_fixtures.h"
#include "jpb/globalarrays.h"
#include "jpb/input.h"
#include "jpb/intersec.h"
#include "jpb/jedi.h"
#include "jpb/jonny.h"
#include "jpb/level_world.h"
#include "jpb/loader.h"
#include "jpb/menu.h"
#include "jpb/pc_audio_win32.h"
#include "jpb/physics.h"
#include "jpb/player.h"
#include "jpb/platform.h"
#include "jpb/projection.h"
#include "jpb/pwrup.h"
#include "jpb/game_runtime.h"
#include "jpb/resources.h"
#include "jpb/savegame.h"
#include "jpb/sound.h"
#include "jpb/sprite.h"
#include "jpb/text.h"
#include "jpb/theoraplay.h"
#include "jpb/utf16.h"
#include "jpb/texture.h"
#include "jpb/vehicle.h"
#include "jpb/vectors.h"
#include "jpb/whook.h"

#include "pc_image_wic.h"
#include "pc_input_mapping.h"
#include "pc_log_win32.h"
#include "pc_present_d3d11.h"
#include "pc_xinput_win32.h"
#if defined(JPB_PC_HAS_UFBX)
#include "pc_level_fbx.h"
#endif

#include <limits.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PC_FRAMEBUFFER_WIDTH = 960,
    PC_FRAMEBUFFER_HEIGHT = 540,
    PC_VISIBLE_FRAMEBUFFER_WIDTH = 1920,
    PC_VISIBLE_FRAMEBUFFER_HEIGHT = 1080,
    PC_HEADLESS_PHASE_CAPACITY = 128,
    PC_MOVIE_AUDIO_BUFFER_BYTES = 16384,
    PC_MOVIE_AUDIO_PREBUFFER_MS = 2000,
    /* Maximum canonical publication set plus one portrait and two saber
     * icons for every supported mod ID. Browsing must not exhaust the bank.
     * White pair, 132 front-end records,
     * 15 level previews, 23 results portraits, and 77 controller/KBM records. Duplicate paths are
     * coalesced by the cache, but capacity must not depend on that. */
    PC_MENU_TEXTURE_CAPACITY =
        2 + JPB_MENU_TEXTURE_ENTRY_COUNT + 15 + 23 + 77 +
        3 * (JPB_MOD_LAST_ID - JPB_MOD_FIRST_ID + 1),
    PC_MENU_TEXTURE_PATH_CAPACITY = 1024
};

typedef struct PcMenuTexture {
    char path[PC_MENU_TEXTURE_PATH_CAPACITY];
    uint32_t *pixels;
    JPBSoftwareTexture texture;
} PcMenuTexture;

typedef struct PcGameplayLogState {
    uint32_t pressed;
    uint32_t held;
    int motion;
    int activeMotion;
    int inputType;
    int authoredAi;
    int energy;
    int maxEnergy;
    int force;
    int maxForce;
    int items;
    JPBPlayerCallback forceCallback;
    int initialized;
} PcGameplayLogState;

typedef struct PcMenuTextureCache {
    PcMenuTexture textures[PC_MENU_TEXTURE_CAPACITY];
    size_t count;
} PcMenuTextureCache;

typedef struct PcHeadlessPhase {
    uint32_t bits;
    int frames;
    uint32_t playerTwoBits;
    int independentPlayers;
    JPBPCGameplayKeyboardState keyboard;
    uint8_t keyboardMask;
    JPBPCXInputGamepad gamepads[2];
    uint8_t xinputMask;
} PcHeadlessPhase;

typedef struct PcRetailInputSample {
    int32_t frame;
    uint32_t buttons;
    float axisX;
    float axisY;
} PcRetailInputSample;

typedef struct PcExpectedScreenDraw {
    int left;
    int top;
    int right;
    int bottom;
    unsigned red;
    unsigned green;
    unsigned blue;
    unsigned alpha;
    int textureWidth;
    int textureHeight;
    float layerDepth;
} PcExpectedScreenDraw;

typedef struct PcMovieAudioBuffer {
    WAVEHDR header;
    uint8_t bytes[PC_MOVIE_AUDIO_BUFFER_BYTES];
    struct PcMovieAudioBuffer *next;
} PcMovieAudioBuffer;

typedef struct PcMoviePlayback {
    int active;
    int timingProbe;
    DWORD nextTimingReportMs;
    unsigned timingSamples;
    unsigned timingClockErrors;
    unsigned timingDeadlineMisses;
    unsigned timingStallMs;
    int timingStallDone;
    double timingMaxClockSkewMs;
    DWORD timingMaxDeadlineLateMs;
    LARGE_INTEGER timingFrameStart;
    LARGE_INTEGER timingAfterAudio;
    LARGE_INTEGER timingAfterVideo;
    LARGE_INTEGER timingAfterBlit;
    uint64_t timingFrameCpuStart;
    int timingFrameCpuValid;
    int audioOutputEnabled;
    int audioOutputPaused;
    HWAVEOUT audioOutput;
    PcMovieAudioBuffer *audioBuffers;
    THEORAPLAY_Decoder *decoder;
    const THEORAPLAY_VideoFrame *nextVideo;
    const THEORAPLAY_VideoFrame *currentVideo;
    const THEORAPLAY_AudioPacket *nextAudio;
    size_t nextAudioSampleOffset;
    DWORD playbackStartTicks;
    int width;
    int height;
    unsigned framesDecoded;
    unsigned framesPresented;
    unsigned lastPresentedFrame;
    volatile LONG audioBytesDecoded;
    volatile LONG audioBytesQueued;
    volatile LONG audioChunksDecoded;
    volatile LONG audioChunksQueued;
    unsigned audioBytesQueuedAtStart;
    unsigned audioSampleRate;
    unsigned audioChannels;
    unsigned audioBytesPerSample;
    char path[MAX_PATH];
    char error[160];
} PcMoviePlayback;

enum {
    PC_FED_NAVIGATION_COLUMNS = 256,
    PC_FED_NAVIGATION_ROWS = 256,
    PC_FED_NAVIGATION_MAX_NODES = 8192,
    PC_FED_NAVIGATION_MAX_LAYERS = 16,
    PC_FED_NAVIGATION_MAX_STEP = 0x100,
    PC_FED_NAVIGATION_REBUILD_FRAMES = 300
};

typedef struct PcFedNavigationNode {
    int32_t x;
    int32_t y;
    int32_t z;
    uint8_t column;
    uint8_t row;
    int16_t nextInCell;
} PcFedNavigationNode;

typedef struct PcFedNavigation {
    const int32_t *levelDataOwner;
    PcFedNavigationNode nodes[PC_FED_NAVIGATION_MAX_NODES];
    int16_t cellHeads[
        PC_FED_NAVIGATION_COLUMNS * PC_FED_NAVIGATION_ROWS];
    int16_t predecessors[PC_FED_NAVIGATION_MAX_NODES];
    int16_t queue[PC_FED_NAVIGATION_MAX_NODES];
    int16_t reversePath[PC_FED_NAVIGATION_MAX_NODES];
    int nodeCount;
    int buildFrame;
} PcFedNavigation;

static PcFedNavigation pc_fed_navigation;

typedef struct PcAchievementHarness {
    uint8_t complete[JPB_ACHIEVEMENT_COUNT];
} PcAchievementHarness;

static int pc_complete_harness_achievement(int id, void *user_data)
{
    PcAchievementHarness *harness = (PcAchievementHarness *)user_data;

    if (harness == NULL || id < 0 || id >= JPB_ACHIEVEMENT_COUNT) {
        return 0;
    }
    harness->complete[id] = 1;
    return 1;
}

static int pc_get_harness_achievement(int id, void *user_data)
{
    const PcAchievementHarness *harness =
        (const PcAchievementHarness *)user_data;

    if (harness == NULL || id < 0 || id >= JPB_ACHIEVEMENT_COUNT) {
        return 0;
    }
    return harness->complete[id] != 0;
}

typedef struct PcInput {
    HWND window;
    int headless;
    int hiddenWindow;
    int scriptedInput;
    int headlessActive;
    int validateCombat;
    int validateJump;
    int validateMultiEnemy;
    int validateRadar;
    int validateRadar1080;
    int validateHudCore;
    int validateHudCore1080;
    int validateHudNormal;
    int validateHudNormal1080;
    int validateHudNormalProof1080;
    int validateHudP2Core;
    int validateHudP2Core1080;
    int validateHudContinue;
    int validateHudContinue1080;
    int validateHudRescue;
    int validateHudRescue1080;
    int validateHudPilotCounter;
    int validateHudPilotCounter1080;
    int validateHudCountdown;
    int validateHudCountdown1080;
    int validateHudCountdownKill;
    int validateHudCountdownKill1080;
    int validateHudCountdownSuccess;
    int validateHudCountdownSuccess1080;
    int validateHudCountdownFail;
    int validateHudCountdownFail1080;
    int validateHudHangar;
    int validateHudHangar1080;
    int validateHudArena;
    int validateHudArena1080;
    int validateHudMini4;
    int validateHudMini41080;
    int validateHudDamage;
    int validateHudDamage1080;
    int validateHudDamageCompact;
    int validateHudDamageCompact1080;
    int validateHudDamageP2;
    int validateHudDamageP21080;
    int validateHudDamageP2Compact;
    int validateHudDamageP2Compact1080;
    int validateHudKadu;
    int validateHudKadu1080;
    int validateHudOffscreen;
    int validateHudOffscreen1080;
    int validateHudLifeTile;
    int validateHudLifeTile1080;
    int validateHudProjectedLifeTile;
    int validateHudProjectedLifeTile1080;
    int validateHudDebugLabels;
    int validateHudDebugLabels1080;
    int validateHudDebugLabels3;
    int validateHudDebugLabels31080;
    int validateHudOwnerCoverage;
    int validateTeleport;
    int validateDeathRestart;
    int validatePalaceLifecycle;
    int validateCameraFollow;
    int validateTitleAudio;
    int validateTitleMovie;
    unsigned validateTitleMovieIndex;
    int validatePlayerSaber;
    int validatePlayerProjectile;
    int validatePresentationHandoff;
    int validateAudioHandoff;
    int validatePersistenceHandoff;
    int validateNeutralHandoff;
    int headlessMaximumProgression;
    int fedTraversalHarness;
    int fedProjectileSoakHarness;
    int fedTraversalTargetPlacement;
    int fedTraversalAttackCooldown;
    int fedTraversalNavigationPathNodes;
    int fedTraversalNavigationReachedTarget;
    int controllerConfigOverride[2];
    int requireFbxLevel;
    int profileRuntime;
    uint32_t headlessBits;
    uint32_t headlessPhaseBits;
    uint32_t observedPlayerBits[2];
    uint32_t observedGameplayPlayerBits[2];
    uint32_t headlessPhasePlayerTwoBits;
    int headlessPhaseIndependentPlayers;
    JPBPCGameplayKeyboardState headlessPhaseKeyboard;
    uint8_t headlessPhaseKeyboardMask;
    JPBPCXInputGamepad headlessPhaseGamepads[2];
    uint8_t headlessPhaseXInputMask;
    PcHeadlessPhase phases[PC_HEADLESS_PHASE_CAPACITY];
    int phaseCount;
    int cycleInputPhases;
    int persistenceEnabled;
    int noValidGameSave;
    unsigned gameSaveWriteCount;
    unsigned movieRequestCount;
    unsigned movieResolvedCount;
    unsigned movieLaunchCount;
    unsigned movieDecodeCount;
    unsigned moviePresentCount;
    unsigned movieAudioByteCount;
    unsigned movieAudioSampleCount;
    unsigned movieAudioChunkCount;
    unsigned movieAudioQueuedByteCount;
    unsigned movieAudioQueuedChunkCount;
    unsigned movieAudioPrebufferByteCount;
    unsigned movieStartFailureCount;
    unsigned movieSkipCount;
    unsigned movieLastIndex;
    int movieLastFlags;
    int moviePending;
    float moviePendingVolume;
    unsigned movieQueueCount;
    unsigned movieQueueIndex[8];
    int movieQueueFlags[8];
    float movieQueueVolume[8];
    int movieAudioOutputEnabled;
    int autoLevelMovieStarted;
    char movieLastPath[MAX_PATH];
    char movieLastError[160];
    PcMoviePlayback *moviePlayback;
    JPBPCAudio *currentAudio;
    int movieFramebufferWidth;
    int movieFramebufferHeight;
    uint16_t previousMovieXInputButtons[4];
    int movieXInputSkipSeeded;
    int playerOneUsesKeyboard;
    int playerTwoUsesKeyboard;
    int twoPlayerInputSessionActive;
    int gameplayRumbleEnabled;
    unsigned nonGameplayRumbleSuppressed;
    /* A menu confirmation must be released before it can become gameplay. */
    uint8_t gameplayHandoffReleaseMask;
    /* Zero means unassigned; otherwise this is physical XInput user + 1. */
    unsigned playerTwoControllerSlot;
    uint32_t previousControllerMask;
    char saveGamePath[MAX_PATH];
    char optionsPath[MAX_PATH];
    JPBPCXInput xinput;
    uint8_t livePadCacheValid;
    uint8_t spaceKeyDown;
    uint8_t spaceKeyPressed;
    uint32_t livePadCacheBits[2];
    float livePadCacheX[2];
    float livePadCacheY[2];
    int livePadCacheInputType[2];
    int livePadCacheP2Connected;
    int retailReplayEnabled;
    int retailReplayStarted;
    int retailReplayComplete;
    int retailReplayError;
    unsigned retailReplayFramesApplied;
    int retailReplayFrameColumn;
    int retailReplayAxisXColumn;
    int retailReplayAxisYColumn;
    int retailReplayButtonsColumn;
    FILE *retailReplayFile;
    PcRetailInputSample retailReplayNext;
    int retailReplayNextValid;
    PcRetailInputSample retailReplayCurrent;
    int retailReplayCurrentValid;
    char retailReplayPath[MAX_PATH];
    int resolutionChangePending;
    int resolutionWidth;
    int resolutionHeight;
    unsigned resolutionWindowMode;
    int exclusiveFullscreenActive;
} PcInput;

static void pc_apply_control_scheme_overrides(const PcInput *input);
static void pc_save_game_data(void *user_data);
static wsl_ENEMY *pc_enemy_for_placement(
    const JPBGameRuntime *runtime,
    int placement_index);

typedef struct PcPlayerSaberDiagnostics {
    int playerModel;
    int expectsSaber;
    int authoredChainsMatched;
    uint32_t outerColor;
    size_t outerDrawCount;
    size_t trailDrawCount;
    size_t matchedCoreDrawCount;
    size_t matchedAttachmentDrawCount;
    size_t unmatchedAttachmentDrawCount;
    int minimumOuterWidth;
    int maximumOuterWidth;
    float minimumBladeLength;
    float maximumBladeLength;
} PcPlayerSaberDiagnostics;

typedef struct PcPlayerSaberActionDiagnostics {
    int playerModel;
    int expectsSaber;
    size_t actionFrames;
    size_t validActionFrames;
    size_t invalidActionFrames;
    size_t attachedBladeDrawCount;
    size_t trailDrawCount;
    int minimumOuterWidth;
    int maximumOuterWidth;
    float minimumBladeLength;
    float maximumBladeLength;
} PcPlayerSaberActionDiagnostics;

typedef struct PcDefaultAssets {
    char mesh[MAX_PATH];
    char cad[MAX_PATH];
    char bmd[MAX_PATH];
    char cmb[MAX_PATH];
    char enemyCad[MAX_PATH];
    char enemyBmd[MAX_PATH];
} PcDefaultAssets;

typedef struct PcPlayerAssets {
    char cad[MAX_PATH];
    char bmd[MAX_PATH];
    char cmb[MAX_PATH];
    /* Voice bank source: a stock model's own name (loader_LoadJedi), which
     * can differ from its animation file; a mod's animation path. */
    char voice[MAX_PATH];
} PcPlayerAssets;

typedef struct PcLoadScreenPresentation {
    JPBGameRuntime *runtime;
    JPBPCD3D11Presenter *presenter;
    JPBSoftwareFramebuffer *framebuffer;
    unsigned presented;
    unsigned failures;
    const char *capturePath;
    unsigned captured;
    HRESULT lastError;
} PcLoadScreenPresentation;

typedef enum PcPlayerSaberColorMode {
    PC_PLAYER_SABER_COLOR_CURRENT,
    PC_PLAYER_SABER_COLOR_CANON,
    PC_PLAYER_SABER_COLOR_LEGACY
} PcPlayerSaberColorMode;

static int pc_running = 1;
static char pc_asset_root[MAX_PATH];

static int pc_write_ppm(
    const char *path,
    const JPBSoftwareFramebuffer *framebuffer);

static int pc_pump_window_messages(void)
{
    MSG message;

    while (PeekMessageA(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            pc_running = 0;
            return 0;
        }
        TranslateMessage(&message);
        DispatchMessageA(&message);
    }
    return pc_running;
}

static int pc_present_load_screen(void *user_data)
{
    PcLoadScreenPresentation *presentation =
        (PcLoadScreenPresentation *)user_data;
    int capture_ready = 0;

    if (presentation == NULL || presentation->runtime == NULL ||
        presentation->presenter == NULL ||
        presentation->framebuffer == NULL) {
        return 0;
    }
    if (presentation->capturePath != NULL &&
        presentation->captured == 0 &&
        presentation->runtime->screenDrawCount >= 7 &&
        presentation->runtime->textDrawCount >= 2 &&
        (int)(int8_t)LevelSelect >= 1 &&
        (int)(int8_t)LevelSelect <= 15 &&
        fontSpec[409 + (int)(int8_t)LevelSelect].clut ==
            (uint16_t)(79 + (int)(int8_t)LevelSelect)) {
        capture_ready = 1;
    }
    if (!pc_pump_window_messages() ||
        jpb_GameRuntimeRenderLoadScreen(
            presentation->runtime,
            presentation->framebuffer) != JPB_GAME_RUNTIME_OK ||
        !jpb_PCD3D11PresenterPresent(
            presentation->presenter,
            presentation->framebuffer)) {
        presentation->lastError =
            jpb_PCD3D11PresenterLastError(presentation->presenter);
        ++presentation->failures;
        jpb_PCLog(
            "load-screen present failed HRESULT=0x%08lx",
            (unsigned long)presentation->lastError);
        return 0;
    }
    if (capture_ready) {
        if (!pc_write_ppm(
                presentation->capturePath,
                presentation->framebuffer)) {
            ++presentation->failures;
            return 0;
        }
        presentation->captured = 1;
    }
    ++presentation->presented;
    return 1;
}

static int pc_parse_player_saber_color_mode(
    const char *text,
    PcPlayerSaberColorMode *mode)
{
    if (text == NULL || mode == NULL) {
        return 0;
    }
    if (strcmp(text, "current") == 0) {
        *mode = PC_PLAYER_SABER_COLOR_CURRENT;
        return 1;
    }
    if (strcmp(text, "canon") == 0) {
        *mode = PC_PLAYER_SABER_COLOR_CANON;
        return 1;
    }
    if (strcmp(text, "legacy") == 0) {
        *mode = PC_PLAYER_SABER_COLOR_LEGACY;
        return 1;
    }
    return 0;
}

static int pc_apply_player_saber_color_mode(
    int player_model,
    PcPlayerSaberColorMode mode)
{
    uint64_t index = (uint32_t)player_model;

    if (mode == PC_PLAYER_SABER_COLOR_CURRENT) {
        return 1;
    }
    {
        const JPBModCharacter *mod = jpb_ModCharacterById(player_model);
        if (mod != NULL) {
            int slot = mode == PC_PLAYER_SABER_COLOR_LEGACY ? 1 : 0;
            return jpb_ModSelectColor(player_model, slot);
        }
    }
    if (player_model < 0 ||
        index >= gJediColourArrayLength ||
        !jedi_CanToggleSaber((model_id)player_model)) {
        return 0;
    }
    if (mode == PC_PLAYER_SABER_COLOR_LEGACY) {
        gJediColourCurrent[index] = gJediColourLegacy[index];
        gJediColorSpriteCurrent[index] =
            gJediColorSpriteLegacy[index];
        return 1;
    }
    gJediColourCurrent[index] = gJediColourCanon[index];
    gJediColorSpriteCurrent[index] = gJediColorSpriteCanon[index];
    return 1;
}

static int pc_base_player_expects_saber(int player_model)
{
    return ((player_model >= obi_wan_model &&
             player_model <= maul_model) ||
            player_model == maul_d_model ||
            (player_model >= 0x50 && player_model <= 0x54)) &&
           player_model != amidala_model &&
           player_model != panaka_model;
}

static int pc_player_saber_model_supported(int player_model)
{
    return (player_model >= obi_wan_model &&
            player_model <= maul_model) ||
           player_model == maul_d_model ||
           (player_model >= 0x50 && player_model <= 0x54);
}

static int pc_double_blade_maul(int player_model)
{
    return player_model == maul_p_model ||
           player_model == maul_d_model;
}

static uint64_t pc_player_saber_color_index(int player_model)
{
    if (player_model == maul_model ||
        player_model == maul_d_model) {
        return maul_p_model;
    }
    if (player_model >= 0x50 && player_model < 0x59) {
        return (uint64_t)(player_model - 0x50);
    }
    return (uint64_t)(uint32_t)player_model;
}

static int pc_same_glow_segment(
    const JPBGameRuntimeGlowDraw *left,
    const JPBGameRuntimeGlowDraw *right)
{
    return left->start.vx == right->start.vx &&
           left->start.vy == right->start.vy &&
           left->start.vz == right->start.vz &&
           left->end.vx == right->end.vx &&
           left->end.vy == right->end.vy &&
           left->end.vz == right->end.vz;
}

static int16_t pc_saber_scaled_component(
    int component, int scale)
{
    int product = component * scale;

    return (int16_t)(
        (product + ((product >> 31) & 0xfff)) >> 12);
}

static int16_t pc_saber_low_word(int32_t value)
{
    return (int16_t)(uint16_t)(uint32_t)value;
}

static int16_t pc_saber_add_low(int16_t left, int16_t right)
{
    return (int16_t)(uint16_t)(
        (uint16_t)left + (uint16_t)right);
}

static int16_t pc_saber_sub_low(int16_t left, int16_t right)
{
    return (int16_t)(uint16_t)(
        (uint16_t)left - (uint16_t)right);
}

static int pc_player_saber_node_ids(
    int player_model,
    unsigned *base_id,
    unsigned *tip_id,
    unsigned *second_base_id,
    unsigned *second_tip_id)
{
    /* Diagnostic mirror of the gameplay selection. Maul's pairs follow the
     * two v_weapon -> v_coll chains authored in both shipped Maul BMDs. */
    if (base_id == NULL || tip_id == NULL ||
        second_base_id == NULL || second_tip_id == NULL ||
        !pc_base_player_expects_saber(player_model)) {
        return 0;
    }
    *second_base_id = 0;
    *second_tip_id = 0;
    if (player_model == qui_gon_model ||
        player_model == mace_model) {
        *base_id = 0x14;
        *tip_id = 0x16;
    } else if (pc_double_blade_maul(player_model)) {
        *base_id = 0x12;
        *tip_id = 0x14;
        *second_base_id = 0x13;
        *second_tip_id = 0x17;
    } else if (player_model == adi_model) {
        *base_id = 0x13;
        *tip_id = 0x15;
    } else {
        *base_id = 0x11;
        *tip_id = 0x13;
    }
    return 1;
}

static int pc_expected_player_saber_segment(
    const playerObject *player,
    int second_blade,
    JPBGameRuntimeGlowDraw *expected)
{
    unsigned base_id;
    unsigned tip_id;
    unsigned second_base_id;
    unsigned second_tip_id;
    Mnode *base;
    Mnode *tip;
    _svector direction;
    int16_t base_x;
    int16_t base_y;
    int16_t base_z;
    int16_t tip_x;
    int16_t tip_y;
    int16_t tip_z;
    int direction_sign;
    int inner_scale;

    if (player == NULL || expected == NULL ||
        !pc_player_saber_node_ids(
            player->playerID,
            &base_id,
            &tip_id,
            &second_base_id,
            &second_tip_id)) {
        return 0;
    }
    (void)jpb_ModSaberNodes(player->playernum, &base_id, &tip_id,
                          &second_base_id, &second_tip_id);
    if (second_blade) {
        if (second_base_id == 0 && second_tip_id == 0) {
            return 0;
        }
        base_id = second_base_id;
        tip_id = second_tip_id;
        direction_sign = -1;
        inner_scale = 0;
    } else {
        direction_sign = -1;
        inner_scale = 0;
    }
    base = coll_GetNode(player->playernum, base_id);
    tip = coll_GetNode(player->playernum, tip_id);
    if (base == NULL || tip == NULL) {
        return 0;
    }
    base_x = pc_saber_low_word(base->v3RotCenter.vx);
    base_y = pc_saber_low_word(base->v3RotCenter.vy);
    base_z = pc_saber_low_word(base->v3RotCenter.vz);
    tip_x = pc_saber_low_word(tip->v3RotCenter.vx);
    tip_y = pc_saber_low_word(tip->v3RotCenter.vy);
    tip_z = pc_saber_low_word(tip->v3RotCenter.vz);
    (void)normalize(
        pc_saber_sub_low(base_x, tip_x),
        pc_saber_sub_low(base_y, tip_y),
        pc_saber_sub_low(base_z, tip_z),
        &direction);
    if (direction_sign > 0) {
        expected->start.vx = pc_saber_add_low(
            base_x, pc_saber_scaled_component(direction.vx, 0x70));
        expected->start.vy = pc_saber_add_low(
            base_y, pc_saber_scaled_component(direction.vy, 0x70));
        expected->start.vz = pc_saber_add_low(
            base_z, pc_saber_scaled_component(direction.vz, 0x70));
        expected->end.vx = pc_saber_add_low(
            base_x,
            pc_saber_scaled_component(direction.vx, inner_scale));
        expected->end.vy = pc_saber_add_low(
            base_y,
            pc_saber_scaled_component(direction.vy, inner_scale));
        expected->end.vz = pc_saber_add_low(
            base_z,
            pc_saber_scaled_component(direction.vz, inner_scale));
    } else {
        expected->start.vx = pc_saber_sub_low(
            base_x, pc_saber_scaled_component(direction.vx, 0x70));
        expected->start.vy = pc_saber_sub_low(
            base_y, pc_saber_scaled_component(direction.vy, 0x70));
        expected->start.vz = pc_saber_sub_low(
            base_z, pc_saber_scaled_component(direction.vz, 0x70));
        expected->end.vx = base_x;
        expected->end.vy = base_y;
        expected->end.vz = base_z;
    }
    expected->start.pad = 0;
    expected->end.pad = 0;
    return 1;
}

static int pc_maul_saber_chains_match_authored_data(
    const playerObject *player)
{
    Mnode *positive_base;
    Mnode *positive_tip;
    Mnode *negative_base;
    Mnode *negative_tip;

    if (player == NULL || !pc_double_blade_maul(player->playerID)) {
        return 1;
    }
    positive_base = coll_GetNode(player->playernum, 0x12);
    positive_tip = coll_GetNode(player->playernum, 0x14);
    negative_base = coll_GetNode(player->playernum, 0x13);
    negative_tip = coll_GetNode(player->playernum, 0x17);
    return positive_base != NULL && positive_tip != NULL &&
           negative_base != NULL && negative_tip != NULL &&
           positive_base->pGeomData != NULL &&
           positive_tip->pGeomData != NULL &&
           negative_base->pGeomData != NULL &&
           negative_tip->pGeomData != NULL &&
           strcmp(positive_base->pGeomData->name, "v_weapon2") == 0 &&
           strcmp(positive_tip->pGeomData->name, "v_coll1") == 0 &&
           strcmp(negative_base->pGeomData->name, "v_weapon3") == 0 &&
           strcmp(negative_tip->pGeomData->name, "v_coll4") == 0;
}

static int pc_player_saber_segment_is_attached(
    const playerObject *player,
    const JPBGameRuntimeGlowDraw *draw)
{
    JPBGameRuntimeGlowDraw expected = {0};

    if (draw == NULL) {
        return 0;
    }
    if (pc_expected_player_saber_segment(
            player, 0, &expected) &&
        pc_same_glow_segment(draw, &expected)) {
        return 1;
    }
    return pc_expected_player_saber_segment(
               player, 1, &expected) &&
           pc_same_glow_segment(draw, &expected);
}

static void pc_collect_player_saber_diagnostics(
    const JPBGameRuntime *runtime,
    const playerObject *player,
    PcPlayerSaberDiagnostics *diagnostics)
{
    size_t outer_index;

    memset(diagnostics, 0, sizeof(*diagnostics));
    diagnostics->playerModel = -1;
    if (runtime == NULL || player == NULL) {
        return;
    }
    diagnostics->playerModel = player->playerID;
    diagnostics->expectsSaber = pc_base_player_expects_saber(
        diagnostics->playerModel);
    diagnostics->authoredChainsMatched =
        pc_maul_saber_chains_match_authored_data(player);
    if (!pc_player_saber_model_supported(diagnostics->playerModel) ||
        !diagnostics->expectsSaber) {
        return;
    }
    diagnostics->outerColor =
        jedi_GetColour32(pc_player_saber_color_index(
            diagnostics->playerModel)) |
        UINT32_C(0x7f000000);
    {
        const JPBModCharacter *mod = jpb_ModPlayer(player->playernum);
        if (mod != NULL) diagnostics->outerColor =
            (mod->colors[2] & UINT32_C(0x00ffffff)) | UINT32_C(0x7f000000);
    }
    for (outer_index = 0;
         outer_index < runtime->glowDrawCount;
         ++outer_index) {
        const JPBGameRuntimeGlowDraw *outer =
            &runtime->glowDraws[outer_index];
        int matched_core = 0;
        size_t core_index;

        if (outer->color != diagnostics->outerColor) {
            continue;
        }
        ++diagnostics->outerDrawCount;
        for (core_index = 0;
             core_index < runtime->glowDrawCount;
             ++core_index) {
            const JPBGameRuntimeGlowDraw *core =
                &runtime->glowDraws[core_index];

            if (core->color == UINT32_C(0xffffffff) &&
                core->radius == 2 &&
                pc_same_glow_segment(outer, core)) {
                ++diagnostics->matchedCoreDrawCount;
                matched_core = 1;
                break;
            }
        }
        if (matched_core) {
            float delta_x =
                (float)outer->end.vx - (float)outer->start.vx;
            float delta_y =
                (float)outer->end.vy - (float)outer->start.vy;
            float delta_z =
                (float)outer->end.vz - (float)outer->start.vz;
            float length = sqrtf(
                delta_x * delta_x +
                delta_y * delta_y +
                delta_z * delta_z);

            if (pc_player_saber_segment_is_attached(player, outer)) {
                ++diagnostics->matchedAttachmentDrawCount;
                if (diagnostics->matchedAttachmentDrawCount == 1 ||
                    outer->radius < diagnostics->minimumOuterWidth) {
                    diagnostics->minimumOuterWidth = outer->radius;
                }
                if (diagnostics->matchedAttachmentDrawCount == 1 ||
                    outer->radius > diagnostics->maximumOuterWidth) {
                    diagnostics->maximumOuterWidth = outer->radius;
                }
                if (diagnostics->matchedAttachmentDrawCount == 1 ||
                    length < diagnostics->minimumBladeLength) {
                    diagnostics->minimumBladeLength = length;
                }
                if (diagnostics->matchedAttachmentDrawCount == 1 ||
                    length > diagnostics->maximumBladeLength) {
                    diagnostics->maximumBladeLength = length;
                }
            } else {
                ++diagnostics->unmatchedAttachmentDrawCount;
            }
        } else {
            ++diagnostics->trailDrawCount;
        }
    }
}

static int pc_validate_player_saber(
    const PcPlayerSaberDiagnostics *diagnostics)
{
    size_t expected_draws;

    if (diagnostics == NULL ||
        !pc_player_saber_model_supported(
            diagnostics->playerModel)) {
        return 0;
    }
    if (!diagnostics->expectsSaber) {
        return diagnostics->outerDrawCount == 0 &&
               diagnostics->matchedCoreDrawCount == 0 &&
               diagnostics->matchedAttachmentDrawCount == 0;
    }
    expected_draws = pc_double_blade_maul(
        diagnostics->playerModel)
        ? 2u
        : 1u;
    if (!diagnostics->authoredChainsMatched ||
        diagnostics->matchedAttachmentDrawCount != expected_draws ||
        diagnostics->minimumOuterWidth < 0x0e ||
        diagnostics->maximumOuterWidth > 0x13 ||
        diagnostics->maximumBladeLength < 108.0f ||
        diagnostics->maximumBladeLength > 114.0f) {
        return 0;
    }
    return 1;
}

static void pc_trace_player_saber_action_frame(
    const JPBGameRuntime *runtime,
    const playerObject *player,
    PcPlayerSaberActionDiagnostics *trace)
{
    PcPlayerSaberDiagnostics sample;

    if (runtime == NULL || player == NULL || trace == NULL ||
        player->pMotion == NULL || *player->pMotion == NULL ||
        ((*player->pMotion)->Damage <= 1 &&
         ((*player->pMotion)->FunctPtr < 18 ||
          (*player->pMotion)->FunctPtr > 20))) {
        return;
    }
    pc_collect_player_saber_diagnostics(runtime, player, &sample);
    if (trace->actionFrames == 0) {
        trace->playerModel = sample.playerModel;
        trace->expectsSaber = sample.expectsSaber;
    }
    ++trace->actionFrames;
    if (pc_validate_player_saber(&sample)) {
        ++trace->validActionFrames;
    } else {
        ++trace->invalidActionFrames;
    }
    trace->attachedBladeDrawCount +=
        sample.matchedAttachmentDrawCount;
    trace->trailDrawCount += sample.trailDrawCount;
    if (sample.matchedCoreDrawCount != 0) {
        if (trace->attachedBladeDrawCount ==
                sample.matchedAttachmentDrawCount ||
            sample.minimumOuterWidth < trace->minimumOuterWidth) {
            trace->minimumOuterWidth = sample.minimumOuterWidth;
        }
        if (trace->attachedBladeDrawCount ==
                sample.matchedAttachmentDrawCount ||
            sample.maximumOuterWidth > trace->maximumOuterWidth) {
            trace->maximumOuterWidth = sample.maximumOuterWidth;
        }
        if (trace->attachedBladeDrawCount ==
                sample.matchedAttachmentDrawCount ||
            sample.minimumBladeLength < trace->minimumBladeLength) {
            trace->minimumBladeLength = sample.minimumBladeLength;
        }
        if (trace->attachedBladeDrawCount ==
                sample.matchedAttachmentDrawCount ||
            sample.maximumBladeLength > trace->maximumBladeLength) {
            trace->maximumBladeLength = sample.maximumBladeLength;
        }
    }
}

static void pc_request_exit(void *user_data)
{
    (void)user_data;
    jpb_PCLog("menu requested application exit");
    pc_running = 0;
}

static void pc_get_window_size(
    int *width, int *height, void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    RECT client;

    if (input->window != NULL &&
        GetClientRect(input->window, &client) != 0) {
        *width = client.right - client.left;
        *height = client.bottom - client.top;
        return;
    }
    *width = input->movieFramebufferWidth;
    *height = input->movieFramebufferHeight;
}

static void pc_menu_sound_cue(const char *name, void *user_data)
{
    (void)user_data;
    (void)sound_PlayController(NULL, 0, (char *)name, 8);
}

static void pc_open_url(const char *url, void *user_data)
{
    HINSTANCE result;

    (void)user_data;
    result = ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)result <= 32) {
        jpb_PCLog(
            "menu URL open failed code=%lld url=%s",
            (long long)(INT_PTR)result,
            url != NULL ? url : "<null>");
    }
}

static int pc_activate_menu_item(
    uint32_t destination, void *user_data)
{
    PcInput *input = (PcInput *)user_data;

    if (destination == 0x90 && input != NULL &&
        input->noValidGameSave) {
        /* menu_mainMenu has already applied the recovered default trigger
         * and pushed the overwrite-confirmation state. The installed PC
         * persistence result selects the recovered no-save destination 9. */
        menu_menuExit();
        (void)menu_handleMenuTriggers(9);
        jpb_PCLog("New Game used no-save route");
    }
    return 0;
}

static int pc_compare_resolutions(
    const void *left_value, const void *right_value)
{
    const RESOLUTION *left = (const RESOLUTION *)left_value;
    const RESOLUTION *right = (const RESOLUTION *)right_value;

    if (left->height != right->height) {
        return left->height > right->height ? -1 : 1;
    }
    if (left->width != right->width) {
        return left->width > right->width ? -1 : 1;
    }
    return 0;
}

static void pc_update_valid_resolutions(void)
{
    DEVMODEA current = {0};
    DEVMODEA candidate = {0};
    DWORD mode_index = 0;

    current.dmSize = sizeof(current);
    candidate.dmSize = sizeof(candidate);
    g_resolutionsCount = 0;
    (void)EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &current);
    while (EnumDisplaySettingsA(NULL, mode_index++, &candidate)) {
        int duplicate = 0;
        int index;

        if (candidate.dmPelsWidth > current.dmPelsWidth ||
            candidate.dmPelsHeight > current.dmPelsHeight) {
            continue;
        }
        for (index = 0; index < g_resolutionsCount; ++index) {
            if (g_resolutions[index].width ==
                    (int32_t)candidate.dmPelsWidth &&
                g_resolutions[index].height ==
                    (int32_t)candidate.dmPelsHeight) {
                duplicate = 1;
                break;
            }
        }
        if (!duplicate && g_resolutionsCount < 256) {
            g_resolutions[g_resolutionsCount].width =
                (int32_t)candidate.dmPelsWidth;
            g_resolutions[g_resolutionsCount].height =
                (int32_t)candidate.dmPelsHeight;
            ++g_resolutionsCount;
        }
    }
    qsort(
        g_resolutions,
        (size_t)g_resolutionsCount,
        sizeof(g_resolutions[0]),
        pc_compare_resolutions);
}

static int pc_select_startup_resolution(int width, int height)
{
    int index;

    /* Exact getDefaultResolutionIndex ownership: find the active window
     * dimensions in the sorted valid-mode table. */
    for (index = 0; index < g_resolutionsCount; ++index) {
        if (g_resolutions[index].width == width &&
            g_resolutions[index].height == height) {
            defaultOptionStruct.ResolutionChanged = (uint32_t)index;
            defaultOptionStruct.ScreenWidth = (uint32_t)width;
            defaultOptionStruct.ScreenHeight = (uint32_t)height;
            return 1;
        }
    }
    return 0;
}

static int pc_menu_paths_equal(const char *left, const char *right)
{
    if (left == NULL || right == NULL) {
        return left == right;
    }
    while (*left != '\0' && *right != '\0') {
        unsigned char left_character = (unsigned char)*left++;
        unsigned char right_character = (unsigned char)*right++;

        if (left_character == '/') left_character = '\\';
        if (right_character == '/') right_character = '\\';
        if (left_character >= 'A' && left_character <= 'Z') {
            left_character = (unsigned char)(left_character - 'A' + 'a');
        }
        if (right_character >= 'A' && right_character <= 'Z') {
            right_character =
                (unsigned char)(right_character - 'A' + 'a');
        }
        if (left_character != right_character) {
            return 0;
        }
    }
    return *left == '\0' && *right == '\0';
}

static void *pc_load_menu_texture(
    void *user_data,
    const char *filename,
    unsigned option,
    int material_type,
    int16_t *width,
    int16_t *height)
{
    PcMenuTextureCache *cache =
        (PcMenuTextureCache *)user_data;
    PcMenuTexture *entry;
    size_t index;
    int image_width;
    int image_height;

    (void)material_type;
    if (cache == NULL || filename == NULL ||
        width == NULL || height == NULL) {
        return NULL;
    }
    for (index = 0; index < cache->count; ++index) {
        entry = &cache->textures[index];
        if (pc_menu_paths_equal(entry->path, filename)) {
            *width = (int16_t)entry->texture.width;
            *height = (int16_t)entry->texture.height;
            return &entry->texture;
        }
    }
    if (cache->count >= PC_MENU_TEXTURE_CAPACITY ||
        strlen(filename) >= PC_MENU_TEXTURE_PATH_CAPACITY ||
        !jpb_PCInspectImageWIC(
            filename, &image_width, &image_height) ||
        image_width > INT16_MAX || image_height > INT16_MAX ||
        (size_t)image_width >
            SIZE_MAX / (size_t)image_height / sizeof(uint32_t)) {
        jpb_PCLog(
            "menu texture load rejected count=%zu requested=%s first=%s",
            cache->count,
            filename,
            cache->count != 0 ? cache->textures[0].path : "<none>");
        return NULL;
    }
    entry = &cache->textures[cache->count];
    entry->pixels = (uint32_t *)malloc(
        (size_t)image_width * (size_t)image_height *
        sizeof(*entry->pixels));
    if (entry->pixels == NULL ||
        !jpb_PCLoadImageWIC(
            filename,
            image_width,
            image_height,
            entry->pixels,
            image_width)) {
        free(entry->pixels);
        memset(entry, 0, sizeof(*entry));
        return NULL;
    }
    memcpy(entry->path, filename, strlen(filename) + 1);
    entry->texture.pixels = entry->pixels;
    entry->texture.width = (size_t)image_width;
    entry->texture.height = (size_t)image_height;
    entry->texture.stridePixels = (size_t)image_width;
    entry->texture.materialFlags = 0;
    entry->texture.samplerType = TEXTURESAMPLER_LINEARCLAMP;
    entry->texture.colorOverride = -1;
    entry->texture.materialType = (int32_t)(option & UINT32_C(0xff));
    entry->texture.descriptorIndex = (int32_t)cache->count;
    ++cache->count;
    *width = (int16_t)image_width;
    *height = (int16_t)image_height;
    return &entry->texture;
}

static void pc_release_menu_textures(PcMenuTextureCache *cache)
{
    size_t index;

    if (cache == NULL) {
        return;
    }
    for (index = 0; index < cache->count; ++index) {
        free(cache->textures[index].pixels);
    }
    memset(cache, 0, sizeof(*cache));
}

static int pc_restore_menu_materials(PcMenuTextureCache *cache)
{
    size_t index;

    if (cache == NULL) {
        return 1;
    }
    /* CleanupLevelData owns this invalidation in the shipped executable.
     * The portable runtime tears the level down directly, so perform the
     * same invalidation before republishing front-end material pointers.
     * Otherwise a path-cache hit can return a material slot since reused by
     * the level (most visibly white.png for the Pause panel). */
    _ClearTextureCache();
    jpb_TextureSetPlatformHooks(
        pc_load_menu_texture, NULL, cache);
    menuTexLoaded = 0;
    menu_winLoadTextures();
    if (menuTexLoaded == 0) {
        return 0;
    }
    for (index = 0; index < JPB_MENU_TEXTURE_ENTRY_COUNT; ++index) {
        unsigned texture_index =
            menuTextureList[index].textureIndex;
        _Material *material;

        if (texture_index >=
            sizeof(menuTextures) / sizeof(menuTextures[0])) {
            return 0;
        }
        material = menuTextures[texture_index];
        if (material == NULL || material->texture == NULL ||
            (menuTextureList[index].filename != NULL &&
             !pc_menu_paths_equal(
                 material->filename,
                 resource_getPath(
                     menuTextureList[index].filename,
                     JPB_RESOURCE_FRONT)))) {
            jpb_PCLog(
                "menu material restore failed index=%u file=%s actual=%s",
                texture_index,
                menuTextureList[index].filename,
                material != NULL ? material->filename : "<null>");
            return 0;
        }
    }
    for (index = 0; index < 15; ++index) {
        _Material *material = menuTextures[80u + index];

        if (material == NULL || material->texture == NULL) {
            jpb_PCLog(
                "menu level-preview restore failed index=%zu",
                index);
            return 0;
        }
    }
    return 1;
}

/* Test only (--invincible): refill both players' health before each frame. */
static void pc_keep_players_at_full_health(void)
{
    static int logged;
    int p;

    for (p = 0; p < 2; ++p) {
        int max_energy = game_gGetMaxEnergy(p);
        if (game_gGetEnergy(p) > 0 && game_gGetEnergy(p) < max_energy) {
            (void)game_gSetEnergy(p, max_energy);
            if (!logged) {
                jpb_PCLog("invincible: refilled player %d to %d", p + 1, max_energy);
                logged = 1;
            }
        }
    }
}

/* Direct quickload has no front-end bank until gameplay returns to a menu.
 * Publish that bank without reinitializing the menu or saved game state. */
static int pc_ensure_return_menu_resources(
    PcMenuTextureCache **cache, uint32_t **title_pixels,
    const JPBSoftwareFramebuffer *framebuffer)
{
    if (*cache != NULL && *title_pixels != NULL) return 1;
    if (*cache == NULL) *cache = (PcMenuTextureCache *)calloc(1, sizeof(**cache));
    if (*title_pixels == NULL) {
        *title_pixels = (uint32_t *)malloc(
            (size_t)framebuffer->width * framebuffer->height * sizeof(**title_pixels));
        if (*title_pixels == NULL || !jpb_PCLoadImageWIC(
                resource_getPath("JPB_SplashV3_Sharpened.png", JPB_RESOURCE_FRONT),
                framebuffer->width, framebuffer->height, *title_pixels,
                framebuffer->stridePixels)) return 0;
    }
    if (*cache == NULL || !pc_restore_menu_materials(*cache)) return 0;
    jpb_PCLog("initialized front-end resources after direct gameplay textures=%zu", (*cache)->count);
    return 1;
}

static const char *pc_save_result_name(JPBSaveResult result)
{
    switch (result) {
    case JPB_SAVE_OK:
        return "ok";
    case JPB_SAVE_NOT_FOUND:
        return "not found";
    case JPB_SAVE_INVALID_DATA:
        return "invalid data";
    case JPB_SAVE_IO_ERROR:
        return "I/O error";
    case JPB_SAVE_MOD_UNAVAILABLE:
        return "required mod package unavailable";
    case JPB_SAVE_BAD_ARGUMENT:
        return "bad argument";
    default:
        return "unknown error";
    }
}

static int pc_configure_persistence_directory(
    PcInput *input, const char *save_directory)
{
    int written;

    if (input == NULL || save_directory == NULL ||
        *save_directory == '\0') {
        return 0;
    }
    if (!CreateDirectoryA(save_directory, NULL) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        return 0;
    }
    written = snprintf(
        input->saveGamePath,
        sizeof(input->saveGamePath),
        "%s\\Game",
        save_directory);
    if (written < 0 ||
        (size_t)written >= sizeof(input->saveGamePath)) {
        return 0;
    }
    written = snprintf(
        input->optionsPath,
        sizeof(input->optionsPath),
        "%s\\Options",
        save_directory);
    if (written < 0 ||
        (size_t)written >= sizeof(input->optionsPath)) {
        return 0;
    }
    input->persistenceEnabled = 1;
    return 1;
}

static int pc_configure_persistence(PcInput *input)
{
    char module_path[MAX_PATH];
    char save_directory[MAX_PATH];
    char *slash;
    char *forward_slash;
    DWORD length;
    int written;

    if (input == NULL) {
        return 0;
    }
    length = GetModuleFileNameA(
        NULL, module_path, (DWORD)sizeof(module_path));
    if (length == 0 || length >= sizeof(module_path)) {
        return 0;
    }
    slash = strrchr(module_path, '\\');
    forward_slash = strrchr(module_path, '/');
    if (forward_slash != NULL &&
        (slash == NULL || forward_slash > slash)) {
        slash = forward_slash;
    }
    if (slash == NULL) {
        return 0;
    }
    *slash = '\0';
    written = snprintf(
        save_directory,
        sizeof(save_directory),
        "%s\\SAVEDATA0",
        module_path);
    if (written < 0 || (size_t)written >= sizeof(save_directory)) {
        return 0;
    }
    return pc_configure_persistence_directory(
        input, save_directory);
}

static int pc_get_module_directory(
    char *directory, size_t directory_capacity)
{
    char *slash;
    char *forward_slash;
    DWORD length;

    if (directory == NULL || directory_capacity == 0 ||
        directory_capacity > (size_t)UINT32_MAX) {
        return 0;
    }
    length = GetModuleFileNameA(
        NULL, directory, (DWORD)directory_capacity);
    if (length == 0 || (size_t)length >= directory_capacity) {
        return 0;
    }
    slash = strrchr(directory, '\\');
    forward_slash = strrchr(directory, '/');
    if (forward_slash != NULL &&
        (slash == NULL || forward_slash > slash)) {
        slash = forward_slash;
    }
    if (slash == NULL) {
        return 0;
    }
    *slash = '\0';
    return 1;
}

static int pc_set_asset_root_from_world_path(const char *world_path)
{
    char normalized[MAX_PATH];
    char *marker;
    size_t length;
    size_t index;

    if (world_path == NULL) {
        return 0;
    }
    length = strlen(world_path);
    if (length == 0 || length >= sizeof(normalized)) {
        return 0;
    }
    memcpy(normalized, world_path, length + 1u);
    for (index = 0; index < length; ++index) {
        if (normalized[index] == '/') {
            normalized[index] = '\\';
        }
    }
    marker = normalized;
    while ((marker = strchr(marker, '\\')) != NULL) {
        if (_strnicmp(marker, "\\res\\level\\jpx\\", 15) == 0) {
            *marker = '\0';
            if (snprintf(
                    pc_asset_root,
                    sizeof(pc_asset_root),
                    "%s",
                    normalized) < 0) {
                pc_asset_root[0] = '\0';
                return 0;
            }
            return 1;
        }
        ++marker;
    }
    return 0;
}

static int pc_get_asset_directory(
    char *directory, size_t directory_capacity)
{
    int written;

    if (pc_asset_root[0] == '\0') {
        return pc_get_module_directory(
            directory, directory_capacity);
    }
    written = snprintf(
        directory, directory_capacity, "%s", pc_asset_root);
    return written >= 0 && (size_t)written < directory_capacity;
}

static int pc_default_asset_path(
    char *path,
    size_t path_capacity,
    const char *directory,
    const char *relative_path)
{
    DWORD attributes;
    int written;

    if (path == NULL || path_capacity == 0 || directory == NULL ||
        relative_path == NULL) {
        return 0;
    }
    if (jpb_ModsResolve(relative_path, path, path_capacity)) return 1;
    written = snprintf(
        path, path_capacity, "%s\\%s", directory, relative_path);
    if (written < 0 || (size_t)written >= path_capacity) {
        return 0;
    }
    attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static const char *pc_canonical_level_name(const char *level_name)
{
    size_t index;

    if (level_name == NULL || *level_name == '\0') {
        return NULL;
    }
    for (index = 0; index < JPB_LEVEL_NAME_COUNT; ++index) {
        if (_stricmp(level_name, sLevelNames[index]) == 0) {
            return sLevelNames[index];
        }
    }
    return NULL;
}

static int pc_configure_level_asset(
    char *mesh_path,
    size_t mesh_path_capacity,
    const char *level_name)
{
    char directory[MAX_PATH];
    char relative_path[MAX_PATH];
    const char *canonical_name =
        pc_canonical_level_name(level_name);
    int written;

    if (mesh_path == NULL || canonical_name == NULL ||
        !pc_get_asset_directory(directory, sizeof(directory))) {
        return 0;
    }
    written = snprintf(
        relative_path,
        sizeof(relative_path),
        "res\\level\\jpx\\%s\\%s.jpx",
        canonical_name,
        canonical_name);
    return written >= 0 &&
        (size_t)written < sizeof(relative_path) &&
        pc_default_asset_path(
            mesh_path,
            mesh_path_capacity,
            directory,
            relative_path);
}

static int pc_configure_default_assets(PcDefaultAssets *assets)
{
    char directory[MAX_PATH];

    if (assets == NULL ||
        !pc_get_asset_directory(directory, sizeof(directory))) {
        return 0;
    }
    return
        pc_configure_level_asset(
            assets->mesh,
            sizeof(assets->mesh),
            "fed") &&
        pc_default_asset_path(
            assets->cad,
            sizeof(assets->cad),
            directory,
            "res\\animation\\obi_wan.cad") &&
        pc_default_asset_path(
            assets->bmd,
            sizeof(assets->bmd),
            directory,
            "res\\MODEL\\obi_wan.bmd") &&
        pc_default_asset_path(
            assets->cmb,
            sizeof(assets->cmb),
            directory,
            "res\\combo\\obi_wan.cmb") &&
        pc_default_asset_path(
            assets->enemyCad,
            sizeof(assets->enemyCad),
            directory,
            "res\\animation\\battle_d.cad") &&
        pc_default_asset_path(
            assets->enemyBmd,
            sizeof(assets->enemyBmd),
            directory,
            "res\\MODEL\\battle_d.bmd");
}

static uint64_t pc_identity_bytes(uint64_t hash, const void *data, size_t size)
{
    const unsigned char *bytes = (const unsigned char *)data;
    size_t i;
    for (i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

/* Compare rendered geometry with the package on disk, independent of pointer
 * relocation. A donor ID or a successfully opened path is not identity proof. */
static uint64_t pc_identity_node(const JPBBmdView *view, const geomData *node,
                                uint64_t hash, int depth)
{
    JPBBmdGeometryView geometry;
    int i;
    if (depth > JPB_BMD_NODE_CAPACITY) return 0;
    hash = pc_identity_bytes(hash, node->name, sizeof(node->name));
    hash = pc_identity_bytes(hash, &node->id, sizeof(node->id));
    hash = pc_identity_bytes(hash, &node->trans, sizeof(node->trans));
    hash = pc_identity_bytes(hash, &node->numFaces, 3 * sizeof(int32_t));
    if (node->numFaces > 0) {
        if (jpb_BmdGetGeometry(view, node, &geometry) != JPB_BMD_OK) return 0;
        hash = pc_identity_bytes(hash, geometry.packed_vertices,
                                 geometry.total_vertex_count * sizeof(uint32_t));
        hash = pc_identity_bytes(hash, geometry.face_uvs,
                                 geometry.face_count * sizeof(faceUV));
    }
    for (i = 0; i < node->numChildren; ++i) {
        const geomData *child = (const geomData *)(view->payload +
            (size_t)node->aChildren[i] * sizeof(geomData));
        hash = pc_identity_node(view, child, hash, depth + 1);
        if (!hash) return 0;
    }
    return hash;
}

static void pc_review_mod_identity(const JPBGameRuntime *runtime)
{
    const JPBModCharacter *mod = jpb_ModPlayer(0);
    JPBBmdView expected;
    void *storage;
    uint64_t actual, wanted;
    PcPlayerSaberDiagnostics saber;
    if (mod == NULL || runtime->bmdView.root == NULL) return;
    storage = malloc(JPB_BMD_REFERENCE_CAPACITY);
    if (storage == NULL) return;
    actual = pc_identity_node(&runtime->bmdView, runtime->bmdView.root,
                              UINT64_C(14695981039346656037), 0);
    wanted = jpb_BmdLoadFile(mod->bmd, storage, JPB_BMD_REFERENCE_CAPACITY,
                            &expected) == JPB_BMD_OK
        ? pc_identity_node(&expected, expected.root,
                           UINT64_C(14695981039346656037), 0) : 0;
    jpb_PCLog("mod-identity id=%s actual=%016llx expected=%016llx match=%d",
        mod->id, (unsigned long long)actual, (unsigned long long)wanted,
        actual != 0 && actual == wanted);
    pc_collect_player_saber_diagnostics(runtime, runtime->player, &saber);
    jpb_PCLog("mod-saber id=%s color=%08x expected=%08x core=%zu attached=%zu unmatched=%zu",
        mod->id, (unsigned)saber.outerColor,
        (unsigned)((mod->colors[2] & 0xffffffu) | 0x7f000000u),
        saber.matchedCoreDrawCount, saber.matchedAttachmentDrawCount,
        saber.unmatchedAttachmentDrawCount);
    free(storage);
}

static int pc_configure_player_assets(
    PcPlayerAssets *assets, int model_id)
{
    char directory[MAX_PATH];
    char relative_path[MAX_PATH];
    const char *cad_name;
    const char *bmd_name;
    const char *cmb_name;
    int written;
    const JPBModCharacter *mod = jpb_ModCharacterById(model_id);
    if (assets != NULL && mod != NULL) {
        if (strlen(mod->cad) >= sizeof(assets->cad) ||
            strlen(mod->bmd) >= sizeof(assets->bmd) ||
            strlen(mod->cmb) >= sizeof(assets->cmb)) return 0;
        strcpy(assets->cad, mod->cad);
        strcpy(assets->voice, mod->cad);
        strcpy(assets->bmd, mod->bmd);
        strcpy(assets->cmb, mod->cmb);
        return 1;
    }

    if (assets == NULL || model_id < 0 ||
        model_id >= JPB_MODEL_NAME_COUNT ||
        !pc_get_asset_directory(directory, sizeof(directory))) {
        return 0;
    }
    jpb_LoaderPlayerAssetNames(
        model_id, &cad_name, &bmd_name, &cmb_name);
    snprintf(
        assets->voice, sizeof(assets->voice), "%s", sModelNames[model_id]);
    written = snprintf(
        relative_path,
        sizeof(relative_path),
        "res\\animation\\%s.cad",
        cad_name);
    if (written < 0 || (size_t)written >= sizeof(relative_path) ||
        !pc_default_asset_path(
            assets->cad,
            sizeof(assets->cad),
            directory,
            relative_path)) {
        return 0;
    }
    written = snprintf(
        relative_path,
        sizeof(relative_path),
        "res\\MODEL\\%s.bmd",
        bmd_name);
    if (written < 0 || (size_t)written >= sizeof(relative_path) ||
        !pc_default_asset_path(
            assets->bmd,
            sizeof(assets->bmd),
            directory,
            relative_path)) {
        return 0;
    }
    written = snprintf(
        relative_path,
        sizeof(relative_path),
        "res\\combo\\%s.cmb",
        cmb_name);
    return written >= 0 &&
        (size_t)written < sizeof(relative_path) &&
        pc_default_asset_path(
            assets->cmb,
            sizeof(assets->cmb),
            directory,
            relative_path);
}

static JPBPCAudio *pc_create_current_game_audio(
    const char *world_path,
    const char *player_one_cad_path,
    int level_index,
    int enable_output,
    unsigned *generation_count)
{
    PcPlayerAssets player_two_assets = {0};
    const char *player_two_cad_path = NULL;
    JPBPCAudio *audio;

    if (GameStruct.NumPlayers == 2) {
        if (!pc_configure_player_assets(
                &player_two_assets,
                jpb_ModPlayerModel(1, GameStruct.ModelSelect[1]))) {
            jpb_PCLog(
                "audio initialization failed stage=resolve-p2-assets "
                "model=%d",
                (int)GameStruct.ModelSelect[1]);
            return NULL;
        }
        player_two_cad_path = player_two_assets.voice;
    }
    audio = jpb_PCAudioCreate(
        world_path,
        player_one_cad_path,
        player_two_cad_path,
        level_index,
        enable_output);
    if (audio != NULL && generation_count != NULL) {
        ++*generation_count;
    }
    return audio;
}

/*
 * Mini2's exact ai_Kadu owner always mounts both world player slots.  In a
 * one-player race it drives rider one as the CPU opponent, but that rider
 * still owns the selected character's model, animation, and combo records.
 * Keep GameStruct.NumPlayers at one so ai_Kadu retains its authored CPU path.
 */
static int pc_activate_solo_kadu_rider(
    JPBGameRuntime *runtime,
    const char *cad_path,
    const char *bmd_path,
    const char *cmb_path,
    int player_model_id)
{
    int result;

    if (runtime == NULL ||
        (int)(uint8_t)GameStruct.CurrentLevel != 12 ||
        GameStruct.NumPlayers != 1 ||
        runtime->secondPlayerState != NULL) {
        return JPB_GAME_RUNTIME_OK;
    }
    if (cad_path == NULL || bmd_path == NULL || cmb_path == NULL) {
        return JPB_GAME_RUNTIME_INVALID_ARGUMENT;
    }
    menu_setPlayer(1, (unsigned)player_model_id);
    result = jpb_GameRuntimeActivateSecondPlayer(
        runtime, cad_path, bmd_path, player_model_id);
    if (result == JPB_GAME_RUNTIME_OK) {
        result = jpb_GameRuntimeAddSecondPlayerComboData(
            runtime, cmb_path);
    }
    /* Activating the actor does not change this value, but republish the
     * exact one-player ownership after all rider setup callbacks. */
    menu_setNumPlayers(1);
    return result;
}

static int pc_front_end_requests_gameplay(
    int *level_index,
    int *game_mode)
{
    unsigned stack = menuVars.menuModeSP & 7u;
    unsigned mode = menuVars.menuMode[stack];

    /*
     * The recovered New Game streams return from difficulty to state 4,
     * while the independently recovered character selector is state 0x0e.
     * Keep this PC presentation bridge outside menu_mainLoop so the matched
     * menu owner and its documented evidence boundary remain unchanged.
     */
    if (mode == 4 && stack != 0 &&
        (menuVars.menuMode[(stack - 1u) & 7u] == 0x37 ||
         menuVars.menuMode[(stack - 1u) & 7u] == 0x99)) {
        jpb_PCLog(
            "front end bridge: state 4 predecessor=%u -> character select",
            (unsigned)menuVars.menuMode[(stack - 1u) & 7u]);
        menu_initPlayerSelect();
        menu_pushMenu(0x0e);
        return 0;
    }
    if (GameStruct.gameMode == 6 && GameStruct.inMenuFlag == 0) {
        int selected = 0;

        if (SaveGameStruct.validFlag != 0 &&
            SaveGameStruct.lastlevel >= 1 &&
            SaveGameStruct.lastlevel <= 14) {
            selected = SaveGameStruct.lastlevel;
        } else if (GameStruct.CurrentLevel >= 1 &&
                   GameStruct.CurrentLevel <= 14) {
            selected = (int)(uint8_t)GameStruct.CurrentLevel;
        } else if (LevelSelect >= 1 && LevelSelect <= 14) {
            selected = (int)(uint8_t)LevelSelect;
        }
        if (selected == 0) {
            return 0;
        }
        if (level_index != NULL) {
            *level_index = selected;
        }
        if (game_mode != NULL) {
            *game_mode = 6;
        }
        return 1;
    }
    /* Corus1's results owner continues into Corus2 (level 15) through the
     * same load-screen state. */
    if (mode != 0x66 || LevelSelect < 1 || LevelSelect > 15) {
        return 0;
    }
    if (level_index != NULL) {
        *level_index = (int)(uint8_t)LevelSelect;
    }
    if (game_mode != NULL) {
        *game_mode = 4;
    }
    return 1;
}

static int pc_front_end_requests_training(int *level_index)
{
    unsigned stack = menuVars.menuModeSP & 7u;
    unsigned mode = menuVars.menuMode[stack];
    int selected = (int)(uint8_t)LevelSelect;

    if (mode != 0x0c || GameStruct.gameMode != 2 ||
        selected < 16 || selected > 22) {
        return 0;
    }
    if (level_index != NULL) {
        *level_index = selected;
    }
    return 1;
}

static int pc_front_end_requests_versus(int *level_index)
{
    unsigned stack = menuVars.menuModeSP & 7u;
    unsigned mode = menuVars.menuMode[stack];
    int selected = (int)(uint8_t)LevelSelect;

    if (mode != 0x0d || selected != 25 ||
        GameStruct.NumPlayers != 2 ||
        GameStruct.gameMode != 2 ||
        GameStruct.versusModeFlag == 0) {
        return 0;
    }
    if (level_index != NULL) {
        *level_index = selected;
    }
    return 1;
}

static int pc_gameplay_requests_title(void)
{
    unsigned stack = menuVars.menuModeSP & 7u;

    return GameStruct.inMenuFlag != 0 &&
        menuVars.menuMode[stack] == 0 &&
        (GameStruct.gameMode == 0 || GameStruct.gameMode == 9);
}

static void pc_review_score_trace(int frame)
{
    static unsigned previous = UINT_MAX;
    unsigned menu = menuVars.menuMode[menuVars.menuModeSP & 7u];
    unsigned state = menu | ((unsigned)menuVars.scoreMode << 8) |
        ((unsigned)menuVars.scoreCurrentPlayer << 16);
    unsigned player = menuVars.scoreCurrentPlayer & 1u;
    if (state != previous) {
        AWARDSET *award = &menuVars.awardSet[player];
        printf("score_review=(frame=%d,menu=%u,mode=%u,player=%u,score=%u,"
               "awards=%u/%u,types=%u/%u/%u,combo_count=%u)\n",
               frame, menu, (unsigned)menuVars.scoreMode, player,
               (unsigned)menuVars.scoreScore, (unsigned)award->awardCount,
               (unsigned)award->awardTotal, (unsigned)award->awardType[0],
               (unsigned)award->awardType[1], (unsigned)award->awardType[2],
               (unsigned)menuVars.td.comboListCount);
        fflush(stdout);
        previous = state;
    }
}

static int pc_gameplay_enters_score_mode(void)
{
    /* game_gPlayTheGame mode 9 (game over, versus match end): the retail
     * loop stops looped sounds and enters score mode 9. Without it a
     * finished versus match restarted the arena. */
    if (GameStruct.gameMode == 9 && GameStruct.inMenuFlag == 0) {
        stop_all_looped_sounds();
        menu_enterScoreMode(9);
        return 1;
    }
    if (GameStruct.gameMode != 4 && GameStruct.gameMode != 5) {
        return 0;
    }

    camera_SetCameras();
    menu_enterScoreMode(3);
    GameStruct.CurrentLevel = (uint8_t)LevelSelect;
    return 1;
}

static int pc_release_front_end_gameplay_control(
    JPBGameRuntime *runtime,
    int selected_players)
{
    if (runtime == NULL) {
        return 0;
    }
    /* The retail front end only hands ownership to the loaded game. Player
     * flags, authored AI, letterboxing, and camera dollies are all released
     * by their PDB-owned level/enemy opcode paths. The host must not invent a
     * second release path or overwrite the state those owners just loaded. */
    jpb_PCLog(
        "front-end gameplay handoff preserves authored state players=%d "
        "pflags=%08x/%08x dolly=%d override=%d p1_ai=%d",
        selected_players,
        runtime->player != NULL
            ? (unsigned)runtime->player->pFlags
            : 0u,
        runtime->inactivePlayer != NULL
            ? (unsigned)runtime->inactivePlayer->pFlags
            : 0u,
        runtime->world != NULL
            ? (int)runtime->world->currentDolly
            : -1,
        runtime->world != NULL
            ? (int)runtime->world->overRideDolly
            : 0,
        runtime->player != NULL && runtime->player->pEnemy != NULL);
    return 1;
}

static int pc_start_selected_gameplay(
    JPBGameRuntime *runtime,
    const char *mesh_path,
    PcPlayerAssets *player_assets,
    const char *enemy_cad_path,
    const char *enemy_bmd_path,
    int selected_level,
    int selected_game_mode,
    PcInput *input,
    PcLoadScreenPresentation *load_screen_presentation,
    PcMenuTextureCache *menu_texture_cache,
    JPBPCAudio **audio,
    int audio_output_enabled,
    unsigned *audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
    , JPBPcFbxLevel *fbx_level,
    int *fbx_level_loaded
#endif
    )
{
    optionstruct selected_options = OptionStruct;
    PcPlayerAssets second_player_assets = {0};
    int selected_model = jpb_ModPlayerModel(0, GameStruct.ModelSelect[0]);
    int selected_player_two = jpb_ModPlayerModel(1, GameStruct.ModelSelect[1]);
    int selected_players = GameStruct.NumPlayers;
    int selected_difficulty = GameStruct.difficulty;
    int selected_versus = GameStruct.versusModeFlag;
    uint8_t selected_player_index[2] = {
        menuVars.pplayers[0], menuVars.pplayers[1]
    };
#if defined(JPB_PC_HAS_UFBX)
    char fbx_error[512] = {0};
    int fbx_import_started = 0;
    int fbx_import_result = 0;
#endif
    int result;

    jpb_PCLogSetCheckpoint(
        "gameplay handoff enter level=%d mode=%d players=%d models=%d/%d",
        selected_level,
        (int)GameStruct.gameMode,
        selected_players,
        selected_model,
        selected_player_two);
    jpb_PCLog(
        "gameplay handoff begin level=%d name=%s mode=%d players=%d "
        "models=%d/%d difficulty=%d versus=%d mesh=%s",
        selected_level,
        selected_level >= 0 && selected_level < JPB_LEVEL_NAME_COUNT
            ? sLevelNames[selected_level]
            : "<invalid>",
        selected_game_mode,
        selected_players,
        selected_model,
        selected_player_two,
        selected_difficulty,
        selected_versus,
        mesh_path != NULL ? mesh_path : "<null>");

    if (input != NULL) {
        input->gameplayRumbleEnabled = 0;
        vibration_stop(0);
        vibration_stop(1);
        /*
         * Arm this before runtime construction: player initialization can
         * sample the still-held menu confirmation.  The retail loading
         * owner clears that edge before it constructs controllable actors.
         */
        input->gameplayHandoffReleaseMask =
            selected_players == 2 ? UINT8_C(3) : UINT8_C(1);
    }

    if (!pc_configure_player_assets(
            player_assets, selected_model)) {
        jpb_PCLog(
            "gameplay handoff failed stage=resolve-p1-assets model=%d",
            selected_model);
        fprintf(
            stderr,
            "selected player assets are not installed: model=%d\n",
            selected_model);
        return JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    jpb_PCLogSetCheckpoint(
        "gameplay handoff p1 assets resolved model=%d",
        selected_model);
    LevelSelect = (char)selected_level;
    menu_levelSelect();
    jpb_GameRuntimeCarryCampaign();
    jpb_PCLogSetCheckpoint(
        "gameplay handoff menu level-select complete level=%d",
        selected_level);
    jpb_GameRuntimeShutdown(runtime);
    jpb_PCLogSetCheckpoint(
        "gameplay handoff previous runtime shutdown level=%d",
        selected_level);
    if (audio != NULL) {
        if (input != NULL) {
            input->currentAudio = NULL;
        }
        jpb_PCAudioDestroy(*audio);
        *audio = pc_create_current_game_audio(
            mesh_path,
            player_assets->voice,
            selected_level,
            audio_output_enabled,
            audio_generation_count);
        if (*audio == NULL) {
            jpb_PCLog(
                "gameplay handoff failed stage=audio-create level=%d",
                selected_level);
            return JPB_GAME_RUNTIME_LOAD_FAILED;
        }
        if (input != NULL) {
            input->currentAudio = *audio;
            if (input->moviePending ||
                (input->moviePlayback != NULL &&
                 input->moviePlayback->active)) {
                jpb_PCAudioSetMoviePlayback(*audio, 1);
            }
        }
    }
    result = jpb_GameRuntimeInitWithPlayerAssets(
        runtime,
        mesh_path,
        player_assets->cad,
        player_assets->bmd,
        selected_model);
    if (result != JPB_GAME_RUNTIME_OK) {
        jpb_PCLog(
            "gameplay handoff failed stage=runtime-init status=%d "
            "runtime_stage=%s model=%d cad=%s bmd=%s",
            result,
            jpb_GameRuntimeLastFailureStage(),
            selected_model,
            player_assets->cad,
            player_assets->bmd);
        return result;
    }
    jpb_PCLogSetCheckpoint(
        "gameplay handoff runtime initialized level=%d model=%d",
        selected_level,
        selected_model);
    if (!pc_restore_menu_materials(menu_texture_cache)) {
        jpb_PCLog(
            "gameplay handoff failed stage=menu-material-restore "
            "level=%d",
            selected_level);
        return JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    OptionStruct = selected_options;
    generateAllText(OptionStruct.Language);
    menuVars.pplayers[0] = selected_player_index[0];
    menuVars.pplayers[1] = selected_player_index[1];
    menu_setNumPlayers((unsigned)selected_players);
    menu_setPlayer(0, (unsigned)selected_model);
    if (selected_players == 2) {
        menu_setPlayer(1, (unsigned)selected_player_two);
    }
    GameStruct.versusModeFlag = (int16_t)selected_versus;
    GameStruct.difficulty = (char)(selected_difficulty == 0 ? 0 : 1);
    GameStruct.CurrentLevel = (char)selected_level;
    /* Runtime construction restores default options. Reapply an explicit
     * diagnostic scheme before the first controllable gameplay frame. */
    pc_apply_control_scheme_overrides(input);
    result = jpb_GameRuntimeAddPlayerComboData(
        runtime, player_assets->cmb);
    if (result != JPB_GAME_RUNTIME_OK) {
        jpb_PCLog(
            "gameplay handoff failed stage=p1-combos status=%d path=%s",
            result,
            player_assets->cmb);
        return result;
    }
    jpb_PCLogSetCheckpoint(
        "gameplay handoff p1 combos initialized model=%d",
        selected_model);
    if (selected_players == 2) {
        if (!pc_configure_player_assets(
                &second_player_assets,
                selected_player_two)) {
            jpb_PCLog(
                "gameplay handoff failed stage=resolve-p2-assets model=%d",
                selected_player_two);
            fprintf(
                stderr,
                "selected player-two assets are not installed: model=%d\n",
                selected_player_two);
            return JPB_GAME_RUNTIME_LOAD_FAILED;
        }
        result = jpb_GameRuntimeActivateSecondPlayer(
            runtime,
            second_player_assets.cad,
            second_player_assets.bmd,
            selected_player_two);
        if (result != JPB_GAME_RUNTIME_OK) {
            jpb_PCLog(
                "gameplay handoff failed stage=activate-p2 status=%d "
                "model=%d cad=%s bmd=%s",
                result,
                selected_player_two,
                second_player_assets.cad,
                second_player_assets.bmd);
            return result;
        }
        jpb_PCLogSetCheckpoint(
            "gameplay handoff p2 actor initialized model=%d",
            selected_player_two);
        result = jpb_GameRuntimeAddSecondPlayerComboData(
            runtime, second_player_assets.cmb);
        if (result != JPB_GAME_RUNTIME_OK) {
            jpb_PCLog(
                "gameplay handoff failed stage=p2-combos status=%d path=%s",
                result,
                second_player_assets.cmb);
            return result;
        }
        jpb_PCLogSetCheckpoint(
            "gameplay handoff p2 combos initialized model=%d",
            selected_player_two);
    } else if (selected_level == 12) {
        result = pc_activate_solo_kadu_rider(
            runtime,
            player_assets->cad,
            player_assets->bmd,
            player_assets->cmb,
            selected_model);
        if (result != JPB_GAME_RUNTIME_OK) {
            jpb_PCLog(
                "gameplay handoff failed stage=solo-kadu status=%d "
                "model=%d",
                result,
                selected_model);
            return result;
        }
    }
    if (enemy_cad_path != NULL) {
        result = jpb_GameRuntimeAddEnemyAssets(
            runtime, enemy_cad_path, enemy_bmd_path);
        if (result != JPB_GAME_RUNTIME_OK) {
            jpb_PCLog(
                "gameplay handoff failed stage=enemy-assets status=%d "
                "runtime_stage=%s detail=%s cad=%s bmd=%s",
                result,
                jpb_GameRuntimeLastFailureStage(),
                jpb_GameRuntimeLastFailureDetail(),
                enemy_cad_path,
                enemy_bmd_path != NULL ? enemy_bmd_path : "<null>");
            return result;
        }
        jpb_PCLogSetCheckpoint(
            "gameplay handoff enemy assets initialized level=%d",
            selected_level);
    }

#if defined(JPB_PC_HAS_UFBX)
    if (fbx_level == NULL || fbx_level_loaded == NULL) {
        return JPB_GAME_RUNTIME_INVALID_ARGUMENT;
    }
    if (*fbx_level_loaded) {
        jpb_PCFreeFbxLevel(fbx_level);
        *fbx_level_loaded = 0;
    }
    fbx_import_started = jpb_PCBeginFbxLevelImport(
        selected_level,
        fbx_level,
        fbx_error,
        sizeof(fbx_error));
    if (!fbx_import_started) {
        fprintf(stderr, "canonical FBX import setup failed: %s\n", fbx_error);
        return JPB_GAME_RUNTIME_LOAD_FAILED;
    }
#endif
    if (load_screen_presentation != NULL) {
        load_screen_presentation->runtime = runtime;
        jpb_GameRuntimeSetLoadScreenPresentHook(
            runtime,
            pc_present_load_screen,
            load_screen_presentation);
    }
    result = jpb_GameRuntimeRunCanonicalConstructor(runtime);
    jpb_GameRuntimeSetLoadScreenPresentHook(runtime, NULL, NULL);
    if (load_screen_presentation != NULL) {
        load_screen_presentation->runtime = NULL;
    }
#if defined(JPB_PC_HAS_UFBX)
    fbx_import_result = jpb_PCEndFbxLevelImport();
#endif
    if (result != JPB_GAME_RUNTIME_OK) {
        jpb_PCLog(
            "gameplay handoff failed stage=canonical-constructor status=%d "
            "runtime_stage=%s detail=%s",
            result,
            jpb_GameRuntimeLastFailureStage(),
            jpb_GameRuntimeLastFailureDetail());
        return result;
    }
#if defined(JPB_PC_HAS_UFBX)
    /* loader_LevelLoad skips the FBX for Mini2 (level 12): it has none. */
    if (selected_level != 12 && !fbx_import_result) {
        fprintf(stderr, "canonical FBX import failed: %s\n", fbx_error);
        jpb_PCLog(
            "gameplay handoff failed stage=canonical-fbx-import error=%s",
            fbx_error);
        return JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    *fbx_level_loaded = fbx_import_result;
    jpb_GameRuntimeSetLevelRenderMesh(
        runtime, fbx_import_result ? &fbx_level->mesh : NULL);
#endif
    pc_apply_control_scheme_overrides(input);
    jpb_PCLogSetCheckpoint(
        "gameplay handoff canonical constructor complete level=%d",
        selected_level);

    jpb_PCLogSetCheckpoint(
        "gameplay handoff publishing selected state level=%d",
        selected_level);
    OptionStruct = selected_options;
    generateAllText(OptionStruct.Language);
    menuVars.pplayers[0] = selected_player_index[0];
    menuVars.pplayers[1] = selected_player_index[1];
    menu_setNumPlayers((unsigned)selected_players);
    menu_setPlayer(0, (unsigned)selected_model);
    if (selected_players == 2) {
        menu_setPlayer(1, (unsigned)selected_player_two);
    }
    GameStruct.versusModeFlag = (int16_t)selected_versus;
    GameStruct.difficulty = (char)(selected_difficulty == 0 ? 0 : 1);
    jpb_game_ApplyLevelDifficulty((unsigned)selected_level);
    GameStruct.CurrentLevel = (char)selected_level;
    /* game_gPlayTheGame (retail RVA 0xA98F0) changes load modes 2/3 to
     * active mode 6 after game_initVar(3). The host has just completed that
     * constructor; retaining a request mode here can enter the score screen
     * on the very first gameplay frame (modes 4/5). */
    GameStruct.gameMode = 6;
    /* game_initPerLevel opened the objective menu (or council). Preserve
     * that constructor-owned state until its normal confirmation path. */
    pc_release_front_end_gameplay_control(runtime, selected_players);
    /* Native packages need a stable-ID checkpoint even when the results
     * owner offers no upgrade/combo award (and therefore no save trigger). */
    if (OptionStruct.AutoSave != 0 && selected_level >= 1 && selected_level <= 14 &&
        !selected_versus && (jpb_ModPlayer(0) != NULL || jpb_ModPlayer(1) != NULL)) {
        GameStruct.continueAble = 1;
        pc_save_game_data(input);
    }
    jpb_PCLogSetCheckpoint(
        "gameplay handoff complete level=%d mode=%d players=%d models=%d/%d",
        selected_level,
        (int)GameStruct.gameMode,
        selected_players,
        selected_model,
        selected_player_two);
    jpb_PCLog(
        "gameplay handoff complete level=%d mode=%d players=%d models=%d/%d",
        selected_level,
        (int)GameStruct.gameMode,
        selected_players,
        selected_model,
        selected_player_two);
    return JPB_GAME_RUNTIME_OK;
}

static void pc_apply_front_end_player_model_override(
    int enabled,
    int model)
{
    if (!enabled || jpb_ModPlayer(0) != NULL) {
        return;
    }

    /*
     * This is a command-line diagnostic override, not retail menu state.
     * Apply it at the front-end/gameplay boundary because
     * menu_initPlayerSelect and newMenu_P1CharacterSelect own the real
     * default/cycling behavior before a player confirms a character.
     */
    GameStruct.ModelSelect[0] = (int16_t)model;
    newMenu_currentModelSelectBaseP1 = model;
    newMenu_currentModelSelectNGPP1 = model;
    jpb_PCLog(
        "front-end diagnostic player-model override applied model=%d",
        model);
}

static void pc_save_game_data(void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    JPBSaveResult result;

    if (input == NULL || !input->persistenceEnabled) {
        return;
    }
    result = jpb_SaveGameWriteFile(input->saveGamePath);
    if (result != JPB_SAVE_OK) {
        fprintf(
            stderr,
            "game save failed (%s): %s\n",
            pc_save_result_name(result),
            input->saveGamePath);
    } else {
        ++input->gameSaveWriteCount;
    }
}

static void pc_save_settings_data(
    const optionstruct *options, void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    JPBSaveResult result;

    if (input == NULL || !input->persistenceEnabled || options == NULL) {
        return;
    }
    result = jpb_SaveOptionsWriteFileData(input->optionsPath, options);
    if (result != JPB_SAVE_OK) {
        fprintf(
            stderr,
            "options save failed (%s): %s\n",
            pc_save_result_name(result),
            input->optionsPath);
    }
}

static int pc_validate_persistence_round_trip(PcInput *input)
{
    optionstruct expected;
    JPBSaveResult write_result;
    JPBSaveResult read_result;

    if (input == NULL || !input->persistenceEnabled) {
        return 0;
    }
    write_result = jpb_SaveOptionsWriteFile(input->optionsPath);
    if (write_result != JPB_SAVE_OK) {
        jpb_PCLog(
            "persistence validation failed stage=write-options "
            "result=%s path=%s",
            pc_save_result_name(write_result),
            input->optionsPath);
        return 0;
    }
    expected = OptionStruct;
    memset(&OptionStruct, 0xa5, sizeof(OptionStruct));
    read_result = jpb_SaveOptionsReadFile(input->optionsPath);
    if (read_result != JPB_SAVE_OK ||
        memcmp(&OptionStruct, &expected, sizeof(OptionStruct)) != 0) {
        jpb_PCLog(
            "persistence validation failed stage=read-options "
            "result=%s path=%s",
            pc_save_result_name(read_result),
            input->optionsPath);
        OptionStruct = expected;
        return 0;
    }
    jpb_PCLog(
        "persistence validation complete options=%s game_writes=%u",
        input->optionsPath,
        input->gameSaveWriteCount);
    return 1;
}

static unsigned pc_controller_count(void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    unsigned count;

    if (input == NULL || input->headless) {
        return 0;
    }
    count = jpb_PCXInputConnectedCount(&input->xinput);
    /* checkP2Device sets bit 1 when player two joins, whatever player one
     * uses, and it stays set for the two-player session: one pad beside a
     * keyboard is still a present player two. */
    padExist = (uint8_t)((count >= 1 ? 1u : 0u) |
                         (count >= 2 ? 2u : 0u) |
                         (GameStruct.NumPlayers == 2 &&
                          (p2Connected != 0 || (padExist & 2u) != 0)
                              ? 2u : 0u));
    return count;
}

static int pc_joystick_count(void *user_data)
{
    return (int)pc_controller_count(user_data);
}

static void pc_refresh_controller_ownership(PcInput *input)
{
    uint32_t connected_mask;
    uint32_t added_mask;
    int player_two_user;
    unsigned selected_user;

    if (input == NULL || input->headless || input->scriptedInput) {
        return;
    }
    connected_mask = input->xinput.connectedMask;
    added_mask = connected_mask & ~input->previousControllerMask;
    input->previousControllerMask = connected_mask;
    if (GameStruct.NumPlayers == 2 && input->playerTwoUsesKeyboard) {
        input->playerTwoControllerSlot = 0;
        p2Connected = 1;
        player2InputType = 0;
        return;
    }
    player_two_user = input->playerTwoControllerSlot != 0
        ? (int)input->playerTwoControllerSlot - 1
        : -1;
    if (GameStruct.NumPlayers != 2 ||
        player_two_user < 0 ||
        (connected_mask &
         (UINT32_C(1) << player_two_user)) == 0) {
        if (GameStruct.NumPlayers == 2 &&
            player_two_user >= 0 &&
            (connected_mask &
             (UINT32_C(1) << player_two_user)) == 0) {
            P2Disconnected();
            jpb_PCLog(
                "controller disconnected P2=xinput%d; "
                "waiting for controller reattach",
                player_two_user);
        }
        input->playerTwoControllerSlot = 0;
        player_two_user = -1;
    }
    if (p2Disconnected != 0 && added_mask != 0 &&
        jpb_PCChoosePlayerTwoAddedUser(
            input->playerOneUsesKeyboard,
            connected_mask,
            added_mask,
            &selected_user)) {
        p2Disconnected = 0;
        if (GameStruct.NumPlayers == 2) {
            input->playerTwoControllerSlot = selected_user + 1u;
            player_two_user = (int)selected_user;
            padExist |= 2u;
        }
        jpb_PCLog(
            "controller reattached P2=xinput%u",
            selected_user);
    }
    if (GameStruct.NumPlayers == 2 && player_two_user < 0 &&
        p2Disconnected == 0 &&
        jpb_PCChoosePlayerTwoUser(
            input->playerOneUsesKeyboard,
            connected_mask,
            &selected_user)) {
        input->playerTwoControllerSlot = selected_user + 1u;
        player_two_user = (int)selected_user;
        jpb_PCLog(
            "controller ownership assigned P2=xinput%u P1=%s/fallback",
            selected_user,
            input->playerOneUsesKeyboard ? "keyboard" : "xinput");
    }
    p2Connected = player_two_user >= 0;
    if (p2Connected != 0) {
        padExist |= 2u;
    }
    player2InputType = p2Connected ? 1 : 0;
}

static const char *pc_controller_name(
    unsigned player, void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    unsigned user_index;

    if (input != NULL && input->headless && player < 2 &&
        (input->headlessPhaseXInputMask & (1u << player)) != 0) {
        return "Xbox Series X Controller";
    }
    (void)pc_controller_count(user_data);
    pc_refresh_controller_ownership(input);
    return input != NULL &&
        jpb_PCControllerUserForPlayer(
            player,
            GameStruct.NumPlayers,
            input->playerTwoControllerSlot != 0
                ? (int)input->playerTwoControllerSlot - 1
                : -1,
            input->xinput.connectedMask,
            &user_index)
        ? "Xbox Series X Controller"
        : NULL;
}

static void pc_set_rumble(
    int32_t controller_index,
    uint16_t low_frequency,
    uint16_t high_frequency,
    uint32_t duration_ms,
    void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    unsigned user_index;

    if (input == NULL || input->headless ||
        controller_index < 0 || controller_index > 1) {
        return;
    }
    if ((low_frequency != 0 || high_frequency != 0) &&
        (!input->gameplayRumbleEnabled ||
         GameStruct.inMenuFlag != 0 || input->moviePending ||
         (input->moviePlayback != NULL &&
          input->moviePlayback->active))) {
        ++input->nonGameplayRumbleSuppressed;
        jpb_PCLog(
            "rumble suppressed outside gameplay controller=%d "
            "motors=%u/%u menu=%d pending_movie=%d active_movie=%d",
            (int)controller_index,
            (unsigned)low_frequency,
            (unsigned)high_frequency,
            (int)GameStruct.inMenuFlag,
            input->moviePending,
            input->moviePlayback != NULL &&
            input->moviePlayback->active);
        return;
    }
    if (input->scriptedInput) {
        return;
    }
    (void)jpb_PCXInputConnectedCount(&input->xinput);
    pc_refresh_controller_ownership(input);
    if (!jpb_PCControllerUserForPlayer(
            (unsigned)controller_index,
            GameStruct.NumPlayers,
            input->playerTwoControllerSlot != 0
                ? (int)input->playerTwoControllerSlot - 1
                : -1,
            input->xinput.connectedMask,
            &user_index)) {
        return;
    }
    jpb_PCXInputSetRumbleUser(
        &input->xinput,
        user_index,
        low_frequency,
        high_frequency,
        duration_ms);
}

static LONG WINAPI pc_headless_exception_filter(
    EXCEPTION_POINTERS *exception)
{
    jpb_PCLogException(exception);
    if (exception != NULL &&
        exception->ExceptionRecord != NULL) {
        uintptr_t module_base =
            (uintptr_t)GetModuleHandleA(NULL);
        uintptr_t exception_address =
            (uintptr_t)
                exception->ExceptionRecord->ExceptionAddress;
        uintptr_t return_address = 0;

#if defined(_M_X64) && defined(_MSC_VER)
        if (exception->ContextRecord != NULL) {
            __try {
                return_address = *(const uintptr_t *)(uintptr_t)
                    exception->ContextRecord->Rsp;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return_address = 0;
            }
        }
#endif

        fprintf(
            stderr,
            "unhandled exception code=0x%08lx address=%p rva=0x%zx "
            "return_rva=0x%zx\n",
            (unsigned long)
                exception->ExceptionRecord->ExceptionCode,
            exception->ExceptionRecord->ExceptionAddress,
            exception_address >= module_base
                ? (size_t)(exception_address - module_base)
                : (size_t)0,
            return_address >= module_base
                ? (size_t)(return_address - module_base)
                : (size_t)0);
#if defined(_M_X64) && defined(_MSC_VER)
        if (exception->ContextRecord != NULL) {
            const CONTEXT *context = exception->ContextRecord;
            ULONG_PTR access_type = 0;
            ULONG_PTR access_address = 0;

            if (exception->ExceptionRecord->NumberParameters > 0) {
                access_type =
                    exception->ExceptionRecord->ExceptionInformation[0];
            }
            if (exception->ExceptionRecord->NumberParameters > 1) {
                access_address =
                    exception->ExceptionRecord->ExceptionInformation[1];
            }
            fprintf(
                stderr,
                "exception_context=(rip=%016llx,rsp=%016llx,"
                "rax=%016llx,rbx=%016llx,rcx=%016llx,rdx=%016llx,"
                "access=%llu,address=%016llx)\n",
                (unsigned long long)context->Rip,
                (unsigned long long)context->Rsp,
                (unsigned long long)context->Rax,
                (unsigned long long)context->Rbx,
                (unsigned long long)context->Rcx,
                (unsigned long long)context->Rdx,
                (unsigned long long)access_type,
                (unsigned long long)access_address);
        }
#endif
        fflush(stderr);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static void pc_configure_failure_mode(void)
{
    UINT error_mode =
        GetErrorMode() |
        SEM_FAILCRITICALERRORS |
        SEM_NOGPFAULTERRORBOX |
        SEM_NOOPENFILEERRORBOX;

    SetErrorMode(error_mode);
    SetUnhandledExceptionFilter(
        pc_headless_exception_filter);
#if defined(_MSC_VER)
    /*
     * Failures must report through the log/exit status, never through a
     * desktop CRT/WER dialog that can outlive either the game or a test.
     */
    (void)_set_abort_behavior(
        0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

enum PcLiveMenuKeyBits {
    PC_LIVE_MENU_KEY_J = 1u << 0,
    PC_LIVE_MENU_KEY_K = 1u << 1,
    PC_LIVE_MENU_KEY_L = 1u << 2,
    PC_LIVE_MENU_KEY_SPACE = 1u << 3,
    PC_LIVE_MENU_KEY_ENTER = 1u << 4,
    PC_LIVE_MENU_KEY_ESCAPE = 1u << 5
};

static int pc_keyboard_has_focus(const PcInput *input)
{
    return input != NULL && input->window != NULL &&
           GetForegroundWindow() == input->window;
}

static uint32_t pc_live_menu_key_bits(const PcInput *input)
{
    uint32_t bits = 0;

    if (!pc_keyboard_has_focus(input)) {
        return 0;
    }
    if ((GetAsyncKeyState('J') & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_J;
    }
    if ((GetAsyncKeyState('K') & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_K;
    }
    if ((GetAsyncKeyState('L') & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_L;
    }
    if ((GetAsyncKeyState(VK_SPACE) & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_SPACE;
    }
    if ((GetAsyncKeyState(VK_RETURN) & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_ENTER;
    }
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
        bits |= PC_LIVE_MENU_KEY_ESCAPE;
    }
    return bits;
}

static void pc_append_live_key(
    char *buffer,
    size_t capacity,
    const char *name)
{
    size_t used;

    if (buffer == NULL || capacity == 0 || name == NULL) {
        return;
    }
    used = strlen(buffer);
    if (used != 0 && used + 1 < capacity) {
        buffer[used++] = '+';
        buffer[used] = '\0';
    }
    if (used < capacity) {
        (void)snprintf(buffer + used, capacity - used, "%s", name);
    }
}

static void pc_log_live_menu_key_edges(
    uint32_t previous,
    uint32_t current,
    int frame,
    int title_active)
{
    uint32_t pressed = current & ~previous;
    char keys[64] = {0};

    if (pressed == 0) {
        return;
    }
    if ((pressed & PC_LIVE_MENU_KEY_J) != 0) {
        pc_append_live_key(keys, sizeof(keys), "J/select");
    }
    if ((pressed & PC_LIVE_MENU_KEY_K) != 0) {
        pc_append_live_key(keys, sizeof(keys), "K/west");
    }
    if ((pressed & PC_LIVE_MENU_KEY_L) != 0) {
        pc_append_live_key(keys, sizeof(keys), "L/north");
    }
    if ((pressed & PC_LIVE_MENU_KEY_SPACE) != 0) {
        pc_append_live_key(keys, sizeof(keys), "Space/confirm");
    }
    if ((pressed & PC_LIVE_MENU_KEY_ENTER) != 0) {
        pc_append_live_key(keys, sizeof(keys), "Enter/confirm");
    }
    if ((pressed & PC_LIVE_MENU_KEY_ESCAPE) != 0) {
        pc_append_live_key(keys, sizeof(keys), "Escape/back");
    }
    jpb_PCLog(
        "input key edge frame=%d keys=%s raw=%02x mode=%u stack=%u select=%u",
        frame,
        keys,
        (unsigned)pressed,
        title_active
            ? (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u]
            : UINT_MAX,
        title_active ? (unsigned)menuVars.menuModeSP : UINT_MAX,
        title_active
            ? (unsigned)menuVars.mmSelect1[menuVars.menuModeSP & 7u]
            : UINT_MAX);
}

static int pc_movie_scripted_skip_requested(const PcInput *input)
{
    uint32_t bits;
    unsigned player;

    if (input == NULL || !input->scriptedInput) {
        return 0;
    }
    bits = input->phaseCount != 0
        ? input->headlessPhaseBits
        : input->headlessBits;
    if ((bits & (JPB_PAD_START |
                 JPB_PAD_COMBO_SOUTH |
                 JPB_PAD_JUMP)) != 0) {
        return 1;
    }
    if ((input->headlessPhaseKeyboardMask & UINT8_C(1)) != 0 &&
        (input->headlessPhaseKeyboard.comboSouth ||
         input->headlessPhaseKeyboard.space ||
         input->headlessPhaseKeyboard.enter ||
         input->headlessPhaseKeyboard.escape)) {
        return 1;
    }
    for (player = 0; player < 2; ++player) {
        if ((input->headlessPhaseXInputMask &
             (uint8_t)(1u << player)) != 0 &&
            (input->headlessPhaseGamepads[player].buttons &
             (JPB_PC_XINPUT_A |
              JPB_PC_XINPUT_B |
              JPB_PC_XINPUT_START |
              JPB_PC_XINPUT_BACK)) != 0) {
            return 1;
        }
    }
    return 0;
}

static int pc_movie_xinput_skip_pressed(PcInput *input)
{
    unsigned user;
    uint32_t connected;
    int pressed = 0;

    if (input == NULL || input->scriptedInput || input->xinput.getState == NULL) {
        return 0;
    }
    connected = input->xinput.connectedMask;
    (void)jpb_PCXInputConnectedCount(&input->xinput);
    connected |= input->xinput.connectedMask;
    for (user = 0; user < 4; ++user) {
        JPBPCXInputStatePacket state;
        uint16_t buttons = 0;
        uint16_t edge;

        if ((connected & (1u << user)) != 0 &&
            input->xinput.getState(user, &state) == ERROR_SUCCESS) {
            buttons = state.gamepad.buttons;
        }
        edge = input->movieXInputSkipSeeded
            ? (uint16_t)(buttons &
                         ~input->previousMovieXInputButtons[user])
            : 0;
        input->previousMovieXInputButtons[user] = buttons;
        if ((edge & (JPB_PC_XINPUT_A |
                     JPB_PC_XINPUT_B |
                     JPB_PC_XINPUT_START |
                     JPB_PC_XINPUT_BACK)) != 0) {
            pressed = 1;
        }
    }
    input->movieXInputSkipSeeded = 1;
    return pressed;
}

static int pc_movie_skip_requested(
    PcInput *input,
    uint32_t live_menu_pressed)
{
    if ((live_menu_pressed &
         (PC_LIVE_MENU_KEY_J |
          PC_LIVE_MENU_KEY_SPACE |
          PC_LIVE_MENU_KEY_ENTER |
          PC_LIVE_MENU_KEY_ESCAPE)) != 0) {
        return 1;
    }
    return pc_movie_scripted_skip_requested(input) ||
           pc_movie_xinput_skip_pressed(input);
}

static void pc_prepare_title_framebuffer(
    JPBSoftwareFramebuffer *framebuffer,
    const uint32_t *title_pixels)
{
    unsigned menu_mode;
    size_t pixel_count;

    if (framebuffer == NULL || framebuffer->pixels == NULL ||
        framebuffer->width <= 0 || framebuffer->height <= 0 ||
        framebuffer->stridePixels < framebuffer->width) {
        return;
    }
    pixel_count =
        (size_t)framebuffer->width * (size_t)framebuffer->height;
    menu_mode =
        (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u];
    if (title_pixels != NULL &&
        menu_mode != 0x0e && menu_mode != 0x1a) {
        memcpy(framebuffer->pixels, title_pixels,
               pixel_count * sizeof(*framebuffer->pixels));
        return;
    }
    memset(framebuffer->pixels, 0,
           pixel_count * sizeof(*framebuffer->pixels));
}

static const char *pc_movie_localized_text_scroll_name(unsigned language)
{
    switch (language) {
    case 1:
        return "1080/flipped/German1920Vertical_converted.ogg";
    case 2:
        return "1080/flipped/French1920Vertical_converted.ogg";
    case 3:
        return "1080/flipped/Italian1920Vertical_converted.ogg";
    case 4:
        return "1080/flipped/Spanish1920CorrectVertical_converted.ogg";
    case 5:
        return "1080/flipped/Russian1920Vertical_converted.ogg";
    case 6:
        return "1080/flipped/SChinese1920Vertical_converted.ogg";
    case 0:
    default:
        return "1080/flipped/English1920Vertical_converted.ogg";
    }
}

static const char *pc_movie_name_for_index(unsigned movie)
{
    static const char *const names[] = {
        "1080/flipped/IntroFlippedVertical_converted.ogg",
        NULL,
        "1080/flipped/HorizontalFlippedQui_converted.ogg",
        "1080/flipped/HorizontalFlippedObi_converted.ogg",
        "1080/flipped/HorizontalFlippedMace_converted.ogg",
        "1080/flipped/HorizontalFlippedPlo_converted.ogg",
        "1080/flipped/HorizontalFlippedAdi_converted.ogg",
        "1080/flipped/End1080Flipped_converted.ogg",
        "1080/flipped/Aspyr_Logo_1080_Flipped.ogg",
        "1080/flipped/photo_warning_English_1080_Flipped.ogg"
    };

    if (movie >= sizeof(names) / sizeof(names[0])) {
        return NULL;
    }
    if (movie == 1) {
        return pc_movie_localized_text_scroll_name(
            (unsigned)OptionStruct.Language);
    }
    return names[movie];
}

static int pc_resolve_movie_path(
    unsigned movie,
    char *path,
    size_t capacity)
{
    const char *name;
    const char *resolved;

    if (path == NULL || capacity == 0) {
        return 0;
    }
    path[0] = '\0';
    name = pc_movie_name_for_index(movie);
    if (name == NULL) {
        return 0;
    }
    resolved = resource_getPath(name, JPB_RESOURCE_MOVIE);
    if (resolved == NULL || GetFileAttributesA(resolved) == INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    (void)snprintf(path, capacity, "%s", resolved);
    return 1;
}

static void pc_movie_copy_error(
    PcMoviePlayback *movie,
    char *error,
    size_t error_capacity,
    const char *message)
{
    if (movie != NULL) {
        (void)snprintf(movie->error, sizeof(movie->error), "%s", message);
    }
    if (error != NULL && error_capacity != 0) {
        (void)snprintf(error, error_capacity, "%s", message);
    }
}

static void pc_movie_audio_close_output(PcMoviePlayback *movie)
{
    PcMovieAudioBuffer *buffer;

    if (movie == NULL) {
        return;
    }
    movie->audioOutputPaused = 0;
    if (movie->audioOutput != NULL) {
        waveOutReset(movie->audioOutput);
        for (buffer = movie->audioBuffers;
             buffer != NULL;
             buffer = buffer->next) {
            if ((buffer->header.dwFlags & WHDR_PREPARED) != 0) {
                (void)waveOutUnprepareHeader(
                    movie->audioOutput,
                    &buffer->header,
                    sizeof(buffer->header));
            }
        }
        waveOutClose(movie->audioOutput);
        movie->audioOutput = NULL;
    }
    while (movie->audioBuffers != NULL) {
        buffer = movie->audioBuffers;
        movie->audioBuffers = buffer->next;
        free(buffer);
    }
}

static int pc_movie_pump_audio(
    PcMoviePlayback *movie,
    DWORD elapsed_ms);

static int pc_movie_audio_open_output(
    PcMoviePlayback *movie,
    char *error,
    size_t error_capacity)
{
    WAVEFORMATEX format;
    MMRESULT result;

    if (movie == NULL || !movie->audioOutputEnabled) {
        return 1;
    }
    memset(&format, 0, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = (WORD)movie->audioChannels;
    format.nSamplesPerSec = movie->audioSampleRate;
    format.wBitsPerSample =
        (WORD)(movie->audioBytesPerSample * CHAR_BIT);
    format.nBlockAlign =
        (WORD)(format.nChannels * movie->audioBytesPerSample);
    format.nAvgBytesPerSec =
        format.nSamplesPerSec * format.nBlockAlign;
    result = waveOutOpen(
        &movie->audioOutput,
        WAVE_MAPPER,
        &format,
        0,
        0,
        CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR) {
        pc_movie_copy_error(
            movie,
            error,
            error_capacity,
            "could not open movie audio output");
        return 0;
    }
    result = waveOutPause(movie->audioOutput);
    if (result != MMSYSERR_NOERROR) {
        waveOutClose(movie->audioOutput);
        movie->audioOutput = NULL;
        pc_movie_copy_error(
            movie,
            error,
            error_capacity,
            "could not pause movie audio before first video frame");
        return 0;
    }
    movie->audioOutputPaused = 1;
    return 1;
}

static int pc_movie_audio_start(PcMoviePlayback *movie)
{
    if (movie == NULL || movie->audioOutput == NULL ||
        !movie->audioOutputPaused) {
        return 1;
    }
    movie->playbackStartTicks = GetTickCount();
    if (waveOutRestart(movie->audioOutput) != MMSYSERR_NOERROR) {
        pc_movie_copy_error(
            movie,
            NULL,
            0,
            "could not start movie audio with the first video frame");
        return 0;
    }
    movie->audioOutputPaused = 0;
    return 1;
}

static int pc_movie_thread_cpu_ticks(uint64_t *ticks)
{
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        return 0;
    }
    *ticks = (((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime) +
             (((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime);
    return 1;
}

static void pc_movie_report_timing(PcMoviePlayback *movie, int final)
{
    MMTIME position;
    MMRESULT result;
    DWORD elapsed_ms;
    double audio_ms = -1.0;
    double queued_ms;
    unsigned pending = 0;
    PcMovieAudioBuffer *buffer;
    DWORD deadline_late = 0;

    if (!movie->timingProbe || movie->audioOutput == NULL) return;
    elapsed_ms = GetTickCount() - movie->playbackStartTicks;
    memset(&position, 0, sizeof(position));
    position.wType = TIME_SAMPLES;
    result = waveOutGetPosition(movie->audioOutput, &position, sizeof(position));
    if (result == MMSYSERR_NOERROR && position.wType == TIME_SAMPLES) {
        audio_ms = 1000.0 * position.u.sample / movie->audioSampleRate;
        if (!final) {
            double skew = fabs((double)elapsed_ms - audio_ms);
            if (skew > movie->timingMaxClockSkewMs) {
                movie->timingMaxClockSkewMs = skew;
            }
        }
    } else {
        ++movie->timingClockErrors;
    }
    if (movie->nextVideo != NULL && movie->nextVideo->playms < elapsed_ms) {
        deadline_late = elapsed_ms - movie->nextVideo->playms;
    }
    if (deadline_late > movie->timingMaxDeadlineLateMs) {
        movie->timingMaxDeadlineLateMs = deadline_late;
    }
    if (deadline_late > 100) {
        ++movie->timingDeadlineMisses;
        if (!final && movie->timingFrameCpuValid) {
            uint64_t cpu_now;
            LARGE_INTEGER now, frequency;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&frequency);
            if (pc_movie_thread_cpu_ticks(&cpu_now)) {
                printf("movie_timing_stall=(wall_ms=%lu,frame_wall_ms=%.3f,"
                       "frame_cpu_ms=%.3f,audio_ms=%.3f,video_ms=%.3f,"
                       "blit_ms=%.3f,present_ms=%.3f,deadline_late_ms=%lu)\n",
                       (unsigned long)elapsed_ms,
                       1000.0 * (now.QuadPart - movie->timingFrameStart.QuadPart) /
                           frequency.QuadPart,
                       (double)(cpu_now - movie->timingFrameCpuStart) / 10000.0,
                       1000.0 * (movie->timingAfterAudio.QuadPart -
                           movie->timingFrameStart.QuadPart) / frequency.QuadPart,
                       1000.0 * (movie->timingAfterVideo.QuadPart -
                           movie->timingAfterAudio.QuadPart) / frequency.QuadPart,
                       1000.0 * (movie->timingAfterBlit.QuadPart -
                           movie->timingAfterVideo.QuadPart) / frequency.QuadPart,
                       1000.0 * (now.QuadPart - movie->timingAfterBlit.QuadPart) /
                           frequency.QuadPart,
                       (unsigned long)deadline_late);
            }
        }
    }
    ++movie->timingSamples;
    if (!final && elapsed_ms < movie->nextTimingReportMs) return;
    movie->nextTimingReportMs = elapsed_ms + 1000;
    queued_ms = 1000.0 * movie->audioBytesQueued /
        (movie->audioSampleRate * movie->audioChannels * movie->audioBytesPerSample);
    for (buffer = movie->audioBuffers; buffer != NULL; buffer = buffer->next) {
        if ((buffer->header.dwFlags & WHDR_PREPARED) != 0 &&
            (buffer->header.dwFlags & WHDR_DONE) == 0) ++pending;
    }
    printf("movie_timing=(wall_ms=%lu,audio_ms=%.3f,video_ms=%lu,"
           "queued_ms=%.3f,pending=%u,position_result=%u,position_type=%u,"
           "decoded=%u,presented=%u,final=%d)\n",
           (unsigned long)elapsed_ms, audio_ms,
           movie->currentVideo != NULL ? (unsigned long)movie->currentVideo->playms : 0,
           queued_ms, pending, (unsigned)result, (unsigned)position.wType,
           movie->framesDecoded, movie->framesPresented, final);
    fflush(stdout);
    if (final) {
        printf("movie_timing_summary=(samples=%u,clock_errors=%u,"
               "max_clock_skew_ms=%.3f,deadline_misses=%u,"
               "max_deadline_late_ms=%lu,stall_ms=%u)\n",
               movie->timingSamples, movie->timingClockErrors,
               movie->timingMaxClockSkewMs, movie->timingDeadlineMisses,
               (unsigned long)movie->timingMaxDeadlineLateMs,
               movie->timingStallDone ? movie->timingStallMs : 0);
        fflush(stdout);
    }
}

enum PcMovieAudioQueueResult {
    PC_MOVIE_AUDIO_QUEUE_FAILED,
    PC_MOVIE_AUDIO_QUEUE_QUEUED,
    PC_MOVIE_AUDIO_QUEUE_FULL
};

static LARGE_INTEGER pc_movie_audio_wait_begin(const PcMoviePlayback *movie)
{
    LARGE_INTEGER started = {0};
    if (movie->timingProbe) QueryPerformanceCounter(&started);
    return started;
}

static void pc_movie_audio_wait_end(
    const PcMoviePlayback *movie, const char *operation, LARGE_INTEGER started)
{
    LARGE_INTEGER ended, frequency;
    double elapsed;
    if (!movie->timingProbe) return;
    QueryPerformanceCounter(&ended);
    QueryPerformanceFrequency(&frequency);
    elapsed = 1000.0 * (ended.QuadPart - started.QuadPart) / frequency.QuadPart;
    if (elapsed > 20.0) {
        printf("movie_audio_wait=(operation=%s,elapsed_ms=%.3f)\n", operation, elapsed);
    }
}

static const THEORAPLAY_AudioPacket *pc_movie_get_audio(PcMoviePlayback *movie)
{
    LARGE_INTEGER started = pc_movie_audio_wait_begin(movie);
    const THEORAPLAY_AudioPacket *packet = THEORAPLAY_getAudio(movie->decoder);
    pc_movie_audio_wait_end(movie, "decoder_get", started);
    return packet;
}

static PcMovieAudioBuffer *pc_movie_audio_find_buffer(
    PcMoviePlayback *movie)
{
    PcMovieAudioBuffer *buffer;

    if (movie == NULL || movie->decoder == NULL) {
        return NULL;
    }
    for (buffer = movie->audioBuffers;
         buffer != NULL;
         buffer = buffer->next) {
        if ((buffer->header.dwFlags & WHDR_PREPARED) == 0) {
            return buffer;
        }
        if ((buffer->header.dwFlags & WHDR_DONE) != 0) {
            LARGE_INTEGER started = pc_movie_audio_wait_begin(movie);
            (void)waveOutUnprepareHeader(
                movie->audioOutput,
                &buffer->header,
                sizeof(buffer->header));
            pc_movie_audio_wait_end(movie, "unprepare", started);
            memset(&buffer->header, 0, sizeof(buffer->header));
            return buffer;
        }
    }
    buffer = (PcMovieAudioBuffer *)calloc(1, sizeof(*buffer));
    if (buffer == NULL) {
        return NULL;
    }
    buffer->next = movie->audioBuffers;
    movie->audioBuffers = buffer;
    return buffer;
}

static int pc_movie_audio_queue(
    PcMoviePlayback *movie,
    const uint8_t *bytes,
    DWORD byte_count)
{
    PcMovieAudioBuffer *buffer;
    WAVEHDR *header;
    LARGE_INTEGER started;
    MMRESULT result;

    if (movie == NULL || movie->audioOutput == NULL ||
        bytes == NULL || byte_count == 0) {
        return 0;
    }
    if (byte_count > PC_MOVIE_AUDIO_BUFFER_BYTES) {
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    started = pc_movie_audio_wait_begin(movie);
    buffer = pc_movie_audio_find_buffer(movie);
    pc_movie_audio_wait_end(movie, "buffer_reuse", started);
    if (buffer == NULL) {
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    memcpy(buffer->bytes, bytes, byte_count);
    header = &buffer->header;
    memset(header, 0, sizeof(*header));
    header->lpData = (LPSTR)buffer->bytes;
    header->dwBufferLength = byte_count;
    started = pc_movie_audio_wait_begin(movie);
    result = waveOutPrepareHeader(movie->audioOutput, header, sizeof(*header));
    pc_movie_audio_wait_end(movie, "prepare", started);
    if (result != MMSYSERR_NOERROR) {
        memset(header, 0, sizeof(*header));
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    started = pc_movie_audio_wait_begin(movie);
    result = waveOutWrite(movie->audioOutput, header, sizeof(*header));
    pc_movie_audio_wait_end(movie, "write", started);
    if (result != MMSYSERR_NOERROR) {
        (void)waveOutUnprepareHeader(
            movie->audioOutput, header, sizeof(*header));
        memset(header, 0, sizeof(*header));
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    InterlockedExchangeAdd(
        (volatile LONG *)&movie->audioBytesQueued,
        (LONG)byte_count);
    InterlockedIncrement(
        (volatile LONG *)&movie->audioChunksQueued);
    return PC_MOVIE_AUDIO_QUEUE_QUEUED;
}

static int16_t pc_movie_float_to_s16(float sample)
{
    const float gain =
        (float)OptionStruct.musicVolume * 0.0078125f * VideoVolume;

    sample *= gain;
    if (sample >= 1.0f) {
        return INT16_MAX;
    }
    if (sample <= -1.0f) {
        return INT16_MIN;
    }
    return (int16_t)(int)(sample * 32767.0f);
}

static int pc_movie_consume_audio(
    PcMoviePlayback *movie,
    const THEORAPLAY_AudioPacket *packet)
{
    int16_t converted[
        PC_MOVIE_AUDIO_BUFFER_BYTES / sizeof(int16_t)];
    size_t sample_count;
    size_t offset;

    if (movie == NULL || packet == NULL || packet->frames < 0 ||
        packet->channels <= 0 || packet->samples == NULL) {
        THEORAPLAY_freeAudio(packet);
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    sample_count = (size_t)packet->frames * (size_t)packet->channels;
    offset = movie->nextAudioSampleOffset;
    if (offset > sample_count) {
        THEORAPLAY_freeAudio(packet);
        movie->nextAudioSampleOffset = 0;
        return PC_MOVIE_AUDIO_QUEUE_FAILED;
    }
    while (offset < sample_count) {
        size_t chunk_samples = sample_count - offset;
        DWORD chunk_bytes;
        size_t index;
        int queue_result = PC_MOVIE_AUDIO_QUEUE_QUEUED;

        if (chunk_samples > sizeof(converted) / sizeof(converted[0])) {
            chunk_samples = sizeof(converted) / sizeof(converted[0]);
        }
        for (index = 0; index < chunk_samples; ++index) {
            converted[index] = pc_movie_float_to_s16(
                packet->samples[offset + index]);
        }
        chunk_bytes = (DWORD)(chunk_samples * sizeof(converted[0]));
        if (movie->audioOutput != NULL) {
            queue_result = pc_movie_audio_queue(
                movie, (const uint8_t *)converted, chunk_bytes);
            if (queue_result == PC_MOVIE_AUDIO_QUEUE_FULL) {
                movie->nextAudioSampleOffset = offset;
                return PC_MOVIE_AUDIO_QUEUE_FULL;
            }
            if (queue_result != PC_MOVIE_AUDIO_QUEUE_QUEUED) {
                THEORAPLAY_freeAudio(packet);
                movie->nextAudioSampleOffset = 0;
                return PC_MOVIE_AUDIO_QUEUE_FAILED;
            }
        }
        InterlockedExchangeAdd(
            (volatile LONG *)&movie->audioBytesDecoded,
            (LONG)chunk_bytes);
        InterlockedIncrement(
            (volatile LONG *)&movie->audioChunksDecoded);
        offset += chunk_samples;
    }
    {
        LARGE_INTEGER started = pc_movie_audio_wait_begin(movie);
        THEORAPLAY_freeAudio(packet);
        pc_movie_audio_wait_end(movie, "packet_free", started);
    }
    movie->nextAudioSampleOffset = 0;
    return PC_MOVIE_AUDIO_QUEUE_QUEUED;
}

static int pc_movie_pump_audio(
    PcMoviePlayback *movie,
    DWORD elapsed_ms)
{
    (void)elapsed_ms;
    if (movie == NULL || movie->decoder == NULL) {
        return 0;
    }
    if (movie->nextAudio == NULL) {
        movie->nextAudio = pc_movie_get_audio(movie);
        movie->nextAudioSampleOffset = 0;
    }
    if (movie->nextAudio != NULL && movie->audioSampleRate == 0) {
        movie->audioSampleRate = (unsigned)movie->nextAudio->freq;
        movie->audioChannels = (unsigned)movie->nextAudio->channels;
    }
    while (movie->nextAudio != NULL) {
        const THEORAPLAY_AudioPacket *packet = movie->nextAudio;
        int queue_result = pc_movie_consume_audio(movie, packet);

        if (queue_result == PC_MOVIE_AUDIO_QUEUE_FULL) {
            return 1;
        }
        movie->nextAudio = NULL;
        if (queue_result != PC_MOVIE_AUDIO_QUEUE_QUEUED) {
            return 0;
        }
        movie->nextAudio = pc_movie_get_audio(movie);
        movie->nextAudioSampleOffset = 0;
    }
    return 1;
}

static void pc_movie_playback_shutdown(PcMoviePlayback *movie)
{
    if (movie == NULL) {
        return;
    }
    if (movie->active) {
        pc_movie_report_timing(movie, 1);
    }
    movie->active = 0;
    pc_movie_audio_close_output(movie);
    if (movie->nextVideo != NULL) {
        THEORAPLAY_freeVideo(movie->nextVideo);
        movie->nextVideo = NULL;
    }
    if (movie->currentVideo != NULL) {
        THEORAPLAY_freeVideo(movie->currentVideo);
        movie->currentVideo = NULL;
    }
    if (movie->nextAudio != NULL) {
        THEORAPLAY_freeAudio(movie->nextAudio);
        movie->nextAudio = NULL;
    }
    movie->nextAudioSampleOffset = 0;
    if (movie->decoder != NULL) {
        THEORAPLAY_stopDecode(movie->decoder);
        movie->decoder = NULL;
    }
    movie->width = 0;
    movie->height = 0;
    movie->playbackStartTicks = 0;
    movie->lastPresentedFrame = 0;
}


static int pc_movie_playback_start(
    PcMoviePlayback *movie,
    const char *path,
    int width,
    int height,
    int audio_output_enabled,
    char *error,
    size_t error_capacity)
{
    DWORD waited_ms = 0;

    if (movie == NULL) {
        return 0;
    }
    pc_movie_playback_shutdown(movie);
    movie->framesDecoded = 0;
    movie->framesPresented = 0;
    movie->nextTimingReportMs = 0;
    movie->timingSamples = 0;
    movie->timingClockErrors = 0;
    movie->timingDeadlineMisses = 0;
    movie->timingMaxClockSkewMs = 0.0;
    movie->timingMaxDeadlineLateMs = 0;
    movie->timingStallDone = 0;
    InterlockedExchange((volatile LONG *)&movie->audioBytesDecoded, 0);
    InterlockedExchange((volatile LONG *)&movie->audioBytesQueued, 0);
    InterlockedExchange((volatile LONG *)&movie->audioChunksDecoded, 0);
    InterlockedExchange((volatile LONG *)&movie->audioChunksQueued, 0);
    movie->audioBytesQueuedAtStart = 0;
    movie->audioSampleRate = 0;
    movie->audioChannels = 0;
    movie->audioBytesPerSample = 2;
    movie->nextAudioSampleOffset = 0;
    movie->audioOutputEnabled = audio_output_enabled;
    movie->path[0] = '\0';
    movie->error[0] = '\0';
    if (path == NULL || path[0] == '\0' || width <= 0 || height <= 0) {
        pc_movie_copy_error(
            movie, error, error_capacity,
            "invalid movie playback request");
        return 0;
    }
    movie->width = width;
    movie->height = height;
    (void)snprintf(movie->path, sizeof(movie->path), "%s", path);
    movie->decoder = THEORAPLAY_startDecodeFile(
        path, 240, THEORAPLAY_VIDFMT_RGBA);
    if (movie->decoder == NULL) {
        pc_movie_copy_error(
            movie, error, error_capacity,
            "could not start linked Theora movie decoder");
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    while (!THEORAPLAY_isInitialized(movie->decoder) &&
           THEORAPLAY_isDecoding(movie->decoder) &&
           waited_ms < 10000U) {
        if (!pc_pump_window_messages()) {
            pc_movie_copy_error(
                movie, error, error_capacity,
                "movie preload canceled while waiting for decoder");
            pc_movie_playback_shutdown(movie);
            return 0;
        }
        Sleep(5);
        waited_ms += 5;
    }
    if (!THEORAPLAY_isInitialized(movie->decoder) ||
        !THEORAPLAY_hasVideoStream(movie->decoder)) {
        pc_movie_copy_error(
            movie, error, error_capacity,
            THEORAPLAY_decodingError(movie->decoder)
                ? "linked Theora movie decoder rejected the stream"
                : "movie did not provide a video stream");
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    waited_ms = 0;
    while (movie->nextVideo == NULL &&
           THEORAPLAY_isDecoding(movie->decoder) &&
           waited_ms < 10000U) {
        movie->nextVideo = THEORAPLAY_getVideo(movie->decoder);
        if (movie->nextVideo == NULL) {
            if (!pc_pump_window_messages()) {
                pc_movie_copy_error(
                    movie, error, error_capacity,
                    "movie preload canceled while waiting for video");
                pc_movie_playback_shutdown(movie);
                return 0;
            }
            Sleep(5);
            waited_ms += 5;
        }
    }
    if (movie->nextVideo == NULL) {
        pc_movie_copy_error(
            movie, error, error_capacity,
            "movie decoder did not produce a video frame");
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    ++movie->framesDecoded;
    movie->nextAudio = THEORAPLAY_getAudio(movie->decoder);
    waited_ms = 0;
    while (movie->nextAudio == NULL &&
           THEORAPLAY_hasAudioStream(movie->decoder) &&
           THEORAPLAY_isDecoding(movie->decoder) &&
           waited_ms < 10000U) {
        if (!pc_pump_window_messages()) {
            pc_movie_copy_error(
                movie, error, error_capacity,
                "movie preload canceled while waiting for audio");
            pc_movie_playback_shutdown(movie);
            return 0;
        }
        Sleep(5);
        waited_ms += 5;
        movie->nextAudio = THEORAPLAY_getAudio(movie->decoder);
    }
    if (movie->nextAudio != NULL) {
        movie->audioSampleRate = (unsigned)movie->nextAudio->freq;
        movie->audioChannels = (unsigned)movie->nextAudio->channels;
    }
    if (movie->audioOutputEnabled &&
        (movie->nextAudio == NULL || movie->audioSampleRate == 0 ||
         movie->audioChannels == 0)) {
        pc_movie_copy_error(
            movie, error, error_capacity,
            "movie did not provide audio before playback");
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    if (!pc_movie_audio_open_output(movie, error, error_capacity)) {
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    if (movie->audioOutput != NULL) {
        DWORD prebuffer_started = GetTickCount();
        LONG queued_bytes;

        while (GetTickCount() - prebuffer_started <
               PC_MOVIE_AUDIO_PREBUFFER_MS) {
            if (!pc_pump_window_messages()) {
                pc_movie_copy_error(
                    movie,
                    error,
                    error_capacity,
                    "movie preload canceled while buffering audio");
                pc_movie_playback_shutdown(movie);
                return 0;
            }
            Sleep(10);
        }
        if (!pc_movie_pump_audio(
                movie, PC_MOVIE_AUDIO_PREBUFFER_MS)) {
            pc_movie_copy_error(
                movie,
                error,
                error_capacity,
                "could not prebuffer movie audio");
            pc_movie_playback_shutdown(movie);
            return 0;
        }
        queued_bytes = InterlockedCompareExchange(
            (volatile LONG *)&movie->audioBytesQueued, 0, 0);
        if (queued_bytes <= 0) {
            pc_movie_copy_error(
                movie,
                error,
                error_capacity,
                "movie audio prebuffer was empty");
            pc_movie_playback_shutdown(movie);
            return 0;
        }
        movie->audioBytesQueuedAtStart = (unsigned)queued_bytes;
        jpb_PCLog(
            "movie audio prebuffer bytes=%u chunks=%ld wait_ms=%u",
            movie->audioBytesQueuedAtStart,
            InterlockedCompareExchange(
                (volatile LONG *)&movie->audioChunksQueued, 0, 0),
            (unsigned)PC_MOVIE_AUDIO_PREBUFFER_MS);
    }
    movie->playbackStartTicks = GetTickCount();
    movie->active = 1;
    pc_movie_copy_error(movie, error, error_capacity, "none");
    return 1;
}

static void pc_movie_fill_black(JPBSoftwareFramebuffer *framebuffer)
{
    size_t row;

    if (framebuffer == NULL || framebuffer->pixels == NULL ||
        framebuffer->width <= 0 || framebuffer->height <= 0 ||
        framebuffer->stridePixels < framebuffer->width) {
        return;
    }
    for (row = 0; row < (size_t)framebuffer->height; ++row) {
        memset(
            framebuffer->pixels + row * (size_t)framebuffer->stridePixels,
            0,
            (size_t)framebuffer->width * sizeof(*framebuffer->pixels));
    }
}

static int pc_movie_present_frame(
    PcMoviePlayback *movie,
    JPBSoftwareFramebuffer *framebuffer,
    DWORD first_frame_wait_ms)
{
    DWORD elapsed_ms;
    int audio_pending = 0;
    PcMovieAudioBuffer *audio_buffer;

    (void)first_frame_wait_ms;
    if (movie == NULL || !movie->active || framebuffer == NULL ||
        framebuffer->pixels == NULL || movie->decoder == NULL) {
        return 0;
    }
    if (movie->timingProbe) {
        QueryPerformanceCounter(&movie->timingFrameStart);
        movie->timingFrameCpuValid =
            pc_movie_thread_cpu_ticks(&movie->timingFrameCpuStart);
    }
    if (movie->timingProbe && movie->timingStallMs != 0 &&
        !movie->timingStallDone && !movie->audioOutputPaused &&
        GetTickCount() - movie->playbackStartTicks >= 5000) {
        movie->timingStallDone = 1;
        Sleep(movie->timingStallMs);
    }
    elapsed_ms = GetTickCount() - movie->playbackStartTicks;
    if (!movie->audioOutputPaused &&
        !pc_movie_pump_audio(movie, elapsed_ms)) {
        pc_movie_copy_error(
            movie, NULL, 0, "could not queue decoded movie audio");
        pc_movie_playback_shutdown(movie);
        return 0;
    }
    if (movie->timingProbe) QueryPerformanceCounter(&movie->timingAfterAudio);
    if (movie->nextVideo == NULL) {
        movie->nextVideo = THEORAPLAY_getVideo(movie->decoder);
        if (movie->nextVideo != NULL) {
            ++movie->framesDecoded;
        }
    }
    while (movie->nextVideo != NULL &&
           (movie->currentVideo == NULL ||
            movie->nextVideo->playms <= elapsed_ms)) {
        if (movie->currentVideo != NULL) {
            THEORAPLAY_freeVideo(movie->currentVideo);
        }
        movie->currentVideo = movie->nextVideo;
        movie->nextVideo = THEORAPLAY_getVideo(movie->decoder);
        if (movie->nextVideo != NULL) {
            ++movie->framesDecoded;
        }
    }
    if (movie->timingProbe) QueryPerformanceCounter(&movie->timingAfterVideo);
    pc_movie_fill_black(framebuffer);
    if (movie->currentVideo != NULL &&
        movie->currentVideo->pixels != NULL &&
        movie->currentVideo->width != 0 &&
        movie->currentVideo->height != 0) {
        const THEORAPLAY_VideoFrame *video = movie->currentVideo;
        int destination_width = framebuffer->width;
        int destination_height = (int)(
            (int64_t)destination_width * video->height / video->width);
        int destination_x;
        int destination_y;
        int y;

        if (destination_height > framebuffer->height) {
            destination_height = framebuffer->height;
            destination_width = (int)(
                (int64_t)destination_height * video->width /
                video->height);
        }
        destination_x = (framebuffer->width - destination_width) / 2;
        destination_y = (framebuffer->height - destination_height) / 2;
        for (y = 0; y < destination_height; ++y) {
            unsigned source_y = (unsigned)(
                (int64_t)y * video->height / destination_height);
            const uint8_t *source = video->pixels +
                (size_t)source_y * video->width * 4U;
            uint32_t *destination = framebuffer->pixels +
                (size_t)(destination_y + y) * framebuffer->stridePixels +
                destination_x;
            int x;

            for (x = 0; x < destination_width; ++x) {
                unsigned source_x = (unsigned)(
                    (int64_t)x * video->width / destination_width);
                const uint8_t *pixel = source + source_x * 4U;

                destination[x] = UINT32_C(0xff000000) |
                    ((uint32_t)pixel[0] << 16) |
                    ((uint32_t)pixel[1] << 8) |
                    (uint32_t)pixel[2];
            }
        }
        movie->lastPresentedFrame = movie->framesDecoded;
        ++movie->framesPresented;
    }
    if (movie->timingProbe) QueryPerformanceCounter(&movie->timingAfterBlit);
    if (movie->audioOutput != NULL) {
        for (audio_buffer = movie->audioBuffers;
             audio_buffer != NULL;
             audio_buffer = audio_buffer->next) {
            if ((audio_buffer->header.dwFlags & WHDR_PREPARED) != 0 &&
                (audio_buffer->header.dwFlags & WHDR_DONE) == 0) {
                audio_pending = 1;
                break;
            }
        }
    }
    if (movie->nextVideo == NULL && movie->nextAudio == NULL &&
        !THEORAPLAY_isDecoding(movie->decoder) && !audio_pending) {
        if (THEORAPLAY_decodingError(movie->decoder)) {
            pc_movie_copy_error(
                movie, NULL, 0, "linked Theora movie decode failed");
        }
        pc_movie_playback_shutdown(movie);
    }
    return movie->active;
}

static void pc_movie_sync_input_counts(PcInput *input)
{
    LONG audio_bytes;
    LONG audio_chunks;
    LONG audio_queued_bytes;
    LONG audio_queued_chunks;
    unsigned bytes_per_sample_frame;

    if (input == NULL || input->moviePlayback == NULL) {
        return;
    }
    input->movieDecodeCount = input->moviePlayback->framesDecoded;
    input->moviePresentCount = input->moviePlayback->framesPresented;
    audio_bytes = InterlockedCompareExchange(
        (volatile LONG *)&input->moviePlayback->audioBytesDecoded,
        0,
        0);
    audio_chunks = InterlockedCompareExchange(
        (volatile LONG *)&input->moviePlayback->audioChunksDecoded,
        0,
        0);
    audio_queued_bytes = InterlockedCompareExchange(
        (volatile LONG *)&input->moviePlayback->audioBytesQueued,
        0,
        0);
    audio_queued_chunks = InterlockedCompareExchange(
        (volatile LONG *)&input->moviePlayback->audioChunksQueued,
        0,
        0);
    input->movieAudioByteCount =
        audio_bytes > 0 ? (unsigned)audio_bytes : 0;
    input->movieAudioChunkCount =
        audio_chunks > 0 ? (unsigned)audio_chunks : 0;
    input->movieAudioQueuedByteCount =
        audio_queued_bytes > 0 ? (unsigned)audio_queued_bytes : 0;
    input->movieAudioQueuedChunkCount =
        audio_queued_chunks > 0 ? (unsigned)audio_queued_chunks : 0;
    input->movieAudioPrebufferByteCount =
        input->moviePlayback->audioBytesQueuedAtStart;
    bytes_per_sample_frame =
        input->moviePlayback->audioChannels *
        input->moviePlayback->audioBytesPerSample;
    input->movieAudioSampleCount =
        bytes_per_sample_frame != 0
            ? input->movieAudioByteCount / bytes_per_sample_frame
            : 0;
    if (input->moviePlayback->error[0] != '\0') {
        (void)snprintf(
            input->movieLastError,
            sizeof(input->movieLastError),
            "%s",
            input->moviePlayback->error);
    }
}

static void pc_trigger_movie(
    unsigned movie,
    int flags,
    void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    char path[MAX_PATH];
    int resolved;

    if (input == NULL) {
        return;
    }
    /* Retail PlayVideo blocks: menu_demoMovie requests 9, 8, 0 in order.
     * Keep those requests and their individual gains across async playback. */
    if (input->moviePending ||
        (input->moviePlayback != NULL && input->moviePlayback->active)) {
        unsigned queued = input->movieQueueCount;
        if (queued < 8) {
            input->movieQueueIndex[queued] = movie;
            input->movieQueueFlags[queued] = flags;
            input->movieQueueVolume[queued] = VideoVolume;
            ++input->movieQueueCount;
        }
        return;
    }
    ++input->movieRequestCount;
    input->movieLastIndex = movie;
    input->movieLastFlags = flags;
    input->moviePending = 0;
    input->movieLastPath[0] = '\0';
    memset(
        input->previousMovieXInputButtons,
        0,
        sizeof(input->previousMovieXInputButtons));
    input->movieXInputSkipSeeded = 0;
    resolved = pc_resolve_movie_path(movie, path, sizeof(path));
    if (resolved) {
        ++input->movieResolvedCount;
        (void)snprintf(
            input->movieLastPath,
            sizeof(input->movieLastPath),
            "%s",
            path);
        input->moviePending = 1;
        input->moviePendingVolume = VideoVolume;
        vibration_stop(0);
        vibration_stop(1);
        jpb_PCAudioSetMoviePlayback(input->currentAudio, 1);
    }
    jpb_PCLog(
        "movie trigger index=%u flags=%d resolved=%d queued=%d "
        "path=%s error=%s",
        movie,
        flags,
        resolved,
        input->moviePending,
        resolved ? path : "(none)",
        input->movieLastError[0] != '\0'
            ? input->movieLastError
            : "none");
}

static int pc_start_pending_movie(PcInput *input)
{
    int started;

    if (input == NULL || !input->moviePending) {
        return 1;
    }
    if (input->moviePlayback == NULL || input->moviePlayback->active) {
        return 0;
    }
    input->moviePending = 0;
    VideoVolume = input->moviePendingVolume;
    vibration_stop(0);
    vibration_stop(1);
    jpb_PCAudioSetMoviePlayback(input->currentAudio, 1);
    started = pc_movie_playback_start(
        input->moviePlayback,
        input->movieLastPath,
        input->movieFramebufferWidth,
        input->movieFramebufferHeight,
        input->movieAudioOutputEnabled,
        input->movieLastError,
        sizeof(input->movieLastError));
    if (started) {
        ++input->movieLaunchCount;
    } else {
        ++input->movieStartFailureCount;
        jpb_PCAudioSetMoviePlayback(input->currentAudio, 0);
    }
    jpb_PCLog(
        "movie launch index=%u started=%d path=%s error=%s",
        input->movieLastIndex,
        started,
        input->movieLastPath,
        input->movieLastError[0] != '\0'
            ? input->movieLastError
            : "none");
    return started;
}

static void pc_end_movie_playback(PcInput *input)
{
    if (input == NULL) {
        return;
    }
    if (input->moviePlayback != NULL && input->moviePlayback->active) {
        pc_movie_playback_shutdown(input->moviePlayback);
    }
    jpb_PCAudioSetMoviePlayback(input->currentAudio, 0);
    if (input->movieQueueCount != 0) {
        unsigned movie = input->movieQueueIndex[0];
        int flags = input->movieQueueFlags[0];
        unsigned i;
        VideoVolume = input->movieQueueVolume[0];
        --input->movieQueueCount;
        for (i = 0; i < input->movieQueueCount; ++i) {
            input->movieQueueIndex[i] = input->movieQueueIndex[i + 1];
            input->movieQueueFlags[i] = input->movieQueueFlags[i + 1];
            input->movieQueueVolume[i] = input->movieQueueVolume[i + 1];
        }
        pc_trigger_movie(movie, flags, input);
    }
}

static void pc_trigger_auto_intro_movie(
    PcInput *input,
    unsigned movie,
    const char *reason)
{
    if (input == NULL) {
        return;
    }
    /* menu_demoMovie establishes this before the title film, and the same
     * value remains in force when menu_initLoadBar owns the FED film. The
     * host invokes those two films after their asynchronous ownership
     * boundaries, so carry forward the PDB-matched movie gain explicitly. */
    if (movie == 0 || movie == 1) {
        VideoVolume = 0.45f;
    }
    pc_trigger_movie(movie, 0, input);
    jpb_PCLog(
        "auto movie request reason=%s index=%u requests=%u resolved=%u "
        "launched=%u failures=%u",
        reason != NULL ? reason : "unknown",
        movie,
        input->movieRequestCount,
        input->movieResolvedCount,
        input->movieLaunchCount,
        input->movieStartFailureCount);
}

static void pc_trigger_first_level_movie(
    PcInput *input,
    int selected_level,
    const char *reason)
{
    if (input == NULL || input->headless || input->autoLevelMovieStarted ||
        selected_level != 1) {
        return;
    }
    if (input->movieLastIndex == 1 &&
        (input->moviePending ||
         (input->moviePlayback != NULL && input->moviePlayback->active))) {
        input->autoLevelMovieStarted = 1;
        return;
    }
    input->autoLevelMovieStarted = 1;
    pc_trigger_auto_intro_movie(input, 1, reason);
}

static int pc_retail_replay_field_end(const char *end)
{
    while (*end == '\r' || *end == '\n') {
        ++end;
    }
    return *end == '\0';
}

static int pc_retail_replay_parse_sample(
    const PcInput *input,
    char *line,
    PcRetailInputSample *sample)
{
    char *context = NULL;
    char *field = strtok_s(line, ",", &context);
    int column = 0;
    unsigned found = 0;

    memset(sample, 0, sizeof(*sample));
    while (field != NULL) {
        char *end = NULL;

        if (column == input->retailReplayFrameColumn) {
            long value = strtol(field, &end, 10);

            if (end == field || !pc_retail_replay_field_end(end) ||
                value < 0 || value > INT32_MAX) {
                return 0;
            }
            sample->frame = (int32_t)value;
            found |= 1u;
        } else if (column == input->retailReplayAxisXColumn) {
            sample->axisX = strtof(field, &end);
            if (end == field || !pc_retail_replay_field_end(end) ||
                !isfinite(sample->axisX)) {
                return 0;
            }
            found |= 2u;
        } else if (column == input->retailReplayAxisYColumn) {
            sample->axisY = strtof(field, &end);
            if (end == field || !pc_retail_replay_field_end(end) ||
                !isfinite(sample->axisY)) {
                return 0;
            }
            found |= 4u;
        } else if (column == input->retailReplayButtonsColumn) {
            unsigned long value = strtoul(field, &end, 16);

            if (end == field || !pc_retail_replay_field_end(end) ||
                value > UINT32_MAX) {
                return 0;
            }
            sample->buttons = (uint32_t)value;
            found |= 8u;
        }
        field = strtok_s(NULL, ",", &context);
        ++column;
    }
    return found == 15u;
}

static int pc_retail_replay_read_next(PcInput *input)
{
    char line[8192];

    input->retailReplayNextValid = 0;
    while (fgets(line, sizeof(line), input->retailReplayFile) != NULL) {
        if (line[0] == '\r' || line[0] == '\n' || line[0] == '\0') {
            continue;
        }
        if (!pc_retail_replay_parse_sample(
                input, line, &input->retailReplayNext)) {
            input->retailReplayError = 1;
            return 0;
        }
        input->retailReplayNextValid = 1;
        return 1;
    }
    if (ferror(input->retailReplayFile)) {
        input->retailReplayError = 1;
        return 0;
    }
    return 1;
}

static int pc_retail_replay_open(PcInput *input)
{
    char header[8192];
    char *context = NULL;
    char *field;
    int column = 0;

    input->retailReplayFrameColumn = -1;
    input->retailReplayAxisXColumn = -1;
    input->retailReplayAxisYColumn = -1;
    input->retailReplayButtonsColumn = -1;
    input->retailReplayFile = fopen(input->retailReplayPath, "rb");
    if (input->retailReplayFile == NULL ||
        fgets(header, sizeof(header), input->retailReplayFile) == NULL) {
        return 0;
    }
    field = strtok_s(header, ",", &context);
    while (field != NULL) {
        size_t length = strcspn(field, "\r\n");

        field[length] = '\0';
        if (strcmp(field, "frame") == 0) {
            input->retailReplayFrameColumn = column;
        } else if (strcmp(field, "input_x") == 0) {
            input->retailReplayAxisXColumn = column;
        } else if (strcmp(field, "input_y") == 0) {
            input->retailReplayAxisYColumn = column;
        } else if (strcmp(field, "p0_pad1") == 0) {
            input->retailReplayButtonsColumn = column;
        }
        field = strtok_s(NULL, ",", &context);
        ++column;
    }
    if (input->retailReplayFrameColumn < 0 ||
        input->retailReplayAxisXColumn < 0 ||
        input->retailReplayAxisYColumn < 0 ||
        input->retailReplayButtonsColumn < 0 ||
        !pc_retail_replay_read_next(input) ||
        !input->retailReplayNextValid) {
        return 0;
    }
    jpb_PCLog(
        "retail input replay loaded path=%s first_frame=%d",
        input->retailReplayPath,
        input->retailReplayNext.frame);
    return 1;
}

static int pc_retail_replay_prepare_frame(
    PcInput *input, int32_t next_total_frame)
{
    input->retailReplayCurrentValid = 0;
    if (!input->retailReplayEnabled || input->retailReplayComplete) {
        return input->retailReplayError == 0;
    }
    if (!input->retailReplayStarted) {
        if (!input->retailReplayNextValid ||
            next_total_frame < input->retailReplayNext.frame) {
            return 1;
        }
        if (next_total_frame != input->retailReplayNext.frame) {
            input->retailReplayError = 1;
            fprintf(
                stderr,
                "retail input replay missed first sample: "
                "portable_total=%d retail_total=%d\n",
                next_total_frame,
                input->retailReplayNext.frame);
            jpb_PCLog(
                "retail input replay missed first sample portable_total=%d "
                "retail_total=%d",
                next_total_frame,
                input->retailReplayNext.frame);
            return 0;
        }
        input->retailReplayStarted = 1;
        jpb_PCLog(
            "retail input replay started portable_total=%d "
            "retail_total=%d",
            next_total_frame,
            input->retailReplayNext.frame);
    }
    if (!input->retailReplayNextValid) {
        input->retailReplayComplete = 1;
        jpb_PCLog(
            "retail input replay complete frames=%u",
            input->retailReplayFramesApplied);
        return 1;
    }
    if (input->retailReplayNext.frame != next_total_frame) {
        input->retailReplayError = 1;
        fprintf(
            stderr,
            "retail input replay frame gap: portable_total=%d "
            "next_retail_total=%d frames_applied=%u\n",
            next_total_frame,
            input->retailReplayNext.frame,
            input->retailReplayFramesApplied);
        jpb_PCLog(
            "retail input replay frame gap portable_total=%d "
            "next_retail_total=%d frames_applied=%u",
            next_total_frame,
            input->retailReplayNext.frame,
            input->retailReplayFramesApplied);
        return 0;
    }
    input->retailReplayCurrent = input->retailReplayNext;
    input->retailReplayCurrentValid = 1;
    ++input->retailReplayFramesApplied;
    return pc_retail_replay_read_next(input);
}

static void pc_retail_replay_close(PcInput *input)
{
    if (input->retailReplayFile != NULL) {
        fclose(input->retailReplayFile);
        input->retailReplayFile = NULL;
    }
}

static uint32_t pc_filter_gameplay_handoff_input(
    PcInput *input,
    unsigned pad_index,
    uint32_t bits)
{
    uint8_t player_mask;
    uint32_t allowed;

    if (input == NULL || pad_index > 1) {
        return bits;
    }
    player_mask = (uint8_t)(1u << pad_index);
    if ((input->gameplayHandoffReleaseMask & player_mask) == 0) {
        return bits;
    }
    if (bits == 0) {
        input->gameplayHandoffReleaseMask &= (uint8_t)~player_mask;
        return 0;
    }

    allowed = bits & (
        JPB_PAD_UP | JPB_PAD_LEFT | JPB_PAD_DOWN |
        JPB_PAD_RIGHT | JPB_PAD_ANALOG_MOVEMENT);
    if (allowed != 0) {
        input->gameplayHandoffReleaseMask &= (uint8_t)~player_mask;
        return allowed;
    }
    return 0;
}

static void pc_begin_input_frame(PcInput *input)
{
    jpb_WHookEndInputFrame();
    if (input != NULL) {
        int space_down =
            pc_keyboard_has_focus(input) &&
            (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;

        input->spaceKeyPressed =
            (uint8_t)(space_down && !input->spaceKeyDown);
        input->spaceKeyDown = (uint8_t)space_down;
        input->livePadCacheValid = 0;
    }
}

static void pc_restore_cached_live_pad_state(
    PcInput *input,
    unsigned pad_index)
{
    if (pad_index == 0) {
        player1InputType = input->livePadCacheInputType[0];
        g_p1X = input->livePadCacheX[0];
        g_p1Y = input->livePadCacheY[0];
    } else {
        player2InputType = input->livePadCacheInputType[1];
        p2Connected = input->livePadCacheP2Connected;
        g_p2X = input->livePadCacheX[1];
        g_p2Y = input->livePadCacheY[1];
    }
}

static void pc_store_cached_live_pad_state(
    PcInput *input,
    unsigned pad_index,
    uint32_t bits)
{
    input->livePadCacheBits[pad_index] = bits;
    input->livePadCacheX[pad_index] =
        pad_index == 0 ? g_p1X : g_p2X;
    input->livePadCacheY[pad_index] =
        pad_index == 0 ? g_p1Y : g_p2Y;
    input->livePadCacheInputType[pad_index] =
        pad_index == 0 ? player1InputType : player2InputType;
    input->livePadCacheP2Connected = p2Connected;
    input->livePadCacheValid |= (uint8_t)(1u << pad_index);
}

static int pc_keyboard_player(PcInput *input)
{
    uint16_t menu_mode;

    if (input == NULL) {
        return 0;
    }

    menu_mode = menuVars.menuMode[menuVars.menuModeSP & 7u];
    if ((menu_mode == 0x0d || menu_mode == 0x0e) &&
        GameStruct.NumPlayers == 2) {
        if (!input->twoPlayerInputSessionActive) {
            /* Lock the device that entered two-player character selection
             * to P1, for both co-op and Versus. Before this boundary either
             * device may own P1; afterward keyboard can join P2 immediately. */
            input->playerOneUsesKeyboard = lastUsedInputType == 0;
            input->playerTwoUsesKeyboard = 0;
            input->playerTwoControllerSlot = 0;
            input->twoPlayerInputSessionActive = 1;
        }
    } else if (GameStruct.NumPlayers != 2) {
        if (input->twoPlayerInputSessionActive) {
            input->playerOneUsesKeyboard = 0;
            input->playerTwoUsesKeyboard = 0;
            input->playerTwoControllerSlot = 0;
            input->gameplayHandoffReleaseMask = 0;
            p2Connected = 0;
            p2Disconnected = 0;
        }
        input->twoPlayerInputSessionActive = 0;
    }

    if (GameStruct.NumPlayers != 2) {
        if (input != NULL) {
            input->playerTwoUsesKeyboard = 0;
        }
        return 0;
    }
    if (input->playerTwoUsesKeyboard) {
        return 1;
    }
    if (input->playerOneUsesKeyboard) {
        return 0;
    }

    if (input->twoPlayerInputSessionActive) {
        return 1;
    }
    return 0;
}

static uint32_t pc_read_live_keyboard(
    const PcInput *input,
    float *keyboard_x,
    float *keyboard_y)
{
    JPBPCGameplayKeyboardState keyboard;

    memset(&keyboard, 0, sizeof(keyboard));
    if (pc_keyboard_has_focus(input)) {
        keyboard.moveUp =
            (GetAsyncKeyState('W') & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
        keyboard.moveLeft =
            (GetAsyncKeyState('A') & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
        keyboard.moveDown =
            (GetAsyncKeyState('S') & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
        keyboard.moveRight =
            (GetAsyncKeyState('D') & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
        keyboard.walkModifier =
            (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0;
        keyboard.zoomIn = (GetAsyncKeyState('T') & 0x8000) != 0;
        keyboard.comboSouth = (GetAsyncKeyState('J') & 0x8000) != 0;
        keyboard.comboWest = (GetAsyncKeyState('K') & 0x8000) != 0;
        keyboard.comboNorth = (GetAsyncKeyState('L') & 0x8000) != 0;
        keyboard.lockOn = (GetAsyncKeyState('H') & 0x8000) != 0;
        keyboard.jumpBlockChord =
            (GetAsyncKeyState('U') & 0x8000) != 0;
        keyboard.northBlockChord =
            (GetAsyncKeyState('I') & 0x8000) != 0;
        keyboard.southBlockChord =
            (GetAsyncKeyState('O') & 0x8000) != 0;
        keyboard.westBlockChord =
            (GetAsyncKeyState('Y') & 0x8000) != 0;
        keyboard.block =
            (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0 ||
            (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
        keyboard.space =
            (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
        keyboard.enter =
            (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        keyboard.escape =
            (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    }
    return jpb_PCMapKeyboard(
        &keyboard,
        GameStruct.inMenuFlag,
        GameStruct.gameMode,
        keyboard_x,
        keyboard_y);
}

static uint32_t pc_read_pad_uncached(int32_t pad_index, void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    uint32_t bits = 0;
    uint32_t controller_bits = 0;
    float controller_x = 0.0f;
    float controller_y = 0.0f;
    float keyboard_x = 0.0f;
    float keyboard_y = 0.0f;
    unsigned controller_user = 0;
    int read_controller;
    int controller_connected;
    int keyboard_player;

    if (pad_index < 0 || pad_index > 1) {
        return 0;
    }
    if (input->retailReplayEnabled) {
        if (pad_index == 0) {
            player1InputType = 1;
            lastUsedInputType = 1;
            input->playerOneUsesKeyboard = 0;
            g_p1X = input->retailReplayCurrentValid
                ? input->retailReplayCurrent.axisX : 0.0f;
            g_p1Y = input->retailReplayCurrentValid
                ? input->retailReplayCurrent.axisY : 0.0f;
            return input->retailReplayCurrentValid
                ? input->retailReplayCurrent.buttons : 0;
        }
        player2InputType = 1;
        g_p2X = 0.0f;
        g_p2Y = 0.0f;
        return 0;
    }
    if (input->headless || input->scriptedInput) {
        uint32_t headless_bits = input->headlessBits;
        float headless_x = 0.0f;
        float headless_y = 0.0f;

        if (input->phaseCount != 0) {
            headless_bits = input->headlessPhaseBits;
            if (input->headlessPhaseIndependentPlayers &&
                pad_index == 1) {
                headless_bits = input->headlessPhasePlayerTwoBits;
                /* A scripted second player stands for a connected pad. */
                p2Connected = 1;
                padExist |= 2u;
            }
        }
        keyboard_player = pc_keyboard_player(input);
        if (pad_index == keyboard_player &&
            input->headlessPhaseKeyboardMask != 0) {
            headless_bits = jpb_PCMapKeyboard(
                &input->headlessPhaseKeyboard,
                GameStruct.inMenuFlag,
                GameStruct.gameMode,
                &headless_x,
                &headless_y);
            if (headless_bits != 0) {
                input->playerOneUsesKeyboard = pad_index == 0;
                input->playerTwoUsesKeyboard = pad_index == 1;
                lastUsedInputType = 0;
            }
            if (pad_index == 0) {
                player1InputType = 0;
                g_p1X = headless_x;
                g_p1Y = headless_y;
            } else {
                player2InputType = 0;
                p2Connected = 1;
                g_p2X = headless_x;
                g_p2Y = headless_y;
            }
        } else if ((input->headlessPhaseXInputMask &
             (uint8_t)(1u << (unsigned)pad_index)) != 0) {
            if (pad_index == 0 && GameStruct.NumPlayers == 2 &&
                input->playerOneUsesKeyboard) {
                player1InputType = 0;
                g_p1X = 0.0f;
                g_p1Y = 0.0f;
                return 0;
            }
            headless_bits = jpb_PCXInputMapGamepad(
                &input->headlessPhaseGamepads[pad_index],
                OptionStruct.WalkLimit[pad_index],
                OptionStruct.RunLimit[pad_index],
                OptionStruct.ControllerConfig[pad_index],
                GameStruct.inMenuFlag != 0,
                &headless_x,
                &headless_y);
            if (pad_index == 0) {
                player1InputType = 1;
                g_p1X = headless_x;
                g_p1Y = headless_y;
            } else {
                player2InputType = 1;
                p2Connected = 1;
                padExist |= 2u;
                g_p2X = headless_x;
                g_p2Y = headless_y;
            }
            if (headless_bits != 0) {
                lastUsedInputType = 1;
                if (pad_index == 0 && GameStruct.NumPlayers != 2) {
                    input->playerOneUsesKeyboard = 0;
                }
            }
        } else if (input->headlessPhaseKeyboardMask != 0 ||
                   input->headlessPhaseXInputMask != 0) {
            if (pad_index == 0) {
                g_p1X = 0.0f;
                g_p1Y = 0.0f;
            } else {
                g_p2X = 0.0f;
                g_p2Y = 0.0f;
            }
            return 0;
        } else {
            if (input->phaseCount != 0 && !input->headlessActive) {
                if (pad_index == 0) {
                    g_p1X = 0.0f;
                    g_p1Y = 0.0f;
                } else {
                    g_p2X = 0.0f;
                    g_p2Y = 0.0f;
                }
                return 0;
            }
            if ((headless_bits & JPB_PAD_LEFT) != 0) headless_x += 1.0f;
            if ((headless_bits & JPB_PAD_RIGHT) != 0) headless_x -= 1.0f;
            if ((headless_bits & JPB_PAD_UP) != 0) headless_y -= 1.0f;
            if ((headless_bits & JPB_PAD_DOWN) != 0) headless_y += 1.0f;
            if (pad_index == 0) {
                if (headless_bits != 0 && !input->twoPlayerInputSessionActive) {
                    input->playerOneUsesKeyboard = 1;
                    lastUsedInputType = 0;
                }
                player1InputType = input->playerOneUsesKeyboard ? 0 : 1;
                g_p1X = headless_x;
                g_p1Y = headless_y;
            } else {
                player2InputType = input->playerTwoUsesKeyboard ? 0 : 1;
                g_p2X = headless_x;
                g_p2Y = headless_y;
            }
        }

        if (input->headlessActive) {
            headless_bits = pc_filter_gameplay_handoff_input(
                input, (unsigned)pad_index, headless_bits);

            if (headless_bits == 0) {
                if (pad_index == 0) {
                    g_p1X = 0.0f;
                    g_p1Y = 0.0f;
                } else {
                    g_p2X = 0.0f;
                    g_p2Y = 0.0f;
                }
                return 0;
            }
            input->observedPlayerBits[pad_index] |= headless_bits;
            if (GameStruct.inMenuFlag == 0) {
                input->observedGameplayPlayerBits[pad_index] |=
                    headless_bits;
            }
            return headless_bits;
        }
        return 0;
    }
    /*
     * Once a two-player flow has assigned P1 to keyboard, the
     * first connected controller belongs to P2 instead of being silently
     * reserved as P1's controller.
     */
    (void)jpb_PCXInputConnectedCount(&input->xinput);
    keyboard_player = pc_keyboard_player(input);
    pc_refresh_controller_ownership(input);
    read_controller = jpb_PCControllerUserForPlayer(
        (unsigned)pad_index,
        GameStruct.NumPlayers,
        input->playerTwoControllerSlot != 0
            ? (int)input->playerTwoControllerSlot - 1
            : -1,
        input->xinput.connectedMask,
        &controller_user);
    controller_connected = read_controller
        ? jpb_PCXInputReadUser(
              &input->xinput,
              controller_user,
              OptionStruct.WalkLimit[pad_index],
              OptionStruct.RunLimit[pad_index],
              OptionStruct.ControllerConfig[pad_index],
              GameStruct.inMenuFlag != 0,
              &controller_bits,
              &controller_x,
              &controller_y)
        : 0;
    if (pad_index == 0) {
        player1InputType = controller_connected ? 1 : 0;
        g_p1X = controller_x;
        g_p1Y = controller_y;
    } else {
        player2InputType = controller_connected ? 1 : 0;
        p2Connected = controller_connected;
        g_p2X = controller_x;
        g_p2Y = controller_y;
    }
    if (pad_index == 1) {
        if (keyboard_player == 1) {
            bits = pc_read_live_keyboard(
                input, &keyboard_x, &keyboard_y);
            if (bits != 0) {
                input->playerTwoUsesKeyboard = 1;
                input->playerOneUsesKeyboard = 0;
                lastUsedInputType = 0;
                player2InputType = 0;
                p2Connected = 1;
                padExist |= UINT8_C(2);
                g_p2X = keyboard_x;
                g_p2Y = keyboard_y;
                return pc_filter_gameplay_handoff_input(input, 1u, bits);
            }
            if (input->playerTwoUsesKeyboard) {
                player2InputType = 0;
                p2Connected = 1;
                padExist |= UINT8_C(2);
                g_p2X = 0.0f;
                g_p2Y = 0.0f;
                return 0;
            }
        }
        controller_bits = pc_filter_gameplay_handoff_input(
            input, 1u, controller_bits);
        if (controller_bits == 0) {
            g_p2X = 0.0f;
            g_p2Y = 0.0f;
            return 0;
        }
        if (controller_bits != 0) {
            lastUsedInputType = 1;
        }
        return controller_bits;
    }
    bits = keyboard_player == 0
        ? pc_read_live_keyboard(input, &keyboard_x, &keyboard_y)
        : 0;
    if (bits != 0) {
        input->playerOneUsesKeyboard = 1;
        input->playerTwoUsesKeyboard = 0;
        pc_refresh_controller_ownership(input);
        lastUsedInputType = 0;
        player1InputType = 0;
        g_p1X = keyboard_x;
        g_p1Y = keyboard_y;
    } else if (controller_bits != 0) {
        if (GameStruct.NumPlayers != 2) {
            input->playerOneUsesKeyboard = 0;
            lastUsedInputType = 1;
            player1InputType = 1;
            g_p1X = controller_x;
            g_p1Y = controller_y;
        } else if (input->playerOneUsesKeyboard) {
            player1InputType = 0;
            g_p1X = 0.0f;
            g_p1Y = 0.0f;
            controller_bits = 0;
        } else {
            lastUsedInputType = 1;
            player1InputType = 1;
            g_p1X = controller_x;
            g_p1Y = controller_y;
        }
    } else if (input->playerOneUsesKeyboard) {
        player1InputType = 0;
        g_p1X = 0.0f;
        g_p1Y = 0.0f;
    }
    bits = jpb_PCSelectPlayerOneOwnedInput(
        bits, controller_bits, input->playerOneUsesKeyboard);
    bits = pc_filter_gameplay_handoff_input(input, 0u, bits);
    if (bits == 0) {
        g_p1X = 0.0f;
        g_p1Y = 0.0f;
        return 0;
    }
    return bits;
}

static uint32_t pc_read_pad(int32_t pad_index, void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    uint32_t bits;

    if (input == NULL || pad_index < 0 || pad_index > 1) {
        return 0;
    }
    if (!input->headless && !input->scriptedInput &&
        (input->livePadCacheValid &
         (uint8_t)(1u << (unsigned)pad_index)) != 0) {
        pc_restore_cached_live_pad_state(input, (unsigned)pad_index);
        return input->livePadCacheBits[pad_index];
    }
    bits = pc_read_pad_uncached(pad_index, user_data);
    if (!input->headless && !input->scriptedInput) {
        pc_store_cached_live_pad_state(
            input, (unsigned)pad_index, bits);
    }
    return bits;
}

/* Process-local regression: exercises the same pad reader as scripted/live
 * flows without creating a window, polling hardware, or loading game data. */
static int pc_test_two_player_input_lifecycle(void)
{
    PcInput probe = {0};
    unsigned cases = 0;
    int mode;
    int keyboard_first;
    int pass;

#define PC_INPUT_CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "two-player input check failed line=%d mode=%d keyboard=%d pass=%d\n", \
        __LINE__, mode, keyboard_first, pass); return 1; } } while (0)
    OptionStruct = defaultOptionStruct;
    probe.headless = 1;
    probe.headlessActive = 1;
    GameStruct.inMenuFlag = 1;
    menuVars.menuModeSP = 0;
    for (mode = 0x0d; mode <= 0x0e; ++mode) {
        for (keyboard_first = 0; keyboard_first <= 1; ++keyboard_first) {
            for (pass = 0; pass < 2; ++pass) {
                /* The second pass starts with the preceding session's
                 * ownership intact, as it does on Quit or selector abort. */
                GameStruct.NumPlayers = 1;
                GameStruct.gameMode = 0;
                menuVars.menuMode[0] = 0;
                probe.headlessPhaseXInputMask = 0;
                probe.headlessPhaseKeyboardMask = 1;
                probe.headlessPhaseKeyboard.space = 1;
                PC_INPUT_CHECK(pc_read_pad(0, &probe) & (JPB_PAD_COMBO_SOUTH | JPB_PAD_START));
                PC_INPUT_CHECK(!probe.twoPlayerInputSessionActive);
                PC_INPUT_CHECK(probe.playerTwoControllerSlot == 0);
                probe.headlessPhaseKeyboardMask = 0;
                probe.headlessPhaseXInputMask = 1;
                probe.headlessPhaseGamepads[0].buttons = JPB_PC_XINPUT_A;
                PC_INPUT_CHECK(pc_read_pad(0, &probe) & (JPB_PAD_COMBO_SOUTH | JPB_PAD_START));
                PC_INPUT_CHECK(!probe.playerOneUsesKeyboard);
                if (keyboard_first) {
                    probe.headlessPhaseXInputMask = 0;
                    probe.headlessPhaseKeyboardMask = 1;
                    PC_INPUT_CHECK(pc_read_pad(0, &probe) & (JPB_PAD_COMBO_SOUTH | JPB_PAD_START));
                }
                GameStruct.NumPlayers = 2;
                menuVars.menuMode[0] = (uint16_t)mode;
                (void)pc_keyboard_player(&probe);
                PC_INPUT_CHECK(probe.twoPlayerInputSessionActive);
                PC_INPUT_CHECK(probe.playerOneUsesKeyboard == keyboard_first);
                /* P2 can confirm first without stealing P1's device. */
                probe.headlessPhaseKeyboardMask = keyboard_first ? 0 : 1;
                probe.headlessPhaseXInputMask = keyboard_first ? 2 : 0;
                probe.headlessPhaseGamepads[1].buttons = JPB_PC_XINPUT_A;
                PC_INPUT_CHECK(pc_read_pad(0, &probe) == 0);
                PC_INPUT_CHECK(pc_read_pad(1, &probe) & (JPB_PAD_COMBO_SOUTH | JPB_PAD_START));
                PC_INPUT_CHECK(probe.playerOneUsesKeyboard == keyboard_first);
                probe.headlessPhaseKeyboardMask = keyboard_first ? 1 : 0;
                probe.headlessPhaseXInputMask = keyboard_first ? 0 : 1;
                PC_INPUT_CHECK(pc_read_pad(0, &probe) & (JPB_PAD_COMBO_SOUTH | JPB_PAD_START));
                PC_INPUT_CHECK(pc_read_pad(1, &probe) == 0);
                GameStruct.gameMode = 6;
                menuVars.menuMode[0] = 0x2a;
                PC_INPUT_CHECK(pc_keyboard_player(&probe) == (keyboard_first ? 0 : 1));
                ++cases;
            }
        }
    }
#undef PC_INPUT_CHECK
    printf("two_player_input_lifecycle=(cases=%u,valid=1)\n", cases);
    return 0;
}

static uint32_t pc_read_brainutl_cheat_chords(void *user_data)
{
    PcInput *input = (PcInput *)user_data;
    uint32_t chords = 0;
    int b;
    int down;

    if (!pc_keyboard_has_focus(input)) {
        return 0;
    }
    b = (GetAsyncKeyState('B') & 0x8000) != 0;
    down = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
    if (!b || !down) {
        return 0;
    }
    /* Exact SDL scancodes: B=5, H=11, K=14, R=21, Down=81. */
    if ((GetAsyncKeyState('K') & 0x8000) != 0) {
        chords |= JPB_BRAINUTL_CHEAT_BIG_HEAD;
    }
    if ((GetAsyncKeyState('H') & 0x8000) != 0) {
        chords |= JPB_BRAINUTL_CHEAT_BIG_FEET_AND_SABER;
    }
    if ((GetAsyncKeyState('R') & 0x8000) != 0) {
        chords |= JPB_BRAINUTL_CHEAT_SMALL_MODE;
    }
    return chords;
}

static int pc_key_pressed(int virtual_key, void *user_data)
{
    PcInput *input = (PcInput *)user_data;

    return input != NULL && virtual_key == VK_SPACE &&
           input->spaceKeyPressed != 0;
}

typedef struct PcKeyboardMap {
    int virtualKey;
    unsigned sdlScancode;
} PcKeyboardMap;

static const uint8_t *pc_read_keyboard_state(
    size_t *key_count, void *user_data)
{
    static uint8_t state[512];
    static const PcKeyboardMap extra_keys[] = {
        {VK_RETURN, 40}, {VK_ESCAPE, 41}, {VK_BACK, 42}, {VK_TAB, 43},
        {VK_SPACE, 44}, {VK_OEM_MINUS, 45}, {VK_OEM_PLUS, 46},
        {VK_OEM_4, 47}, {VK_OEM_6, 48}, {VK_OEM_5, 49},
        {VK_OEM_1, 51}, {VK_OEM_7, 52}, {VK_OEM_3, 53},
        {VK_OEM_COMMA, 54}, {VK_OEM_PERIOD, 55}, {VK_OEM_2, 56},
        {VK_CAPITAL, 57},
        {VK_F1, 58}, {VK_F2, 59}, {VK_F3, 60}, {VK_F4, 61},
        {VK_F5, 62}, {VK_F6, 63}, {VK_F7, 64}, {VK_F8, 65},
        {VK_F9, 66}, {VK_F10, 67}, {VK_F11, 68}, {VK_F12, 69},
        {VK_SNAPSHOT, 70}, {VK_SCROLL, 71}, {VK_PAUSE, 72},
        {VK_INSERT, 73}, {VK_HOME, 74}, {VK_PRIOR, 75},
        {VK_DELETE, 76}, {VK_END, 77}, {VK_NEXT, 78},
        {VK_RIGHT, 79}, {VK_LEFT, 80}, {VK_DOWN, 81}, {VK_UP, 82},
        {VK_LCONTROL, 224}, {VK_LSHIFT, 225}, {VK_LMENU, 226},
        {VK_LWIN, 227}, {VK_RCONTROL, 228}, {VK_RSHIFT, 229},
        {VK_RMENU, 230}, {VK_RWIN, 231}
    };
    PcInput *input = (PcInput *)user_data;
    unsigned index;

    memset(state, 0, sizeof(state));
    *key_count = sizeof(state);
    if (input == NULL || input->headless ||
        !pc_keyboard_has_focus(input)) {
        return state;
    }

    /* SDL scancodes use the USB keyboard usage-page ordering. */
    for (index = 0; index < 26; ++index) {
        if ((GetAsyncKeyState('A' + (int)index) & 0x8000) != 0) {
            state[4u + index] = 1;
        }
    }
    for (index = 0; index < 9; ++index) {
        if ((GetAsyncKeyState('1' + (int)index) & 0x8000) != 0) {
            state[30u + index] = 1;
        }
    }
    if ((GetAsyncKeyState('0') & 0x8000) != 0) {
        state[39] = 1;
    }
    for (index = 0;
         index < sizeof(extra_keys) / sizeof(extra_keys[0]);
         ++index) {
        if ((GetAsyncKeyState(extra_keys[index].virtualKey) & 0x8000) != 0) {
            state[extra_keys[index].sdlScancode] = 1;
        }
    }
    return state;
}

static LRESULT CALLBACK pc_window_proc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        jpb_WHookHandleKeyEvent((int)wparam, (int)lparam, 1);
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        jpb_WHookHandleKeyEvent((int)wparam, (int)lparam, 0);
        break;
    case WM_KILLFOCUS:
        jpb_WHookClearKeyState();
        break;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        pc_running = 0;
        PostQuitMessage(0);
        return 0;
    case WM_ERASEBKGND: {
        RECT client;

        if (GetClientRect(window, &client)) {
            FillRect(
                (HDC)wparam,
                &client,
                (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
        return 1;
    }
    default:
        return DefWindowProcA(window, message, wparam, lparam);
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

static HWND pc_create_window(
    HINSTANCE instance,
    int visible,
    int maximize,
    int framebuffer_width,
    int framebuffer_height)
{
    WNDCLASSA window_class;
    RECT rectangle = {0, 0, framebuffer_width, framebuffer_height};
    HWND window;

    memset(&window_class, 0, sizeof(window_class));
    window_class.style = CS_OWNDC;
    window_class.lpfnWndProc = pc_window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorA(NULL, IDC_ARROW);
    window_class.hbrBackground =
        (HBRUSH)GetStockObject(BLACK_BRUSH);
    window_class.lpszClassName = "JediPowerBattlesPC";
    if (!RegisterClassA(&window_class) &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return NULL;
    }
    AdjustWindowRect(&rectangle, WS_OVERLAPPEDWINDOW, FALSE);
    window = CreateWindowExA(
        0,
        window_class.lpszClassName,
        "Star Wars: Episode I: Jedi Power Battles",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rectangle.right - rectangle.left,
        rectangle.bottom - rectangle.top,
        NULL,
        NULL,
        instance,
        NULL);
    if (window != NULL && visible) {
        ShowWindow(window, maximize ? SW_MAXIMIZE : SW_SHOW);
        UpdateWindow(window);
    }
    return window;
}

static int pc_set_window_resolution(
    HWND window,
    int width,
    int height,
    unsigned window_mode,
    int visible,
    int *exclusive_fullscreen_active)
{
    HMONITOR monitor = MonitorFromWindow(
        window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor_info = {sizeof(monitor_info)};
    DWORD style;
    RECT rectangle;
    int x;
    int y;

    if (!GetMonitorInfoA(monitor, &monitor_info)) {
        return 0;
    }
    if (window_mode == 1) {
        DEVMODEA mode = {0};

        mode.dmSize = sizeof(mode);
        mode.dmPelsWidth = (DWORD)width;
        mode.dmPelsHeight = (DWORD)height;
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        if (visible && ChangeDisplaySettingsA(&mode, CDS_FULLSCREEN) !=
            DISP_CHANGE_SUCCESSFUL) {
            return 0;
        }
        *exclusive_fullscreen_active = visible;
        style = WS_POPUP;
        x = monitor_info.rcMonitor.left;
        y = monitor_info.rcMonitor.top;
    } else if (window_mode == 0) {
        if (*exclusive_fullscreen_active) {
            (void)ChangeDisplaySettingsA(NULL, 0);
            *exclusive_fullscreen_active = 0;
        }
        style = WS_POPUP;
        width = monitor_info.rcMonitor.right -
                monitor_info.rcMonitor.left;
        height = monitor_info.rcMonitor.bottom -
                 monitor_info.rcMonitor.top;
        x = monitor_info.rcMonitor.left;
        y = monitor_info.rcMonitor.top;
    } else {
        if (*exclusive_fullscreen_active) {
            (void)ChangeDisplaySettingsA(NULL, 0);
            *exclusive_fullscreen_active = 0;
        }
        style = WS_OVERLAPPEDWINDOW;
        rectangle.left = 0;
        rectangle.top = 0;
        rectangle.right = width;
        rectangle.bottom = height;
        if (!AdjustWindowRect(&rectangle, style, FALSE)) {
            return 0;
        }
        width = rectangle.right - rectangle.left;
        height = rectangle.bottom - rectangle.top;
        x = monitor_info.rcMonitor.left +
            ((monitor_info.rcMonitor.right -
              monitor_info.rcMonitor.left) - width) / 2;
        y = monitor_info.rcMonitor.top +
            ((monitor_info.rcMonitor.bottom -
              monitor_info.rcMonitor.top) - height) / 2;
    }
    SetLastError(0);
    if (SetWindowLongPtrA(window, GWL_STYLE, (LONG_PTR)style) == 0 &&
        GetLastError() != 0) {
        return 0;
    }
    return SetWindowPos(
               window,
               HWND_TOP,
               x,
               y,
               width,
               height,
               SWP_FRAMECHANGED | SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : 0)) != 0;
}

static int pc_apply_pending_resolution(
    PcInput *input,
    HWND window,
    JPBSoftwareFramebuffer *framebuffer,
    uint32_t **pixels_owner,
    uint32_t **title_pixels_owner)
{
    uint32_t *new_pixels;
    uint32_t *new_title_pixels = NULL;
    size_t pixel_count;
    const char *title_path;
    int width = input->resolutionWidth;
    int height = input->resolutionHeight;

    input->resolutionChangePending = 0;
    if (width <= 0 || height <= 0 ||
        (size_t)width > SIZE_MAX / (size_t)height /
                            sizeof(*new_pixels)) {
        return 0;
    }
    pixel_count = (size_t)width * (size_t)height;
    new_pixels = (uint32_t *)malloc(
        pixel_count * sizeof(*new_pixels));
    if (new_pixels == NULL) {
        return 0;
    }
    if (*title_pixels_owner != NULL) {
        new_title_pixels = (uint32_t *)malloc(
            pixel_count * sizeof(*new_title_pixels));
        title_path = resource_getPath(
            "JPB_SplashV3_Sharpened.png", JPB_RESOURCE_FRONT);
        if (new_title_pixels == NULL ||
            !jpb_PCLoadImageWIC(
                title_path,
                width,
                height,
                new_title_pixels,
                width)) {
            free(new_title_pixels);
            free(new_pixels);
            return 0;
        }
    }
    if (!pc_set_window_resolution(
            window,
            width,
            height,
            input->resolutionWindowMode,
            !input->hiddenWindow,
            &input->exclusiveFullscreenActive)) {
        free(new_title_pixels);
        free(new_pixels);
        return 0;
    }
    free(*pixels_owner);
    *pixels_owner = new_pixels;
    framebuffer->pixels = new_pixels;
    framebuffer->width = width;
    framebuffer->height = height;
    framebuffer->stridePixels = width;
    if (*title_pixels_owner != NULL) {
        free(*title_pixels_owner);
        *title_pixels_owner = new_title_pixels;
    }
    input->movieFramebufferWidth = width;
    input->movieFramebufferHeight = height;
    jpb_PCLog(
        "resolution applied source=%dx%d window_mode=%u style=%08lx visible=%d",
        width,
        height,
        input->resolutionWindowMode,
        (unsigned long)GetWindowLongPtrA(window, GWL_STYLE),
        IsWindowVisible(window) != 0);
    return 1;
}

static void pc_update_window_fps_title(
    HWND window,
    double fps,
    double frame_ms,
    double worst_ms)
{
    char title[160];

    if (window == NULL) {
        return;
    }
    snprintf(
        title,
        sizeof(title),
        "Star Wars: Episode I: Jedi Power Battles - %.1f FPS "
        "(frame %.1f ms, worst %.1f ms)",
        fps,
        frame_ms,
        worst_ms);
    SetWindowTextA(window, title);
}

static int pc_render_level_d3d11(
    void *user_data,
    const JPBSoftwareLevelMesh *mesh,
    JPBLevelFbxMeshPass pass,
    const JPBSoftwareJpxScene *world_scene,
    MATRIX *view_matrix,
    JPBSoftwareFramebuffer *framebuffer,
    uint32_t clear_color,
    JPBSoftwareTextureResolver resolve_texture,
    void *texture_user_data,
    JPBSoftwareDepthBuffer *depth_buffer,
    JPBSoftwareRenderStats *stats)
{
    return jpb_PCD3D11PresenterRenderLevelPass(
        (JPBPCD3D11Presenter *)user_data,
        mesh,
        pass,
        world_scene,
        view_matrix,
        framebuffer,
        clear_color,
        resolve_texture,
        texture_user_data,
        depth_buffer,
        stats);
}

static int pc_begin_models_d3d11(
    void *user_data,
    JPBSoftwareFramebuffer *framebuffer,
    JPBSoftwareDepthBuffer *depth_buffer)
{
    return jpb_PCD3D11PresenterBeginModels(
        (JPBPCD3D11Presenter *)user_data,
        framebuffer, depth_buffer);
}

static int pc_end_models_d3d11(
    void *user_data,
    JPBSoftwareFramebuffer *framebuffer,
    JPBSoftwareDepthBuffer *depth_buffer)
{
    return jpb_PCD3D11PresenterEndModels(
        (JPBPCD3D11Presenter *)user_data,
        framebuffer, depth_buffer);
}

static int pc_begin_screen_polys_d3d11(
    void *user_data,
    JPBSoftwareFramebuffer *framebuffer,
    JPBSoftwareDepthBuffer *depth_buffer)
{
    return jpb_PCD3D11PresenterBeginScreenPolys(
        (JPBPCD3D11Presenter *)user_data,
        framebuffer, depth_buffer);
}

static int pc_end_screen_polys_d3d11(
    void *user_data,
    JPBSoftwareFramebuffer *framebuffer,
    JPBSoftwareDepthBuffer *depth_buffer)
{
    return jpb_PCD3D11PresenterEndScreenPolys(
        (JPBPCD3D11Presenter *)user_data,
        framebuffer, depth_buffer);
}

static int pc_render_title_screen_draws_d3d11(
    void *user_data,
    const JPBGameRuntimeScreenDraw *draws,
    size_t draw_count,
    JPBSoftwareFramebuffer *framebuffer)
{
    int result = jpb_PCD3D11PresenterRenderTitleScreenDraws(
        (JPBPCD3D11Presenter *)user_data,
        draws, draw_count, framebuffer);

    if (!result) {
        jpb_PCLog(
            "D3D11 title draw failed HRESULT=0x%08lx draws=%zu",
            (unsigned long)jpb_PCD3D11PresenterLastError(
                (JPBPCD3D11Presenter *)user_data),
            draw_count);
    }
    return result;
}

static int pc_gameplay_composite_d3d11(
    void *user_data,
    enum JPBGameRuntimeGameplayCompositeStage stage,
    const JPBSoftwareFramebuffer *framebuffer,
    JPBSoftwareRenderStats *stats)
{
    return jpb_PCD3D11PresenterGameplayComposite(
        (JPBPCD3D11Presenter *)user_data,
        (int)stage, framebuffer, stats);
}

static int pc_set_hardware_render_hooks(
    JPBGameRuntime *runtime,
    JPBPCD3D11Presenter *presenter,
    JPBSoftwareOwnedLevelMesh *jpx_hardware_level,
    int require_level_mesh)
{
    jpb_PCD3D11PresenterResetLevelResources(presenter);
    if (runtime->levelRenderMesh != &jpx_hardware_level->mesh) {
        jpb_SoftwareFreeOwnedLevelMesh(jpx_hardware_level);
    }
    jpb_GameRuntimeSetTitleScreenDrawRenderHook(
        runtime, pc_render_title_screen_draws_d3d11, presenter);
    /* Mini2 (level 12) has no FBX: retail cube_NewWorldRender draws its
     * world through plotsomecubes screen polygons. Attach an empty level
     * mesh so the level pass still clears colour and depth. */
    if (runtime->levelRenderMesh == NULL && LevelSelect == 12) {
        memset(jpx_hardware_level, 0, sizeof(*jpx_hardware_level));
        jpx_hardware_level->mesh.levelIndex = 12;
        jpb_GameRuntimeSetLevelRenderMesh(
            runtime, &jpx_hardware_level->mesh);
    }
    if (runtime->levelRenderMesh == NULL &&
        jpb_SoftwareBuildJpxLevelMesh(
            &runtime->scene, jpx_hardware_level) ==
            JPB_SOFTWARE_RENDER_OK) {
        jpb_GameRuntimeSetLevelRenderMesh(
            runtime, &jpx_hardware_level->mesh);
        jpb_PCLog(
            "hardware JPX level mesh attached batches=%zu "
            "vertices=%zu triangles=%zu",
            jpx_hardware_level->mesh.batchCount,
            jpx_hardware_level->mesh.vertices,
            jpx_hardware_level->mesh.triangles);
    }
    if (runtime->levelRenderMesh == NULL) {
        jpb_GameRuntimeSetLevelRenderHook(runtime, NULL, NULL);
        jpb_GameRuntimeSetModelRenderHooks(
            runtime, NULL, NULL, NULL, NULL);
        jpb_GameRuntimeSetScreenPolyRenderHooks(
            runtime, NULL, NULL, NULL, NULL);
        jpb_GameRuntimeSetGameplayCompositeHook(runtime, NULL, NULL);
        if (require_level_mesh) {
            jpb_PCLog(
                "hardware gameplay unavailable reason=no-level-mesh");
            return 0;
        }
        return 1;
    }
    jpb_GameRuntimeSetLevelRenderHook(
        runtime, pc_render_level_d3d11, presenter);
    jpb_GameRuntimeSetModelRenderHooks(
        runtime,
        pc_begin_models_d3d11,
        jpb_PCD3D11PresenterModelTriangle,
        pc_end_models_d3d11,
        presenter);
    jpb_GameRuntimeSetScreenPolyRenderHooks(
        runtime,
        pc_begin_screen_polys_d3d11,
        jpb_PCD3D11PresenterScreenPolyTriangle,
        pc_end_screen_polys_d3d11,
        presenter);
    jpb_GameRuntimeSetGameplayCompositeHook(
        runtime, pc_gameplay_composite_d3d11, presenter);
    return 1;
}

static HANDLE pc_create_frame_timer(void)
{
    HANDLE timer = CreateWaitableTimerExA(
        NULL,
        NULL,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);

    if (timer == NULL) {
        timer = CreateWaitableTimerA(NULL, FALSE, NULL);
    }
    return timer;
}

static void pc_cap_frame_rate(
    HANDLE frame_timer,
    LARGE_INTEGER frame_started,
    LARGE_INTEGER frequency)
{
    const double target_seconds = 1.0 / 60.0;

    for (;;) {
        LARGE_INTEGER now;
        double elapsed;
        double remaining;
        LARGE_INTEGER due_time;

        QueryPerformanceCounter(&now);
        elapsed = (double)(now.QuadPart - frame_started.QuadPart) /
            (double)frequency.QuadPart;
        remaining = target_seconds - elapsed;
        if (remaining <= 0.0) {
            return;
        }
        if (remaining < 0.003) {
            continue;
        }
        if (frame_timer == NULL) {
            Sleep((DWORD)((remaining - 0.001) * 1000.0));
            continue;
        }
        due_time.QuadPart =
            -(LONGLONG)((remaining - 0.0025) * 10000000.0);
        if (!SetWaitableTimer(
                frame_timer, &due_time, 0, NULL, NULL, FALSE) ||
            WaitForSingleObject(frame_timer, INFINITE) != WAIT_OBJECT_0) {
            SwitchToThread();
        }
    }
}

static int pc_resolve_level_texture(
    void *user_data,
    const char *texture_name,
    JPBSoftwareTexture *texture)
{
    return jpb_GameRuntimeResolveLevelTexture(
        (JPBGameRuntime *)user_data, texture_name, texture);
}

static int pc_prewarm_hardware_level(
    JPBGameRuntime *runtime,
    JPBPCD3D11Presenter *presenter,
    const JPBSoftwareFramebuffer *framebuffer)
{
    JPBSoftwareDepthBuffer depth_buffer;
    JPBSoftwareFramebuffer warm_framebuffer;
    JPBSoftwareRenderStats warm_stats = {0};
    MATRIX warm_view;
    float *depth_values;
    int result;

    if (runtime == NULL || runtime->levelRenderMesh == NULL) {
        return 1;
    }
    if (presenter == NULL || framebuffer == NULL ||
        framebuffer->width <= 0 || framebuffer->height <= 0 ||
        framebuffer->stridePixels < framebuffer->width) {
        return 0;
    }
    if (!jpb_PCD3D11PresenterPrewarmLevel(
            presenter,
            runtime->levelRenderMesh,
            pc_resolve_level_texture,
            runtime)) {
        jpb_PCLog(
            "D3D11 level prewarm failed stage=textures HRESULT=0x%08lx",
            (unsigned long)jpb_PCD3D11PresenterLastError(presenter));
        return 0;
    }
    depth_values = (float *)malloc(
        (size_t)framebuffer->width *
        (size_t)framebuffer->height *
        sizeof(*depth_values));
    if (depth_values == NULL) {
        return 0;
    }
    memset(&depth_buffer, 0, sizeof(depth_buffer));
    depth_buffer.values = depth_values;
    depth_buffer.width = (size_t)framebuffer->width;
    depth_buffer.height = (size_t)framebuffer->height;
    depth_buffer.strideValues = (size_t)framebuffer->width;
    warm_framebuffer = *framebuffer;
    memset(&warm_view, 0, sizeof(warm_view));
    warm_view.m[0][0] = 1.0f;
    warm_view.m[1][1] = 1.0f;
    warm_view.m[2][2] = 1.0f;
    warm_view.t[2] = 32768;
    result = jpb_PCD3D11PresenterRenderLevel(
        presenter,
        runtime->levelRenderMesh,
        &runtime->scene,
        &warm_view,
        &warm_framebuffer,
        UINT32_C(0x00000000),
        pc_resolve_level_texture,
        runtime,
        &depth_buffer,
        &warm_stats) == 0;
    free(depth_values);
    if (result) {
        jpb_PCLog(
            "D3D11 level draw prewarm completed source=%dx%d",
            framebuffer->width,
            framebuffer->height);
    } else {
        jpb_PCLog(
            "D3D11 level prewarm failed stage=draw HRESULT=0x%08lx",
            (unsigned long)jpb_PCD3D11PresenterLastError(presenter));
    }
    return result;
}

static int pc_screen_draw_is_enemy_radar(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           !draw->hasSource &&
           ((draw->color.cd == 0x9f &&
             draw->color.r == 0x00 &&
             draw->color.g == 0x00 &&
             draw->color.b == 0x00) ||
            (draw->color.cd == 0xff &&
             ((draw->color.r == 0xff &&
               draw->color.g == 0xff &&
               draw->color.b == 0xff) ||
              (draw->color.r == 0xff &&
               draw->color.g == 0x20 &&
               draw->color.b == 0x20) ||
              (draw->color.r == 0x20 &&
               draw->color.g == 0xff &&
               draw->color.b == 0x20))));
}

static int pc_screen_draw_is_enemy_radar_background_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->destination.left == 426 &&
           draw->destination.top == 34 &&
           draw->destination.right == 532 &&
           draw->destination.bottom == 154 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 0 &&
           draw->color.cd == 159;
}

static int pc_screen_draw_is_enemy_radar_player_marker_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->destination.left == 478 &&
           draw->destination.top == 93 &&
           draw->destination.right == 480 &&
           draw->destination.bottom == 95 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 255;
}

static int pc_screen_draw_is_enemy_radar_red_marker(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->color.r == 255 &&
           draw->color.g == 32 &&
           draw->color.b == 32 &&
           draw->color.cd == 255;
}

static int pc_screen_draw_is_enemy_radar_green_marker(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->color.r == 32 &&
           draw->color.g == 255 &&
           draw->color.b == 32 &&
           draw->color.cd == 255;
}

static int pc_screen_draw_is_enemy_radar_background_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->destination.left == 852 &&
           draw->destination.top == 69 &&
           draw->destination.right == 1065 &&
           draw->destination.bottom == 308 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 0 &&
           draw->color.cd == 159;
}

static int pc_screen_draw_is_enemy_radar_player_marker_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           transHandle != NULL && draw->texture == transHandle &&
           !draw->hasSource &&
           draw->destination.left == 956 &&
           draw->destination.top == 186 &&
           draw->destination.right == 960 &&
           draw->destination.bottom == 191 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 255;
}

static int pc_screen_draw_is_damage_tracker(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->color.cd == 0x7f &&
           draw->color.r == 0xfc &&
           draw->color.b == 0x00 &&
           draw->color.g != 0 &&
           draw->color.g <= 0xfc;
}

static int pc_screen_draw_is_damage_tracker_full_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 105 &&
           draw->destination.top == 63 &&
           draw->destination.right == 115 &&
           draw->destination.bottom == 70 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xd4 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_full_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 211 &&
           draw->destination.top == 127 &&
           draw->destination.right == 231 &&
           draw->destination.bottom == 140 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xd4 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_p2_full_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 839 &&
           draw->destination.top == 63 &&
           draw->destination.right == 854 &&
           draw->destination.bottom == 70 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xc0 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_p2_full_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 1679 &&
           draw->destination.top == 127 &&
           draw->destination.right == 1709 &&
           draw->destination.bottom == 140 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xc0 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_compact_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 25 &&
           draw->destination.top == 63 &&
           draw->destination.right == 35 &&
           draw->destination.bottom == 70 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xd4 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_compact_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 50 &&
           draw->destination.top == 127 &&
           draw->destination.right == 70 &&
           draw->destination.bottom == 140 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xd4 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_p2_compact_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 921 &&
           draw->destination.top == 63 &&
           draw->destination.right == 936 &&
           draw->destination.bottom == 70 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xc0 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_damage_tracker_p2_compact_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 1842 &&
           draw->destination.top == 127 &&
           draw->destination.right == 1872 &&
           draw->destination.bottom == 140 &&
           draw->color.r == 0xfc &&
           draw->color.g == 0xc0 &&
           draw->color.b == 0x00 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_lifetile_exact_960(
    const JPBGameRuntimeScreenDraw *draw,
    int left,
    int top,
    int right,
    int bottom,
    unsigned red,
    unsigned green,
    unsigned blue,
    unsigned alpha)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->isPlayerHudTile &&
           draw->destination.left == left &&
           draw->destination.top == top &&
           draw->destination.right == right &&
           draw->destination.bottom == bottom &&
           draw->color.r == red &&
           draw->color.g == green &&
           draw->color.b == blue &&
           draw->color.cd == alpha;
}

static int pc_screen_draw_is_lifetile_health_left_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 680, 195, 685, 199, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_health_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 685, 195, 738, 199, 16, 128, 16, 87);
}

static int pc_screen_draw_is_lifetile_health_right_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 738, 195, 743, 199, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_force_left_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 680, 201, 685, 205, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_force_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 685, 201, 738, 205, 16, 16, 128, 87);
}

static int pc_screen_draw_is_lifetile_force_right_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 738, 201, 743, 205, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_health_left_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1361, 391, 1370, 398, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_health_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1371, 391, 1476, 398, 16, 128, 16, 87);
}

static int pc_screen_draw_is_lifetile_health_right_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1477, 391, 1486, 398, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_force_left_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1361, 403, 1370, 410, 128, 128, 128, 76);
}

static int pc_screen_draw_is_lifetile_force_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1371, 403, 1476, 410, 16, 16, 128, 87);
}

static int pc_screen_draw_is_lifetile_force_right_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_lifetile_exact_960(
        draw, 1477, 403, 1486, 410, 128, 128, 128, 76);
}

static int pc_screen_draw_matches_expected_player_hud_tile(
    const JPBGameRuntimeScreenDraw *draw,
    const PcExpectedScreenDraw *expected)
{
    return draw != NULL &&
           expected != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->isPlayerHudTile &&
           draw->destination.left == expected->left &&
           draw->destination.top == expected->top &&
           draw->destination.right == expected->right &&
           draw->destination.bottom == expected->bottom &&
           draw->color.r == expected->red &&
           draw->color.g == expected->green &&
           draw->color.b == expected->blue &&
           draw->color.cd == expected->alpha &&
           draw->textureWidth == expected->textureWidth &&
           draw->textureHeight == expected->textureHeight &&
           fabsf(draw->layerDepth - expected->layerDepth) < 0.001f;
}

static size_t pc_count_expected_player_hud_tile_draws(
    const JPBGameRuntime *runtime,
    const PcExpectedScreenDraw *expected)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL || expected == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->screenDrawCount;
         ++draw_index) {
        if (pc_screen_draw_matches_expected_player_hud_tile(
                &runtime->screenDraws[draw_index],
                expected)) {
            ++count;
        }
    }
    return count;
}

static int pc_runtime_has_expected_player_hud_tiles(
    const JPBGameRuntime *runtime,
    const PcExpectedScreenDraw *expected,
    size_t expected_count)
{
    size_t expected_index;

    if (runtime == NULL || expected == NULL) {
        return 0;
    }
    for (expected_index = 0;
         expected_index < expected_count;
         ++expected_index) {
        if (pc_count_expected_player_hud_tile_draws(
                runtime,
                &expected[expected_index]) != 1) {
            return 0;
        }
    }
    return 1;
}

static const PcExpectedScreenDraw kProjectedLifeTile960[] = {
    {230, 1026, 238, 1032, 128, 128, 128, 165, 1024, 512, 257.550f},
    {237, 1026, 269, 1032, 16, 128, 16, 189, 128, 128, 257.550f},
    {267, 1026, 275, 1032, 128, 128, 128, 165, 0, 0, 257.550f},
    {-711, 623, -705, 628, 128, 128, 128, 165, 0, 0, 443.069f},
    {-705, 623, -677, 628, 16, 128, 16, 189, 0, 0, 443.069f},
    {-677, 623, -671, 628, 128, 128, 128, 165, 0, 0, 443.069f},
    {-2426, 1621, -2415, 1629, 128, 128, 128, 165, 0, 0, 159.105f},
    {-2418, 1621, -2381, 1629, 16, 128, 16, 189, 0, 0, 159.105f},
    {-2384, 1621, -2373, 1629, 128, 128, 128, 165, 0, 0, 159.105f},
    {0, 278, 4, 282, 128, 128, 128, 132, 0, 0, 1159.105f},
    {5, 278, 30, 282, 16, 128, 16, 151, 0, 0, 1159.105f},
    {30, 278, 35, 282, 128, 128, 128, 132, 0, 0, 1159.105f},
    {123252, 83212, 123585, 83461, 128, 128, 128, 165, 0, 0, 2.979f},
    {123381, 83212, 124170, 83461, 16, 128, 16, 189, 0, 0, 2.979f},
    {123966, 83212, 124299, 83461, 128, 128, 128, 165, 0, 0, 2.979f}
};

static const PcExpectedScreenDraw kProjectedLifeTile1080[] = {
    {461, 2052, 477, 2064, 128, 128, 128, 165, 1024, 512, 257.550f},
    {475, 2052, 538, 2064, 16, 128, 16, 189, 128, 128, 257.550f},
    {535, 2052, 551, 2064, 128, 128, 128, 165, 0, 0, 257.550f},
    {-1423, 1247, -1410, 1257, 128, 128, 128, 165, 0, 0, 443.069f},
    {-1410, 1247, -1355, 1257, 16, 128, 16, 189, 0, 0, 443.069f},
    {-1355, 1247, -1342, 1257, 128, 128, 128, 165, 0, 0, 443.069f},
    {-4852, 3242, -4831, 3258, 128, 128, 128, 165, 0, 0, 159.105f},
    {-4837, 3242, -4762, 3258, 16, 128, 16, 189, 0, 0, 159.105f},
    {-4768, 3242, -4747, 3258, 128, 128, 128, 165, 0, 0, 159.105f},
    {0, 557, 9, 564, 128, 128, 128, 132, 0, 0, 1159.105f},
    {10, 557, 60, 564, 16, 128, 16, 151, 0, 0, 1159.105f},
    {61, 557, 71, 564, 128, 128, 128, 132, 0, 0, 1159.105f},
    {246505, 166424, 247171, 166923, 128, 128, 128, 165, 0, 0, 2.979f},
    {246762, 166424, 248341, 166923, 16, 128, 16, 189, 0, 0, 2.979f},
    {247932, 166424, 248598, 166923, 128, 128, 128, 165, 0, 0, 2.979f}
};

#define PC_HUD_ITEM_PIXELS_960 ((size_t)4381)
#define PC_HUD_ITEM_PIXELS_1080 ((size_t)17489)
#define PC_HUD_ITEM_PIXELS_P2_960 ((size_t)8762)
#define PC_HUD_ITEM_PIXELS_P2_1080 ((size_t)34975)

static int pc_screen_draw_is_normal_item_panel_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_detonator") != NULL &&
           draw->destination.left == 22 &&
           draw->destination.top == 428 &&
           draw->destination.right == 118 &&
           draw->destination.bottom == 524 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_normal_item_panel_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_detonator") != NULL &&
           draw->destination.left == 44 &&
           draw->destination.top == 856 &&
           draw->destination.right == 236 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_normal_item_panel_proof_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_detonator") != NULL &&
           draw->destination.left == 44 &&
           draw->destination.top == 856 &&
           draw->destination.right == 236 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 200;
}

static int pc_screen_draw_is_core_score_panel_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_meter_main") != NULL &&
           draw->destination.left == 24 &&
           draw->destination.top == 18 &&
           draw->destination.right == 264 &&
           draw->destination.bottom == 120 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 1024 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 1024 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_core_item_panel_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_detonator") != NULL &&
           draw->destination.left == 22 &&
           draw->destination.top == 428 &&
           draw->destination.right == 118 &&
           draw->destination.bottom == 524 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_core_life_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 105 &&
           draw->destination.top == 75 &&
           draw->destination.right == 263 &&
           draw->destination.bottom == 82 &&
           draw->color.r == 16 &&
           draw->color.g == 252 &&
           draw->color.b == 16 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_core_force_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 105 &&
           draw->destination.top == 87 &&
           draw->destination.right == 263 &&
           draw->destination.bottom == 94 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 255 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_core_score_panel_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_meter_main") != NULL &&
           draw->destination.left == 48 &&
           draw->destination.top == 36 &&
           draw->destination.right == 528 &&
           draw->destination.bottom == 240 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 1024 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 1024 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_core_item_panel_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_detonator") != NULL &&
           draw->destination.left == 44 &&
           draw->destination.top == 856 &&
           draw->destination.right == 236 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_core_life_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 211 &&
           draw->destination.top == 151 &&
           draw->destination.right == 527 &&
           draw->destination.bottom == 164 &&
           draw->color.r == 16 &&
           draw->color.g == 252 &&
           draw->color.b == 16 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_core_force_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 211 &&
           draw->destination.top == 175 &&
           draw->destination.right == 527 &&
           draw->destination.bottom == 188 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 255 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_p2_core_score_panel_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_meter_main") != NULL &&
           draw->destination.left == 696 &&
           draw->destination.top == 18 &&
           draw->destination.right == 936 &&
           draw->destination.bottom == 120 &&
           draw->source.left == 1024 &&
           draw->source.top == 0 &&
           draw->source.right == 0 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 1024 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_p2_core_item_panel_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_bolt") != NULL &&
           draw->destination.left == 842 &&
           draw->destination.top == 428 &&
           draw->destination.right == 938 &&
           draw->destination.bottom == 524 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_p2_core_life_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 696 &&
           draw->destination.top == 75 &&
           draw->destination.right == 854 &&
           draw->destination.bottom == 82 &&
           draw->color.r == 16 &&
           draw->color.g == 252 &&
           draw->color.b == 16 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_p2_core_force_bar_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 696 &&
           draw->destination.top == 87 &&
           draw->destination.right == 854 &&
           draw->destination.bottom == 94 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 255 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_p2_core_score_panel_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_meter_main") != NULL &&
           draw->destination.left == 1392 &&
           draw->destination.top == 36 &&
           draw->destination.right == 1872 &&
           draw->destination.bottom == 240 &&
           draw->source.left == 1024 &&
           draw->source.top == 0 &&
           draw->source.right == 0 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 1024 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_p2_core_item_panel_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_bolt") != NULL &&
           draw->destination.left == 1684 &&
           draw->destination.top == 856 &&
           draw->destination.right == 1876 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_p2_core_life_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 1393 &&
           draw->destination.top == 151 &&
           draw->destination.right == 1709 &&
           draw->destination.bottom == 164 &&
           draw->color.r == 16 &&
           draw->color.g == 252 &&
           draw->color.b == 16 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_p2_core_force_bar_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 1393 &&
           draw->destination.top == 175 &&
           draw->destination.right == 1709 &&
           draw->destination.bottom == 188 &&
           draw->color.r == 0 &&
           draw->color.g == 0 &&
           draw->color.b == 255 &&
           draw->color.cd == 1;
}

static int pc_screen_draw_is_continue_credit_exact_960(
    const JPBGameRuntimeScreenDraw *draw,
    int left,
    int top,
    int right,
    int bottom,
    unsigned alpha)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_credit") != NULL &&
           draw->destination.left == left &&
           draw->destination.top == top &&
           draw->destination.right == right &&
           draw->destination.bottom == bottom &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == alpha;
}

static int pc_screen_draw_is_continue_credit_exact_1080(
    const JPBGameRuntimeScreenDraw *draw,
    int left,
    int top,
    int right,
    int bottom,
    unsigned alpha)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_credit") != NULL &&
           draw->destination.left == left &&
           draw->destination.top == top &&
           draw->destination.right == right &&
           draw->destination.bottom == bottom &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 128 &&
           draw->source.bottom == 128 &&
           draw->textureWidth == 128 &&
           draw->textureHeight == 128 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == alpha;
}

static int pc_screen_draw_is_continue_credit_first_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 428, 22, 455, 49, 110);
}

static int pc_screen_draw_is_continue_credit_second_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 447, 22, 474, 49, 0);
}

static int pc_screen_draw_is_continue_credit_third_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 466, 22, 493, 49, 0);
}

static int pc_screen_draw_is_continue_credit_fourth_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 485, 22, 512, 49, 0);
}

static int pc_screen_draw_is_continue_credit_fifth_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 504, 22, 531, 49, 0);
}

static int pc_screen_draw_is_continue_credit_wrapped_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_960(
        draw, 466, 41, 493, 68, 0);
}

static int pc_screen_draw_is_continue_credit_first_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 857, 44, 911, 98, 110);
}

static int pc_screen_draw_is_continue_credit_second_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 895, 44, 949, 98, 0);
}

static int pc_screen_draw_is_continue_credit_third_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 933, 44, 987, 98, 0);
}

static int pc_screen_draw_is_continue_credit_fourth_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 971, 44, 1025, 98, 0);
}

static int pc_screen_draw_is_continue_credit_fifth_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 1009, 44, 1063, 98, 0);
}

static int pc_screen_draw_is_continue_credit_wrapped_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return pc_screen_draw_is_continue_credit_exact_1080(
        draw, 933, 82, 987, 136, 0);
}

static int pc_screen_draw_is_rescue_counter_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_maiden") != NULL &&
           draw->destination.left == 432 &&
           draw->destination.top == 428 &&
           draw->destination.right == 528 &&
           draw->destination.bottom == 524 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 512 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 512 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_rescue_counter_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_maiden") != NULL &&
           draw->destination.left == 864 &&
           draw->destination.top == 856 &&
           draw->destination.right == 1056 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 512 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 512 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_pilot_counter_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_pilot") != NULL &&
           draw->destination.left == 432 &&
           draw->destination.top == 428 &&
           draw->destination.right == 528 &&
           draw->destination.bottom == 524 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 512 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 512 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_pilot_counter_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL || draw->texture == NULL ||
        !draw->hasSource) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_pilot") != NULL &&
           draw->destination.left == 864 &&
           draw->destination.top == 856 &&
           draw->destination.right == 1056 &&
           draw->destination.bottom == 1048 &&
           draw->source.left == 0 &&
           draw->source.top == 0 &&
           draw->source.right == 512 &&
           draw->source.bottom == 512 &&
           draw->textureWidth == 512 &&
           draw->textureHeight == 512 &&
           draw->color.r == 255 &&
           draw->color.g == 255 &&
           draw->color.b == 255 &&
           draw->color.cd == 2;
}

static int pc_screen_draw_is_kadu_race_bar(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->color.cd == 0x7f &&
           ((draw->color.r == 0xff &&
             draw->color.g == 0x40 &&
             draw->color.b == 0x10) ||
            (draw->color.r == 0x10 &&
             draw->color.g == 0x40 &&
             draw->color.b == 0xff));
}

static int pc_screen_draw_is_kadu_race_p1_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 305 &&
           draw->destination.top == 514 &&
           draw->destination.right == 369 &&
           draw->destination.bottom == 520 &&
           draw->color.r == 0xff &&
           draw->color.g == 0x40 &&
           draw->color.b == 0x10 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_kadu_race_p2_frame10_960(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 555 &&
           draw->destination.top == 514 &&
           draw->destination.right == 655 &&
           draw->destination.bottom == 520 &&
           draw->color.r == 0x10 &&
           draw->color.g == 0x40 &&
           draw->color.b == 0xff &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_kadu_race_p1_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 610 &&
           draw->destination.top == 1028 &&
           draw->destination.right == 674 &&
           draw->destination.bottom == 1040 &&
           draw->color.r == 0xff &&
           draw->color.g == 0x40 &&
           draw->color.b == 0x10 &&
           draw->color.cd == 0x7f;
}

static int pc_screen_draw_is_kadu_race_p2_frame10_1080(
    const JPBGameRuntimeScreenDraw *draw)
{
    return draw != NULL &&
           draw->texture == NULL &&
           !draw->hasSource &&
           draw->destination.left == 1210 &&
           draw->destination.top == 1028 &&
           draw->destination.right == 1310 &&
           draw->destination.bottom == 1040 &&
           draw->color.r == 0x10 &&
           draw->color.g == 0x40 &&
           draw->color.b == 0xff &&
           draw->color.cd == 0x7f;
}

static int pc_screen_poly_is_offscreen_arrow(
    const JPBGameRuntimeScreenPolyDraw *draw)
{
    return draw != NULL &&
           draw->vertexCount == 4 &&
           draw->vertices[0].z == 0.0001f &&
           draw->vertices[1].z == 0.0001f &&
           draw->vertices[2].z == 0.0001f &&
           draw->vertices[3].z == 0.0001f &&
           draw->vertices[1].argb == 0 &&
           (draw->vertices[0].argb & UINT32_C(0xff000000)) ==
               UINT32_C(0xff000000) &&
           draw->vertices[0].argb == draw->vertices[3].argb &&
           draw->vertices[2].argb != 0 &&
           draw->vertices[2].argb != draw->vertices[0].argb;
}

static int pc_screen_poly_is_offscreen_arrow_frame1_960(
    const JPBGameRuntimeScreenPolyDraw *draw)
{
    return draw != NULL &&
           draw->vertexCount == 4 &&
           draw->noScale == 0 &&
           draw->vertices[0].x == 1848.0f &&
           draw->vertices[0].y == 437.0f &&
           draw->vertices[0].z == 0.0001f &&
           draw->vertices[0].argb == UINT32_C(0xff3880f8) &&
           draw->vertices[1].x == 1863.0f &&
           draw->vertices[1].y == 446.0f &&
           draw->vertices[1].z == 0.0001f &&
           draw->vertices[1].argb == 0 &&
           draw->vertices[2].x == 1896.0f &&
           draw->vertices[2].y == 449.0f &&
           draw->vertices[2].z == 0.0001f &&
           draw->vertices[2].argb == UINT32_C(0xdae2ecfd) &&
           draw->vertices[3].x == 1846.0f &&
           draw->vertices[3].y == 453.0f &&
           draw->vertices[3].z == 0.0001f &&
           draw->vertices[3].argb == UINT32_C(0xff3880f8);
}

static int pc_screen_poly_is_offscreen_arrow_frame1_1080(
    const JPBGameRuntimeScreenPolyDraw *draw)
{
    return draw != NULL &&
           draw->vertexCount == 4 &&
           draw->noScale == 0 &&
           draw->vertices[0].x == 1848.0f &&
           draw->vertices[0].y == 628.0f &&
           draw->vertices[0].z == 0.0001f &&
           draw->vertices[0].argb == UINT32_C(0xff3880f8) &&
           draw->vertices[1].x == 1863.0f &&
           draw->vertices[1].y == 637.0f &&
           draw->vertices[1].z == 0.0001f &&
           draw->vertices[1].argb == 0 &&
           draw->vertices[2].x == 1896.0f &&
           draw->vertices[2].y == 639.0f &&
           draw->vertices[2].z == 0.0001f &&
           draw->vertices[2].argb == UINT32_C(0xdae2ecfd) &&
           draw->vertices[3].x == 1846.0f &&
           draw->vertices[3].y == 644.0f &&
           draw->vertices[3].z == 0.0001f &&
           draw->vertices[3].argb == UINT32_C(0xff3880f8);
}

static int pc_screen_draw_has_recovered_hud_owner(
    const JPBGameRuntimeScreenDraw *draw)
{
    const char *filename;

    if (draw == NULL) {
        return 0;
    }
    if (draw->isPlayerHudTile ||
        pc_screen_draw_is_enemy_radar(draw) ||
        pc_screen_draw_is_damage_tracker(draw) ||
        pc_screen_draw_is_kadu_race_bar(draw)) {
        return 1;
    }
    if (draw->texture == NULL && !draw->hasSource &&
        ((draw->color.r == 0x10 &&
          draw->color.g == 0xfc &&
          draw->color.b == 0x10) ||
         (draw->color.r == 0x00 &&
          draw->color.g == 0x00 &&
          draw->color.b == 0xff))) {
        return 1;
    }
    if (draw->texture == NULL) {
        return 0;
    }
    filename = draw->texture->filename;
    return strstr(filename, "a_meter_main") != NULL ||
           strstr(filename, "a_meter_bars") != NULL ||
           strstr(filename, "a_detonator") != NULL ||
           strstr(filename, "a_bolt") != NULL ||
           strstr(filename, "a_battery") != NULL ||
           strstr(filename, "a_shield") != NULL ||
           strstr(filename, "a_credit") != NULL ||
           strstr(filename, "a_lives") != NULL ||
           strstr(filename, "a_pilot") != NULL ||
           strstr(filename, "a_maiden") != NULL;
}

static size_t pc_count_screen_draws_without_recovered_hud_owner(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->screenDrawCount;
         ++draw_index) {
        if (!pc_screen_draw_has_recovered_hud_owner(
                &runtime->screenDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_sprite_display_has_recovered_hud_owner(
    const JPBGameRuntimeSpriteDisplay *draw)
{
    const char *filename;

    if (draw == NULL || draw->material == NULL) {
        return 0;
    }
    filename = draw->material->filename;
    return strstr(filename, "a_meter_main") != NULL ||
           strstr(filename, "a_detonator") != NULL ||
           strstr(filename, "a_bolt") != NULL ||
           strstr(filename, "a_battery") != NULL ||
           strstr(filename, "a_shield") != NULL ||
           strstr(filename, "a_credit") != NULL ||
           strstr(filename, "a_lives") != NULL ||
           strstr(filename, "a_pilot") != NULL ||
           strstr(filename, "a_maiden") != NULL;
}

static size_t pc_count_sprite_displays_without_recovered_hud_owner(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->spriteDisplayDrawCount;
         ++draw_index) {
        if (!pc_sprite_display_has_recovered_hud_owner(
                &runtime->spriteDisplayDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_psx_texture_draw_has_recovered_hud_owner(
    const JPBGameRuntimePsxTextureDraw *draw)
{
    if (draw == NULL) {
        return 0;
    }
    return draw->texture >= 0xb5u &&
           draw->texture <= 0xbeu &&
           draw->width == 0.0f &&
           draw->height == 0.0f &&
           draw->transparency == 255u &&
           draw->red == 0x80 &&
           draw->green == 0x80 &&
           draw->blue == 0x80;
}

static size_t pc_count_psx_texture_draws_without_recovered_hud_owner(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->psxTextureDrawCount;
         ++draw_index) {
        if (!pc_psx_texture_draw_has_recovered_hud_owner(
                &runtime->psxTextureDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_screen_poly_has_recovered_hud_owner(
    const JPBGameRuntimeScreenPolyDraw *draw)
{
    if (draw == NULL) {
        return 0;
    }
    return pc_screen_poly_is_offscreen_arrow(draw);
}

static size_t pc_count_screen_polys_without_recovered_hud_owner(
    const JPBGameRuntime *runtime,
    int require_hud_owner)
{
    size_t count = 0;
    size_t draw_index;
    size_t captured_count;

    if (runtime == NULL || !require_hud_owner) {
        return 0;
    }
    captured_count = runtime->screenPolyDrawCount;
    if (captured_count > runtime->screenPolyCapacity) {
        captured_count = runtime->screenPolyCapacity;
    }
    for (draw_index = 0; draw_index < captured_count; ++draw_index) {
        const JPBGameRuntimeScreenPolyDraw *draw =
            &runtime->screenPolyDraws[draw_index];
        const char *filename =
            draw->texture != NULL ? draw->texture->filename : "";

        if (strstr(filename, "a_shadow") != NULL) {
            continue;
        }
        if (!pc_screen_poly_has_recovered_hud_owner(draw)) {
            ++count;
        }
    }
    return count;
}

static size_t pc_count_enemy_radar_draws(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->screenDrawCount;
         ++draw_index) {
        if (pc_screen_draw_is_enemy_radar(
                &runtime->screenDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static size_t pc_count_screen_draws_matching(
    const JPBGameRuntime *runtime,
    int (*predicate)(const JPBGameRuntimeScreenDraw *))
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL || predicate == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->screenDrawCount;
         ++draw_index) {
        if (predicate(&runtime->screenDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static size_t pc_count_screen_polys_matching(
    const JPBGameRuntime *runtime,
    int (*predicate)(const JPBGameRuntimeScreenPolyDraw *))
{
    size_t count = 0;
    size_t draw_index;
    size_t captured_count;

    if (runtime == NULL || predicate == NULL) {
        return 0;
    }
    captured_count = runtime->screenPolyDrawCount;
    if (captured_count > runtime->screenPolyCapacity) {
        captured_count = runtime->screenPolyCapacity;
    }
    for (draw_index = 0; draw_index < captured_count; ++draw_index) {
        if (predicate(&runtime->screenPolyDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_text_draw_matches(
    const JPBGameRuntimeTextDraw *draw,
    const uint16_t *text,
    int x,
    int y,
    float scale,
    int alpha)
{
    if (draw == NULL || text == NULL) {
        return 0;
    }
    return jpb_utf16_compare(draw->text, text) == 0 &&
           draw->compositePixels != 0 &&
           draw->x == x &&
           draw->y == y &&
           draw->mode == 0 &&
           draw->tint == 11 &&
           draw->alpha == alpha &&
           draw->fontStyle == 2 &&
           fabsf(draw->scale - scale) < 0.001f;
}

static int pc_text_draw_matches_mode(
    const JPBGameRuntimeTextDraw *draw,
    const uint16_t *text,
    int mode,
    int x,
    int y,
    float scale,
    int alpha)
{
    if (draw == NULL || text == NULL) {
        return 0;
    }
    return jpb_utf16_compare(draw->text, text) == 0 &&
           draw->compositePixels != 0 &&
           draw->x == x &&
           draw->y == y &&
           draw->mode == mode &&
           draw->tint == 11 &&
           draw->alpha == alpha &&
           draw->fontStyle == 2 &&
           fabsf(draw->scale - scale) < 0.001f;
}

static int pc_text_draw_matches_owner(
    const JPBGameRuntimeTextDraw *draw,
    const uint16_t *text,
    int mode,
    int x,
    int y,
    float scale)
{
    if (draw == NULL || text == NULL) {
        return 0;
    }
    return jpb_utf16_compare(draw->text, text) == 0 &&
           draw->compositePixels != 0 &&
           draw->x == x &&
           draw->y == y &&
           draw->mode == mode &&
           draw->tint == 11 &&
           draw->alpha >= 0 &&
           draw->alpha <= 255 &&
           draw->fontStyle == 2 &&
           fabsf(draw->scale - scale) < 0.001f;
}

static int pc_text_draw_is_seven_digit_score_at(
    const JPBGameRuntimeTextDraw *draw,
    int x,
    int y)
{
    size_t index;

    if (draw == NULL ||
        jpb_utf16_length(draw->text) != 7u ||
        !pc_text_draw_matches_owner(
            draw, draw->text, 0, x, y, 3.24f)) {
        return 0;
    }
    for (index = 0; index < 7u; ++index) {
        if (draw->text[index] < L'0' ||
            draw->text[index] > L'9') {
            return 0;
        }
    }
    return 1;
}

static int pc_runtime_has_text_draw(
    const JPBGameRuntime *runtime,
    const uint16_t *text,
    int x,
    int y,
    float scale,
    int alpha)
{
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->textDrawCount;
         ++draw_index) {
        if (pc_text_draw_matches(
                &runtime->textDraws[draw_index],
                text,
                x,
                y,
                scale,
                alpha)) {
            return 1;
        }
    }
    return 0;
}

static int pc_runtime_has_text_draw_mode(
    const JPBGameRuntime *runtime,
    const uint16_t *text,
    int mode,
    int x,
    int y,
    float scale,
    int alpha)
{
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->textDrawCount;
         ++draw_index) {
        if (pc_text_draw_matches_mode(
                &runtime->textDraws[draw_index],
                text,
                mode,
                x,
                y,
                scale,
                alpha)) {
            return 1;
        }
    }
    return 0;
}

static int pc_draw3d_text_matches(
    const JPBGameRuntimeDraw3dText *draw,
    const char *text,
    float x,
    float y,
    float z,
    float scale,
    uint32_t color)
{
    if (draw == NULL || text == NULL) {
        return 0;
    }
    return strcmp(draw->text, text) == 0 &&
           fabsf(draw->x - x) < 0.001f &&
           fabsf(draw->y - y) < 0.001f &&
           fabsf(draw->z - z) < 0.001f &&
           fabsf(draw->scale - scale) < 0.001f &&
           draw->color == color;
}

static int pc_runtime_has_draw3d_text(
    const JPBGameRuntime *runtime,
    const char *text,
    float x,
    float y,
    float z,
    float scale,
    uint32_t color)
{
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->draw3dTextDrawCount;
         ++draw_index) {
        if (pc_draw3d_text_matches(
                &runtime->draw3dTextDraws[draw_index],
                text,
                x,
                y,
                z,
                scale,
                color)) {
            return 1;
        }
    }
    return 0;
}

static int pc_text_draw_has_recovered_hud_owner(
    const JPBGameRuntimeTextDraw *draw)
{
    if (draw == NULL) {
        return 0;
    }
    return pc_text_draw_is_seven_digit_score_at(draw, 106, 30) ||
           pc_text_draw_is_seven_digit_score_at(draw, 212, 60) ||
           pc_text_draw_is_seven_digit_score_at(draw, 708, 30) ||
           pc_text_draw_is_seven_digit_score_at(draw, 1416, 60) ||
           pc_text_draw_is_seven_digit_score_at(draw, 24, 31) ||
           pc_text_draw_is_seven_digit_score_at(draw, 48, 62) ||
           pc_text_draw_matches_owner(draw, L"0", 0, 94, 484, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"0", 0, 188, 968, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"4", 0, 914, 484, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"4", 0, 1828, 968, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"5", 0, 504, 484, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"5", 0, 1008, 968, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"7", 0, 504, 484, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"7", 0, 1008, 968, 1.8f) ||
           pc_text_draw_matches_owner(draw, L"035", 0, 435, 464, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"sec", 0, 496, 479, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"035", 0, 871, 928, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"sec", 0, 993, 959, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"015", 0, 24, 100, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"t", 0, 24, 130, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"015", 0, 48, 200, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"t", 0, 48, 260, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"SUCCESS", 2, 480, 100, 1.0f) ||
           pc_text_draw_matches_owner(draw, L"SUCCESS", 2, 960, 200, 1.0f) ||
           pc_text_draw_matches_owner(draw, L"FAILED", 2, 480, 100, 1.0f) ||
           pc_text_draw_matches_owner(draw, L"FAILED", 2, 960, 200, 1.0f) ||
           pc_text_draw_matches_owner(draw, L"400", 0, 435, 406, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"sec", 0, 496, 422, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"400", 0, 871, 813, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"sec", 0, 993, 844, 1.5f) ||
           pc_text_draw_matches_owner(draw, L"O", 0, 352, 142, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"O", 0, 832, 412, 3.0f) ||
           pc_text_draw_matches_owner(draw, L"1", 0, 240, 184, 2.0f) ||
           pc_text_draw_matches_owner(draw, L"0", 0, 242, 184, 2.0f) ||
           pc_text_draw_matches_owner(draw, L"0", 0, 244, 184, 2.0f);
}

static size_t pc_count_text_draws_without_recovered_hud_owner(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->textDrawCount;
         ++draw_index) {
        if (!pc_text_draw_has_recovered_hud_owner(
                &runtime->textDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_draw3d_text_has_recovered_hud_owner(
    const JPBGameRuntimeDraw3dText *draw)
{
    if (draw == NULL) {
        return 0;
    }
    return pc_draw3d_text_matches(
               draw,
               "0- ai 0\nt-LAND\n   ",
               6.0f,
               102.0f,
               22.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "0- ai 0\nt-LAND\n   ",
               18.0f,
               136.0f,
               50.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "2-enemy000 enemy000",
               20224.0f,
               3328.0f,
               -14848.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "3-enemy001 enemy001",
               22157.0f,
               3328.0f,
               -14976.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "4-enemy004 enemy004",
               22823.0f,
               3328.0f,
               -15181.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "5-enemy005 enemy005",
               22580.0f,
               3328.0f,
               -15386.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "6-enemy008 enemy008",
               23271.0f,
               3328.0f,
               -14554.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "7-enemy014 enemy014",
               22272.0f,
               3328.0f,
               -13671.0f,
               1.0f,
               UINT32_C(0xff8090a0)) ||
           pc_draw3d_text_matches(
               draw,
               "8-enemy129 enemy129",
               21492.0f,
               3328.0f,
               -14861.0f,
               1.0f,
               UINT32_C(0xff8090a0));
}

static size_t pc_count_draw3d_text_without_recovered_hud_owner(
    const JPBGameRuntime *runtime)
{
    size_t count = 0;
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->draw3dTextDrawCount;
         ++draw_index) {
        if (!pc_draw3d_text_has_recovered_hud_owner(
                &runtime->draw3dTextDraws[draw_index])) {
            ++count;
        }
    }
    return count;
}

static int pc_sprite_display_matches(
    const JPBGameRuntimeSpriteDisplay *draw,
    int type,
    const char *filename_fragment,
    int x,
    int y,
    int width,
    int height,
    int clut,
    int texture_width,
    int texture_height)
{
    const char *filename;

    if (draw == NULL || filename_fragment == NULL ||
        draw->material == NULL) {
        return 0;
    }
    filename = draw->material->filename;
    return strstr(filename, filename_fragment) != NULL &&
           draw->type == type &&
           draw->x == x &&
           draw->y == y &&
           draw->width == width &&
           draw->height == height &&
           draw->clut == clut &&
           draw->textureWidth == texture_width &&
           draw->textureHeight == texture_height;
}

static int pc_runtime_has_sprite_display(
    const JPBGameRuntime *runtime,
    int type,
    const char *filename_fragment,
    int x,
    int y,
    int width,
    int height,
    int clut,
    int texture_width,
    int texture_height)
{
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->spriteDisplayDrawCount;
         ++draw_index) {
        if (pc_sprite_display_matches(
                &runtime->spriteDisplayDraws[draw_index],
                type,
                filename_fragment,
                x,
                y,
                width,
                height,
                clut,
                texture_width,
                texture_height)) {
            return 1;
        }
    }
    return 0;
}

static int pc_psx_texture_draw_matches(
    const JPBGameRuntimePsxTextureDraw *draw,
    unsigned texture,
    float x,
    float y,
    float width,
    float height,
    unsigned transparency,
    int red,
    int green,
    int blue)
{
    return draw != NULL &&
           draw->texture == texture &&
           fabsf(draw->x - x) < 0.001f &&
           fabsf(draw->y - y) < 0.001f &&
           fabsf(draw->width - width) < 0.001f &&
           fabsf(draw->height - height) < 0.001f &&
           draw->transparency == transparency &&
           draw->red == red &&
           draw->green == green &&
           draw->blue == blue;
}

static int pc_runtime_has_psx_texture_draw(
    const JPBGameRuntime *runtime,
    unsigned texture,
    float x,
    float y,
    float width,
    float height,
    unsigned transparency,
    int red,
    int green,
    int blue)
{
    size_t draw_index;

    if (runtime == NULL) {
        return 0;
    }
    for (draw_index = 0;
         draw_index < runtime->psxTextureDrawCount;
         ++draw_index) {
        if (pc_psx_texture_draw_matches(
                &runtime->psxTextureDraws[draw_index],
                texture,
                x,
                y,
                width,
                height,
                transparency,
                red,
                green,
                blue)) {
            return 1;
        }
    }
    return 0;
}

static int pc_validate_normal_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->playerHudTileDrawCount == 6 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_score_panel_960) == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_normal_item_panel_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_left_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_right_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_left_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_right_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               22,
               428,
               96,
               96,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_960 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               24,
               31,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               94,
               484,
               1.8f,
               1);
}

static int pc_validate_normal_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->playerHudTileDrawCount == 6 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_score_panel_1080) == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_normal_item_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_left_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_right_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_left_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_right_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               44,
               856,
               192,
               192,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               48,
               62,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               188,
               968,
               1.8f,
               1);
}

static int pc_validate_normal_hud_proof_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->screenDrawDroppedCount == 0 &&
           runtime->textDrawDroppedCount == 0 &&
           runtime->playerHudTileDrawCount >= 24 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount >= 4000 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_score_panel_1080) == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_normal_item_panel_proof_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               44,
               856,
               192,
               192,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           runtime->screenDrawCompositePixelCount != 0 &&
           runtime->textDrawCompositePixelCount != 0 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               48,
               62,
               3.24f,
               130) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               188,
               968,
               1.8f,
               130);
}

static int pc_validate_core_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_score_panel_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_item_panel_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_life_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_force_bar_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               40,
               "a_meter_main",
               24,
               18,
               240,
               102,
               8,
               1024,
               512) &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               22,
               428,
               96,
               96,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_960 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               106,
               30,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               94,
               484,
               1.8f,
               1);
}

static int pc_validate_core_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_score_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_item_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_life_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_force_bar_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               40,
               "a_meter_main",
               48,
               36,
               480,
               204,
               8,
               1024,
               512) &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               44,
               856,
               192,
               192,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               212,
               60,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               188,
               968,
               1.8f,
               1);
}

static int pc_validate_lifetile_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->playerHudTileDrawCount == 6 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               22,
               428,
               96,
               96,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_960 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_left_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_right_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_left_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_right_960) == 1 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               24,
               31,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               94,
               484,
               1.8f,
               1);
}

static int pc_validate_lifetile_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->playerHudTileDrawCount == 6 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_runtime_has_sprite_display(
               runtime,
               45,
               "a_detonator",
               44,
               856,
               192,
               192,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_core_item_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_left_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_health_right_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_left_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_lifetile_force_right_1080) == 1 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0000000",
               48,
               62,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               188,
               968,
               1.8f,
               1);
}

static int pc_validate_projected_lifetile_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->playerHudTileDrawCount == 15 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           runtime->screenDrawDroppedCount == 0 &&
           pc_runtime_has_expected_player_hud_tiles(
               runtime,
               kProjectedLifeTile960,
               sizeof(kProjectedLifeTile960) /
                   sizeof(kProjectedLifeTile960[0]));
}

static int pc_validate_projected_lifetile_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->playerHudTileDrawCount == 15 &&
           runtime->playerHudTileDroppedCount == 0 &&
           runtime->playerHudTileCompositePixelCount != 0 &&
           runtime->screenDrawDroppedCount == 0 &&
           pc_runtime_has_expected_player_hud_tiles(
               runtime,
               kProjectedLifeTile1080,
               sizeof(kProjectedLifeTile1080) /
                   sizeof(kProjectedLifeTile1080[0]));
}

static int pc_validate_debug_labels_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->draw3dTextDrawCount == 1 &&
           runtime->draw3dTextDroppedCount == 0 &&
           pc_runtime_has_draw3d_text(
               runtime,
               "0- ai 0\nt-LAND\n   ",
               6.0f,
               102.0f,
               22.0f,
               1.0f,
               UINT32_C(0xff8090a0));
}

static int pc_validate_debug_labels_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->draw3dTextDrawCount == 1 &&
           runtime->draw3dTextDroppedCount == 0 &&
           pc_runtime_has_draw3d_text(
               runtime,
               "0- ai 0\nt-LAND\n   ",
               18.0f,
               136.0f,
               50.0f,
               1.0f,
               UINT32_C(0xff8090a0));
}

static int pc_validate_debug_labels3_hud(
    const JPBGameRuntime *runtime)
{
    return runtime != NULL &&
           runtime->draw3dTextDrawCount == 7 &&
           runtime->draw3dTextDroppedCount == 0 &&
           pc_runtime_has_draw3d_text(
               runtime,
               "2-enemy000 enemy000",
               20224.0f,
               3328.0f,
               -14848.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "3-enemy001 enemy001",
               22157.0f,
               3328.0f,
               -14976.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "4-enemy004 enemy004",
               22823.0f,
               3328.0f,
               -15181.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "5-enemy005 enemy005",
               22580.0f,
               3328.0f,
               -15386.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "6-enemy008 enemy008",
               23271.0f,
               3328.0f,
               -14554.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "7-enemy014 enemy014",
               22272.0f,
               3328.0f,
               -13671.0f,
               1.0f,
               UINT32_C(0xff8090a0)) &&
           pc_runtime_has_draw3d_text(
               runtime,
               "8-enemy129 enemy129",
               21492.0f,
               3328.0f,
               -14861.0f,
               1.0f,
               UINT32_C(0xff8090a0));
}

static int pc_validate_enemy_radar_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           OptionStruct.ScreenWidth == 960 &&
           OptionStruct.ScreenHeight == 540 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_background_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_player_marker_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_red_marker) == 6 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_green_marker) == 1;
}

static int pc_validate_enemy_radar_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           OptionStruct.ScreenWidth == 1920 &&
           OptionStruct.ScreenHeight == 1080 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_background_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_player_marker_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_red_marker) == 6 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_enemy_radar_green_marker) == 1;
}

static int pc_validate_p2_core_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           GameStruct.NumPlayers == 2 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_score_panel_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_item_panel_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_life_bar_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_force_bar_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               40,
               "a_meter_main",
               936,
               18,
               -240,
               102,
               8,
               1024,
               512) &&
           pc_runtime_has_sprite_display(
               runtime,
               46,
               "a_bolt",
               842,
               428,
               96,
               96,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_P2_960 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0009001",
               708,
               30,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"4",
               914,
               484,
               1.8f,
               1);
}

static int pc_validate_p2_core_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           GameStruct.NumPlayers == 2 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_score_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_item_panel_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_life_bar_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_p2_core_force_bar_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               40,
               "a_meter_main",
               1872,
               36,
               -480,
               204,
               8,
               1024,
               512) &&
           pc_runtime_has_sprite_display(
               runtime,
               46,
               "a_bolt",
               1684,
               856,
               192,
               192,
               8,
               128,
               128) &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_P2_1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"0009001",
               1416,
               60,
               3.24f,
               1) &&
           pc_runtime_has_text_draw(
               runtime,
               L"4",
               1828,
               968,
               1.8f,
               1);
}

static int pc_validate_continue_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_960 &&
           runtime->creditHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_first_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_second_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_third_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_fourth_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_fifth_960) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_wrapped_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 428, 22, 27, 27, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 447, 22, 27, 27, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 466, 22, 27, 27, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 485, 22, 27, 27, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 504, 22, 27, 27, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 466, 41, 27, 27, 8, 128, 128);
}

static int pc_validate_continue_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           runtime->creditHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_first_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_second_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_third_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_fourth_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_fifth_1080) == 1 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_continue_credit_wrapped_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 857, 44, 54, 54, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 895, 44, 54, 54, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 933, 44, 54, 54, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 971, 44, 54, 54, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 1009, 44, 54, 54, 8, 128, 128) &&
           pc_runtime_has_sprite_display(
               runtime, 49, "a_credit", 933, 82, 54, 54, 8, 128, 128);
}

static int pc_validate_rescue_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_960 &&
           runtime->rescueHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_rescue_counter_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               44,
               "a_maiden",
               432,
               428,
               96,
               96,
               8,
               512,
               512) &&
           pc_runtime_has_text_draw(
               runtime,
               L"5",
               504,
               484,
               1.8f,
               1);
}

static int pc_validate_rescue_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount ==
               PC_HUD_ITEM_PIXELS_1080 &&
           runtime->rescueHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_rescue_counter_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               44,
               "a_maiden",
               864,
               856,
               192,
               192,
               8,
               512,
               512) &&
           pc_runtime_has_text_draw(
               runtime,
               L"5",
               1008,
               968,
               1.8f,
               1);
}

static int pc_validate_pilot_counter_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount == 0 &&
           runtime->rescueHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_pilot_counter_960) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               43,
               "a_pilot",
               432,
               428,
               96,
               96,
               8,
               512,
               512) &&
           pc_runtime_has_text_draw(
               runtime,
               L"7",
               504,
               484,
               1.8f,
               1);
}

static int pc_validate_pilot_counter_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           runtime->spriteDisplayDroppedCount == 0 &&
           runtime->itemHudTextureAlphaModulatedPixelCount == 0 &&
           runtime->rescueHudTextureAlphaModulatedPixelCount != 0 &&
           pc_count_screen_draws_matching(
               runtime,
               pc_screen_draw_is_pilot_counter_1080) == 1 &&
           pc_runtime_has_sprite_display(
               runtime,
               43,
               "a_pilot",
               864,
               856,
               192,
               192,
               8,
               512,
               512) &&
           pc_runtime_has_text_draw(
               runtime,
               L"7",
               1008,
               968,
               1.8f,
               1);
}

static int pc_validate_countdown_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw(
               runtime,
               L"035",
               435,
               464,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"sec",
               496,
               479,
               1.5f,
               127);
}

static int pc_validate_countdown_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"035",
               871,
               928,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"sec",
               993,
               959,
               1.5f,
               127);
}

static int pc_validate_countdown_kill_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw(
               runtime,
               L"015",
               24,
               100,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"t",
               24,
               130,
               1.5f,
               127);
}

static int pc_validate_countdown_kill_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"015",
               48,
               200,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"t",
               48,
               260,
               1.5f,
               127);
}

static int pc_validate_countdown_success_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw_mode(
               runtime,
               L"SUCCESS",
               2,
               480,
               100,
               1.0f,
               128);
}

static int pc_validate_countdown_success_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw_mode(
               runtime,
               L"SUCCESS",
               2,
               960,
               200,
               1.0f,
               128);
}

static int pc_validate_countdown_fail_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw_mode(
               runtime,
               L"FAILED",
               2,
               480,
               100,
               1.0f,
               128);
}

static int pc_validate_countdown_fail_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw_mode(
               runtime,
               L"FAILED",
               2,
               960,
               200,
               1.0f,
               128);
}

static int pc_validate_hangar_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw(
               runtime,
               L"400",
               435,
               406,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"sec",
               496,
               422,
               1.5f,
               127);
}

static int pc_validate_hangar_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"400",
               871,
               813,
               3.0f,
               127) &&
           pc_runtime_has_text_draw(
               runtime,
               L"sec",
               993,
               844,
               1.5f,
               127);
}

static int pc_validate_arena_hud_960(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 960 &&
           framebuffer->height == 540 &&
           pc_runtime_has_text_draw(
               runtime,
               L"O",
               352,
               142,
               3.0f,
               252);
}

static int pc_validate_arena_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_runtime_has_text_draw(
               runtime,
               L"O",
               832,
               412,
               3.0f,
               252);
}

static int pc_validate_mini4_hud(
    const JPBGameRuntime *runtime)
{
    return runtime != NULL &&
           pc_runtime_has_psx_texture_draw(
               runtime,
               0xb6,
               240.0f,
               184.0f,
               0.0f,
               0.0f,
               0xff,
               0x80,
               0x80,
               0x80) &&
           pc_runtime_has_psx_texture_draw(
               runtime,
               0xb5,
               242.0f,
               184.0f,
               0.0f,
               0.0f,
               0xff,
               0x80,
               0x80,
               0x80) &&
           pc_runtime_has_psx_texture_draw(
               runtime,
               0xb5,
               244.0f,
               184.0f,
               0.0f,
               0.0f,
               0xff,
               0x80,
               0x80,
               0x80);
}

static int pc_validate_mini4_hud_1080(
    const JPBGameRuntime *runtime,
    const JPBSoftwareFramebuffer *framebuffer)
{
    return runtime != NULL &&
           framebuffer != NULL &&
           framebuffer->width == 1920 &&
           framebuffer->height == 1080 &&
           pc_validate_mini4_hud(runtime) &&
           pc_runtime_has_text_draw(
               runtime,
               L"1",
               240,
               184,
               2.0f,
               255) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               242,
               184,
               2.0f,
               255) &&
           pc_runtime_has_text_draw(
               runtime,
               L"0",
               244,
               184,
               2.0f,
               255);
}

static void pc_seed_hud_p2_core_validation(void)
{
    GameStruct.NumPlayers = 2;
    menu_setNumPlayers(2);
    GameStruct.ModelSelect[1] = 1;
    menu_setPlayer(1, 1u);
    GameStruct.aCharacterData[1].Score = 9001;
    GameStruct.aCharacterData[1].Items = 4;
    GameStruct.aCharacterData[1].Energy = 1000;
    GameStruct.aCharacterData[1].Force = 1000;
    GameStruct.aCharacterData[1].MaxEnergy = 1000;
    GameStruct.aCharacterData[1].MaxForce = 1000;
}

static void pc_seed_hud_continue_validation(void)
{
    GameStruct.mNumContinues = 6;
    GameStruct.ContinuesUsed = 0;
    GameStruct.aCharacterData[0].Energy = 100;
    GameStruct.aCharacterData[1].Energy = 100;
}

static void pc_seed_hud_rescue_validation(void)
{
    LevelSelect = 3;
    GameStruct.CurrentLevel = 3;
    GameStruct.Counter = 5;
    GameStruct.GameState |= UINT32_C(0x01000000);
}

static void pc_seed_hud_pilot_counter_validation(void)
{
    LevelSelect = 11;
    GameStruct.CurrentLevel = 11;
    GameStruct.GameState = 0;
    gPilotDeathCount = 7;
}

static void pc_seed_hud_countdown_validation(void)
{
    LevelSelect = 17;
    GameStruct.CurrentLevel = 17;
    GameStruct.GameState = 0;
    OptionStruct.DebugLevel = 0;
    nextLevel = 0;
    gGlobalTimer = 100;
    zerobss_levelReset = 9001;
}

static void pc_seed_hud_countdown_kill_validation(void)
{
    LevelSelect = 19;
    GameStruct.CurrentLevel = 19;
    GameStruct.GameState = 0;
    OptionStruct.DebugLevel = 0;
    nextLevel = 0;
    gGlobalTimer = 100;
    zerobss_levelReset = 9011;
    allText[427] = "targets";
}

static void pc_seed_hud_countdown_success_validation(void)
{
    LevelSelect = 14;
    GameStruct.CurrentLevel = 14;
    GameStruct.GameState = 0;
    OptionStruct.DebugLevel = 0;
    nextLevel = 0;
    memset(abGlobalBits, 0, sizeof(abGlobalBits));
    zerobss_levelReset = 9012;
    allText[435] = "SUCCESS";
    level_CountDown(0, 0, 0);
    abGlobalBits[3] = UINT8_C(2);
    level_CountDown(0, 0, 0);
}

static void pc_seed_hud_countdown_fail_validation(void)
{
    LevelSelect = 18;
    GameStruct.CurrentLevel = 18;
    GameStruct.GameState = 0;
    OptionStruct.DebugLevel = 0;
    nextLevel = 0;
    memset(abGlobalBits, 0, sizeof(abGlobalBits));
    gGlobalTimer = 100;
    zerobss_levelReset = 9013;
    allText[436] = "FAILED";
    level_CountDown(1, 0, 0);
    level_CountDown(1, 0, 0);
    gGlobalTimer = 100 + UINT32_C(0x3c00);
    level_CountDown(1, 0, 0);
}

static void pc_seed_hud_hangar_validation(void)
{
    LevelSelect = 9;
    GameStruct.CurrentLevel = 9;
    GameStruct.GameState = 0;
    GameStruct.Counter = 6;
    gGlobalTimer = 100;
    zerobss_levelReset = 9002;
    memset(abGlobalBits, 0, sizeof(abGlobalBits));
}

static void pc_seed_hud_arena_validation(void)
{
    LevelSelect = 25;
    GameStruct.CurrentLevel = 25;
    GameStruct.NumPlayers = 2;
    menu_setNumPlayers(2);
    GameStruct.mNumContinues = 3;
    GameStruct.ContinuesUsed = 3;
    GameStruct.aCharacterData[0].Score = 100;
    GameStruct.aCharacterData[1].Score = 50;
    gaPlayerData[0].playerRoot.objectID = 0;
    gaPlayerData[1].playerRoot.objectID = 1;
    allText[437] = "ONE WINS";
    allText[438] = "TWO WINS";
    allText[439] = "DRAW";
    zerobss_levelReset = 9003;
}

static void pc_seed_hud_mini4_validation(void)
{
    LevelSelect = 15;
    GameStruct.CurrentLevel = 15;
    GameStruct.GameState = 0;
    gDeathCount = 25;
    gPilotDeathCount = 11;
    zerobss_levelReset = 9004;
}

static void pc_seed_hud_damage_validation(void)
{
    memset(damageTracking, 0, sizeof(damageTracking));
    damageTracking[0].total = 20.0f;
}

static void pc_seed_hud_p2_damage_validation(void)
{
    pc_seed_hud_p2_core_validation();
    memset(damageTracking, 0, sizeof(damageTracking));
    damageTracking[1].total = 30.0f;
}

static void pc_seed_hud_offscreen_validation(
    JPBGameRuntime *runtime)
{
    sceneObject *scene;

    if (runtime == NULL || runtime->physics == NULL ||
        runtime->player == NULL ||
        runtime->player->playerRoot.pParent == NULL) {
        return;
    }
    scene = (sceneObject *)runtime->player->playerRoot.pParent;
    runtime->physics->pos.vx = -1000.0f;
    runtime->physics->pos.vy = 0.0f;
    runtime->physics->pos.vz = 100.0f;
    maPhysicsData[0].pos = runtime->physics->pos;
    runtime->physics->physicsRoot.objectID = 0;
    runtime->physics->physicsRoot.pParent = &scene->sceneRoot;
    runtime->player->playerRoot.objectID = 0;
    runtime->player->playerRoot.flags &=
        ~UINT32_C(0x20);
    runtime->player->pFlags &=
        ~UINT32_C(0x00040202);
    gaPlayerData[0].pFlags &=
        ~UINT32_C(0x00040202);
    gaPlayerData[1].pFlags &=
        ~UINT32_C(0x00040202);
    scene->pPlayer = &runtime->player->playerRoot;
    GameStruct.GameState &= ~UINT32_C(0x00000800);
    if (gpWorld != NULL &&
        gpWorld->currentDolly >= 0 &&
        gpWorld->currentDolly < 256) {
        gpWorld->aDolly[gpWorld->currentDolly].flags &=
            ~UINT32_C(0x400);
    }
    gGlobalTimer = UINT32_C(0x2200);
    gSCENE_READY = 1;
    playeronscreen[0] = 1;
}

static void pc_print_screen_draw_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;

    if (runtime == NULL) {
        return;
    }
    for (draw_index = 0;
         draw_index < runtime->screenDrawCount;
         ++draw_index) {
        const JPBGameRuntimeScreenDraw *draw =
            &runtime->screenDraws[draw_index];
        const char *filename =
            draw->texture != NULL && draw->texture->filename[0] != '\0'
                ? draw->texture->filename
                : "<none>";
        const char *hud_owner = "other";

        if (draw->isPlayerHudTile) {
            hud_owner = "player-hud-tile";
        } else if (draw->texture == NULL &&
             !draw->hasSource &&
             ((draw->color.r == 0x10 &&
               draw->color.g == 0xfc &&
               draw->color.b == 0x10) ||
              (draw->color.r == 0x00 &&
               draw->color.g == 0x00 &&
               draw->color.b == 0xff))) {
            hud_owner = "meter-bar";
        } else if (pc_screen_draw_is_damage_tracker(draw)) {
            hud_owner = "damage-tracker";
        } else if (pc_screen_draw_is_kadu_race_bar(draw)) {
            hud_owner = "kadu-race-bar";
        } else if (pc_screen_draw_is_enemy_radar(draw)) {
            hud_owner = "enemy-radar";
        } else if (strstr(filename, "a_meter_main") != NULL) {
            hud_owner = "score-panel";
        } else if (strstr(filename, "a_meter_bars") != NULL) {
            hud_owner = "meter-bar";
        } else if (strstr(filename, "a_detonator") != NULL ||
                   strstr(filename, "a_bolt") != NULL ||
                   strstr(filename, "a_battery") != NULL ||
                   strstr(filename, "a_shield") != NULL) {
            hud_owner = "item-panel";
        } else if (strstr(filename, "a_credit") != NULL ||
                   strstr(filename, "a_lives") != NULL) {
            hud_owner = "continue-credit";
        } else if (strstr(filename, "a_pilot") != NULL ||
                   strstr(filename, "a_maiden") != NULL) {
            hud_owner = "rescue-counter";
        }

        printf(
            "screen_draw[%zu]=(owner=%s,file=%s,dst=%d/%d/%d/%d,"
            "src=%s:%d/%d/%d/%d,material=%dx%d,color=%u/%u/%u/%u,"
            "layer=%.3f,hud=%d)\n",
            draw_index,
            hud_owner,
            filename,
            draw->destination.left,
            draw->destination.top,
            draw->destination.right,
            draw->destination.bottom,
            draw->hasSource ? "yes" : "no",
            draw->source.left,
            draw->source.top,
            draw->source.right,
            draw->source.bottom,
            draw->textureWidth,
            draw->textureHeight,
            (unsigned)draw->color.r,
            (unsigned)draw->color.g,
            (unsigned)draw->color.b,
            (unsigned)draw->color.cd,
            draw->layerDepth,
            draw->isPlayerHudTile);
    }
}

static void pc_print_screen_poly_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;
    size_t captured_count;

    if (runtime == NULL) {
        return;
    }
    captured_count = runtime->screenPolyDrawCount;
    if (captured_count > runtime->screenPolyCapacity) {
        captured_count = runtime->screenPolyCapacity;
    }
    for (draw_index = 0; draw_index < captured_count; ++draw_index) {
        const JPBGameRuntimeScreenPolyDraw *draw =
            &runtime->screenPolyDraws[draw_index];
        const char *filename =
            draw->texture != NULL && draw->texture->filename[0] != '\0'
                ? draw->texture->filename
                : "<none>";
        const JPBSoftwareTexture *software_texture =
            draw->texture != NULL
                ? (const JPBSoftwareTexture *)draw->texture->texture
                : NULL;
        int material_type = software_texture != NULL
            ? software_texture->materialType
            : -1;
        uint32_t material_flags = draw->texture != NULL
            ? draw->texture->flags
            : UINT32_MAX;
        int sampler_type = draw->texture != NULL
            ? (int)draw->texture->samplerType
            : -1;
        const char *hud_owner = "other";
        int vertex_index;

        if (pc_screen_poly_is_offscreen_arrow(draw)) {
            hud_owner = "offscreen-arrow";
        }

        printf(
            "screen_poly[%zu]=(owner=%s,file=%s,vertices=%d,"
            "no_scale=%d,dropped=%zu,type=%d,flags=%u,sampler=%d",
            draw_index,
            hud_owner,
            filename,
            draw->vertexCount,
            draw->noScale,
            runtime->screenPolyDroppedCount,
            material_type,
            (unsigned)material_flags,
            sampler_type);
        for (vertex_index = 0;
             vertex_index < draw->vertexCount &&
             vertex_index < JPB_SCREEN_POLY_VERTEX_CAPACITY;
             ++vertex_index) {
            printf(
                ",v%d=%.1f/%.1f/%.4f/%08x/%.3f/%.3f",
                vertex_index,
                draw->vertices[vertex_index].x,
                draw->vertices[vertex_index].y,
                draw->vertices[vertex_index].z,
                (unsigned)draw->vertices[vertex_index].argb,
                draw->vertices[vertex_index].tu,
                draw->vertices[vertex_index].tv);
        }
        printf(")\n");
    }
}

static void pc_print_text_draw_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;

    if (runtime == NULL) {
        return;
    }
    for (draw_index = 0;
         draw_index < runtime->textDrawCount;
         ++draw_index) {
        const JPBGameRuntimeTextDraw *draw =
            &runtime->textDraws[draw_index];
        char text[JPB_GAME_RUNTIME_TEXT_CAPACITY * 4];
        size_t output_index = 0;
        size_t input_index;

        for (input_index = 0;
             input_index < JPB_GAME_RUNTIME_TEXT_CAPACITY &&
             draw->text[input_index] != L'\0' &&
             output_index + 2 < sizeof(text);
             ++input_index) {
            uint16_t ch = draw->text[input_index];

            if (ch == L'\n') {
                text[output_index++] = '\\';
                text[output_index++] = 'n';
            } else if (ch >= 32 && ch < 127) {
                text[output_index++] = (char)ch;
            } else {
                text[output_index++] = '?';
            }
        }
        text[output_index] = '\0';
        printf(
            "text_draw[%zu]=(text=\"%s\",x=%d,y=%d,scale=%.3f,"
            "mode=%d,tint=%d,alpha=%d,style=%d,pixels=%zu,"
            "clip=%d:%d/%d/%d/%d)\n",
            draw_index,
            text,
            draw->x,
            draw->y,
            draw->scale,
            draw->mode,
            draw->tint,
            draw->alpha,
            draw->fontStyle,
            draw->compositePixels,
            draw->clipEnabled,
            draw->clipLeft,
            draw->clipTop,
            draw->clipRight,
            draw->clipBottom);
    }
}

static void pc_print_psx_texture_draw_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;

    if (runtime == NULL) {
        return;
    }
    for (draw_index = 0;
         draw_index < runtime->psxTextureDrawCount;
         ++draw_index) {
        const JPBGameRuntimePsxTextureDraw *draw =
            &runtime->psxTextureDraws[draw_index];

        printf(
            "psx_texture_draw[%zu]=(texture=0x%x,x=%.1f,y=%.1f,"
            "size=%.1f/%.1f,alpha=%u,rgb=%d/%d/%d)\n",
            draw_index,
            draw->texture,
            draw->x,
            draw->y,
            draw->width,
            draw->height,
            draw->transparency,
            draw->red,
            draw->green,
            draw->blue);
    }
}

static void pc_print_draw3d_text_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;

    if (runtime == NULL) {
        return;
    }
    for (draw_index = 0;
         draw_index < runtime->draw3dTextDrawCount;
         ++draw_index) {
        const JPBGameRuntimeDraw3dText *draw =
            &runtime->draw3dTextDraws[draw_index];
        char text[JPB_GAME_RUNTIME_DRAW3D_TEXT_BYTES * 2];
        size_t output_index = 0;
        size_t input_index;

        for (input_index = 0;
             input_index < sizeof(draw->text) &&
             draw->text[input_index] != '\0' &&
             output_index + 2 < sizeof(text);
             ++input_index) {
            char ch = draw->text[input_index];

            if (ch == '\n') {
                text[output_index++] = '\\';
                text[output_index++] = 'n';
            } else if ((unsigned char)ch >= 32 &&
                       (unsigned char)ch < 127) {
                text[output_index++] = ch;
            } else {
                text[output_index++] = '?';
            }
        }
        text[output_index] = '\0';
        printf(
            "draw3d_text[%zu]=(text=\"%s\",x=%.1f,y=%.1f,z=%.1f,"
            "scale=%.3f,color=%08x)\n",
            draw_index,
            text,
            draw->x,
            draw->y,
            draw->z,
            draw->scale,
            (unsigned)draw->color);
    }
}

static void pc_print_sprite_display_trace(
    const JPBGameRuntime *runtime)
{
    size_t draw_index;

    if (runtime == NULL) {
        return;
    }
    for (draw_index = 0;
         draw_index < runtime->spriteDisplayDrawCount;
         ++draw_index) {
        const JPBGameRuntimeSpriteDisplay *draw =
            &runtime->spriteDisplayDraws[draw_index];
        const char *filename =
            draw->material != NULL && draw->material->filename[0] != '\0'
                ? draw->material->filename
                : "<none>";
        const char *hud_owner = "other";

        if (strstr(filename, "a_meter_main") != NULL) {
            hud_owner = "score-panel";
        } else if (strstr(filename, "a_detonator") != NULL ||
                   strstr(filename, "a_bolt") != NULL ||
                   strstr(filename, "a_battery") != NULL ||
                   strstr(filename, "a_shield") != NULL) {
            hud_owner = "item-panel";
        } else if (strstr(filename, "a_credit") != NULL ||
                   strstr(filename, "a_lives") != NULL) {
            hud_owner = "continue-credit";
        } else if (strstr(filename, "a_pilot") != NULL ||
                   strstr(filename, "a_maiden") != NULL) {
            hud_owner = "rescue-counter";
        }

        printf(
            "sprite_display[%zu]=(owner=%s,type=%d,file=%s,x=%d,y=%d,"
            "size=%d/%d,clut=%d,material=%dx%d)\n",
            draw_index,
            hud_owner,
            draw->type,
            filename,
            draw->x,
            draw->y,
            draw->width,
            draw->height,
            draw->clut,
            draw->textureWidth,
            draw->textureHeight);
    }
}

static int pc_write_ppm(
    const char *path, const JPBSoftwareFramebuffer *framebuffer)
{
    FILE *output = fopen(path, "wb");
    uint8_t *row_bytes;
    int y;

    if (output == NULL) {
        return 0;
    }
    row_bytes = (uint8_t *)malloc((size_t)framebuffer->width * 3);
    if (row_bytes == NULL) {
        fclose(output);
        return 0;
    }
    fprintf(
        output,
        "P6\n%d %d\n255\n",
        framebuffer->width,
        framebuffer->height);
    for (y = 0; y < framebuffer->height; ++y) {
        const uint32_t *source =
            framebuffer->pixels +
            (size_t)y * (size_t)framebuffer->stridePixels;
        int x;

        for (x = 0; x < framebuffer->width; ++x) {
            row_bytes[x * 3] = (uint8_t)(source[x] >> 16);
            row_bytes[x * 3 + 1] = (uint8_t)(source[x] >> 8);
            row_bytes[x * 3 + 2] = (uint8_t)source[x];
        }
        if (fwrite(
                row_bytes,
                (size_t)framebuffer->width * 3,
                1,
                output) != 1) {
            free(row_bytes);
            fclose(output);
            return 0;
        }
    }
    free(row_bytes);
    return fclose(output) == 0;
}

#if defined(JPB_PC_HAS_UFBX)
static int pc_fbx_sidecar_path(
    const char *level_path,
    char *fbx_path,
    size_t capacity)
{
    const char *slash;
    const char *backslash;
    const char *dot;
    size_t stem_length;

    if (level_path == NULL || fbx_path == NULL || capacity == 0) {
        return 0;
    }
    slash = strrchr(level_path, '/');
    backslash = strrchr(level_path, '\\');
    dot = strrchr(level_path, '.');
    if (dot == NULL ||
        (slash != NULL && dot < slash) ||
        (backslash != NULL && dot < backslash)) {
        dot = level_path + strlen(level_path);
    }
    stem_length = (size_t)(dot - level_path);
    if (stem_length + sizeof(".fbx") > capacity) {
        return 0;
    }
    memcpy(fbx_path, level_path, stem_length);
    memcpy(fbx_path + stem_length, ".fbx", sizeof(".fbx"));
    (void)jpb_ModsResolvePath(fbx_path, fbx_path, capacity);
    return 1;
}

static int pc_attach_fbx_level(
    const char *mesh_path,
    JPBGameRuntime *runtime,
    JPBPcFbxLevel *fbx_level,
    int *fbx_level_loaded)
{
    char fbx_path[4096];
    char fbx_error[512];
    int level_index;

    if (mesh_path == NULL || runtime == NULL || fbx_level == NULL ||
        fbx_level_loaded == NULL) {
        return 0;
    }
    level_index = jpb_LevelIndexFromPath(mesh_path);
    if (*fbx_level_loaded &&
        fbx_level->mesh.levelIndex == level_index) {
        jpb_GameRuntimeSetLevelRenderMesh(runtime, &fbx_level->mesh);
        return 1;
    }
    if (*fbx_level_loaded) {
        jpb_PCFreeFbxLevel(fbx_level);
        memset(fbx_level, 0, sizeof(*fbx_level));
        *fbx_level_loaded = 0;
    }
    if (level_index == JPB_LEVEL_INDEX_NONE ||
        !pc_fbx_sidecar_path(
            mesh_path, fbx_path, sizeof(fbx_path)) ||
        GetFileAttributesA(fbx_path) == INVALID_FILE_ATTRIBUTES) {
        return 1;
    }
    if (!jpb_PCLoadFbxLevel(
            fbx_path,
            level_index,
            fbx_level,
            fbx_error,
            sizeof(fbx_error))) {
        fprintf(stderr, "live FBX level import failed: %s\n", fbx_error);
        jpb_PCLog("live FBX level import failed path=%s error=%s",
            fbx_path, fbx_error);
        return 0;
    }
    *fbx_level_loaded = 1;
    jpb_GameRuntimeSetLevelRenderMesh(runtime, &fbx_level->mesh);
    jpb_PCLog(
        "level_fbx=%s batches=%zu vertices=%zu triangles=%zu\n",
        fbx_path,
        fbx_level->mesh.batchCount,
        fbx_level->mesh.vertices,
        fbx_level->mesh.triangles);
    jpb_PCLog("FBX level attached path=%s triangles=%zu",
        fbx_path, fbx_level->mesh.triangles);
    return 1;
}
#endif

static int pc_parse_headless_buttons(
    const char *text, uint32_t *bits)
{
    const char *cursor = text;
    uint32_t parsed = 0;

    if (text == NULL || bits == NULL || *text == '\0') {
        return 0;
    }
    while (*cursor != '\0') {
        const char *end = cursor;
        size_t length;
        uint32_t button = 0;

        while (*end != '\0' && *end != '+' && *end != ',') {
            ++end;
        }
        length = (size_t)(end - cursor);
        if (length == 2 && strncmp(cursor, "up", length) == 0) {
            button = JPB_PAD_UP;
        } else if (
            length == 4 && strncmp(cursor, "left", length) == 0) {
            /* Matched ReadKeyboardInput emits RIGHT for physical left. */
            button = JPB_PAD_RIGHT;
        } else if (
            length == 4 && strncmp(cursor, "down", length) == 0) {
            button = JPB_PAD_DOWN;
        } else if (
            length == 5 && strncmp(cursor, "right", length) == 0) {
            /* Matched ReadKeyboardInput emits LEFT for physical right. */
            button = JPB_PAD_LEFT;
        } else if (
            length == 6 && strncmp(cursor, "attack", length) == 0) {
            button = JPB_PAD_COMBO_NORTH;
        } else if (
            length == 12 &&
            strncmp(cursor, "attack-north", length) == 0) {
            button = JPB_PAD_COMBO_NORTH;
        } else if (
            length == 12 &&
            strncmp(cursor, "attack-south", length) == 0) {
            button = JPB_PAD_COMBO_SOUTH;
        } else if (
            length == 11 &&
            strncmp(cursor, "attack-west", length) == 0) {
            button = JPB_PAD_COMBO_WEST;
        } else if (
            length == 5 && strncmp(cursor, "block", length) == 0) {
            button = JPB_PAD_BLOCK;
        } else if (
            length == 5 && strncmp(cursor, "force", length) == 0) {
            button = JPB_PAD_LEFT_TRIGGER;
        } else if (
            length == 4 && strncmp(cursor, "lock", length) == 0) {
            button = JPB_PAD_LOCK_ON;
        } else if (
            length == 4 && strncmp(cursor, "item", length) == 0) {
            button = JPB_PAD_ITEM;
        } else if (
            length == 4 && strncmp(cursor, "jump", length) == 0) {
            button = JPB_PAD_JUMP;
        } else if (
            length == 6 && strncmp(cursor, "select", length) == 0) {
            button = JPB_PAD_COMBO_SOUTH;
        } else if (
            length == 5 && strncmp(cursor, "start", length) == 0) {
            button = JPB_PAD_START;
        } else if (
            length == 4 && strncmp(cursor, "back", length) == 0) {
            button = JPB_PAD_JUMP;
        } else if (
            length != 4 || strncmp(cursor, "none", length) != 0) {
            return 0;
        }
        parsed |= button;
        if (*end == '\0') {
            break;
        }
        cursor = end + 1;
        if (*cursor == '\0') {
            return 0;
        }
    }
    *bits = parsed;
    return 1;
}

static int pc_parse_i16(const char *text, int16_t *value)
{
    char *end = NULL;
    long parsed;

    if (text == NULL || value == NULL || *text == '\0') {
        return 0;
    }
    parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0' ||
        parsed < INT16_MIN || parsed > INT16_MAX) {
        return 0;
    }
    *value = (int16_t)parsed;
    return 1;
}

static const char *pc_control_scheme_name(int scheme)
{
    if (scheme == 0) {
        return "classic";
    }
    if (scheme == 1) {
        return "modern";
    }
    return "unknown";
}

static int pc_parse_control_scheme_override(
    const char *player_text,
    const char *scheme_text,
    int *player_index,
    int *scheme)
{
    int parsed_player;
    int parsed_scheme;

    if (player_text == NULL || scheme_text == NULL ||
        player_index == NULL || scheme == NULL) {
        return 0;
    }
    if (strcmp(player_text, "p1") == 0 ||
        strcmp(player_text, "player1") == 0) {
        parsed_player = 0;
    } else if (strcmp(player_text, "p2") == 0 ||
               strcmp(player_text, "player2") == 0) {
        parsed_player = 1;
    } else {
        return 0;
    }
    if (strcmp(scheme_text, "classic") == 0) {
        parsed_scheme = 0;
    } else if (strcmp(scheme_text, "modern") == 0) {
        parsed_scheme = 1;
    } else {
        return 0;
    }
    *player_index = parsed_player;
    *scheme = parsed_scheme;
    return 1;
}

static void pc_apply_control_scheme_overrides(const PcInput *input)
{
    int player_index;

    if (input == NULL) {
        return;
    }
    for (player_index = 0; player_index < 2; ++player_index) {
        int scheme = input->controllerConfigOverride[player_index];

        if (scheme < 0) {
            continue;
        }
        OptionStruct.ControllerConfig[player_index] = (uint8_t)scheme;
        jpb_PCLog(
            "control scheme override player=%d scheme=%s",
            player_index + 1,
            pc_control_scheme_name(scheme));
    }
}

static int pc_parse_headless_xinput_buttons(
    const char *text, JPBPCXInputGamepad *gamepad)
{
    const char *cursor = text;

    if (text == NULL || gamepad == NULL || *text == '\0') {
        return 0;
    }
    memset(gamepad, 0, sizeof(*gamepad));
    while (*cursor != '\0') {
        const char *end = cursor;
        size_t length;
        uint16_t button = 0;

        while (*end != '\0' && *end != '+' && *end != ',') {
            ++end;
        }
        length = (size_t)(end - cursor);
        if (length == 2 && strncmp(cursor, "up", length) == 0) {
            button = JPB_PC_XINPUT_DPAD_UP;
        } else if (
            length == 4 && strncmp(cursor, "down", length) == 0) {
            button = JPB_PC_XINPUT_DPAD_DOWN;
        } else if (
            length == 4 && strncmp(cursor, "left", length) == 0) {
            button = JPB_PC_XINPUT_DPAD_LEFT;
        } else if (
            length == 5 && strncmp(cursor, "right", length) == 0) {
            button = JPB_PC_XINPUT_DPAD_RIGHT;
        } else if (length == 1 && *cursor == 'a') {
            button = JPB_PC_XINPUT_A;
        } else if (length == 1 && *cursor == 'b') {
            button = JPB_PC_XINPUT_B;
        } else if (length == 1 && *cursor == 'x') {
            button = JPB_PC_XINPUT_X;
        } else if (length == 1 && *cursor == 'y') {
            button = JPB_PC_XINPUT_Y;
        } else if (length == 2 && strncmp(cursor, "lb", length) == 0) {
            button = JPB_PC_XINPUT_LEFT_SHOULDER;
        } else if (length == 2 && strncmp(cursor, "rb", length) == 0) {
            button = JPB_PC_XINPUT_RIGHT_SHOULDER;
        } else if (
            length == 4 && strncmp(cursor, "back", length) == 0) {
            button = JPB_PC_XINPUT_BACK;
        } else if (
            length == 5 && strncmp(cursor, "start", length) == 0) {
            button = JPB_PC_XINPUT_START;
        } else if (length == 2 && strncmp(cursor, "lt", length) == 0) {
            gamepad->leftTrigger = UINT8_MAX;
        } else if (length == 2 && strncmp(cursor, "rt", length) == 0) {
            gamepad->rightTrigger = UINT8_MAX;
        } else if (
            length != 4 || strncmp(cursor, "none", length) != 0) {
            return 0;
        }
        gamepad->buttons |= button;
        if (*end == '\0') {
            break;
        }
        cursor = end + 1;
        if (*cursor == '\0') {
            return 0;
        }
    }
    return 1;
}

static int pc_parse_headless_keyboard(
    const char *text, JPBPCGameplayKeyboardState *keyboard)
{
    const char *cursor = text;

    if (text == NULL || keyboard == NULL || *text == '\0') {
        return 0;
    }
    memset(keyboard, 0, sizeof(*keyboard));
    while (*cursor != '\0') {
        const char *end = cursor;
        size_t length;

        while (*end != '\0' && *end != '+' && *end != ',') {
            ++end;
        }
        length = (size_t)(end - cursor);
        if (length == 1 && *cursor == 'w') {
            keyboard->moveUp = 1;
        } else if (length == 1 && *cursor == 'a') {
            keyboard->moveLeft = 1;
        } else if (length == 1 && *cursor == 's') {
            keyboard->moveDown = 1;
        } else if (length == 1 && *cursor == 'd') {
            keyboard->moveRight = 1;
        } else if (
            length == 5 && strncmp(cursor, "lctrl", length) == 0) {
            keyboard->walkModifier = 1;
        } else if (length == 1 && *cursor == 't') {
            keyboard->zoomIn = 1;
        } else if (length == 1 && *cursor == 'j') {
            keyboard->comboSouth = 1;
        } else if (length == 1 && *cursor == 'k') {
            keyboard->comboWest = 1;
        } else if (length == 1 && *cursor == 'l') {
            keyboard->comboNorth = 1;
        } else if (length == 1 && *cursor == 'h') {
            keyboard->lockOn = 1;
        } else if (length == 1 && *cursor == 'u') {
            keyboard->jumpBlockChord = 1;
        } else if (length == 1 && *cursor == 'i') {
            keyboard->northBlockChord = 1;
        } else if (length == 1 && *cursor == 'o') {
            keyboard->southBlockChord = 1;
        } else if (length == 1 && *cursor == 'y') {
            keyboard->westBlockChord = 1;
        } else if (
            length == 5 && strncmp(cursor, "shift", length) == 0) {
            keyboard->block = 1;
        } else if (
            length == 5 && strncmp(cursor, "space", length) == 0) {
            keyboard->space = 1;
        } else if (
            length == 5 && strncmp(cursor, "enter", length) == 0) {
            keyboard->enter = 1;
        } else if (
            length == 6 && strncmp(cursor, "escape", length) == 0) {
            keyboard->escape = 1;
        } else if (
            length != 4 || strncmp(cursor, "none", length) != 0) {
            return 0;
        }
        if (*end == '\0') {
            break;
        }
        cursor = end + 1;
        if (*cursor == '\0') {
            return 0;
        }
    }
    return 1;
}

static void pc_select_headless_phase(
    PcInput *input, int active_frame)
{
    int phase;
    int cycle_frames = 0;

    input->headlessPhaseBits = 0;
    input->headlessPhasePlayerTwoBits = 0;
    input->headlessPhaseIndependentPlayers = 0;
    memset(
        &input->headlessPhaseKeyboard,
        0,
        sizeof(input->headlessPhaseKeyboard));
    input->headlessPhaseKeyboardMask = 0;
    memset(
        input->headlessPhaseGamepads,
        0,
        sizeof(input->headlessPhaseGamepads));
    input->headlessPhaseXInputMask = 0;
    if (active_frame < 0) {
        return;
    }
    if (input->cycleInputPhases) {
        for (phase = 0; phase < input->phaseCount; ++phase) {
            if (input->phases[phase].frames > INT_MAX - cycle_frames) {
                cycle_frames = 0;
                break;
            }
            cycle_frames += input->phases[phase].frames;
        }
        if (cycle_frames > 0) {
            active_frame %= cycle_frames;
        }
    }
    for (phase = 0; phase < input->phaseCount; ++phase) {
        if (active_frame < input->phases[phase].frames) {
            input->headlessPhaseBits =
                input->phases[phase].bits;
            input->headlessPhasePlayerTwoBits =
                input->phases[phase].playerTwoBits;
            input->headlessPhaseIndependentPlayers =
                input->phases[phase].independentPlayers;
            input->headlessPhaseKeyboard =
                input->phases[phase].keyboard;
            input->headlessPhaseKeyboardMask =
                input->phases[phase].keyboardMask;
            memcpy(
                input->headlessPhaseGamepads,
                input->phases[phase].gamepads,
                sizeof(input->headlessPhaseGamepads));
            input->headlessPhaseXInputMask =
                input->phases[phase].xinputMask;
            return;
        }
        active_frame -= input->phases[phase].frames;
    }
}

static int pc_angle_delta_abs(int first, int second)
{
    int delta = (first - second) & 0xfff;

    if (delta > 0x7ff) {
        delta -= 0x1000;
    }
    return delta < 0 ? -delta : delta;
}

static int pc_fed_navigation_waypoint(
    const JPBGameRuntime *runtime,
    const FVECTOR *target,
    int active_frame,
    FVECTOR *waypoint,
    int *path_nodes,
    int *reached_target);

static uint32_t pc_fed_traversal_direction(int desired_facing)
{
    struct DirectionCandidate {
        uint32_t bits;
        int facing;
    };
    const int camera_angle = mCameraAngleDest;
    const struct DirectionCandidate candidates[] = {
        {JPB_PAD_UP, 0x800 - camera_angle},
        {JPB_PAD_UP | JPB_PAD_LEFT, 0x600 - camera_angle},
        {JPB_PAD_LEFT, 0x400 - camera_angle},
        {JPB_PAD_DOWN | JPB_PAD_LEFT, 0x200 - camera_angle},
        {JPB_PAD_DOWN, -camera_angle},
        {JPB_PAD_DOWN | JPB_PAD_RIGHT, 0xe00 - camera_angle},
        {JPB_PAD_RIGHT, 0xc00 - camera_angle},
        {JPB_PAD_UP | JPB_PAD_RIGHT, 0xa00 - camera_angle}
    };
    size_t best = 0;
    int best_delta = INT_MAX;
    size_t index;

    for (index = 0;
         index < sizeof(candidates) / sizeof(candidates[0]);
         ++index) {
        int delta = pc_angle_delta_abs(
            desired_facing, candidates[index].facing);

        if (delta < best_delta) {
            best = index;
            best_delta = delta;
        }
    }
    return candidates[best].bits;
}

static int pc_fed_traversal_target(
    const PcInput *input,
    const JPBGameRuntime *runtime,
    FVECTOR *target,
    int *target_enemy,
    int *target_placement)
{
    enum {
        FED_TRAVERSAL_BLOCKING_ENEMY_RANGE = 1280,
        FED_TRAVERSAL_TARGET_GATE_RANGE = 1536
    };
    const FVECTOR *player_position;
    FVECTOR placement_target = {0.0f, 0.0f, 0.0f};
    FVECTOR enemy_target = {0.0f, 0.0f, 0.0f};
    float best_placement_distance_squared = FLT_MAX;
    float best_enemy_distance_squared = FLT_MAX;
    int placement_index = -1;
    int enemy_index = -1;
    int index;

    if (runtime == NULL || runtime->physics == NULL ||
        target == NULL || target_enemy == NULL ||
        target_placement == NULL) {
        return 0;
    }
    player_position = &runtime->physics->pos;
    *target_enemy = -1;
    *target_placement = -1;

    if (input != NULL && input->fedTraversalTargetPlacement >= 0) {
        const int requested = input->fedTraversalTargetPlacement;
        const wsl_BAP_PLACEMENT *placement;

        if (runtime->world == NULL || runtime->world->apEnemy == NULL ||
            requested >= runtime->world->nEnemy) {
            return 0;
        }
        placement = runtime->world->apEnemy[requested];
        if (placement == NULL) {
            return 0;
        }
        if (!input->fedProjectileSoakHarness) {
            for (index = 0; index < 20; ++index) {
                wsl_ENEMY *enemy = &aEnemyListNodes[index];
                VECTOR *position;
                float delta_x;
                float delta_z;
                float trigger_delta_x;
                float trigger_delta_z;
                float distance_squared;

                if (enemy->active == 0 || enemy->ownerType != 2 ||
                    enemy->pPlayer == NULL ||
                    game_gGetEnergy(enemy->pPlayer->playernum) <= 0) {
                    continue;
                }
                position = physics_gGetPosition(
                    &enemy->pPlayer->playerRoot);
                if (position == NULL) {
                    continue;
                }
                delta_x = (float)position->vx - player_position->vx;
                delta_z = (float)position->vz - player_position->vz;
                trigger_delta_x =
                    (float)position->vx - (float)placement->loc.vx;
                trigger_delta_z =
                    (float)position->vz - (float)placement->loc.vz;
                if (trigger_delta_x * trigger_delta_x +
                        trigger_delta_z * trigger_delta_z >
                    (float)(FED_TRAVERSAL_TARGET_GATE_RANGE *
                            FED_TRAVERSAL_TARGET_GATE_RANGE)) {
                    continue;
                }
                distance_squared = delta_x * delta_x + delta_z * delta_z;
                if (distance_squared < best_enemy_distance_squared) {
                    best_enemy_distance_squared = distance_squared;
                    enemy_target.vx = (float)position->vx;
                    enemy_target.vy = (float)position->vy;
                    enemy_target.vz = (float)position->vz;
                    enemy_index = enemy->enemyID;
                }
            }
            if (enemy_index >= 0 &&
                best_enemy_distance_squared <=
                    (float)(FED_TRAVERSAL_BLOCKING_ENEMY_RANGE *
                            FED_TRAVERSAL_BLOCKING_ENEMY_RANGE)) {
                *target = enemy_target;
                *target_enemy = enemy_index;
                return 1;
            }
        }
        if (input->fedProjectileSoakHarness) {
            wsl_ENEMY *enemy = pc_enemy_for_placement(runtime, requested);
            VECTOR *position =
                enemy != NULL && enemy->pPlayer != NULL
                    ? physics_gGetPosition(&enemy->pPlayer->playerRoot)
                    : NULL;

            if (position != NULL) {
                target->vx = (float)position->vx;
                target->vy = (float)position->vy;
                target->vz = (float)position->vz;
            } else {
                target->vx = (float)placement->loc.vx;
                target->vy = (float)placement->loc.vy;
                target->vz = (float)placement->loc.vz;
            }
        } else {
            target->vx = (float)placement->loc.vx;
            target->vy = (float)placement->loc.vy;
            target->vz = (float)placement->loc.vz;
        }
        *target_placement = requested;
        return 1;
    }

    /*
     * Camera traversal needs forward route coverage, so visit unopened
     * authored placements before settling into combat with an activated
     * actor. This remains explicit control-harness input only.
     */
    if (runtime->world != NULL && runtime->world->apEnemy != NULL) {
        for (index = 0; index < runtime->world->nEnemy; ++index) {
            const wsl_BAP_PLACEMENT *placement =
                runtime->world->apEnemy[index];
            float delta_x;
            float delta_z;
            float distance_squared;

            if (placement == NULL || placement->status != 0 ||
                placement->aiDf.ownerType != 2 ||
                placement->actorNum == 7) {
                continue;
            }
            delta_x = (float)placement->loc.vx - player_position->vx;
            delta_z = (float)placement->loc.vz - player_position->vz;
            distance_squared = delta_x * delta_x + delta_z * delta_z;
            if (distance_squared < best_placement_distance_squared) {
                best_placement_distance_squared = distance_squared;
                placement_target.vx = (float)placement->loc.vx;
                placement_target.vy = (float)placement->loc.vy;
                placement_target.vz = (float)placement->loc.vz;
                placement_index = index;
            }
        }
    }

    for (index = 0; index < 20; ++index) {
        wsl_ENEMY *enemy = &aEnemyListNodes[index];
        VECTOR *position;
        int energy;
        float delta_x;
        float delta_z;
        float distance_squared;

        if (enemy->active == 0 || enemy->ownerType != 2 ||
            enemy->pPlayer == NULL ||
            enemy->pPlayer == runtime->player) {
            continue;
        }
        energy = game_gGetEnergy(enemy->pPlayer->playernum);
        if (energy <= 0) {
            continue;
        }
        if ((enemy->pPlayer->pFlags & UINT32_C(0x80)) != 0 ||
            game_gGetMaxEnergy(enemy->pPlayer->playernum) <= 0) {
            continue;
        }
        position = physics_gGetPosition(
            &enemy->pPlayer->playerRoot);
        if (position == NULL) {
            continue;
        }
        delta_x = (float)position->vx - player_position->vx;
        delta_z = (float)position->vz - player_position->vz;
        distance_squared = delta_x * delta_x + delta_z * delta_z;
        if (distance_squared < best_enemy_distance_squared) {
            best_enemy_distance_squared = distance_squared;
            enemy_target.vx = (float)position->vx;
            enemy_target.vy = (float)position->vy;
            enemy_target.vz = (float)position->vz;
            enemy_index = enemy->enemyID;
        }
    }

    if (enemy_index >= 0 &&
        (placement_index < 0 ||
         best_enemy_distance_squared <=
             (float)(FED_TRAVERSAL_BLOCKING_ENEMY_RANGE *
                     FED_TRAVERSAL_BLOCKING_ENEMY_RANGE))) {
        *target = enemy_target;
        *target_enemy = enemy_index;
        return 1;
    }
    if (placement_index >= 0) {
        *target = placement_target;
        *target_placement = placement_index;
        return 1;
    }
    if (enemy_index >= 0) {
        *target = enemy_target;
        *target_enemy = enemy_index;
        return 1;
    }

    return 0;
}

static void pc_report_fed_first_door_gate(
    const PcInput *input,
    const JPBGameRuntime *runtime,
    int active_frame)
{
    enum {
        FED_FIRST_DOOR_CONTROLLER_PLACEMENT = 123,
        FED_FIRST_DOOR_TRIGGER_PLACEMENT = 157,
        FED_FIRST_DOOR_OWNER_CLEAR_RANGE = 1536
    };
    const wsl_BAP_PLACEMENT *trigger_placement;
    wsl_ENEMY *trigger;
    const wsl_BAP_PLACEMENT *door_placement;
    wsl_ENEMY *door;
    JPBGameRuntimeEnemyPlacementState door_state;
    physicsObject *door_physics = NULL;
    modelObject *door_model = NULL;
    _solid *door_solid = NULL;
    _svector door_solid_min = {0, 0, 0, 0};
    _svector door_solid_max = {0, 0, 0, 0};
    int door_solid_vertices = 0;
    int door_state_valid;
    int player_range = 0x1fffe;
    int owner_range = 0x1fffe;
    int nearest_owner_placement = -1;
    int nearest_owner_energy = -1;
    int nearest_owner_active = 0;
    int nearest_owner_exit = 0;
    int nearest_owner_status = -1;
    uint32_t nearest_owner_flags = 0;
    int owners_inside_gate = 0;
    int enemy_index;
    char report[1400];

    if (input == NULL || !input->fedTraversalHarness ||
        runtime == NULL || runtime->world == NULL ||
        runtime->world->apEnemy == NULL || active_frame < 0 ||
        (active_frame >= 10 && active_frame % 30 != 0) ||
        runtime->world->nEnemy <= FED_FIRST_DOOR_TRIGGER_PLACEMENT) {
        return;
    }
    trigger_placement = runtime->world->apEnemy[
        FED_FIRST_DOOR_TRIGGER_PLACEMENT];
    trigger = pc_enemy_for_placement(
        runtime, FED_FIRST_DOOR_TRIGGER_PLACEMENT);
    door_placement = runtime->world->apEnemy[
        FED_FIRST_DOOR_CONTROLLER_PLACEMENT];
    door = pc_enemy_for_placement(
        runtime, FED_FIRST_DOOR_CONTROLLER_PLACEMENT);
    memset(&door_state, 0, sizeof(door_state));
    door_state_valid = jpb_GameRuntimeGetEnemyPlacementState(
        runtime,
        FED_FIRST_DOOR_CONTROLLER_PLACEMENT,
        &door_state);
    if (door != NULL && door->pPlayer != NULL &&
        door->pPlayer->playerRoot.pParent != NULL) {
        sceneObject *door_scene;

        door_scene = (sceneObject *)door->pPlayer->playerRoot.pParent;
        door_physics = (physicsObject *)door_scene->pPhysics;
        door_model = (modelObject *)door_scene->pModel;
    } else if (door_state_valid && door_state.objectId >= 0 &&
               door_state.objectId < 20) {
        sceneObject *door_scene;

        door_physics = &maPhysicsData[door_state.objectId];
        door_solid = door_physics->solid;
        door_scene = (sceneObject *)door_physics->physicsRoot.pParent;
        if (door_scene != NULL) {
            door_model = (modelObject *)door_scene->pModel;
        }
    }
    if (door_physics != NULL) {
        door_solid = door_physics->solid;
    }
    if (door_solid != NULL && door_solid->geometry != NULL &&
        door_solid->coords != NULL) {
        int vertex_index;

        door_solid_vertices = door_solid->geometry->numVerts * 3;
        if (door_solid_vertices > 0) {
            door_solid_min = door_solid->coords[0];
            door_solid_max = door_solid->coords[0];
        }
        for (vertex_index = 1;
             vertex_index < door_solid_vertices;
             ++vertex_index) {
            const _svector *vertex = &door_solid->coords[vertex_index];

            if (vertex->vx < door_solid_min.vx) door_solid_min.vx = vertex->vx;
            if (vertex->vy < door_solid_min.vy) door_solid_min.vy = vertex->vy;
            if (vertex->vz < door_solid_min.vz) door_solid_min.vz = vertex->vz;
            if (vertex->vx > door_solid_max.vx) door_solid_max.vx = vertex->vx;
            if (vertex->vy > door_solid_max.vy) door_solid_max.vy = vertex->vy;
            if (vertex->vz > door_solid_max.vz) door_solid_max.vz = vertex->vz;
        }
    }
    if (trigger != NULL && trigger->pPlayer != NULL) {
        if (runtime->player != NULL) {
            player_range = physics_gGetRange(
                &trigger->pPlayer->playerRoot,
                &runtime->player->playerRoot);
        }
        owner_range = physics_FindNearestEnemy(
            &trigger->pPlayer->playerRoot, 2);
        for (enemy_index = 0; enemy_index < 20; ++enemy_index) {
            wsl_ENEMY *enemy = &aEnemyListNodes[enemy_index];
            int range;
            int placement_index;

            if (enemy->active == 0 || enemy->ownerType != 2 ||
                enemy->pPlayer == NULL || enemy == trigger) {
                continue;
            }
            range = physics_gGetRange(
                &trigger->pPlayer->playerRoot,
                &enemy->pPlayer->playerRoot);
            if (range <= FED_FIRST_DOOR_OWNER_CLEAR_RANGE) {
                ++owners_inside_gate;
            }
            if (range != owner_range) {
                continue;
            }
            nearest_owner_energy = game_gGetEnergy(
                enemy->pPlayer->playernum);
            nearest_owner_active = enemy->active;
            nearest_owner_exit = enemy->exit_flag;
            nearest_owner_flags = enemy->pPlayer->pFlags;
            nearest_owner_status = enemy->pPlace != NULL
                ? enemy->pPlace->status
                : -1;
            for (placement_index = 0;
                 placement_index < runtime->world->nEnemy;
                 ++placement_index) {
                if (runtime->world->apEnemy[placement_index] ==
                    enemy->pPlace) {
                    nearest_owner_placement = placement_index;
                    break;
                }
            }
        }
    }
    (void)snprintf(
        report,
        sizeof(report),
        "FED first-door gate frame=%d status=%d active=%d "
        "global108=%u global110=%u global113=%u "
        "player_range=%d owner2_range=%d "
        "nearest_owner=%d/energy:%d/active:%d/exit:%d/status:%d/flags:%08x "
        "owners_inside_1536=%d "
        "door=status:%d/handle:%u/enemy:%d/active:%d/exit:%d/"
        "flags:%08x/force:%08x/observer:%d/object:%d/motion:%d/"
        "ai:%d/%d/%d/"
        "model:%08x/physics:%08x/"
        "solid:%d/solid_flags:%08x/node:%d/faces:%d/vertices:%d/"
        "bounds:%d,%d,%d:%d,%d,%d "
        "player=%.1f/%.1f/%.1f "
        "p0_absent=%d p1_absent=%d p0pos=%d/%d/%d p1pos=%d/%d/%d\n",
        active_frame,
        trigger_placement != NULL ? trigger_placement->status : -1,
        trigger != NULL,
        (unsigned)((abGlobalBits[108 >> 3] >> (108 & 7)) & 1U),
        (unsigned)((abGlobalBits[110 >> 3] >> (110 & 7)) & 1U),
        (unsigned)((abGlobalBits[113 >> 3] >> (113 & 7)) & 1U),
        player_range,
        owner_range,
        nearest_owner_placement,
        nearest_owner_energy,
        nearest_owner_active,
        nearest_owner_exit,
        nearest_owner_status,
        (unsigned)nearest_owner_flags,
        owners_inside_gate,
        door_placement != NULL ? door_placement->status : -1,
        door_placement != NULL ? door_placement->pLastEnemy : UINT32_MAX,
        door != NULL,
        door != NULL ? door->active : -1,
        door != NULL ? door->exit_flag : -1,
        door != NULL && door->pPlayer != NULL
            ? (unsigned)door->pPlayer->pFlags
            : 0U,
        door != NULL && door->pPlayer != NULL
            ? (unsigned)door->pPlayer->forceFlags
            : 0U,
        door_state_valid,
        door != NULL && door->pPlayer != NULL
            ? door->pPlayer->playerRoot.objectID
            : (door_state_valid ? door_state.objectId : -1),
        door != NULL && door->pPlayer != NULL
            ? door->pPlayer->currentMotion
            : (door_state_valid ? door_state.currentMotion : -1),
        door != NULL ? door->currAIMode
            : (door_state_valid ? door_state.currentAiMode : -1),
        door != NULL ? door->aiLocation
            : (door_state_valid ? door_state.aiLocation : -1),
        door != NULL && door->pAI != NULL && door->pAINode != NULL
            ? (int)(door->pAINode - door->pAI->aiNodes)
            : (door_state_valid ? door_state.aiNodeIndex : -1),
        door_model != NULL ? (unsigned)door_model->flags : 0U,
        door_physics != NULL ? (unsigned)door_physics->flags : 0U,
        door_solid != NULL,
        door_solid != NULL ? (unsigned)door_solid->flags : 0U,
        door_solid != NULL ? door_solid->node : -1,
        door_solid != NULL && door_solid->geometry != NULL
            ? door_solid->geometry->numFaces
            : -1,
        door_solid_vertices,
        (int)door_solid_min.vx,
        (int)door_solid_min.vy,
        (int)door_solid_min.vz,
        (int)door_solid_max.vx,
        (int)door_solid_max.vy,
        (int)door_solid_max.vz,
        runtime->physics != NULL ? runtime->physics->pos.vx : 0.0f,
        runtime->physics != NULL ? runtime->physics->pos.vy : 0.0f,
        runtime->physics != NULL ? runtime->physics->pos.vz : 0.0f,
        runtime->world->player0 != NULL
            ? obj_gCheckObjectFlag(
                  &runtime->world->player0->playerRoot,
                  0,
                  UINT32_C(0x20))
            : -1,
        runtime->world->player1 != NULL
            ? obj_gCheckObjectFlag(
                  &runtime->world->player1->playerRoot,
                  0,
                  UINT32_C(0x20))
            : -1,
        runtime->world->player0 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player0->playerRoot)->vx
            : 0,
        runtime->world->player0 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player0->playerRoot)->vy
            : 0,
        runtime->world->player0 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player0->playerRoot)->vz
            : 0,
        runtime->world->player1 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player1->playerRoot)->vx
            : 0,
        runtime->world->player1 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player1->playerRoot)->vy
            : 0,
        runtime->world->player1 != NULL
            ? physics_gGetPosition(
                  &runtime->world->player1->playerRoot)->vz
            : 0);
    puts(report);
    jpb_PCLog("%s", report);
}

static void pc_select_fed_traversal_input(
    PcInput *input, const JPBGameRuntime *runtime, int active_frame)
{
    enum {
        FED_PROJECTILE_SOAK_MIN_DISTANCE = 650,
        FED_PROJECTILE_SOAK_MAX_DISTANCE = 900
    };
    FVECTOR target;
    FVECTOR actual_target;
    FVECTOR direction;
    _svector rotation = {0, 0, 0, 0};
    float distance;
    float actual_distance;
    uint32_t bits = 0;
    int target_enemy;
    int target_placement;
    int navigation_path_nodes = 0;
    int navigation_reached_target = 0;

    if (input == NULL || !input->fedTraversalHarness) {
        return;
    }
    input->headlessBits = 0;
    if (active_frame < 0 || runtime == NULL || runtime->player == NULL ||
        runtime->physics == NULL || runtime->player->pEnemy != NULL) {
        return;
    }
    pc_report_fed_first_door_gate(input, runtime, active_frame);
    if (!pc_fed_traversal_target(
            input,
            runtime,
            &target,
            &target_enemy,
            &target_placement)) {
        return;
    }
    actual_target = target;
    {
        float actual_delta_x =
            actual_target.vx - runtime->physics->pos.vx;
        float actual_delta_z =
            actual_target.vz - runtime->physics->pos.vz;

        actual_distance = sqrtf(
            actual_delta_x * actual_delta_x +
            actual_delta_z * actual_delta_z);
    }
    if (target_enemy >= 0 || target_placement >= 0) {
        FVECTOR waypoint;

        if (pc_fed_navigation_waypoint(
                runtime,
                &target,
                active_frame,
                &waypoint,
                &navigation_path_nodes,
                &navigation_reached_target)) {
            target = waypoint;
        }
    }
    input->fedTraversalNavigationPathNodes = navigation_path_nodes;
    input->fedTraversalNavigationReachedTarget =
        navigation_reached_target;

    direction.vx = target.vx - runtime->physics->pos.vx;
    direction.vy = 0.0f;
    direction.vz = target.vz - runtime->physics->pos.vz;
    distance = sqrtf(
        direction.vx * direction.vx +
        direction.vz * direction.vz);
    (void)vec_RotFromNormalF(&rotation, &direction);

    if (input->fedProjectileSoakHarness) {
        if (actual_distance > FED_PROJECTILE_SOAK_MAX_DISTANCE) {
            bits |= pc_fed_traversal_direction(rotation.vy);
        } else if (actual_distance < FED_PROJECTILE_SOAK_MIN_DISTANCE) {
            rotation.vy = (int16_t)(rotation.vy + 0x800);
            bits |= pc_fed_traversal_direction(rotation.vy);
        }
    } else if (target_enemy < 0 || actual_distance > 160.0f ||
               navigation_path_nodes > 2) {
        bits |= pc_fed_traversal_direction(rotation.vy);
    }
    if (!input->fedProjectileSoakHarness &&
        target_enemy >= 0 && actual_distance <= 900.0f &&
        (navigation_path_nodes == 0 ||
         navigation_path_nodes <= 4)) {
        if (input->fedTraversalAttackCooldown <= 0) {
            static const uint32_t attacks[] = {
                JPB_PAD_COMBO_NORTH,
                JPB_PAD_COMBO_WEST,
                JPB_PAD_COMBO_SOUTH
            };

            bits |= attacks[
                ((unsigned)active_frame / 60U) %
                (sizeof(attacks) / sizeof(attacks[0]))];
            input->fedTraversalAttackCooldown = 36;
        } else {
            --input->fedTraversalAttackCooldown;
            bits |= JPB_PAD_BLOCK;
        }
    } else {
        input->fedTraversalAttackCooldown = 0;
    }
    if (target_enemy < 0 &&
        (!input->fedProjectileSoakHarness ||
         actual_distance > FED_PROJECTILE_SOAK_MAX_DISTANCE) &&
        (target.vy > runtime->physics->pos.vy + 64.0f ||
         (active_frame > 0 && active_frame % 180 == 0))) {
        bits |= JPB_PAD_JUMP;
    }
    input->headlessBits = bits;

    if (active_frame % 60 == 0) {
        jpb_PCLog(
            "FED traversal frame=%d target_enemy=%d "
            "target_placement=%d distance=%.1f/actual:%.1f bits=%08x "
            "nav=%d/reached:%d waypoint=%.1f/%.1f/%.1f "
            "player=%.1f/%.1f/%.1f dolly=%d",
            active_frame,
            target_enemy,
            target_placement,
            distance,
            actual_distance,
            (unsigned)bits,
            navigation_path_nodes,
            navigation_reached_target,
            target.vx,
            target.vy,
            target.vz,
            runtime->physics->pos.vx,
            runtime->physics->pos.vy,
            runtime->physics->pos.vz,
            runtime->world != NULL
                ? (int)runtime->world->currentDolly : -1);
        if (jpb_PCLogPath() == NULL || jpb_PCLogPath()[0] == '\0') {
            printf(
                "fed_traversal=(frame=%d,enemy=%d,placement=%d,"
                "distance=%.1f,actual=%.1f,bits=0x%08x,"
                "nav=%d,reached=%d,"
                "waypoint=%.1f/%.1f/%.1f,player=%.1f/%.1f/%.1f,"
                "dolly=%d)\n",
                active_frame,
                target_enemy,
                target_placement,
                distance,
                actual_distance,
                (unsigned)bits,
                navigation_path_nodes,
                navigation_reached_target,
                target.vx,
                target.vy,
                target.vz,
                runtime->physics->pos.vx,
                runtime->physics->pos.vy,
                runtime->physics->pos.vz,
                runtime->world != NULL
                    ? (int)runtime->world->currentDolly : -1);
        }
    }
}

static int pc_player_active_motion_index(
    const playerObject *player)
{
    Motion *motion;

    if (player == NULL || player->pMotion == NULL ||
        player->paMotions == NULL) {
        return -1;
    }
    motion = *player->pMotion;
    if (motion < player->paMotions ||
        motion >= player->paMotions + player->maxMotions) {
        return -1;
    }
    return (int)(motion - player->paMotions);
}

static const char *pc_player_active_motion_name(
    const playerObject *player, int motion_index)
{
    return player != NULL && player->paMotions != NULL &&
        motion_index >= 0 && motion_index < player->maxMotions
            ? player->paMotions[motion_index].name
            : "<invalid>";
}

static int pc_player_authored_attack_motion(
    const playerObject *player, uint32_t attack_bit)
{
    const char *input_name;
    int index;

    if (player == NULL || player->paCombos == NULL ||
        player->maxCombos <= 0) {
        return -1;
    }
    switch (attack_bit) {
    case JPB_PAD_COMBO_NORTH:
        input_name = "n";
        break;
    case JPB_PAD_COMBO_SOUTH:
        input_name = "s";
        break;
    case JPB_PAD_COMBO_WEST:
        input_name = "w";
        break;
    default:
        return -1;
    }
    for (index = 0; index < player->maxCombos; ++index) {
        const Combo *combo = &player->paCombos[index];

        /*
         * combo_InitComboData has already applied the retail 59-motion Jedi
         * offset encoded by CMB flag 0x04000000.  The one-character entries
         * are therefore the exact per-character base attacks selected by
         * combo_ReadCombo/combo_CheckCombo, not a shared Obi-Wan table.
         */
        if (combo->Len == 1 && strcmp(combo->String, input_name) == 0) {
            return (int)combo->Index;
        }
    }
    return -1;
}

static int pc_player_is_authored_combo_motion(
    const playerObject *player,
    int motion_index,
    uint32_t observed_attack_bits)
{
    int combo_index;

    if (player == NULL || player->paCombos == NULL ||
        player->maxCombos <= 0 || motion_index < 0) {
        return 0;
    }
    for (combo_index = 0;
         combo_index < player->maxCombos;
         ++combo_index) {
        const Combo *combo = &player->paCombos[combo_index];
        const char *input = combo->String;
        int saw_attack = 0;
        int uses_unobserved_attack = 0;

        if ((int)combo->Index != motion_index) {
            continue;
        }
        for (; *input != '\0'; ++input) {
            uint32_t required_bit = 0;

            if (*input == 'n') {
                required_bit = JPB_PAD_COMBO_NORTH;
            } else if (*input == 's') {
                required_bit = JPB_PAD_COMBO_SOUTH;
            } else if (*input == 'w') {
                required_bit = JPB_PAD_COMBO_WEST;
            }
            if (required_bit != 0) {
                saw_attack = 1;
                if ((observed_attack_bits & required_bit) == 0) {
                    uses_unobserved_attack = 1;
                    break;
                }
            }
        }
        if (saw_attack && !uses_unobserved_attack) {
            return 1;
        }
    }
    return 0;
}

static int pc_player_running_attack_motion(uint32_t attack_bit)
{
    switch (attack_bit) {
    case JPB_PAD_COMBO_SOUTH:
        return 92;
    case JPB_PAD_COMBO_WEST:
        return 93;
    case JPB_PAD_COMBO_NORTH:
        return 94;
    default:
        return -1;
    }
}

static void pc_player_combo_tally_summary(
    const playerObject *player,
    int *total,
    int *last_record)
{
    int record;

    *total = 0;
    *last_record = -1;
    if (player == NULL || player->playernum < 0 ||
        player->playernum >= 2) {
        return;
    }
    for (record = 0; record < 32; ++record) {
        int count = comboTally[player->playernum][record];

        if (count != 0) {
            *total += count;
            *last_record = record;
        }
    }
}

static void pc_player_animation_queue_summary(
    const playerObject *player,
    const animObject *animation,
    char *text,
    size_t capacity)
{
    const Node *node;
    int queued = 0;
    size_t length = 0;

    if (text == NULL || capacity == 0) {
        return;
    }
    text[0] = '\0';
    if (player == NULL || animation == NULL) {
        (void)snprintf(text, capacity, "<unavailable>");
        return;
    }
    node = animation->animList.head;
    while (node != NULL && queued < JPB_ANIM_QUEUE_NODE_CAPACITY) {
        const animListNode *sequence = (const animListNode *)node;
        const Motion *motion = sequence->pMotion;
        int motion_index = -1;
        const char *motion_name = "<invalid>";
        int written;

        if (motion != NULL && player->paMotions != NULL &&
            motion >= player->paMotions &&
            motion < player->paMotions + player->maxMotions) {
            motion_index = (int)(motion - player->paMotions);
            motion_name = motion->name;
        }
        written = snprintf(
            text + length,
            capacity - length,
            "%s%d[%.*s]",
            queued != 0 ? ">" : "",
            motion_index,
            JPB_MOTION_NAME_BYTES,
            motion_name);
        if (written < 0 || (size_t)written >= capacity - length) {
            text[capacity - 1] = '\0';
            return;
        }
        length += (size_t)written;
        node = node->next;
        ++queued;
    }
    if (queued == 0) {
        (void)snprintf(text, capacity, "<empty>");
    } else if (node != NULL && length + 4 < capacity) {
        (void)snprintf(text + length, capacity - length, ">...");
    }
}

static const char *pc_force_callback_name(
    JPBPlayerCallback callback)
{
    if (callback == NULL) {
        return "none";
    }
    if (callback == force_ShieldCallBack) {
        return "force_ShieldCallBack";
    }
    if (callback == force_MesmerizeCallBack) {
        return "force_MesmerizeCallBack";
    }
    if (callback == force_StarCallBack) {
        return "force_StarCallBack";
    }
    if (callback == force_CloakCallBack) {
        return "force_CloakCallBack";
    }
    return "unknown";
}

static void pc_print_collision_diagnostics(void)
{
    JPBPhysicsCollisionDiagnostics diagnostics;
    const _movement_packet *packet;

    if (!jpb_PhysicsGetCollisionDiagnostics(&diagnostics)) {
        return;
    }
    packet = &diagnostics.packet;
    printf(
        "collision_contact=(seq=%llu,object=%d,index=%d,"
        "from=%a/%a/%a,to=%a/%a/%a,move=%a/%a/%a,"
        "resolved=%a/%a/%a,radius=%a,distance=%a,sides=%d,"
        "normal=%a/%a/%a,"
        "p0=%a/%a/%a,p1=%a/%a/%a,p2=%a/%a/%a,p3=%a/%a/%a,"
        "type=%d,flags=0x%04x,dist=%a,edge=%d,"
        "kiss=%a/%a/%a,n=%a/%a/%a,face=%a/%a/%a,"
        "cube=0x%llx,entry=0x%llx,poly=0x%llx)\n",
        (unsigned long long)diagnostics.sequence,
        diagnostics.objectId,
        diagnostics.collisionIndex,
        (double)diagnostics.from.vx,
        (double)diagnostics.from.vy,
        (double)diagnostics.from.vz,
        (double)diagnostics.to.vx,
        (double)diagnostics.to.vy,
        (double)diagnostics.to.vz,
        (double)diagnostics.movement.vx,
        (double)diagnostics.movement.vy,
        (double)diagnostics.movement.vz,
        (double)diagnostics.resolvedMovement.vx,
        (double)diagnostics.resolvedMovement.vy,
        (double)diagnostics.resolvedMovement.vz,
        (double)packet->radius,
        (double)packet->distance,
        packet->numsides,
        (double)packet->facenormal.vx,
        (double)packet->facenormal.vy,
        (double)packet->facenormal.vz,
        (double)packet->points[0].vx,
        (double)packet->points[0].vy,
        (double)packet->points[0].vz,
        (double)packet->points[1].vx,
        (double)packet->points[1].vy,
        (double)packet->points[1].vz,
        (double)packet->points[2].vx,
        (double)packet->points[2].vy,
        (double)packet->points[2].vz,
        (double)packet->points[3].vx,
        (double)packet->points[3].vy,
        (double)packet->points[3].vz,
        (int)diagnostics.selectedInfo.type,
        (unsigned)(uint16_t)diagnostics.selectedInfo.flags,
        (double)diagnostics.selectedInfo.dist,
        diagnostics.selectedInfo.edge,
        (double)diagnostics.selectedInfo.kisspoint.vx,
        (double)diagnostics.selectedInfo.kisspoint.vy,
        (double)diagnostics.selectedInfo.kisspoint.vz,
        (double)diagnostics.selectedInfo.n.vx,
        (double)diagnostics.selectedInfo.n.vy,
        (double)diagnostics.selectedInfo.n.vz,
        (double)diagnostics.selectedInfo.facenormal.vx,
        (double)diagnostics.selectedInfo.facenormal.vy,
        (double)diagnostics.selectedInfo.facenormal.vz,
        (unsigned long long)diagnostics.cube,
        (unsigned long long)diagnostics.entry,
        (unsigned long long)diagnostics.poly);
}

static void pc_print_headless_phase_boundary(
    const PcInput *input,
    const JPBGameRuntime *runtime,
    int completed_active_frames)
{
    int phase;
    int boundary = 0;

    for (phase = 0; phase < input->phaseCount; ++phase) {
        boundary += input->phases[phase].frames;
        if (completed_active_frames == boundary) {
            int motion_index = pc_player_active_motion_index(
                runtime->player);
            const playerObject *second_player =
                runtime->secondPlayerState != NULL
                    ? runtime->inactivePlayer
                    : NULL;
            const animObject *second_animation =
                second_player != NULL &&
                runtime->inactivePlayerScene != NULL
                    ? (const animObject *)
                        runtime->inactivePlayerScene->pAnim
                    : NULL;
            int second_motion_index =
                pc_player_active_motion_index(second_player);
            int combo_tally_total;
            int combo_tally_last;
            char queue_summary[512];
            const char *motion_name =
                pc_player_active_motion_name(
                    runtime->player, motion_index);
            const char *second_motion_name =
                pc_player_active_motion_name(
                    second_player, second_motion_index);
            const VECTOR *landing_node = coll_GetNodeCenter(
                runtime->player->playernum, 3);
            const VECTOR *root_node = coll_GetNodeCenter(
                runtime->player->playernum, 0);
            const VECTOR *second_landing_node = second_player != NULL
                ? coll_GetNodeCenter(second_player->playernum, 3)
                : NULL;
            const VECTOR *second_root_node = second_player != NULL
                ? coll_GetNodeCenter(second_player->playernum, 0)
                : NULL;

            pc_player_combo_tally_summary(
                runtime->player,
                &combo_tally_total,
                &combo_tally_last);
            pc_player_animation_queue_summary(
                runtime->player,
                runtime->animation,
                queue_summary,
                sizeof(queue_summary));

            printf(
                "phase_end=%d active_frames=%d bits=%08x/%08x "
                "player=(%.1f,%.1f,%.1f,facing=%d) "
                "pad=%08x/%08x motion=%d[%.*s] combo=%u "
                "combo_tally=%d/%d pre=%s "
                "anim_frame=%d queue=%s lock=%u "
                "lock_target=(active=%d,id=%d) "
                "lock_flag=%d "
                "state=(flags=%08x,callbacks=%d/%d/%d,force_owner=%s,"
                "resources=%d/%d/%d/%d/%d,"
                "force_data=%lld/%lld/%lld/%lld/%lld/%lld,"
                "air=%.1f/%.1f/%d/%d/%.1f,nodes=%d/%d) "
                "p2=(ready=%d,pos=%.1f/%.1f/%.1f,facing=%d,"
                "pad=%08x/%08x,motion=%d[%.*s],anim_frame=%d,"
                "lock=%u,target=%d,lock_flag=%d,state=%08x,"
                "callbacks=%d/%d/%d,force_owner=%s,"
                "resources=%d/%d/%d/%d/%d,"
                "force_data=%lld/%lld/%lld/%lld/%lld/%lld,"
                "air=%.1f/%.1f/%d/%d/%.1f,"
                "nodes=%d/%d) "
                "enemy=(%.1f,%.1f,%.1f)\n",
                phase,
                completed_active_frames,
                (unsigned)input->phases[phase].bits,
                (unsigned)(input->phases[phase].independentPlayers
                    ? input->phases[phase].playerTwoBits
                    : input->phases[phase].bits),
                runtime->physics->pos.vx,
                runtime->physics->pos.vy,
                runtime->physics->pos.vz,
                runtime->physics->angle.vy,
                (unsigned)runtime->player->playerPad.cpad[0],
                (unsigned)runtime->player->playerPad.cpad[1],
                motion_index,
                JPB_MOTION_NAME_BYTES,
                motion_name,
                motion_index >= 0
                    ? (unsigned)runtime->player
                          ->paMotions[motion_index].combo
                    : 0u,
                combo_tally_total,
                combo_tally_last,
                runtime->player->PreMotion,
                runtime->animation->animFrameIndex /
                    JPB_FIXED_ONE,
                queue_summary,
                (unsigned)runtime->animation->Lock,
                runtime->player->locked != NULL,
                runtime->player->locked != NULL
                    ? (int)runtime->player->locked->playerID
                    : -1,
                (runtime->player->pFlags &
                 UINT32_C(0x00400000)) != 0,
                (unsigned)runtime->player->pFlags,
                runtime->player->pMainCallBack != NULL,
                runtime->player->pMotionCallBack != NULL,
                runtime->player->pForceCallBack != NULL,
                pc_force_callback_name(
                    runtime->player->pForceCallBack),
                game_gGetEnergy(runtime->player->playernum),
                game_gGetMaxEnergy(runtime->player->playernum),
                game_gGetForce(runtime->player->playernum),
                game_gGetMaxForce(runtime->player->playernum),
                game_gGetItemCount(runtime->player->playernum),
                (long long)runtime->player->forceData[0],
                (long long)runtime->player->forceData[1],
                (long long)runtime->player->forceData[2],
                (long long)runtime->player->forceData[3],
                (long long)runtime->player->forceData[4],
                (long long)runtime->player->forceData[5],
                runtime->physics->airmov.vy,
                runtime->physics->mov.vy,
                (int)runtime->physics->airTime,
                (int)runtime->physics->realAirTime,
                runtime->physics->airGround,
                landing_node != NULL ? landing_node->vy : INT_MIN,
                root_node != NULL ? root_node->vy : INT_MIN,
                second_player != NULL,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->pos.vx
                    : 0.0f,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->pos.vy
                    : 0.0f,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->pos.vz
                    : 0.0f,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->angle.vy
                    : 0,
                second_player != NULL
                    ? (unsigned)second_player->playerPad.cpad[0]
                    : 0u,
                second_player != NULL
                    ? (unsigned)second_player->playerPad.cpad[1]
                    : 0u,
                second_motion_index,
                JPB_MOTION_NAME_BYTES,
                second_motion_name,
                second_animation != NULL
                    ? second_animation->animFrameIndex /
                        JPB_FIXED_ONE
                    : 0,
                second_animation != NULL
                    ? (unsigned)second_animation->Lock
                    : 0u,
                second_player != NULL && second_player->locked != NULL
                    ? (int)second_player->locked->playerID
                    : -1,
                second_player != NULL &&
                    (second_player->pFlags &
                     UINT32_C(0x00400000)) != 0,
                second_player != NULL
                    ? (unsigned)second_player->pFlags
                    : 0u,
                second_player != NULL &&
                    second_player->pMainCallBack != NULL,
                second_player != NULL &&
                    second_player->pMotionCallBack != NULL,
                second_player != NULL &&
                    second_player->pForceCallBack != NULL,
                pc_force_callback_name(
                    second_player != NULL
                        ? second_player->pForceCallBack
                        : NULL),
                second_player != NULL
                    ? game_gGetEnergy(second_player->playernum)
                    : 0,
                second_player != NULL
                    ? game_gGetMaxEnergy(second_player->playernum)
                    : 0,
                second_player != NULL
                    ? game_gGetForce(second_player->playernum)
                    : 0,
                second_player != NULL
                    ? game_gGetMaxForce(second_player->playernum)
                    : 0,
                second_player != NULL
                    ? game_gGetItemCount(second_player->playernum)
                    : 0,
                second_player != NULL
                    ? (long long)second_player->forceData[0]
                    : 0ll,
                second_player != NULL
                    ? (long long)second_player->forceData[1]
                    : 0ll,
                second_player != NULL
                    ? (long long)second_player->forceData[2]
                    : 0ll,
                second_player != NULL
                    ? (long long)second_player->forceData[3]
                    : 0ll,
                second_player != NULL
                    ? (long long)second_player->forceData[4]
                    : 0ll,
                second_player != NULL
                    ? (long long)second_player->forceData[5]
                    : 0ll,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->airmov.vy
                    : 0.0f,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->mov.vy
                    : 0.0f,
                runtime->inactivePlayerPhysics != NULL
                    ? (int)runtime->inactivePlayerPhysics->airTime
                    : 0,
                runtime->inactivePlayerPhysics != NULL
                    ? (int)runtime->inactivePlayerPhysics->realAirTime
                    : 0,
                runtime->inactivePlayerPhysics != NULL
                    ? runtime->inactivePlayerPhysics->airGround
                    : 0.0f,
                second_landing_node != NULL
                    ? second_landing_node->vy
                    : INT_MIN,
                second_root_node != NULL
                    ? second_root_node->vy
                    : INT_MIN,
                runtime->enemyPhysics != NULL
                    ? runtime->enemyPhysics->pos.vx
                    : 0.0f,
                runtime->enemyPhysics != NULL
                    ? runtime->enemyPhysics->pos.vy
                    : 0.0f,
                runtime->enemyPhysics != NULL
                    ? runtime->enemyPhysics->pos.vz
                    : 0.0f);
            pc_print_collision_diagnostics();
            return;
        }
    }
}

static void pc_append_pad_name(
    char *text, size_t capacity, const char *name)
{
    size_t length;

    if (text == NULL || capacity == 0 || name == NULL) {
        return;
    }
    length = strlen(text);
    if (length >= capacity - 1) {
        return;
    }
    (void)snprintf(
        text + length,
        capacity - length,
        "%s%s",
        length != 0 ? "|" : "",
        name);
}

static void pc_describe_pad_bits(
    uint32_t bits, char *text, size_t capacity)
{
    struct PadBitName {
        uint32_t bit;
        const char *name;
    };
    static const struct PadBitName names[] = {
        {JPB_PAD_LEFT_TRIGGER, "LT"},
        {JPB_PAD_RIGHT_TRIGGER, "RT"},
        {JPB_PAD_BLOCK, "BLOCK"},
        {JPB_PAD_LOCK_ON, "LOCK"},
        {JPB_PAD_COMBO_NORTH, "NORTH"},
        {JPB_PAD_JUMP, "JUMP"},
        {JPB_PAD_COMBO_SOUTH, "SOUTH"},
        {JPB_PAD_COMBO_WEST, "WEST"},
        {JPB_PAD_ZOOM_IN, "ZOOM_IN"},
        {JPB_PAD_ZOOM_OUT, "ZOOM_OUT"},
        {JPB_PAD_ANALOG_MOVEMENT, "ANALOG"},
        {JPB_PAD_START, "START"},
        {JPB_PAD_UP, "UP"},
        {JPB_PAD_LEFT, "RAW_LEFT/PHYS_RIGHT"},
        {JPB_PAD_DOWN, "DOWN"},
        {JPB_PAD_RIGHT, "RAW_RIGHT/PHYS_LEFT"}
    };
    size_t index;

    if (text == NULL || capacity == 0) {
        return;
    }
    text[0] = '\0';
    for (index = 0; index < sizeof(names) / sizeof(names[0]); ++index) {
        if ((bits & names[index].bit) != 0) {
            pc_append_pad_name(text, capacity, names[index].name);
        }
    }
    if (text[0] == '\0') {
        (void)snprintf(text, capacity, "NONE");
    }
}

static void pc_log_player_controls(
    int frame,
    int player_index,
    playerObject *player,
    PcGameplayLogState *state)
{
    uint32_t pressed;
    uint32_t held;
    int input_type;
    int authored_ai;
    int active_motion_index;
    int energy;
    int max_energy;
    int force;
    int max_force;
    int items;
    float axis_x;
    float axis_y;
    animObject *animation = NULL;
    sceneObject *scene;
    const char *control_motion_name = "<invalid>";
    const char *active_motion_name;
    char pressed_names[256];
    char held_names[256];

    if (player == NULL || state == NULL) {
        return;
    }
    scene = (sceneObject *)player->playerRoot.pParent;
    if (scene != NULL) {
        animation = (animObject *)scene->pAnim;
    }
    pressed = player->playerPad.cpad[0];
    held = player->playerPad.cpad[1];
    input_type = player_index == 0
        ? player1InputType
        : player2InputType;
    authored_ai = player->pEnemy != NULL;
    axis_x = player_index == 0 ? g_p1X : g_p2X;
    axis_y = player_index == 0 ? g_p1Y : g_p2Y;
    if (player->paMotions != NULL &&
        player->currentMotion >= 0 &&
        player->currentMotion < player->maxMotions) {
        control_motion_name =
            player->paMotions[player->currentMotion].name;
    }
    active_motion_index = pc_player_active_motion_index(player);
    active_motion_name = pc_player_active_motion_name(
        player, active_motion_index);
    energy = game_gGetEnergy(player->playernum);
    max_energy = game_gGetMaxEnergy(player->playernum);
    force = game_gGetForce(player->playernum);
    max_force = game_gGetMaxForce(player->playernum);
    items = game_gGetItemCount(player->playernum);
    if (state->initialized &&
        state->pressed == pressed &&
        state->held == held &&
        state->motion == player->currentMotion &&
        state->activeMotion == active_motion_index &&
        state->inputType == input_type &&
        state->authoredAi == authored_ai &&
        state->energy == energy &&
        state->maxEnergy == max_energy &&
        state->force == force &&
        state->maxForce == max_force &&
        state->items == items &&
        state->forceCallback == player->pForceCallBack) {
        return;
    }
    pc_describe_pad_bits(
        pressed, pressed_names, sizeof(pressed_names));
    pc_describe_pad_bits(held, held_names, sizeof(held_names));
    jpb_PCLog(
        "controls frame=%d player=%d input=%s "
        "pressed=%08x[%s] held=%08x[%s] axes=(%.3f,%.3f) "
        "control_motion=%d[%.*s] active_motion=%d[%.*s] "
        "previous=%d action_lock=%d anim=(frame=%d,lock=%u) "
        "combo=(pre=%s,held=%08x,release=%08x,slack=%d/%d) "
        "callbacks=(main=%d,motion=%d,force=%d,owner=%s) "
        "resources=(energy=%d/%d,force=%d/%d,items=%d) "
        "flags=%08x facing=%d",
        frame,
        player_index + 1,
        authored_ai
            ? "authored-ai"
            : (input_type == 0 ? "keyboard" : "xinput"),
        (unsigned)pressed,
        pressed_names,
        (unsigned)held,
        held_names,
        axis_x,
        axis_y,
        (int)player->currentMotion,
        JPB_MOTION_NAME_BYTES,
        control_motion_name,
        active_motion_index,
        JPB_MOTION_NAME_BYTES,
        active_motion_name,
        (int)player->previousMotion,
        (int)player->ACTION_LOCK,
        animation != NULL
            ? animation->animFrameIndex / JPB_FIXED_ONE
            : -1,
        animation != NULL ? (unsigned)animation->Lock : 0u,
        player->PreMotion,
        (unsigned)player->heldMask,
        (unsigned)player->releaseMask,
        (int)player->chainSlack,
        (int)player->chainSlackEnd,
        player->pMainCallBack != NULL,
        player->pMotionCallBack != NULL,
        player->pForceCallBack != NULL,
        pc_force_callback_name(player->pForceCallBack),
        energy,
        max_energy,
        force,
        max_force,
        items,
        (unsigned)player->pFlags,
        physics_gGetFacing(&player->playerRoot));
    state->pressed = pressed;
    state->held = held;
    state->motion = player->currentMotion;
    state->activeMotion = active_motion_index;
    state->inputType = input_type;
    state->authoredAi = authored_ai;
    state->energy = energy;
    state->maxEnergy = max_energy;
    state->force = force;
    state->maxForce = max_force;
    state->items = items;
    state->forceCallback = player->pForceCallBack;
    state->initialized = 1;
}

static void pc_log_gameplay_controls(
    int frame,
    JPBGameRuntime *runtime,
    PcGameplayLogState states[2])
{
    if (runtime == NULL || states == NULL) {
        return;
    }
    pc_log_player_controls(
        frame, 0, runtime->player, &states[0]);
    if (runtime->secondPlayerState != NULL) {
        pc_log_player_controls(
            frame, 1, runtime->inactivePlayer, &states[1]);
    }
}

static void pc_print_usage(const char *program)
{
    fprintf(
        stderr,
        "usage: %s [<world.jpx>] [--cad actor.cad] [--bmd actor.bmd] "
        "[--cmb actor.cmb] [--player-model id] "
        "[--player-saber-color current|canon|legacy] "
        "[--player-two-cad actor.cad] [--player-two-bmd actor.bmd] "
        "[--player-two-cmb actor.cmb] [--player-two-model id] "
        "[--enemy-cad enemy.cad] [--enemy-bmd enemy.bmd] "
        "[--headless] [--hidden-window] [--control-harness] [--review-fighter-audio] "
        "[--review-menu ID] "
        "[--review-level-complete | --review-level-complete-two-player] "
        "[--review-score points] [--review-complete-level 1..15] "
        "[--review-fed-ending | --review-fed-ending-two-player] "
        "[--enemy-placement-diagnostics] "
        "[--profile-runtime] "
        "[--mute | --silent-audio] "
        "[--persistence-directory path] [--quickload level] "
        "[--overlay-mode 0|1|2] "
        "[--control-scheme p1|p2 classic|modern] "
        "[--title] [--front-end-flow] [--title-main-select index] "
        "[--title-valid-save] "
        "[--title-character-select] "
        "[--title-character-select-completed] "
        "[--title-character-select-two-player] "
        "[--title-character-select-two-player-completed] "
        "[--title-level-select] "
        "[--headless-move] [--headless-left] "
        "[--headless-down] [--headless-right] "
        "[--headless-attack] [--headless-block] [--headless-lock] "
        "[--input-phase buttons frames] "
        "[--input-phase-p1 buttons frames] "
        "[--input-phase-p2 buttons frames] "
        "[--input-phase-pair p1-buttons p2-buttons frames] "
        "[--headless-keyboard-phase keys frames] "
        "[--headless-xinput-phase buttons frames] "
        "[--headless-xinput-phase-pair p1-buttons p2-buttons frames] "
        "[--headless-stick-pair p1-lx p1-ly p2-lx p2-ly frames] "
        "[--cycle-input-phases] "
        "[--validate-combat] [--validate-jump] "
        "[--validate-multi-enemy] [--validate-radar] "
        "[--validate-radar-1080] "
        "[--validate-hud-core] [--validate-hud-core-1080] "
        "[--validate-hud-normal] [--validate-hud-normal-1080] "
        "[--validate-hud-normal-proof-1080] "
        "[--validate-hud-p2-core] [--validate-hud-p2-core-1080] "
        "[--validate-hud-continue] [--validate-hud-continue-1080] "
        "[--validate-hud-rescue] [--validate-hud-rescue-1080] "
        "[--validate-hud-pilot-counter] "
        "[--validate-hud-pilot-counter-1080] "
        "[--validate-hud-countdown] [--validate-hud-countdown-1080] "
        "[--validate-hud-countdown-kill] "
        "[--validate-hud-countdown-kill-1080] "
        "[--validate-hud-countdown-success] "
        "[--validate-hud-countdown-success-1080] "
        "[--validate-hud-countdown-fail] "
        "[--validate-hud-countdown-fail-1080] "
        "[--validate-hud-hangar] [--validate-hud-hangar-1080] "
        "[--validate-hud-arena] [--validate-hud-arena-1080] "
        "[--validate-hud-mini4] [--validate-hud-mini4-1080] "
        "[--validate-hud-damage] [--validate-hud-damage-1080] "
        "[--validate-hud-damage-compact] "
        "[--validate-hud-damage-compact-1080] "
        "[--validate-hud-damage-p2] "
        "[--validate-hud-damage-p2-1080] "
        "[--validate-hud-damage-p2-compact] "
        "[--validate-hud-damage-p2-compact-1080] "
        "[--validate-hud-kadu] [--validate-hud-kadu-1080] "
        "[--validate-hud-offscreen] [--validate-hud-offscreen-1080] "
        "[--validate-hud-lifetile] [--validate-hud-lifetile-1080] "
        "[--validate-hud-lifetile-projected] "
        "[--validate-hud-lifetile-projected-1080] "
        "[--validate-hud-debug-labels] [--validate-hud-debug-labels-1080] "
        "[--validate-hud-debug-labels3] "
        "[--validate-hud-debug-labels3-1080] "
        "[--validate-hud-owner-coverage] "
        "[--animation-blend-ms 0..250] [--validate-teleport] [--validate-death-restart] "
        "[--validate-palace-lifecycle] "
        "[--validate-camera-follow] "
        "[--validate-title-audio] [--validate-title-movie N] "
        "[--movie-timing-probe] "
        "[--movie-timing-stall-ms N] "
        "[--validate-player-saber] "
        "[--validate-player-projectile] "
        "[--validate-presentation-handoff] "
        "[--validate-audio-handoff] "
        "[--validate-persistence-handoff] "
        "[--validate-neutral-handoff] "
        "[--validate-player-two-sound name] "
        "[--headless-maximum-progression] "
        "[--fed-traversal-harness] "
        "[--fed-projectile-soak-harness] "
        "[--fed-traversal-target-placement N] "
        "[--require-fbx-level] "
        "[--spawn-position x y z] "
        "[--force-enemy-placement id] [--force-enemy-energy value] "
        "[--validate-enemy-class-placement id] "
        "[--validate-enemy-death-placement id] "
        "[--validate-fed-hover-boss-intro] "
        "[--camera-dolly N] "
        "[--camera-diagnostics] "
        "[--collision-diagnostics] "
        "[--review-disable-ai] "
        "[--camera-region-sweep path.csv] "
        "[--record-input-trail path.csv] "
        "[--replay-retail-input retail-trail.csv] "
        "[--load-screen-output frame.ppm] "
        "[--framebuffer-size width height] "
        "[--frames N] [--output frame.ppm]\n"
        "with no world path, the installed front end is shown and its "
        "FED/player/enemy assets are resolved relative to the executable\n"
        "--invincible keeps the players at full health (testing).\n"
        "--review-boss-ending placement (repeatable) fights the bosses the "
        "level activates and reports how the level ends; "
        "[--review-boss-drain n] [--review-boss-rest-step n] [--review-boss-flag n] [--review-boss-ranged] [--review-boss-watch placement] "
        "[--review-boss-before x y z] [--review-boss-after x y z].\n"
        "--quickload level skips the front end and loads a named installed "
        "level for development\n"
        "keys: arrows/WASD move, J/K/L attacks, Shift block, "
        "Space jump, H lock-on, T zoom, J select, "
        "Escape start/pause\n",
        program);
}

static int pc_collision_storage_contains(
    const JPBGameRuntime *runtime,
    const void *pointer,
    size_t size)
{
    uintptr_t start;
    uintptr_t address;

    if (runtime == NULL ||
        runtime->collisionStorage == NULL ||
        pointer == NULL ||
        size > runtime->collisionStorageSize) {
        return 0;
    }
    start = (uintptr_t)(const void *)runtime->collisionStorage;
    address = (uintptr_t)pointer;
    return address >= start &&
        address - start <= runtime->collisionStorageSize - size;
}

static int pc_camera_index_from_height_stuff(
    const JPBGameRuntime *runtime,
    const _jheightstuff *height_stuff)
{
    const int32_t *camera_record;
    uint32_t cube_word;

    if (runtime == NULL || height_stuff == NULL || leveldata == NULL ||
        !pc_collision_storage_contains(
            runtime,
            height_stuff->cube,
            sizeof(*height_stuff->cube))) {
        return -1;
    }
    camera_record = height_stuff->cube;
    cube_word = (uint32_t)*camera_record;
    if ((cube_word & UINT32_C(0x3c000000)) == 0) {
        if (!pc_collision_storage_contains(
                runtime,
                leveldata - 4,
                5 * sizeof(*leveldata))) {
            return -1;
        }
        camera_record =
            leveldata +
            (leveldata[-4] >> 11) +
            (int32_t)(((cube_word >> 14) &
                       UINT32_C(0xff)) * 9U);
    }
    if (!pc_collision_storage_contains(
            runtime, camera_record, 2 * sizeof(*camera_record))) {
        return -1;
    }
    return ((const uint8_t *)(const void *)camera_record)[7] &
        UINT8_C(0x7f);
}

static int pc_camera_index_at_world_position(
    const JPBGameRuntime *runtime,
    int32_t x,
    int32_t y,
    int32_t z)
{
    return jpb_TestCameraIndexAtWorldPosition(runtime, x, y, z);
}

static double pc_fed_navigation_distance_squared(
    const PcFedNavigationNode *node,
    const FVECTOR *position)
{
    double dx = (double)node->x - (double)position->vx;
    double dy = (double)node->y - (double)position->vy;
    double dz = (double)node->z - (double)position->vz;

    return dx * dx + dz * dz + 4.0 * dy * dy;
}

static int pc_build_fed_navigation(
    const JPBGameRuntime *runtime,
    int active_frame)
{
    PcFedNavigation *navigation = &pc_fed_navigation;
    int rows;
    int row;

    if (runtime == NULL || leveldata == NULL ||
        runtime->collisionStorage == NULL) {
        return 0;
    }
    rows = leveldata[-2] >> 10;
    if (rows <= 0 || rows > PC_FED_NAVIGATION_ROWS) {
        return 0;
    }
    memset(navigation->cellHeads, 0xff, sizeof(navigation->cellHeads));
    navigation->nodeCount = 0;
    navigation->levelDataOwner = leveldata;
    navigation->buildFrame = active_frame;

    for (row = 0; row < rows; ++row) {
        int column;
        int32_t z = row * 0x100 - 0x7e80;

        for (column = 0; column < PC_FED_NAVIGATION_COLUMNS;
             ++column) {
            VECTOR high_point;
            int32_t x = 0x8080 - column * 0x100;
            int layer;

            high_point.vx = x;
            high_point.vy = 0x7fff;
            high_point.vz = z;
            high_point.pad = 0;
            for (layer = 0; layer < PC_FED_NAVIGATION_MAX_LAYERS;
                 ++layer) {
                _jheightstuff height_stuff;
                int height;

                memset(&height_stuff, 0, sizeof(height_stuff));
                height = intersec_FindWalkHeight(
                    &high_point,
                    NULL,
                    (objectRoot *)(void *)&height_stuff,
                    1);
                if (height <= 0 || height_stuff.cube == NULL) {
                    break;
                }
                if (navigation->nodeCount >=
                    PC_FED_NAVIGATION_MAX_NODES) {
                    jpb_PCLog(
                        "FED navigation overflow frame=%d nodes=%d",
                        active_frame,
                        navigation->nodeCount);
                    return 0;
                }
                {
                    int node_index = navigation->nodeCount++;
                    int cell_index =
                        row * PC_FED_NAVIGATION_COLUMNS + column;
                    PcFedNavigationNode *node =
                        &navigation->nodes[node_index];

                    node->x = x;
                    node->y = height;
                    node->z = z;
                    node->column = (uint8_t)column;
                    node->row = (uint8_t)row;
                    node->nextInCell =
                        navigation->cellHeads[cell_index];
                    navigation->cellHeads[cell_index] =
                        (int16_t)node_index;
                }
                high_point.vy = height - 0x41;
            }
        }
    }
    jpb_PCLog(
        "FED navigation built frame=%d nodes=%d rows=%d",
        active_frame,
        navigation->nodeCount,
        rows);
    return navigation->nodeCount > 0;
}

static int pc_fed_navigation_waypoint(
    const JPBGameRuntime *runtime,
    const FVECTOR *target,
    int active_frame,
    FVECTOR *waypoint,
    int *path_nodes,
    int *reached_target)
{
    static const int neighbor_offsets[4][2] = {
        {-1, 0},
        {1, 0},
        {0, -1},
        {0, 1}
    };
    PcFedNavigation *navigation = &pc_fed_navigation;
    int start = -1;
    int goal = -1;
    double start_distance = DBL_MAX;
    double goal_distance = DBL_MAX;
    int queue_read = 0;
    int queue_write = 0;
    int best;
    double best_distance;
    int index;
    int path_length = 0;
    int cursor;

    if (runtime == NULL || runtime->physics == NULL || target == NULL ||
        waypoint == NULL || path_nodes == NULL || reached_target == NULL) {
        return 0;
    }
    *path_nodes = 0;
    *reached_target = 0;
    if (navigation->levelDataOwner != leveldata ||
        navigation->nodeCount == 0 ||
        active_frame < navigation->buildFrame ||
        active_frame - navigation->buildFrame >=
            PC_FED_NAVIGATION_REBUILD_FRAMES) {
        if (!pc_build_fed_navigation(runtime, active_frame)) {
            return 0;
        }
    }

    for (index = 0; index < navigation->nodeCount; ++index) {
        double player_distance = pc_fed_navigation_distance_squared(
            &navigation->nodes[index], &runtime->physics->pos);
        double target_distance = pc_fed_navigation_distance_squared(
            &navigation->nodes[index], target);

        if (player_distance < start_distance) {
            start = index;
            start_distance = player_distance;
        }
        if (target_distance < goal_distance) {
            goal = index;
            goal_distance = target_distance;
        }
    }
    if (start < 0 || goal < 0) {
        return 0;
    }

    memset(
        navigation->predecessors,
        0xff,
        (size_t)navigation->nodeCount *
            sizeof(navigation->predecessors[0]));
    navigation->predecessors[start] = -2;
    navigation->queue[queue_write++] = (int16_t)start;
    best = start;
    best_distance = pc_fed_navigation_distance_squared(
        &navigation->nodes[start], target);

    while (queue_read < queue_write) {
        int current_index = navigation->queue[queue_read++];
        const PcFedNavigationNode *current =
            &navigation->nodes[current_index];
        double distance = pc_fed_navigation_distance_squared(
            current, target);
        int neighbor_direction;

        if (distance < best_distance) {
            best = current_index;
            best_distance = distance;
        }
        for (neighbor_direction = 0;
             neighbor_direction < 4;
             ++neighbor_direction) {
            int column =
                (int)current->column +
                neighbor_offsets[neighbor_direction][0];
            int row =
                (int)current->row +
                neighbor_offsets[neighbor_direction][1];
            int neighbor_index;

            if (column < 0 ||
                column >= PC_FED_NAVIGATION_COLUMNS ||
                row < 0 || row >= PC_FED_NAVIGATION_ROWS) {
                continue;
            }
            neighbor_index = navigation->cellHeads[
                row * PC_FED_NAVIGATION_COLUMNS + column];
            while (neighbor_index >= 0) {
                const PcFedNavigationNode *neighbor =
                    &navigation->nodes[neighbor_index];

                if (navigation->predecessors[neighbor_index] == -1 &&
                    abs(neighbor->y - current->y) <=
                        PC_FED_NAVIGATION_MAX_STEP) {
                    navigation->predecessors[neighbor_index] =
                        (int16_t)current_index;
                    navigation->queue[queue_write++] =
                        (int16_t)neighbor_index;
                }
                neighbor_index = neighbor->nextInCell;
            }
        }
    }
    if (navigation->predecessors[goal] != -1) {
        best = goal;
        *reached_target = 1;
    }

    cursor = best;
    while (cursor >= 0 &&
           path_length < PC_FED_NAVIGATION_MAX_NODES) {
        navigation->reversePath[path_length++] = (int16_t)cursor;
        if (navigation->predecessors[cursor] == -2) {
            break;
        }
        cursor = navigation->predecessors[cursor];
    }
    if (path_length == 0 ||
        navigation->predecessors[
            navigation->reversePath[path_length - 1]] != -2) {
        return 0;
    }
    *path_nodes = path_length;
    if (path_length > 1) {
        const PcFedNavigationNode *next =
            &navigation->nodes[
                navigation->reversePath[path_length - 2]];

        waypoint->vx = (float)next->x;
        waypoint->vy = (float)next->y;
        waypoint->vz = (float)next->z;
    } else {
        const PcFedNavigationNode *current =
            &navigation->nodes[best];
        double dx = (double)target->vx - runtime->physics->pos.vx;
        double dz = (double)target->vz - runtime->physics->pos.vz;

        if (dx * dx + dz * dz <= 1024.0 * 1024.0) {
            *waypoint = *target;
        } else {
            waypoint->vx = (float)current->x;
            waypoint->vy = (float)current->y;
            waypoint->vz = (float)current->z;
        }
    }
    return 1;
}

static int pc_write_camera_region_sweep(
    const char *path,
    const JPBGameRuntime *runtime)
{
    FILE *file;
    int rows;
    int row;

    if (path == NULL || runtime == NULL || leveldata == NULL ||
        runtime->world == NULL) {
        return 0;
    }
    rows = leveldata[-2] >> 10;
    if (rows <= 0 || rows > 256) {
        fprintf(stderr, "camera region sweep has invalid row count: %d\n", rows);
        return 0;
    }
    file = fopen(path, "w");
    if (file == NULL) {
        fprintf(stderr, "could not open camera region sweep: %s\n", path);
        return 0;
    }
    fputs(
        "column,row,layer,x,height,z,camera,flags,cube,entry,poly\n",
        file);
    for (row = 0; row < rows; ++row) {
        int column;
        int32_t z = row * 0x100 - 0x7e80;

        for (column = 0; column < 256; ++column) {
            VECTOR high_point;
            int32_t x = 0x8080 - column * 0x100;
            int layer;

            high_point.vx = x;
            high_point.vy = 0x7fff;
            high_point.vz = z;
            high_point.pad = 0;
            for (layer = 0; layer < 16; ++layer) {
                _jheightstuff height_stuff;
                int height;
                int camera;

                memset(&height_stuff, 0, sizeof(height_stuff));
                height = intersec_FindWalkHeight(
                    &high_point,
                    NULL,
                    (objectRoot *)(void *)&height_stuff,
                    1);
                if (!pc_collision_storage_contains(
                        runtime,
                        height_stuff.cube,
                        sizeof(*height_stuff.cube))) {
                    break;
                }
                camera = pc_camera_index_from_height_stuff(
                    runtime, &height_stuff);
                if (camera >= 0 && camera < 256) {
                    fprintf(
                        file,
                        "%d,%d,%d,%d,%d,%d,%d,%08x,%td,%td,%td\n",
                        column,
                        row,
                        layer,
                        x,
                        height,
                        z,
                        camera,
                        (unsigned)runtime->world->aDolly[camera].flags,
                        height_stuff.cube - leveldata,
                        height_stuff.entry != NULL
                            ? height_stuff.entry - leveldata
                            : (ptrdiff_t)-1,
                        height_stuff.poly - leveldata);
                }
                if (height <= 0) {
                    break;
                }
                high_point.vy = height - 0x41;
            }
        }
    }
    if (fclose(file) != 0) {
        fprintf(stderr, "could not finalize camera region sweep: %s\n", path);
        return 0;
    }
    return 1;
}

static void pc_log_camera_collision_source(
    const JPBGameRuntime *runtime,
    int frame)
{
    VECTOR high_point;
    _jheightstuff height_stuff;
    const int32_t *camera_record;
    uint32_t cube_word;
    int height;

    if (runtime == NULL || runtime->world == NULL ||
        leveldata == NULL) {
        return;
    }
    high_point.vx = runtime->world->location.vx;
    high_point.vy = runtime->world->location.vy;
    high_point.vz = runtime->world->location.vz;
    high_point.pad = 0;
    high_point.vy += 0x100;
    memset(&height_stuff, 0, sizeof(height_stuff));
    height = intersec_FindWalkHeight(
        &high_point,
        NULL,
        (objectRoot *)(void *)&height_stuff,
        1);
    if (!pc_collision_storage_contains(
            runtime,
            height_stuff.cube,
            sizeof(*height_stuff.cube))) {
        jpb_PCLog(
            "camera source frame=%d target=(%d,%d,%d) height=%d "
            "target_delta=%d cube=none-or-invalid current=%d override=%d",
            frame,
            runtime->world->location.vx,
            runtime->world->location.vy,
            runtime->world->location.vz,
            height,
            runtime->world->location.vy - height,
            (int)runtime->world->currentDolly,
            (int)runtime->world->overRideDolly);
        return;
    }

    camera_record = height_stuff.cube;
    cube_word = (uint32_t)*camera_record;
    if ((cube_word & UINT32_C(0x3c000000)) == 0) {
        if (!pc_collision_storage_contains(
                runtime,
                leveldata - 4,
                5 * sizeof(*leveldata))) {
            jpb_PCLog(
                "camera source frame=%d target=(%d,%d,%d) height=%d "
                "poly=invalid-header current=%d override=%d",
                frame,
                runtime->world->location.vx,
                runtime->world->location.vy,
                runtime->world->location.vz,
                height,
                (int)runtime->world->currentDolly,
                (int)runtime->world->overRideDolly);
            return;
        }
        camera_record =
            leveldata +
            (leveldata[-4] >> 11) +
            (int32_t)(((cube_word >> 14) &
                       UINT32_C(0xff)) * 9U);
    }
    if (!pc_collision_storage_contains(
            runtime, camera_record, 2 * sizeof(*camera_record))) {
        jpb_PCLog(
            "camera source frame=%d target=(%d,%d,%d) height=%d "
            "cube=%td entry=%td poly=%td record=invalid "
            "word=0x%08x current=%d override=%d",
            frame,
            runtime->world->location.vx,
            runtime->world->location.vy,
            runtime->world->location.vz,
            height,
            height_stuff.cube - leveldata,
            height_stuff.entry != NULL
                ? height_stuff.entry - leveldata
                : (ptrdiff_t)-1,
            height_stuff.poly - leveldata,
            (unsigned)cube_word,
            (int)runtime->world->currentDolly,
            (int)runtime->world->overRideDolly);
        return;
    }
    jpb_PCLog(
        "camera source frame=%d target=(%d,%d,%d) height=%d "
        "target_delta=%d cube=%td entry=%td poly=%td record=%td "
        "record_words=0x%08x/0x%08x candidate=%u "
        "current=%d override=%d",
        frame,
        runtime->world->location.vx,
        runtime->world->location.vy,
        runtime->world->location.vz,
        height,
        runtime->world->location.vy - height,
        height_stuff.cube - leveldata,
        height_stuff.entry != NULL
            ? height_stuff.entry - leveldata
            : (ptrdiff_t)-1,
        height_stuff.poly - leveldata,
        camera_record - leveldata,
        (unsigned)cube_word,
        (unsigned)(uint32_t)camera_record[1],
        (unsigned)(((const uint8_t *)(const void *)camera_record)[7] &
                   UINT8_C(0x7f)),
        (int)runtime->world->currentDolly,
        (int)runtime->world->overRideDolly);
}

static void pc_log_camera_selection_decision(int frame)
{
    JPBCameraSelectionDiagnostics decision;

    camera_GetSelectionDiagnostics(&decision);
    if (!decision.valid) {
        return;
    }
    jpb_PCLog(
        "camera decision frame=%d previous=%d candidate=%d type=%d "
        "accepted=%d height=%d box=0x%02x clips=0x%02x/0x%02x "
        "offscreen=0x%02x active=%d/%d "
        "distance0=%d/%d/%d/%d/%d "
        "distance1=%d/%d/%d/%d/%d "
        "test_focus=%d/%d/%d test_angle=%d/%d/%d",
        frame,
        decision.previousDolly,
        decision.candidateDolly,
        decision.cameraType,
        decision.accepted,
        decision.height,
        decision.boxMask,
        decision.player0Clip,
        decision.player1Clip,
        decision.offscreen,
        decision.player0Active,
        decision.player1Active,
        decision.distances0[0],
        decision.distances0[1],
        decision.distances0[2],
        decision.distances0[3],
        decision.distances0[4],
        decision.distances1[0],
        decision.distances1[1],
        decision.distances1[2],
        decision.distances1[3],
        decision.distances1[4],
        decision.testFocus.vx,
        decision.testFocus.vy,
        decision.testFocus.vz,
        decision.testAngle.vx,
        decision.testAngle.vy,
        decision.testAngle.vz);
}

static int pc_ai_stored_node_count(const BAP_AI *ai)
{
    if (ai == NULL || ai->numNodes < 0 || ai->numAvailable < 0 ||
        ai->numAvailable > ai->numNodes) {
        return -1;
    }
    return ai->numNodes - ai->numAvailable;
}

static int pc_ai_variable_count(const BAP_AI *ai, int stored_nodes)
{
    int variable_bytes;

    if (ai == NULL || stored_nodes < 0) {
        return -1;
    }
    variable_bytes =
        ai->bSize - (int)offsetof(BAP_AI, aiNodes) -
        stored_nodes * (int)sizeof(BAP_AINODE);
    if (variable_bytes < 0 ||
        variable_bytes % (int)sizeof(UDATA) != 0) {
        return -1;
    }
    return variable_bytes / (int)sizeof(UDATA);
}

static void pc_print_camera_ai_diagnostics(const WorldData *world)
{
    uint8_t *camera_ai;
    int ai_index;

    if (world == NULL || world->nAI <= 0 || world->apAI == NULL) {
        return;
    }
    camera_ai = (uint8_t *)calloc((size_t)world->nAI, sizeof(*camera_ai));
    if (camera_ai == NULL) {
        return;
    }
    for (ai_index = 0; ai_index < world->nAI; ++ai_index) {
        const BAP_AI *ai = world->apAI[ai_index];
        int stored_nodes = pc_ai_stored_node_count(ai);
        int variable_count = pc_ai_variable_count(ai, stored_nodes);
        const UDATA *variables =
            ai != NULL
                ? (const UDATA *)getPtr(
                      (int)ai->pVars, JPB_POINTER_ARRAY_AI)
                : NULL;
        int node_index;

        for (node_index = 0;
             stored_nodes >= 0 && node_index < stored_nodes;
             ++node_index) {
            const BAP_AINODE *node = &ai->aiNodes[node_index];
            unsigned opcode = (unsigned)(uint16_t)node->opcode;
            unsigned base_opcode = opcode & UINT16_C(0x0fff);
            int required_count = base_opcode == 0x20cU
                ? 1
                : (base_opcode == 0x604U ? 2 : 3);
            int variable_index = (int)node->vx.ui;
            int value_index;

            if (base_opcode != 0x20cU &&
                base_opcode != 0x604U && base_opcode != 0x606U) {
                continue;
            }
            camera_ai[ai_index] = 1;
            printf(
                "camera_ai_opcode=(ai=%d,node=%d,parent=%d,child=%d,"
                "sibling=%d,opcode=0x%04x,var=%u,values=",
                ai_index,
                node_index,
                (int)node->iParent,
                (int)node->iChild,
                (int)node->iSibling,
                opcode,
                (unsigned)node->vx.ui);
            if ((opcode & UINT16_C(0x4000)) != 0 &&
                required_count == 1) {
                printf(
                    "%08x/%d/%.6g",
                    (unsigned)node->vx.ui,
                    node->vx.si,
                    (double)node->vx.f);
            } else if ((opcode & UINT16_C(0x4000)) != 0 ||
                       variables == NULL || variable_index < 0 ||
                       variable_index > variable_count ||
                       required_count >
                           variable_count - variable_index) {
                fputs("invalid", stdout);
            } else {
                for (value_index = 0;
                     value_index < required_count;
                     ++value_index) {
                    printf(
                        "%s%08x/%d/%.6g",
                        value_index == 0 ? "" : ",",
                        (unsigned)variables[variable_index + value_index].ui,
                        variables[variable_index + value_index].si,
                        (double)variables[variable_index + value_index].f);
                }
            }
            puts(")");
        }
    }
    for (ai_index = 0; ai_index < world->nAI; ++ai_index) {
        const BAP_AI *ai = world->apAI[ai_index];
        int stored_nodes;
        int variable_count;
        const UDATA *variables;
        int node_index;

        if (camera_ai[ai_index] == 0 || ai == NULL) {
            continue;
        }
        stored_nodes = pc_ai_stored_node_count(ai);
        variable_count = pc_ai_variable_count(ai, stored_nodes);
        variables = (const UDATA *)getPtr(
            (int)ai->pVars, JPB_POINTER_ARRAY_AI);
        for (node_index = 0;
             stored_nodes >= 0 && node_index < stored_nodes;
             ++node_index) {
            const BAP_AINODE *node = &ai->aiNodes[node_index];
            unsigned opcode = (unsigned)(uint16_t)node->opcode;
            int variable_index = (int)node->vx.ui;
            int linked_ai;

            if ((opcode & UINT16_C(0x0fff)) != UINT16_C(0x060f) ||
                (opcode & UINT16_C(0x4000)) != 0 ||
                variables == NULL || variable_index < 0 ||
                variable_index > variable_count ||
                2 > variable_count - variable_index) {
                continue;
            }
            linked_ai = variables[variable_index + 1].si;
            if (linked_ai >= 0 && linked_ai < world->nAI) {
                camera_ai[linked_ai] = 1;
            }
        }
    }
    for (ai_index = 0; ai_index < world->nAI; ++ai_index) {
        const BAP_AI *ai = world->apAI[ai_index];
        int stored_nodes;
        int variable_count;
        const UDATA *variables;
        int node_index;

        if (camera_ai[ai_index] == 0 || ai == NULL) {
            continue;
        }
        stored_nodes = pc_ai_stored_node_count(ai);
        variable_count = pc_ai_variable_count(ai, stored_nodes);
        variables = (const UDATA *)getPtr(
            (int)ai->pVars, JPB_POINTER_ARRAY_AI);
        for (node_index = 0;
             stored_nodes >= 0 && node_index < stored_nodes;
             ++node_index) {
            const BAP_AINODE *node = &ai->aiNodes[node_index];
            unsigned opcode = (unsigned)(uint16_t)node->opcode;
            int variable_index = (int)node->vx.ui;
            int value_index;

            printf(
                "camera_ai_node=(ai=%d,node=%d,parent=%d,child=%d,"
                "sibling=%d,opcode=0x%04x,var=%08x,values=",
                ai_index,
                node_index,
                (int)node->iParent,
                (int)node->iChild,
                (int)node->iSibling,
                opcode,
                (unsigned)node->vx.ui);
            if ((opcode & UINT16_C(0x4000)) != 0) {
                printf(
                    "%08x/%d/%.6g",
                    (unsigned)node->vx.ui,
                    node->vx.si,
                    (double)node->vx.f);
            } else if (variables == NULL || variable_index < 0 ||
                       variable_index >= variable_count) {
                fputs("none", stdout);
            } else {
                int available = variable_count - variable_index;
                int shown = available < 3 ? available : 3;

                for (value_index = 0;
                     value_index < shown;
                     ++value_index) {
                    const UDATA *value =
                        &variables[variable_index + value_index];

                    printf(
                        "%s%08x/%d/%.6g",
                        value_index == 0 ? "" : ",",
                        (unsigned)value->ui,
                        value->si,
                        (double)value->f);
                }
            }
            puts(")");
        }
    }
    if (world->apEnemy != NULL) {
        int placement_index;

        for (placement_index = 0;
             placement_index < world->nEnemy;
             ++placement_index) {
            const wsl_BAP_PLACEMENT *placement =
                world->apEnemy[placement_index];
            int ai = placement != NULL ? placement->aiNum : -1;

            if (placement == NULL || ai < 0 || ai >= world->nAI ||
                camera_ai[ai] == 0) {
                continue;
            }
            printf(
                "camera_ai_placement=(id=%d,name=%s,ai=%d,status=%d,"
                "flags=0x%08x,mode=%d,owner=%d,range=%d,arange=%d,"
                "loc=%.3f/%.3f/%.3f)\n",
                placement_index,
                placement->aName,
                ai,
                placement->status,
                (unsigned)placement->aiDf.activeFlags,
                placement->aiDf.startMode,
                placement->aiDf.ownerType,
                placement->aiDf.range,
                placement->aiDf.aRange,
                (double)placement->loc.vx,
                (double)placement->loc.vy,
                (double)placement->loc.vz);
        }
    }
    free(camera_ai);
}

static void pc_log_camera_ai_event(
    int frame,
    uint32_t *last_sequence,
    const WorldData *world)
{
    JPBEnemyCameraOpcodeDiagnostics diagnostics = {0};
    const char *log_path;
    static int last_override = INT_MIN;
    static int last_dolly = INT_MIN;
    int log_directors = 0;

    if (last_sequence == NULL) {
        return;
    }
    jpb_EnemyGetCameraOpcodeDiagnostics(&diagnostics);
    if (diagnostics.sequence != *last_sequence) {
        jpb_PCLog(
            "camera ai event frame=%d sequence=%u delta=%u "
            "total=%d timer=%u enemy=%d ai=%d node=%d opcode=%04x "
            "value=%d dolly=%d flags=%08x->%08x",
            frame,
            (unsigned)diagnostics.sequence,
            (unsigned)(diagnostics.sequence - *last_sequence),
            diagnostics.totalFrames,
            (unsigned)diagnostics.globalTimer,
            diagnostics.enemyID,
            diagnostics.aiNum,
            diagnostics.nodeIndex,
            (unsigned)diagnostics.encodedOpcode,
            diagnostics.value,
            diagnostics.dolly,
            (unsigned)diagnostics.flagsBefore,
            (unsigned)diagnostics.flagsAfter);
        log_path = jpb_PCLogPath();
        if (log_path == NULL || log_path[0] == '\0') {
            printf(
                "camera_ai_event=(frame=%d,sequence=%u,delta=%u,total=%d,"
                "timer=%u,enemy=%d,ai=%d,node=%d,opcode=0x%04x,"
                "value=%d,dolly=%d,flags=0x%08x->0x%08x)\n",
                frame,
                (unsigned)diagnostics.sequence,
                (unsigned)(diagnostics.sequence - *last_sequence),
                diagnostics.totalFrames,
                (unsigned)diagnostics.globalTimer,
                diagnostics.enemyID,
                diagnostics.aiNum,
                diagnostics.nodeIndex,
                (unsigned)diagnostics.encodedOpcode,
                diagnostics.value,
                diagnostics.dolly,
                (unsigned)diagnostics.flagsBefore,
                (unsigned)diagnostics.flagsAfter);
        }
        *last_sequence = diagnostics.sequence;
    }
    if (world != NULL &&
        ((frame % 60) == 0 ||
         last_override != (int)world->overRideDolly ||
         last_dolly != (int)world->currentDolly)) {
        log_directors = 1;
        last_override = world->overRideDolly;
        last_dolly = world->currentDolly;
    }
    if (log_directors) {
        const Node *node;

        for (node = enemyList[mCurEnemyList].head;
             node != NULL;
             node = node->next) {
            const wsl_ENEMY *enemy =
                (const wsl_ENEMY *)(const void *)node;

            if (enemy->pPlace == NULL ||
                enemy->pPlace->aiDf.ownerType != 3) {
                continue;
            }
            jpb_PCLog(
                "camera director pulse frame=%d total=%d timer=%u "
                "override=%d dolly=%d enemy=%d ai=%d mode=%d "
                "node=%d opcode=%04x ai_timer=%d "
                "counters=%u/%u/%u/%u/%u",
                frame,
                totalframes,
                (unsigned)gGlobalTimer,
                (int)world->overRideDolly,
                (int)world->currentDolly,
                enemy->enemyID,
                enemy->aiNum,
                (int)enemy->currAIMode,
                enemy->aiLocation,
                enemy->pAINode != NULL
                    ? (unsigned)(uint16_t)enemy->pAINode->opcode
                    : 0U,
                enemy->aiTimer,
                (unsigned)enemy->counter[0],
                (unsigned)enemy->counter[1],
                (unsigned)enemy->counter[2],
                (unsigned)enemy->counter[3],
                (unsigned)enemy->counter[4]);
            if (jpb_PCLogPath() == NULL || jpb_PCLogPath()[0] == '\0') {
                printf(
                    "camera_director_pulse=(frame=%d,total=%d,timer=%u,"
                    "override=%d,dolly=%d,enemy=%d,ai=%d,mode=%d,"
                    "node=%d,opcode=0x%04x,ai_timer=%d,"
                    "counters=%u/%u/%u/%u/%u)\n",
                    frame,
                    totalframes,
                    (unsigned)gGlobalTimer,
                    (int)world->overRideDolly,
                    (int)world->currentDolly,
                    enemy->enemyID,
                    enemy->aiNum,
                    (int)enemy->currAIMode,
                    enemy->aiLocation,
                    enemy->pAINode != NULL
                        ? (unsigned)(uint16_t)enemy->pAINode->opcode
                        : 0U,
                    enemy->aiTimer,
                    (unsigned)enemy->counter[0],
                    (unsigned)enemy->counter[1],
                    (unsigned)enemy->counter[2],
                    (unsigned)enemy->counter[3],
                    (unsigned)enemy->counter[4]);
            }
        }
    }
}

static int pc_record_headless_input_trail_frame(
    const char *path,
    FILE **file,
    int *armed,
    int *start_frame,
    int frame,
    const PcInput *input,
    const JPBGameRuntime *runtime)
{
    uint32_t buttons;
    const uint32_t directions =
        JPB_PAD_UP | JPB_PAD_LEFT | JPB_PAD_DOWN | JPB_PAD_RIGHT |
        JPB_PAD_ANALOG_MOVEMENT;
    sceneObject *player_scene;
    animObject *animation;
    Motion *motion;
    _animTemplate *sequence;
    Node *node;
    int queued_motions = 0;
    int free_motion_nodes = 0;
    int dolly;
    const BAP_CAMERADOLLY *dolly_record = NULL;
    const BAP_CAMERADOLLY *backup_dolly = NULL;

    if (path == NULL || file == NULL || armed == NULL ||
        start_frame == NULL || input == NULL || runtime == NULL ||
        runtime->player == NULL || runtime->physics == NULL) {
        return 1;
    }
    buttons = input->retailReplayEnabled
        ? (input->retailReplayCurrentValid
               ? input->retailReplayCurrent.buttons
               : 0)
        : (input->headless
               ? input->headlessPhaseBits
               : ((input->livePadCacheValid & UINT8_C(1)) != 0
                      ? input->livePadCacheBits[0]
                      : 0));
    if (!*armed &&
        (fabsf(g_p1X) >= 0.05f || fabsf(g_p1Y) >= 0.05f ||
         fabsf(runtime->lastControlAxisX[0]) >= 0.05f ||
         fabsf(runtime->lastControlAxisY[0]) >= 0.05f ||
         (buttons & directions) != 0)) {
        *file = fopen(path, "w");
        if (*file == NULL) {
            fprintf(stderr, "could not open input trail: %s\n", path);
            return 0;
        }
        fputs(
            "frame,run_frame,total_frames,global_timer,global_frame_rate,"
            "buttons,axis_x,axis_y,"
            "player_x,player_y,player_z,"
            "player_vpos_x,player_vpos_y,player_vpos_z,"
            "move_x,move_y,move_z,"
            "camera_x,camera_y,camera_z,"
            "eye_x,eye_y,eye_z,"
            "camera_location_x,camera_location_y,camera_location_z,"
            "camera_dest_x,camera_dest_y,camera_dest_z,"
            "pitch,yaw,dest_pitch,dest_yaw,dolly,flags,backup_flags,"
            "override,camera_type,new_camera_flag,camera_view,"
            "lead_x,lead_y,lead_z,lead_dot,"
            "dolly_offset_x,dolly_offset_y,dolly_offset_z,"
            "dolly_slack_x,dolly_slack_y,dolly_slack_z,"
            "dolly_off_x,dolly_off_y,dolly_off_z,"
            "screen_x,screen_y,onscreen_frames,onscreen_samples,"
            "dolly_transitions,unique_dollies,"
            "target_x,target_y,target_z,"
            "player2_x,player2_y,player2_z,"
            "player2_move_x,player2_move_y,player2_move_z,"
            "player2_root_flags,player2_flags,"
            "player_motion,motion_flags,anim_frame,anim_frame_raw,"
            "anim_acc,anim_rate,anim_lock,action_lock,"
            "seq_first,seq_last,seq_cutout,queued_motions,"
            "free_motion_nodes,player_root_flags,player_flags,facing,reverse,air_x,air_y,air_z,air_ground\n",
            *file);
        *armed = 1;
        *start_frame = frame;
    }
    if (*file == NULL) {
        return 1;
    }
    player_scene = (sceneObject *)runtime->player->playerRoot.pParent;
    animation = player_scene != NULL
        ? (animObject *)player_scene->pAnim : NULL;
    motion = animation != NULL ? animation->pMotion : NULL;
    sequence = animation != NULL &&
            animation->pCurrentAnimSeq != NULL
        ? animation->pCurrentAnimSeq->pAnimTemplate : NULL;
    if (animation != NULL) {
        for (node = animation->animList.head;
             node != NULL && queued_motions <= JPB_ANIM_QUEUE_NODE_CAPACITY;
             node = node->next) {
            ++queued_motions;
        }
        for (node = animation->animFreeList.head;
             node != NULL &&
                 free_motion_nodes <= JPB_ANIM_QUEUE_NODE_CAPACITY;
             node = node->next) {
            ++free_motion_nodes;
        }
    }
    dolly = runtime->authoredCameraDolly;
    if (runtime->world != NULL && dolly >= 0 && dolly < 256) {
        dolly_record = &runtime->world->aDolly[dolly];
        backup_dolly = &runtime->world->aBkDolly[dolly];
    }
    fprintf(
        *file,
        "%d,%d,%d,%u,%d,%08x,%.7f,%.7f,"
        "%.3f,%.3f,%.3f,%d,%d,%d,%.3f,%.3f,%.3f,"
        "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
        "%d,%d,%d,%d,%d,%08x,%08x,%d,%d,%d,%08x,"
        "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
        "%d,%d,%u,%u,%u,%u,"
        "%d,%d,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%08x,%08x,"
        "%d,%08x,%d,%d,%d,%d,%u,%u,%d,%d,%u,%d,%d,%08x,%08x,%d,%d,%.3f,%.3f,%.3f,%.3f\n",
        frame,
        frame - *start_frame,
        totalframes,
        (unsigned)gGlobalTimer,
        gGlobalFrameRate,
        (unsigned)buttons,
        g_p1X,
        g_p1Y,
        runtime->physics->pos.vx,
        runtime->physics->pos.vy,
        runtime->physics->pos.vz,
        runtime->physics->vpos.vx,
        runtime->physics->vpos.vy,
        runtime->physics->vpos.vz,
        runtime->physics->mov.vx,
        runtime->physics->mov.vy,
        runtime->physics->mov.vz,
        runtime->camera.focus.vx,
        runtime->camera.focus.vy,
        runtime->camera.focus.vz,
        cameraposition.vx,
        cameraposition.vy,
        cameraposition.vz,
        cameraLocation.vx,
        cameraLocation.vy,
        cameraLocation.vz,
        runtime->camera.focusDest.vx,
        runtime->camera.focusDest.vy,
        runtime->camera.focusDest.vz,
        runtime->camera.angle.vx,
        runtime->camera.angle.vy,
        runtime->camera.angleDest.vx,
        runtime->camera.angleDest.vy,
        dolly,
        (unsigned)runtime->authoredCameraDollyFlags,
        backup_dolly != NULL ? (unsigned)backup_dolly->flags : 0U,
        runtime->world != NULL ? (int)runtime->world->overRideDolly : 0,
        camera_GetCurrentCameraType(),
        newcameraflag,
        (unsigned)runtime->camera.viewType,
        (int)runtime->authoredCameraLeadX,
        (int)runtime->authoredCameraLeadY,
        (int)runtime->authoredCameraLeadZ,
        (int)runtime->authoredCameraLeadDot,
        dolly_record != NULL ? dolly_record->offset.vx : 0,
        dolly_record != NULL ? dolly_record->offset.vy : 0,
        dolly_record != NULL ? dolly_record->offset.vz : 0,
        dolly_record != NULL ? (int)dolly_record->slackx : 0,
        dolly_record != NULL ? (int)dolly_record->slacky : 0,
        dolly_record != NULL ? (int)dolly_record->slackz : 0,
        dolly_record != NULL ? (int)dolly_record->offx : 0,
        dolly_record != NULL ? (int)dolly_record->offy : 0,
        dolly_record != NULL ? (int)dolly_record->offz : 0,
        (int)runtime->playerOffscreenScreenX,
        (int)runtime->playerOffscreenScreenY,
        (unsigned)runtime->playerOnscreenFrameCount,
        (unsigned)runtime->playerOnscreenSampleCount,
        (unsigned)runtime->authoredCameraDollyTransitionCount,
        (unsigned)runtime->authoredCameraUniqueDollyCount,
        runtime->world != NULL ? runtime->world->location.vx : 0,
        runtime->world != NULL ? runtime->world->location.vy : 0,
        runtime->world != NULL ? runtime->world->location.vz : 0,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->pos.vx : 0.0f,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->pos.vy : 0.0f,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->pos.vz : 0.0f,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->mov.vx : 0.0f,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->mov.vy : 0.0f,
        runtime->inactivePlayerPhysics != NULL
            ? runtime->inactivePlayerPhysics->mov.vz : 0.0f,
        runtime->inactivePlayer != NULL
            ? (unsigned)runtime->inactivePlayer->playerRoot.flags : 0U,
        runtime->inactivePlayer != NULL
            ? (unsigned)runtime->inactivePlayer->pFlags : 0U,
        (int)runtime->player->currentMotion,
        motion != NULL ? (unsigned)motion->motionFlags : 0U,
        animation != NULL
            ? animation->animFrameIndex / JPB_FIXED_ONE : 0,
        animation != NULL ? animation->animFrameIndex : 0,
        animation != NULL ? animation->animFrameAcc : 0,
        animation != NULL ? animation->animFrameRate : 0,
        animation != NULL ? (unsigned)animation->Lock : 0U,
        (unsigned)runtime->player->ACTION_LOCK,
        sequence != NULL ? (int)sequence->Fframe : 0,
        sequence != NULL ? (int)sequence->Lframe : 0,
        motion != NULL ? (unsigned)motion->cutout : 0U,
        queued_motions,
        free_motion_nodes,
        (unsigned)runtime->player->playerRoot.flags,
        (unsigned)runtime->player->pFlags,
        runtime->physics->angle.vy,
        runtime->physics->reversoi,
        runtime->physics->airmov.vx,
        runtime->physics->airmov.vy,
        runtime->physics->airmov.vz,
        runtime->physics->airGround);
    if ((frame - *start_frame) % 60 == 0) {
        fflush(*file);
    }
    return 1;
}

static void pc_print_camera_collision_diagnostics(
    const JPBGameRuntime *runtime)
{
    VECTOR high_point;
    _jheightstuff height_stuff;
    const int32_t *camera_record;
    uint32_t cube_word;
    int height;

    if (runtime == NULL || runtime->physics == NULL ||
        leveldata == NULL) {
        return;
    }
    if (pc_collision_storage_contains(
            runtime,
            leveldata - 4,
            5 * sizeof(*leveldata))) {
        printf(
            "camera_leveldata=(header=0x%08x/0x%08x/0x%08x/0x%08x,"
            "first=0x%08x)\n",
            (unsigned)(uint32_t)leveldata[-4],
            (unsigned)(uint32_t)leveldata[-3],
            (unsigned)(uint32_t)leveldata[-2],
            (unsigned)(uint32_t)leveldata[-1],
            (unsigned)(uint32_t)leveldata[0]);
    }
    if (runtime->world != NULL) {
        const wsl_ENEMY *director = runtime->enemy;
        const Node *enemy_node;
        unsigned enemy_count = 0;

        printf(
            "camera_world_data=(start=%d,%d,%d,bounds=%d,%d,%d->%d,%d,%d,"
            "size=%d,%d,%d)\n",
            runtime->world->start.vx,
            runtime->world->start.vy,
            runtime->world->start.vz,
            runtime->world->minX,
            runtime->world->minY,
            runtime->world->minZ,
            runtime->world->maxX,
            runtime->world->maxY,
            runtime->world->maxZ,
            runtime->world->sizeX,
            runtime->world->sizeY,
            runtime->world->sizeZ);
        printf(
            "camera_director=(override=%d,current=%d,"
            "enemy=%d,mode=%d,node=%d,opcode=0x%04x,"
            "timer=%d,counters=%u/%u/%u/%u/%u)\n",
            (int)runtime->world->overRideDolly,
            (int)runtime->world->currentDolly,
            director != NULL ? director->enemyID : -1,
            director != NULL ? (int)director->currAIMode : -1,
            director != NULL ? director->aiLocation : -1,
            director != NULL && director->pAINode != NULL
                ? (unsigned)(uint16_t)director->pAINode->opcode
                : 0U,
            director != NULL ? director->aiTimer : 0,
            director != NULL ? (unsigned)director->counter[0] : 0U,
            director != NULL ? (unsigned)director->counter[1] : 0U,
            director != NULL ? (unsigned)director->counter[2] : 0U,
            director != NULL ? (unsigned)director->counter[3] : 0U,
            director != NULL ? (unsigned)director->counter[4] : 0U);
        fputs("camera_director_enemies=(", stdout);
        for (enemy_node = enemyList[mCurEnemyList].head;
             enemy_node != NULL && enemy_count < 20;
             enemy_node = enemy_node->next, ++enemy_count) {
            const wsl_ENEMY *enemy =
                (const wsl_ENEMY *)(const void *)enemy_node;

            printf(
                "%s%u:id=%d/ai=%d/mode=%d/node=%d/op=0x%04x",
                enemy_count == 0 ? "" : ",",
                enemy_count,
                enemy->enemyID,
                enemy->aiNum,
                (int)enemy->currAIMode,
                enemy->aiLocation,
                enemy->pAINode != NULL
                    ? (unsigned)(uint16_t)enemy->pAINode->opcode
                    : 0U);
        }
        puts(")");
        pc_print_camera_ai_diagnostics(runtime->world);
        {
            static const int diagnostic_dollies[] = {
                0, 1, 2, 3, 144, 145, 146
            };
            size_t dolly_index;

            fputs("camera_dollies=(", stdout);
            for (dolly_index = 0;
                 dolly_index < sizeof(diagnostic_dollies) /
                     sizeof(diagnostic_dollies[0]);
                 ++dolly_index) {
                int index = diagnostic_dollies[dolly_index];
                const BAP_CAMERADOLLY *dolly =
                    &runtime->world->aDolly[index];
                const BAP_CAMERADOLLY *backup_dolly =
                    &runtime->world->aBkDolly[index];

                printf(
                    "%s%d:flags=%08x,backup_flags=%08x,changed=%d,"
                    "pitch=%d,yaw=%d,"
                    "offset=%d/%d/%d,slack=%d/%d/%d,off=%d/%d/%d",
                    dolly_index == 0 ? "" : ";",
                    index,
                    (unsigned)dolly->flags,
                    (unsigned)backup_dolly->flags,
                    memcmp(dolly, backup_dolly, sizeof(*dolly)) != 0,
                    dolly->pitch,
                    dolly->yaw,
                    dolly->offset.vx,
                    dolly->offset.vy,
                    dolly->offset.vz,
                    dolly->slackx,
                    dolly->slacky,
                    dolly->slackz,
                    dolly->offx,
                    dolly->offy,
                    dolly->offz);
            }
            puts(")");
        }
        {
            int z_offset;

            fputs("camera_collision_grid=(step=512,rows=", stdout);
            for (z_offset = -2048;
                 z_offset <= 2048;
                 z_offset += 512) {
                int x_offset;

                if (z_offset != -2048) {
                    fputc('/', stdout);
                }
                for (x_offset = -2048;
                     x_offset <= 2048;
                     x_offset += 512) {
                    int camera_index =
                        pc_camera_index_at_world_position(
                            runtime,
                            (int32_t)runtime->physics->pos.vx + x_offset,
                            (int32_t)runtime->physics->pos.vy,
                            (int32_t)runtime->physics->pos.vz + z_offset);

                    if (x_offset != -2048) {
                        fputc(',', stdout);
                    }
                    if (camera_index < 0) {
                        fputc('-', stdout);
                    } else {
                        printf("%d", camera_index);
                    }
                }
            }
            puts(")");
        }
    }
    high_point.vx = (int32_t)runtime->physics->pos.vx;
    high_point.vy = (int32_t)runtime->physics->pos.vy + 0x100;
    high_point.vz = (int32_t)runtime->physics->pos.vz;
    high_point.pad = 0;
    memset(&height_stuff, 0, sizeof(height_stuff));
    height = intersec_FindWalkHeight(
        &high_point,
        NULL,
        (objectRoot *)(void *)&height_stuff,
        1);
    if (!pc_collision_storage_contains(
            runtime,
            height_stuff.cube,
            sizeof(*height_stuff.cube))) {
        printf(
            "camera_collision_probe=(height=%d,cube=none-or-invalid)\n",
            height);
        return;
    }

    camera_record = height_stuff.cube;
    cube_word = (uint32_t)*camera_record;
    if ((cube_word & UINT32_C(0x3c000000)) == 0) {
        if (!pc_collision_storage_contains(
                runtime,
                leveldata - 4,
                5 * sizeof(*leveldata))) {
            printf(
                "camera_collision_probe=(height=%d,record=invalid)\n",
                height);
            return;
        }
        camera_record =
            leveldata +
            (leveldata[-4] >> 11) +
            (int32_t)(((cube_word >> 14) &
                       UINT32_C(0xff)) * 9U);
    }
    if (!pc_collision_storage_contains(
            runtime, camera_record, 2 * sizeof(*camera_record))) {
        printf(
            "camera_collision_probe=(height=%d,record=invalid)\n",
            height);
        return;
    }
    printf(
        "camera_collision_probe=(height=%d,target_delta=%d,"
        "cube=%td,entry=%td,poly=%td,record=%td,"
        "record_words=0x%08x/0x%08x,camera=%u)\n",
        height,
        (int32_t)runtime->physics->pos.vy - height,
        height_stuff.cube - leveldata,
        height_stuff.entry != NULL
            ? height_stuff.entry - leveldata
            : (ptrdiff_t)-1,
        height_stuff.poly - leveldata,
        camera_record - leveldata,
        (unsigned)cube_word,
        (unsigned)(uint32_t)camera_record[1],
        (unsigned)(((const uint8_t *)(const void *)camera_record)[7] &
                   UINT8_C(0x7f)));
    if (pc_collision_storage_contains(
            runtime,
            height_stuff.entry,
            sizeof(*height_stuff.entry))) {
        uint32_t entry_word = (uint32_t)*height_stuff.entry;
        const int32_t *polygons =
            leveldata + (uint16_t)entry_word + 2;
        const int32_t *library_polygons;
        int polygon_count = 0;

        if (!pc_collision_storage_contains(
                runtime,
                leveldata + (uint16_t)entry_word,
                2 * sizeof(*leveldata))) {
            puts("camera_collision_library=(invalid)");
            return;
        }

        jon_getlibpart(
            height_stuff.entry,
            &(VECTOR){
                (int32_t)((uint32_t)(high_point.vx - 1) &
                          UINT32_C(0xffffff00)),
                (int32_t)(((uint32_t)*height_stuff.cube &
                           UINT32_C(0x7f)) << 8),
                (int32_t)((uint32_t)high_point.vz &
                          UINT32_C(0xffffff00)),
                0
            },
            leveldata);
        library_polygons = polygons;

        {
            const _svector *vertices = (const _svector *)gaScratch;
            uint32_t library_header =
                (uint32_t)leveldata[(uint16_t)entry_word];
            unsigned vertex_count =
                8U + ((library_header >> 16) & UINT32_C(0x1f));
            unsigned vertex_index;

            fputs("camera_collision_vertices=(", stdout);
            for (vertex_index = 0;
                 vertex_index < vertex_count;
                 ++vertex_index) {
                printf(
                    "%s%u:%d/%d/%d",
                    vertex_index == 0 ? "" : ",",
                    vertex_index,
                    vertices[vertex_index].vx,
                    vertices[vertex_index].vy,
                    vertices[vertex_index].vz);
            }
            puts(")");
        }

        printf(
            "camera_collision_library=(entry_word=0x%08x,lib=%u,"
            "header=0x%08x/0x%08x,polygons=",
            (unsigned)entry_word,
            (unsigned)(uint16_t)entry_word,
            (unsigned)(uint32_t)leveldata[(uint16_t)entry_word],
            (unsigned)(uint32_t)leveldata[(uint16_t)entry_word + 1]);
        do {
            uint32_t word0;
            uint32_t word1;
            int32_t isolated_polygon[2];
            int32_t *isolated_selection = isolated_polygon;
            int polygon_height;

            if (!pc_collision_storage_contains(
                    runtime,
                    polygons,
                    2 * sizeof(*polygons))) {
                fputs(
                    polygon_count == 0
                        ? "invalid"
                        : ",invalid",
                    stdout);
                break;
            }
            word0 = (uint32_t)polygons[0];
            word1 = (uint32_t)polygons[1];
            isolated_polygon[0] =
                (int32_t)(word0 | UINT32_C(0x40000000));
            isolated_polygon[1] = (int32_t)word1;
            polygon_height = jpb_JonnyWankCheck(
                (_svector *)gaScratch,
                &isolated_selection,
                &high_point);

            printf(
                "%s%td:%u%s/h=%d/0x%08x/0x%08x",
                polygon_count == 0 ? "" : ",",
                library_polygons - leveldata + polygon_count * 2,
                (unsigned)((word1 >> 24) & UINT32_C(0x7f)),
                polygons == height_stuff.poly ? "*" : "",
                polygon_height,
                (unsigned)word0,
                (unsigned)word1);
            polygons += 2;
            ++polygon_count;
            if (polygon_count >= 64) {
                break;
            }
        } while (((uint32_t)polygons[-2] &
                  UINT32_C(0xc0000000)) == 0);
        puts(")");
    }
}

static int pc_position_for_multi_enemy_validation(
    JPBGameRuntime *runtime)
{
    wsl_BAP_PLACEMENT *best_center = NULL;
    size_t best_class_count = 0;
    int center_index;

    if (runtime == NULL ||
        runtime->world == NULL ||
        runtime->physics == NULL ||
        runtime->enemyLoadedClassCount < 2) {
        return 0;
    }
    for (center_index = 0;
         center_index < runtime->world->nEnemy;
         ++center_index) {
        wsl_BAP_PLACEMENT *center =
            runtime->world->apEnemy[center_index];
        int actor_nums[JPB_PLAYER_CAPACITY];
        size_t actor_count = 0;
        int placement_index;

        if (center == NULL ||
            center->status != 0 ||
            center->aiDf.ownerType == 0 ||
            (center->aiDf.activeFlags & 1U) == 0 ||
            jpb_GameRuntimeEnemyClassModelId(
                runtime, center->actorNum) < 0) {
            continue;
        }
        for (placement_index = 0;
             placement_index < runtime->world->nEnemy;
             ++placement_index) {
            wsl_BAP_PLACEMENT *placement =
                runtime->world->apEnemy[placement_index];
            int duplicate = 0;
            size_t actor_index;

            if (placement == NULL ||
                placement->status != 0 ||
                placement->aiDf.ownerType == 0 ||
                (placement->aiDf.activeFlags & 1U) == 0 ||
                placement->aiDf.aRange < 0 ||
                jpb_GameRuntimeEnemyClassModelId(
                    runtime, placement->actorNum) < 0) {
                continue;
            }
            if (placement->aiDf.aRange != 0 &&
                (abs(center->loc.vx - placement->loc.vx) >
                     placement->aiDf.aRange ||
                 abs(center->loc.vy - placement->loc.vy) >
                     placement->aiDf.aRange ||
                 abs(center->loc.vz - placement->loc.vz) >
                     placement->aiDf.aRange)) {
                continue;
            }
            for (actor_index = 0;
                 actor_index < actor_count;
                 ++actor_index) {
                if (actor_nums[actor_index] ==
                    placement->actorNum) {
                    duplicate = 1;
                    break;
                }
            }
            if (!duplicate) {
                actor_nums[actor_count++] =
                    placement->actorNum;
                if (actor_count ==
                    runtime->enemyLoadedClassCount) {
                    break;
                }
            }
        }
        if (actor_count > best_class_count) {
            best_class_count = actor_count;
            best_center = center;
        }
    }
    if (best_center == NULL ||
        best_class_count < 2) {
        return 0;
    }
    runtime->physics->pos.vx =
        (float)best_center->loc.vx;
    runtime->physics->pos.vy =
        (float)best_center->loc.vy;
    runtime->physics->pos.vz =
        (float)best_center->loc.vz;
    runtime->physics->vpos.vx = best_center->loc.vx;
    runtime->physics->vpos.vy = best_center->loc.vy;
    runtime->physics->vpos.vz = best_center->loc.vz;
    runtime->physics->snapshotpos =
        runtime->physics->pos;
    runtime->physics->lastpos =
        runtime->physics->pos;
    /* A validation teleport cannot retain contact with its prior polygon. */
    runtime->physics->lastpolyhit = NULL;
    runtime->world->location = best_center->loc;
    {
        int camera_index = pc_camera_index_at_world_position(
            runtime,
            best_center->loc.vx,
            best_center->loc.vy,
            best_center->loc.vz);

        if (camera_index < 0 || camera_index >= 256) {
            return 0;
        }
        runtime->world->currentDolly = (int16_t)camera_index;
        runtime->world->overRideDolly = 0;
        newcameraflag = 1;
    }
    return jpb_PhysicsUpdateSceneObject(
               runtime->physics) ==
           JPB_PHYSICS_RESULT_OK;
}

static void pc_print_enemy_placement_diagnostics(
    const JPBGameRuntime *runtime)
{
    int index;

    if (runtime == NULL || runtime->world == NULL ||
        runtime->world->apEnemy == NULL) {
        return;
    }
    printf(
        "enemy_placements=(count=%d,world=%d/%d/%d)\n",
        runtime->world->nEnemy,
        runtime->world->location.vx,
        runtime->world->location.vy,
        runtime->world->location.vz);
    for (index = 0; index < runtime->world->nEnemy; ++index) {
        const wsl_BAP_PLACEMENT *placement =
            runtime->world->apEnemy[index];
        const char *actor_name = "unknown";
        int class_model;

        if (placement == NULL) {
            printf("enemy_placement=(id=%d,null=1)\n", index);
            continue;
        }
        if (runtime->world->apActorNames != NULL &&
            placement->actorNum >= 0 &&
            placement->actorNum < runtime->world->nActor &&
            runtime->world->apActorNames[placement->actorNum] != NULL) {
            actor_name = runtime->world->apActorNames[placement->actorNum];
        }
        class_model = jpb_GameRuntimeEnemyClassModelId(
            runtime, placement->actorNum);
        printf(
            "enemy_placement=(id=%d,actor=%d,ai=%d,actor_name=%s,owner=%d,"
            "flags=%08x,range=%d,deactivate=%d,class=%d,status=%d,handle=%u,"
            "loc=%d/%d/%d,angle=%d,waypoints=%d,enemy_ext0=%u,"
            "links=%d:%u/%u/%u/%u)\n",
            index,
            placement->actorNum,
            placement->aiNum,
            actor_name,
            placement->aiDf.ownerType,
            (unsigned)placement->aiDf.activeFlags,
            placement->aiDf.aRange,
            placement->aiDf.daRange,
            class_model,
            placement->status,
            (unsigned)placement->pLastEnemy,
            placement->loc.vx,
            placement->loc.vy,
            placement->loc.vz,
            placement->aiDf.angle,
            placement->nWaypnt,
            (unsigned)placement->aiDf.enemyExt[0],
            placement->nLink,
            placement->nLink > 0 ? (unsigned)placement->links[0] : 0,
            placement->nLink > 1 ? (unsigned)placement->links[1] : 0,
            placement->nLink > 2 ? (unsigned)placement->links[2] : 0,
            placement->nLink > 3 ? (unsigned)placement->links[3] : 0);
        {
            JPBGameRuntimeEnemyPlacementState state;

            if (jpb_GameRuntimeGetEnemyPlacementState(
                    runtime, index, &state)) {
                wsl_ENEMY *owner = pc_enemy_for_placement(runtime, index);
                sceneObject *owner_scene = owner != NULL && owner->pPlayer != NULL
                    ? (sceneObject *)owner->pPlayer->playerRoot.pParent : NULL;
                modelObject *owner_model = owner_scene != NULL
                    ? (modelObject *)owner_scene->pModel : NULL;
                printf("enemy_visibility=(id=%d,scene=0x%08x,model=0x%08x)\n",
                    index, owner_scene != NULL ? owner_scene->sceneRoot.flags : 0,
                    owner_model != NULL ? owner_model->flags : 0);
                printf(
                    "enemy_placement_runtime=(id=%d,object=%d,enemy=%d/%d,"
                    "model=%d,active=%d,energy=%d/%d,mode=%d,location=%d,"
                    "node=%d,waypoint=%d,"
                    "move=%d/%d,destination=%d/%d/%d,player_flags=0x%08x,"
                    "motion=%d/vel:%d,target=%d,physics_flags=0x%08x,"
                    "facing=%d,pos=%.3f/%.3f/%.3f,velocity=%.3f/%.3f/%.3f,"
                    "current=%.3f/%.3f/%.3f,constant=%.3f/%.3f/%.3f,"
                    "rendered=%zu/%zu)\n",
                    state.placementIndex,
                    state.objectId,
                    state.enemyId,
                    state.enemyNum,
                    state.modelId,
                    state.active,
                    state.energy,
                    state.maxEnergy,
                    state.currentAiMode,
                    state.aiLocation,
                    state.aiNodeIndex,
                    state.lastWaypoint,
                    state.movementMode,
                    state.movementSpeed,
                    state.destinationX,
                    state.destinationY,
                    state.destinationZ,
                    (unsigned)state.playerFlags,
                    state.currentMotion,
                    state.motionVelocity,
                    state.targetObjectId,
                    (unsigned)state.physicsFlags,
                    state.facing,
                    state.positionX,
                    state.positionY,
                    state.positionZ,
                    state.movementX,
                    state.movementY,
                    state.movementZ,
                    state.currentMovementX,
                    state.currentMovementY,
                    state.currentMovementZ,
                    state.constantMovementX,
                    state.constantMovementY,
                    state.constantMovementZ,
                    state.renderedTriangles,
                    state.renderedPixels);
            }
        }
        {
            int waypoint_index;

            for (waypoint_index = 0;
                 waypoint_index < placement->nWaypnt;
                 ++waypoint_index) {
                int waypoint_camera =
                    pc_camera_index_at_world_position(
                        runtime,
                        placement->wayPoints[waypoint_index].loc.vx,
                        placement->wayPoints[waypoint_index].loc.vy,
                        placement->wayPoints[waypoint_index].loc.vz);

                printf(
                    "enemy_waypoint=(id=%d,index=%d,loc=%d/%d/%d,"
                    "flags=0x%08x,camera=%d)\n",
                    index,
                    waypoint_index,
                    placement->wayPoints[waypoint_index].loc.vx,
                    placement->wayPoints[waypoint_index].loc.vy,
                    placement->wayPoints[waypoint_index].loc.vz,
                    (unsigned)placement->wayPoints[waypoint_index].flags,
                    waypoint_camera);
            }
        }
    }
}

static int pc_validate_palace_lifecycle(
    const JPBGameRuntime *runtime)
{
    const wsl_BAP_PLACEMENT *trigger;
    const wsl_BAP_PLACEMENT *controller;
    const wsl_BAP_PLACEMENT *first_guard;
    const wsl_BAP_PLACEMENT *second_guard;
    int valid;

    if (runtime == NULL || runtime->world == NULL ||
        runtime->world->apEnemy == NULL ||
        runtime->world->nEnemy <= 183) {
        return 0;
    }
    trigger = runtime->world->apEnemy[113];
    first_guard = runtime->world->apEnemy[163];
    second_guard = runtime->world->apEnemy[164];
    controller = runtime->world->apEnemy[183];
    if (trigger == NULL || controller == NULL ||
        first_guard == NULL || second_guard == NULL) {
        return 0;
    }
    valid =
        trigger->actorNum == 3 &&
        trigger->aiNum == 60 &&
        trigger->aiDf.ownerType == 3 &&
        (trigger->aiDf.activeFlags & UINT32_C(1)) != 0 &&
        trigger->aiDf.enemyExt[2] == 163 &&
        trigger->aiDf.enemyExt[3] == 164 &&
        trigger->aiDf.enemyExt[4] == 183 &&
        trigger->status == 2 &&
        controller->actorNum == 3 &&
        controller->aiNum == 11 &&
        controller->aiDf.ownerType == 0 &&
        controller->aiDf.enemyExt[1] == 163 &&
        controller->aiDf.enemyExt[2] == 164 &&
        controller->status == 1 &&
        first_guard->actorNum == 13 &&
        first_guard->aiNum == 58 &&
        first_guard->aiDf.ownerType == 2 &&
        first_guard->aiDf.activeFlags == 0 &&
        first_guard->status == 1 &&
        second_guard->actorNum == 13 &&
        second_guard->aiNum == 58 &&
        second_guard->aiDf.ownerType == 2 &&
        second_guard->aiDf.activeFlags == 0 &&
        second_guard->status == 1;
    printf(
        "palace_lifecycle=(trigger=113:%d/ai60,controller=183:%d/ai11,"
        "guards=163:%d/ai58,164:%d/ai58,valid=%d)\n",
        trigger->status,
        controller->status,
        first_guard->status,
        second_guard->status,
        valid);
    return valid;
}

static int pc_position_for_enemy_placement_validation(
    JPBGameRuntime *runtime,
    int placement_index)
{
    wsl_BAP_PLACEMENT *placement;
    rdVECTOR validation_position;
    int camera_index;
    int waypoint_index;

    if (runtime == NULL ||
        runtime->world == NULL ||
        runtime->physics == NULL ||
        runtime->world->apEnemy == NULL ||
        placement_index < 0 ||
        placement_index >= runtime->world->nEnemy) {
        return 0;
    }
    placement = runtime->world->apEnemy[placement_index];
    if (placement == NULL ||
        jpb_GameRuntimeEnemyClassModelId(
            runtime, placement->actorNum) < 0) {
        return 0;
    }
    validation_position = placement->loc;
    camera_index = pc_camera_index_at_world_position(
        runtime,
        validation_position.vx,
        validation_position.vy,
        validation_position.vz);
    /* Flying placements can begin outside any walk-camera collision record.
     * Their authored waypoint chain still identifies the intended camera
     * region; use the first waypoint with a real collision-owned dolly. */
    for (waypoint_index = 0;
         camera_index < 0 && waypoint_index < placement->nWaypnt;
         ++waypoint_index) {
        rdVECTOR waypoint = placement->wayPoints[waypoint_index].loc;
        int waypoint_camera = pc_camera_index_at_world_position(
            runtime, waypoint.vx, waypoint.vy, waypoint.vz);

        if (waypoint_camera >= 0 && waypoint_camera < 256) {
            validation_position = waypoint;
            camera_index = waypoint_camera;
        }
    }
    if (camera_index < 0 || camera_index >= 256) {
        return 0;
    }
    runtime->physics->pos.vx = (float)validation_position.vx;
    runtime->physics->pos.vy = (float)validation_position.vy;
    runtime->physics->pos.vz = (float)validation_position.vz;
    runtime->physics->vpos.vx = validation_position.vx;
    runtime->physics->vpos.vy = validation_position.vy;
    runtime->physics->vpos.vz = validation_position.vz;
    runtime->physics->snapshotpos = runtime->physics->pos;
    runtime->physics->lastpos = runtime->physics->pos;
    runtime->physics->lastpolyhit = NULL;
    runtime->world->location = validation_position;
    runtime->world->currentDolly = (int16_t)camera_index;
    runtime->world->overRideDolly = 0;
    newcameraflag = 1;
    return jpb_PhysicsUpdateSceneObject(runtime->physics) ==
        JPB_PHYSICS_RESULT_OK;
}

static int pc_force_enemy_placement(
    JPBGameRuntime *runtime,
    int placement_index)
{
    wsl_BAP_PLACEMENT *placement;

    if (!jpb_TestForceEnemyPlacement(runtime, placement_index)) return 0;
    placement = runtime->world->apEnemy[placement_index];
    jpb_PCLog(
        "force-enemy-placement applied id=%d actor=%d ai=%d",
        placement_index,
        placement->actorNum,
        placement->aiNum);
    return 1;
}

static wsl_ENEMY *pc_enemy_for_placement(
    const JPBGameRuntime *runtime,
    int placement_index)
{
    wsl_BAP_PLACEMENT *placement;
    wsl_ENEMY *enemy;

    if (runtime == NULL || runtime->world == NULL ||
        runtime->world->apEnemy == NULL || placement_index < 0 ||
        placement_index >= runtime->world->nEnemy) {
        return NULL;
    }
    placement = runtime->world->apEnemy[placement_index];
    if (placement == NULL || placement->status != 1 ||
        placement->pLastEnemy == UINT32_MAX) {
        return NULL;
    }
    enemy = (wsl_ENEMY *)getPtr(
        (int)placement->pLastEnemy,
        JPB_POINTER_ARRAY_ENEMY);
    return enemy != NULL && enemy->pPlace == placement
        ? enemy
        : NULL;
}

static void pc_report_fed_hover_boss_state(
    const JPBGameRuntime *runtime,
    int frame)
{
    static const int placements[] = {143, 87, 124, 177, 178};
    char report[2048];
    size_t used;
    size_t index;

    if (runtime == NULL || runtime->world == NULL ||
        runtime->world->apEnemy == NULL || frame < 0 ||
        (frame >= 180 && frame % 30 != 0)) {
        return;
    }
    used = (size_t)snprintf(
        report,
        sizeof(report),
        "FED boss-intro frame=%d dolly=%d override=%d lock=%d "
        "pflags=%08x global126=%u global127=%u",
        frame,
        runtime->world->currentDolly,
        runtime->world->overRideDolly,
        runtime->player != NULL &&
            (runtime->player->pFlags & UINT32_C(2)) != 0,
        runtime->player != NULL
            ? (unsigned)runtime->player->pFlags
            : 0U,
        (unsigned)((abGlobalBits[126 >> 3] >> (126 & 7)) & 1U),
        (unsigned)((abGlobalBits[127 >> 3] >> (127 & 7)) & 1U));
    for (index = 0;
         index < sizeof(placements) / sizeof(placements[0]) &&
         used < sizeof(report);
         ++index) {
        int placement_index = placements[index];
        const wsl_BAP_PLACEMENT *placement =
            placement_index < runtime->world->nEnemy
                ? runtime->world->apEnemy[placement_index]
                : NULL;
        JPBGameRuntimeEnemyPlacementState state;
        wsl_ENEMY *enemy;
        int valid;
        int written;

        memset(&state, 0, sizeof(state));
        enemy = pc_enemy_for_placement(runtime, placement_index);
        valid = jpb_GameRuntimeGetEnemyPlacementState(
            runtime, placement_index, &state);
        written = snprintf(
            report + used,
            sizeof(report) - used,
            " p%d=%d/%d/a%d/m%d/l%d/n%d/mot%d/c0:%u/pos:%d,%d,%d",
            placement_index,
            placement != NULL ? placement->status : -1,
            valid,
            valid ? state.active : -1,
            valid ? state.currentAiMode : -1,
            valid ? state.aiLocation : -1,
            valid ? state.aiNodeIndex : -1,
            valid ? state.currentMotion : -1,
            enemy != NULL ? (unsigned)enemy->counter[0] : 0U,
            valid ? (int)state.positionX : 0,
            valid ? (int)state.positionY : 0,
            valid ? (int)state.positionZ : 0);
        if (written < 0) {
            break;
        }
        if ((size_t)written >= sizeof(report) - used) {
            used = sizeof(report);
            break;
        }
        used += (size_t)written;
    }
    if (used < sizeof(report) - 1) {
        report[used++] = '\n';
        report[used] = '\0';
    } else {
        report[sizeof(report) - 1] = '\0';
    }
    puts(report);
    jpb_PCLog("%s", report);
}

static void pc_isolate_fed_hover_boss_intro(
    JPBGameRuntime *runtime)
{
    playerObject *players[2];
    size_t index;

    if (runtime == NULL || runtime->world == NULL) {
        return;
    }
    players[0] = runtime->player;
    players[1] = runtime->inactivePlayer;
    for (index = 0; index < 2; ++index) {
        playerObject *player = players[index];

        if (player == NULL) {
            continue;
        }
        if (player->pEnemy != NULL) {
            player->pEnemy->exit_flag = 1;
            player->pEnemy = NULL;
        }
        player->pFlags &= ~UINT32_C(0x12);
    }
    runtime->world->overRideDolly = 0;
    game_clearLetterBox();
    GameStruct.screenShotFlag = 0;
}

/* Retail menu_initLoadBar (0xC9B20) plays an entry movie only for levels 1
 * and 8; level 1's front-end route also plays its opening. */
static unsigned pc_expected_handoff_movies(void)
{
    int level = (int)(uint8_t)GameStruct.CurrentLevel;

    return level == 1 ? 2u : level == 8 ? 1u : 0u;
}

/* The submitted pose is either the authored frame itself or its crossfaded
 * copy (jpb_AnimationBlendFrame), which may differ only in joint angles. */
static int pc_frame_is_authored_pose(
    const _animFrame *posed, const _animFrame *authored)
{
    if (posed == authored) {
        return 1;
    }
    return posed != NULL && authored != NULL &&
        jpb_AnimationBlendSeconds() > 0.0f &&
        memcmp(&posed->v3RootTranslation, &authored->v3RootTranslation,
               sizeof(posed->v3RootTranslation)) == 0 &&
        memcmp(&posed->v3RootTranslationDelta,
               &authored->v3RootTranslationDelta,
               sizeof(posed->v3RootTranslationDelta)) == 0 &&
        memcmp(posed->av3JointAngleDeltas, authored->av3JointAngleDeltas,
               sizeof(posed->av3JointAngleDeltas)) == 0 &&
        memcmp(posed->event, authored->event, sizeof(posed->event)) == 0;
}

static int pc_enemy_is_active(const wsl_ENEMY *target)
{
    const Node *node;

    if (target == NULL) {
        return 0;
    }
    for (node = enemyList[mCurEnemyList].head;
         node != NULL;
         node = node->next) {
        if (node == &target->node) {
            return 1;
        }
    }
    return 0;
}

static int pc_position_for_combat_validation(
    JPBGameRuntime *runtime,
    wsl_ENEMY *preferred_enemy)
{
    wsl_ENEMY *enemy;
    playerObject *target_player = NULL;
    physicsObject *target_physics = NULL;
    int64_t nearest_distance = INT64_MAX;
    int32_t facing;

    if (runtime == NULL || runtime->world == NULL ||
        runtime->physics == NULL) {
        return 0;
    }
    if (preferred_enemy != NULL &&
        preferred_enemy->ownerType == 2 &&
        preferred_enemy->active == 1 &&
        preferred_enemy->pPlayer != NULL &&
        preferred_enemy->pPlayer->playerRoot.pParent != NULL) {
        target_player = preferred_enemy->pPlayer;
        target_physics = (physicsObject *)((sceneObject *)
            target_player->playerRoot.pParent)->pPhysics;
    } else if (runtime->player != NULL &&
        runtime->player->target != NULL &&
        runtime->player->target->pEnemy != NULL &&
        runtime->player->target->pEnemy->ownerType == 2 &&
        runtime->player->target->pEnemy->active == 1 &&
        runtime->player->target->playerRoot.pParent != NULL) {
        target_player = runtime->player->target;
        target_physics = (physicsObject *)((sceneObject *)
            target_player->playerRoot.pParent)->pPhysics;
    }
    for (enemy = target_player == NULL
             ? (wsl_ENEMY *)enemyList[mCurEnemyList].head
             : NULL;
         enemy != NULL;
         enemy = (wsl_ENEMY *)enemy->node.next) {
        sceneObject *scene;
        physicsObject *physics;
        int64_t dx;
        int64_t dz;
        int64_t distance;

        if (enemy->ownerType != 2 ||
            enemy->active != 1 ||
            enemy->pPlayer == NULL ||
            enemy->pPlayer->playerRoot.pParent == NULL) {
            continue;
        }
        scene = (sceneObject *)enemy->pPlayer->playerRoot.pParent;
        physics = (physicsObject *)scene->pPhysics;
        if (physics == NULL) {
            continue;
        }
        dx = (int64_t)physics->vpos.vx -
             (int64_t)runtime->physics->vpos.vx;
        dz = (int64_t)physics->vpos.vz -
             (int64_t)runtime->physics->vpos.vz;
        distance = dx * dx + dz * dz;
        if (distance < nearest_distance) {
            nearest_distance = distance;
            target_player = enemy->pPlayer;
            target_physics = physics;
        }
    }
    if (target_player == NULL || target_physics == NULL) {
        return 0;
    }
    /*
     * This validation deliberately isolates authored combat after positioning
     * beside a live combatant. The real FED room director owns the opening
     * control lock, so release only the validation player's lock here; normal
     * gameplay continues to obey the authored intro lifecycle.
     */
    runtime->player->pFlags &= ~UINT32_C(2);
    runtime->world->overRideDolly = 0;
    if (runtime->world->currentDolly >= 0 &&
        runtime->world->currentDolly < 256) {
        runtime->world
            ->aDolly[runtime->world->currentDolly]
            .flags &= ~UINT32_C(0x400);
    }
    newcameraflag = 1;
    /* Keep the selected actor's callback and movement entirely authored;
     * this harness only positions the player for repeatable attack contact. */
    runtime->player->target = target_player;
    runtime->physics->pos = target_physics->pos;
    runtime->physics->pos.vz += 64.0f;
    runtime->physics->vpos.vx =
        (int32_t)runtime->physics->pos.vx;
    runtime->physics->vpos.vy =
        (int32_t)runtime->physics->pos.vy;
    runtime->physics->vpos.vz =
        (int32_t)runtime->physics->pos.vz;
    runtime->physics->snapshotpos = runtime->physics->pos;
    runtime->physics->lastpos = runtime->physics->pos;
    runtime->physics->lastpolyhit = NULL;
    facing = ratan2(
        (int32_t)(target_physics->pos.vx -
                  runtime->physics->pos.vx),
        (int32_t)(target_physics->pos.vz -
                  runtime->physics->pos.vz)) &
        0x0fff;
    runtime->physics->angle.vy = facing;
    runtime->physics->face.vy = facing;
    runtime->world->location.vx = runtime->physics->vpos.vx;
    runtime->world->location.vy = runtime->physics->vpos.vy;
    runtime->world->location.vz = runtime->physics->vpos.vz;
    return jpb_PhysicsUpdateSceneObject(
               runtime->physics) ==
           JPB_PHYSICS_RESULT_OK;
}

/* Test only (--review-boss-ending): the level activates its own bosses and
 * controllers. This keeps the player beside a listed boss so scripted attacks
 * can land, optionally wears the boss down to one hit, and reports what the
 * level does after it dies. It never touches nextLevel or the finish flag;
 * --review-boss-flag only supplies an earlier objective's story flag. */
typedef struct PcBossEndingReview {
    int placements[24];
    int seen[24];
    int lastEnergy[24];
    int lastState[24];
    uint32_t stepsSeen[24];
    int dead[24];
    int watchOnly[24]; /* Reported, never approached, hurt or awaited. */
    int count;
    int drain;
    uint32_t restSteps; /* Script steps in which the player backs off. */
    FVECTOR before[8]; /* Approach: retail links depend on wake-up order. */
    int beforeCount;
    int beforeNext;
    FVECTOR after[8];
    int afterCount;
    int afterNext;
    int clearFrame;
    int reportFrame;
    int handoffFrame;
    int quiet; /* Release every button while the boss is in a rest step. */
    FVECTOR safe; /* Last firm footing, so chasing a boss cannot fall. */
    int safeSet;
    int steadyFrames;
    int ranged; /* Boss hovers out of reach: end it from where we stand. */
    int rangedFrame;
    float steadyHeight;
    int flag; /* Story flag an earlier objective would have set, or 0. */
} PcBossEndingReview;

static void pc_boss_ending_place(
    JPBGameRuntime *runtime, const FVECTOR *position, const FVECTOR *face)
{
    if (!jpb_TestPlacePlayer(runtime, position, 0)) return;
    if (face != NULL) {
        int32_t facing = ratan2((int32_t)(face->vx - position->vx),
                                (int32_t)(face->vz - position->vz)) & 0x0fff;
        runtime->physics->angle.vy = facing;
        runtime->physics->face.vy = facing;
    }
}

/* Reports the level scripts that watch a boss, and the script flags. */
static void pc_boss_ending_report_links(
    const JPBGameRuntime *runtime, int boss_id, int frame)
{
    int index;
    int extension;
    unsigned byte;

    printf("boss_ending event=flags frame=%d bits=", frame);
    for (byte = 0; byte < sizeof(abGlobalBits); ++byte) {
        printf("%02x", abGlobalBits[byte]);
    }
    putchar('\n');
    for (index = 0; index < runtime->world->nEnemy; ++index) {
        const wsl_BAP_PLACEMENT *placement = runtime->world->apEnemy[index];
        const wsl_ENEMY *linked;

        if (placement == NULL) continue;
        for (extension = 0; extension < 12; ++extension) {
            if (placement->aiDf.enemyExt[extension] == boss_id) break;
        }
        if (extension == 12 || boss_id == 0) continue;
        linked = pc_enemy_for_placement(runtime, index);
        {
            VECTOR *at = linked != NULL && linked->pPlayer != NULL
                ? physics_gGetPosition(&linked->pPlayer->playerRoot) : NULL;

            printf("boss_ending event=linked frame=%d id=%d status=%d ai=%d "
                   "step=%d loc=%d/%d/%d\n", frame, index,
                   (int)placement->status,
                   linked != NULL ? (int)linked->aiNum : (int)placement->aiNum,
                   linked != NULL ? (int)linked->currAIMode : -1,
                   at != NULL ? (int)at->vx : 0, at != NULL ? (int)at->vy : 0,
                   at != NULL ? (int)at->vz : 0);
        }
    }
}

static void pc_review_boss_ending(
    PcBossEndingReview *review, JPBGameRuntime *runtime, int frame)
{
    int i;
    int all_dead = 1;
    int unseen = 0;
    int any_seen = 0;
    int any_resting = 0;
    int any_fighting = 0;
    int placed = 0;
    int locked;

    {
        static JPBEnemyScriptRefusal reported;

        if (jpb_enemy_last_refusal.count != reported.count) {
            int same = jpb_enemy_last_refusal.enemyID == reported.enemyID &&
                jpb_enemy_last_refusal.step == reported.step &&
                jpb_enemy_last_refusal.opcode == reported.opcode;

            reported = jpb_enemy_last_refusal;
            if (!same) {
                printf("script_refused frame=%d id=%d ai=%d step=%d "
                       "opcode=0x%x result=%d\n", frame, reported.enemyID,
                       reported.aiNum, reported.step,
                       (unsigned)reported.opcode, reported.result);
            }
        }
    }
    if (review->count == 0 || review->handoffFrame != 0) return;
    if (GameStruct.gameMode != 6 || nextLevel != 0) {
        review->handoffFrame = frame + 1;
        printf("boss_ending event=level-finished frame=%d mode=%d next=%d "
               "level=%d\n", frame, (int)GameStruct.gameMode, (int)nextLevel,
               (int)LevelSelect);
        return;
    }
    if (runtime->player == NULL || runtime->physics == NULL) return;
    review->quiet = 0;
    if (review->flag > 1 && review->flag < 128 && frame == 1) {
        abGlobalBits[review->flag >> 3] |=
            (uint8_t)(1U << (review->flag & 7));
    }
    if (frame > 0 && frame % 300 == 0 && frame != review->reportFrame) {
        review->reportFrame = frame;
        for (i = 0; i < review->count; ++i) {
            pc_boss_ending_report_links(runtime, review->placements[i], frame);
        }
    }
    locked = (runtime->player->pFlags & UINT32_C(2)) != 0 ||
        runtime->world->overRideDolly > 0;
    if (review->beforeNext < review->beforeCount) {
        if (!locked && frame >= 40 * (review->beforeNext + 1)) {
            pc_boss_ending_place(
                runtime, &review->before[review->beforeNext++], NULL);
        }
        review->quiet = 1;
        return;
    }
    /* A fall resets the whole encounter (enemy_ResetEnemies), which would hide
     * the ending under review. */
    if (review->safeSet &&
        runtime->physics->pos.vy < review->safe.vy - 200.0f) {
        pc_boss_ending_place(runtime, &review->safe, NULL);
    } else if (runtime->physics->pos.vy == review->steadyHeight) {
        /* Neither a jump nor a fall holds one height for this long. */
        if (++review->steadyFrames >= 20) {
            review->safe = runtime->physics->pos;
            review->safeSet = 1;
        }
    } else {
        review->steadyFrames = 0;
    }
    review->steadyHeight = runtime->physics->pos.vy;
    for (i = 0; i < review->count; ++i) {
        wsl_ENEMY *boss;
        physicsObject *physics;
        int energy;
        int resting;

        boss = pc_enemy_for_placement(runtime, review->placements[i]);
        if (review->dead[i]) {
            /* Staged fights send the same guards in again. */
            if (boss == NULL || boss->pPlayer == NULL) continue;
            review->dead[i] = 0;
            review->clearFrame = 0;
        }
        if (boss == NULL || boss->pPlayer == NULL ||
            boss->pPlayer->playerRoot.pParent == NULL) {
            if (review->seen[i]) {
                review->dead[i] = 1;
                printf("boss_ending event=gone id=%d frame=%d "
                       "last_energy=%d\n", review->placements[i], frame,
                       review->lastEnergy[i]);
            } else if (!review->watchOnly[i]) unseen = 1;
            continue;
        }
        energy = game_gGetEnergy(boss->pPlayer->playernum);
        physics = (physicsObject *)((sceneObject *)
            boss->pPlayer->playerRoot.pParent)->pPhysics;
        resting = (review->restSteps &
            (UINT32_C(1) << (boss->currAIMode & 31))) != 0;
        {
            /* Several bosses count hits in their scripts and refill their
             * health, so the script state is the progress to report. */
            int state = (int)((boss->aiNum & 0xff) << 16) |
                (int)(boss->counter[0] & 0xffff);
            uint32_t step = UINT32_C(1) << (boss->currAIMode & 31);
            if (!review->seen[i] || state != review->lastState[i] ||
                (review->stepsSeen[i] & step) == 0 || frame % 300 == 0) {
                printf("boss_ending event=%s id=%d frame=%d energy=%d "
                       "health=%d script=%d step=%d counter0=%u "
                       "boss=%.0f/%.0f/%.0f player=%.0f/%.0f/%.0f\n",
                       review->seen[i] ? "state" : "active",
                       review->placements[i], frame, energy, boss->hitPoints,
                       (int)boss->aiNum, (int)boss->currAIMode,
                       (unsigned)boss->counter[0],
                       physics != NULL ? physics->pos.vx : 0.0f,
                       physics != NULL ? physics->pos.vy : 0.0f,
                       physics != NULL ? physics->pos.vz : 0.0f,
                       runtime->physics->pos.vx, runtime->physics->pos.vy,
                       runtime->physics->pos.vz);
            }
            review->stepsSeen[i] = (state == review->lastState[i]
                ? review->stepsSeen[i] : 0) | step;
            review->seen[i] = 1;
            review->lastState[i] = state;
            review->lastEnergy[i] = energy;
        }
        if (review->watchOnly[i]) continue;
        if (energy <= 0) continue; /* Death animation still playing. */
        all_dead = 0;
        if (resting) {
            any_resting = 1;
            continue;
        }
        any_fighting = 1;
        if (review->drain > 0 && energy > 1 && frame % 30 == 0 &&
            (runtime->player->pFlags & UINT32_C(2)) == 0) {
            energy = energy > review->drain ? energy - review->drain : 1;
            (void)game_gSetEnergy(boss->pPlayer->playernum, energy);
        }
        if (review->ranged) {
            /* The death half of braindmg_DeathReaction; the rest of it needs
             * the contact record of a real blow. */
            if (energy == 1 && review->rangedFrame == 0) {
                review->rangedFrame = frame + 60;
            } else if (review->rangedFrame != 0 &&
                       frame == review->rangedFrame) {
                review->rangedFrame = 0;
                int move = boss->pPlayer->paiMemory != NULL
                    ? ai_Death(boss->pPlayer, 0) : 23;

                if (move > 7 || boss->pPlayer->paiMemory == NULL) {
                    move += boss->pPlayer->subOffset;
                }
                printf("boss_ending event=ranged-kill id=%d frame=%d "
                       "move=%d of %d actor=%d\n", review->placements[i],
                       frame, move, (int)boss->pPlayer->maxMotions,
                       (int)boss->pPlayer->playerID);
                (void)game_gSetEnergy(boss->pPlayer->playernum, 0);
                if (move >= 0 && move < boss->pPlayer->maxMotions) {
                    (void)animctrl_MotionNoLock(
                        &boss->pPlayer->playerRoot,
                        &boss->pPlayer->paMotions[move]);
                }
                if (boss->pPlayer->playerID == 35) boss->exit_flag = 1;
                boss->pPlayer->groundDelay = gGlobalTimer + UINT32_C(0x2800);
                boss->pPlayer->pFlags |= UINT32_C(0x400);
            }
            continue;
        }
        /* An arena camera override is normal in a fight; only a script that
         * holds the player blocks the approach. */
        if (physics != NULL && !placed && frame % 40 == 0 &&
            (runtime->player->pFlags & UINT32_C(2)) == 0) {
            FVECTOR position = physics->pos;
            position.vz += 80.0f;
            runtime->player->target = boss->pPlayer;
            pc_boss_ending_place(runtime, &position, &physics->pos);
            review->steadyFrames = 0;
            placed = 1;
        }
    }
    review->quiet = any_resting && !any_fighting;
    /* A boss that has not appeared may be waiting for the player to walk on
     * to its map trigger, so the walk may go ahead without it. */
    for (i = 0; i < review->count; ++i) {
        any_seen |= review->seen[i] && !review->watchOnly[i];
    }
    if (!all_dead || (unseen &&
        (!any_seen || review->afterNext >= review->afterCount))) return;
    if (review->clearFrame == 0) {
        review->clearFrame = frame;
        printf("boss_ending event=all-defeated frame=%d\n", frame);
    }
    if (review->afterNext < review->afterCount && !locked &&
        frame >= review->clearFrame + 120 * (review->afterNext + 1)) {
        FVECTOR *position = &review->after[review->afterNext++];
        pc_boss_ending_place(runtime, position, NULL);
        printf("boss_ending event=walk-to frame=%d loc=%.0f/%.0f/%.0f\n",
               frame, position->vx, position->vy, position->vz);
    }
}

int main(int argc, char **argv)
{
    JPBGameRuntime runtime;
    JPBSoftwareFramebuffer framebuffer;
    JPBSoftwareRenderStats stats = {0};
    JPBPCAudio *audio = NULL;
    JPBPCAudioStats audio_stats = {0};
    PcInput input = {0};
    PcMoviePlayback movie_playback = {0};
    JPBMenuPlatformHooks menu_hooks = {0};
    JPBPlatformAchievementHooks achievement_hooks = {0};
    PcAchievementHarness achievement_harness = {0};
    LARGE_INTEGER frequency;
    LARGE_INTEGER previous;
    uint32_t *pixels = NULL;
    uint32_t *title_pixels = NULL;
    PcMenuTextureCache *menu_texture_cache = NULL;
    PcPlayerSaberDiagnostics saber_diagnostics = {0};
    PcPlayerSaberActionDiagnostics saber_action_diagnostics = {0};
    PcPlayerSaberDiagnostics second_saber_diagnostics = {
        .playerModel = -1
    };
    PcPlayerSaberActionDiagnostics second_saber_action_diagnostics = {
        .playerModel = -1
    };
    PcDefaultAssets default_assets;
    PcPlayerAssets selected_player_assets;
    PcPlayerAssets validation_player_two_assets;
    const char *mesh_path;
    const char *cad_path = NULL;
    const char *bmd_path = NULL;
    const char *cmb_path = NULL;
    const char *enemy_cad_path = NULL;
    const char *enemy_bmd_path = NULL;
    const char *player_two_cad_path = NULL;
    const char *player_two_bmd_path = NULL;
    const char *player_two_cmb_path = NULL;
    int player_model = 0;
    int player_model_override = 0;
    PcPlayerSaberColorMode player_saber_color_mode =
        PC_PLAYER_SABER_COLOR_CURRENT;
    int player_two_model = 1;
    const char *output_path = NULL;
    const char *session_review_prefix = NULL;
    unsigned session_attack_frames = 0;
    const char *load_screen_output_path = NULL;
    int frame_limit = 0;
    int frame_count = 0;
    int index;
    int result;
    int target_clipped = 1;
    FVECTOR target_screen = {0};
    FVECTOR target_view = {0};
    FVECTOR initial_position = {0};
    FVECTOR run_origin = {0};
    int run_origin_facing = 0;
    int jump_airborne_frames = 0;
    int camera_dolly_override = -1;
    int camera_diagnostics = 0;
    int collision_diagnostics = 0;
    const char *camera_region_sweep_path = NULL;
    uint32_t camera_ai_event_sequence = 0;
    const char *input_trail_path = NULL;
    FILE *input_trail_file = NULL;
    int input_trail_armed = 0;
    int input_trail_start_frame = 0;
    int enemy_placement_diagnostics = 0;
    int mute = 0;
    int audio_output_enabled = 1;
    unsigned audio_generation_count = 0;
    int title_active = 0;
    int title_diagnostic = 0;
    int front_end_flow = 0;
    int front_end_flow_forced = 0;
    int front_end_playable_handoff = 0;
    const char *quickload_level = NULL;
    const char *persistence_directory = NULL;
    const char *validate_player_two_sound = NULL;
    char validated_player_two_sound_path[MAX_PATH] = {0};
    int player_two_audio_validated = 0;
    int using_installed_assets = 0;
    int title_character_select = 0;
    int title_character_select_completed = 0;
    int framebuffer_width = PC_FRAMEBUFFER_WIDTH;
    int framebuffer_height = PC_FRAMEBUFFER_HEIGHT;
    int framebuffer_size_explicit = 0;
    int title_level_select = 0;
    int review_level_complete = 0;
    int review_fed_ending = 0;
    int review_fighter_audio = 0;
    int review_score = 20000;
    int review_complete_level = 1;
    int review_disable_ai = 0;
    int review_menu = -1;
    int title_main_select = -1;
    int title_valid_save = 0;
    int synthetic_input_requested = 0;
    int death_restart_injected = 0;
    int death_restart_observed = 0;
    int death_restart_expected_energy = 0;
    int death_restart_expected_continues = 0;
    powerPoop *death_restart_powerup = NULL;
    int spawn_position_explicit = 0;
    FVECTOR spawn_position = {0};
    int force_enemy_placement = -1;
    int force_enemy_energy = -1;
    int invincible = 0;
    PcBossEndingReview boss_ending = {0};
    int game_counter = -1;
    int force_enemy_mode = -1;
    int force_enemy_counter_index = -1;
    int force_enemy_counter_value = 0;
    int validate_enemy_class_placement = -1;
    int validate_enemy_death_placement = -1;
    int validate_fed_hover_boss_intro = 0;
    int enemy_death_saw_active = 0;
    int enemy_death_identity_mismatch = 0;
    int enemy_death_initial_energy = -1;
    int enemy_death_min_energy = INT_MAX;
    int enemy_death_saw_retired = 0;
    uint32_t fed_hover_boss_dolly_mask = 0;
    int fed_hover_boss_saw_lock = 0;
    int fed_hover_boss_saw_release = 0;
    int fed_hover_boss_saw_active = 0;
    int fed_hover_boss_saw_controller_protected = 0;
    int fed_hover_boss_complete_frame = -1;
    int enemy_death_complete_frame = -1;
    int overlay_mode_override = -1;
    unsigned presentation_frame_count = 0;
    unsigned gameplay_handoff_count = 0;
    PcLoadScreenPresentation load_screen_presentation = {0};
    int presentation_hardware = 0;
    char presentation_backend[160] = "headless";
    long presentation_error = 0;
    size_t hardware_world_depth_pixels = 0;
    int hardware_world_depth_valid = 0;
    int exit_code;
    int steam_services_initialized = 0;
    int achievement_harness_installed = 0;
    playerObject *resource_second_player = NULL;
    JPBSoftwareOwnedLevelMesh jpx_hardware_level = {0};
#if defined(JPB_PC_HAS_UFBX)
    JPBPcFbxLevel fbx_level = {0};
    int fbx_level_loaded = 0;
#endif

    if (argc == 2 && strcmp(argv[1], "--test-two-player-input-lifecycle") == 0) {
        return pc_test_two_player_input_lifecycle();
    }
    input.controllerConfigOverride[0] = -1;
    input.controllerConfigOverride[1] = -1;
    input.fedTraversalTargetPlacement = -1;
    jpb_PCLogStart(argc, argv);
    pc_configure_failure_mode();
    {
        char mod_root[JPB_MOD_PATH];
        char mod_error[1024];
        int no_mods = 0, arg;
        if (argc > 1 && argv[1][0] != '-') pc_set_asset_root_from_world_path(argv[1]);
        if (!pc_get_asset_directory(mod_root, sizeof(mod_root))) return 2;
        for (arg = 1; arg < argc; ++arg) {
            if (strcmp(argv[arg], "--no-mods") == 0) no_mods = 1;
            else if (strcmp(argv[arg], "--mods-root") == 0 && arg + 1 < argc) {
                if (strlen(argv[arg + 1]) >= sizeof(mod_root)) return 2;
                strcpy(mod_root, argv[++arg]);
            }
        }
        if (!no_mods && !jpb_ModsLoad(mod_root, mod_error, sizeof(mod_error))) {
            jpb_PCLog("mods rejected: %s", mod_error);
            fprintf(stderr, "mods rejected: %s\n", mod_error);
            return 2;
        }
        jpb_PCLog("mods loaded: characters=%zu root=%s", jpb_ModsCount(), mod_root);
        if (!pc_get_asset_directory(mod_root, sizeof(mod_root)) ||
            !jpb_ModsSetAssetRoot(mod_root)) return 2;
    }
    jpb_GameRuntimeSetImageHooks(
        jpb_PCInspectImageWIC, jpb_PCLoadImageWIC);
    jpb_PCLog("startup: resolving assets");
    memset(&default_assets, 0, sizeof(default_assets));
    memset(&selected_player_assets, 0, sizeof(selected_player_assets));
    memset(
        &validation_player_two_assets,
        0,
        sizeof(validation_player_two_assets));
    if (argc < 2 || argv[1][0] == '-') {
        if (!pc_configure_default_assets(&default_assets)) {
            fputs(
                "default installed assets were not found beside the "
                "executable\n",
                stderr);
            return 2;
        }
        mesh_path = default_assets.mesh;
        cad_path = default_assets.cad;
        bmd_path = default_assets.bmd;
        cmb_path = default_assets.cmb;
        enemy_cad_path = default_assets.enemyCad;
        enemy_bmd_path = default_assets.enemyBmd;
        using_installed_assets = 1;
        title_active = 1;
        front_end_flow = 1;
        jpb_PCLog("startup: installed assets found; front end enabled");
        index = 1;
    } else {
        mesh_path = argv[1];
        (void)pc_set_asset_root_from_world_path(mesh_path);
        index = 2;
    }
    for (; index < argc; ++index) {
        if (strcmp(argv[index], "--no-mods") == 0) {
            /* Applied before resolving startup assets. */
        } else if (strcmp(argv[index], "--mods-root") == 0 && index + 1 < argc) {
            ++index;
        } else if (strcmp(argv[index], "--headless") == 0) {
            input.headless = 1;
        } else if (strcmp(argv[index], "--hidden-window") == 0) {
            input.hiddenWindow = 1;
        } else if (strcmp(argv[index], "--control-harness") == 0) {
            input.scriptedInput = 1;
        } else if (strcmp(argv[index], "--scripted-input") == 0) {
            fputs(
                "--scripted-input is no longer accepted; "
                "use --control-harness for simulated input\n",
                stderr);
            return 2;
        } else if (strcmp(
                       argv[index],
                       "--enemy-placement-diagnostics") == 0) {
            enemy_placement_diagnostics = 1;
        } else if (strcmp(argv[index], "--profile-runtime") == 0) {
            input.profileRuntime = 1;
        } else if (strcmp(argv[index], "--quickload") == 0 &&
                   index + 1 < argc) {
            quickload_level = argv[++index];
        } else if (strcmp(argv[index], "--overlay-mode") == 0 &&
                   index + 1 < argc) {
            overlay_mode_override = atoi(argv[++index]);
            if (overlay_mode_override < 0 ||
                overlay_mode_override > 2) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--review-disable-ai") == 0) {
            review_disable_ai = 1;
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-fed-ending") == 0 ||
                   strcmp(argv[index], "--review-fed-ending-two-player") == 0) {
            review_fed_ending = 1;
            review_level_complete =
                strcmp(argv[index], "--review-fed-ending-two-player") == 0 ? 2 : 1;
            force_enemy_placement = 166;
            spawn_position_explicit = 1;
            spawn_position = (FVECTOR){-22656, 5376, -9856};
            synthetic_input_requested = 1;
            title_active = 1;
            front_end_flow = 1;
        } else if (strcmp(argv[index], "--review-fighter-audio") == 0) {
            review_fighter_audio = 1;
        } else if (strcmp(argv[index], "--review-menu") == 0 && index + 1 < argc) {
            review_menu = (int)strtoul(argv[++index], NULL, 0);
            title_active = 1;
            title_diagnostic = 1;
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-level-complete") == 0 ||
                   strcmp(argv[index], "--review-level-complete-two-player") == 0) {
            review_level_complete =
                strcmp(argv[index], "--review-level-complete-two-player") == 0 ? 2 : 1;
            synthetic_input_requested = 1;
            title_active = 1;
            front_end_flow = 1;
        } else if (strcmp(argv[index], "--review-score") == 0 && index + 1 < argc) {
            review_score = atoi(argv[++index]);
            if (review_score < 0 || review_score > 999999) return 2;
        } else if (strcmp(argv[index], "--review-complete-level") == 0 &&
                   index + 1 < argc) {
            review_complete_level = atoi(argv[++index]);
            if (review_complete_level < 1 || review_complete_level > 15)
                return 2;
        } else if (strcmp(argv[index], "--title") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = front_end_flow_forced;
        } else if (strcmp(argv[index], "--title-main-select") == 0 &&
                   index + 1 < argc) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = front_end_flow_forced;
            title_main_select = atoi(argv[++index]);
            if (title_main_select < 0 || title_main_select > 7) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--title-valid-save") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = front_end_flow_forced;
            title_valid_save = 1;
        } else if (strcmp(argv[index], "--front-end-flow") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow_forced = 1;
            front_end_flow = 1;
        } else if (strcmp(
                       argv[index],
                       "--title-character-select") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = 0;
            title_character_select = 1;
        } else if (strcmp(
                       argv[index],
                       "--title-character-select-completed") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = 0;
            title_character_select = 1;
            title_character_select_completed = 1;
        } else if (strcmp(
                       argv[index],
                       "--title-character-select-two-player") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = 0;
            title_character_select = 2;
        } else if (strcmp(
                       argv[index],
                       "--title-character-select-two-player-completed") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = 0;
            title_character_select = 2;
            title_character_select_completed = 1;
        } else if (strcmp(
                       argv[index],
                       "--title-level-select") == 0) {
            title_active = 1;
            title_diagnostic = 1;
            front_end_flow = 0;
            title_level_select = 1;
        } else if (strcmp(argv[index], "--mute") == 0) {
            mute = 1;
        } else if (strcmp(argv[index], "--silent-audio") == 0) {
            audio_output_enabled = 0;
        } else if (strcmp(argv[index], "--movie-timing-probe") == 0) {
            movie_playback.timingProbe = 1;
        } else if (strcmp(argv[index], "--movie-timing-stall-ms") == 0 &&
                   index + 1 < argc) {
            int stall_ms = atoi(argv[++index]);
            if (stall_ms < 1 || stall_ms > 2000) return 2;
            movie_playback.timingStallMs = (unsigned)stall_ms;
        } else if (strcmp(
                       argv[index],
                       "--persistence-directory") == 0 &&
                   index + 1 < argc) {
            persistence_directory = argv[++index];
        } else if (strcmp(argv[index], "--control-scheme") == 0 &&
                   index + 2 < argc) {
            int player_index;
            int scheme;

            if (!pc_parse_control_scheme_override(
                    argv[index + 1],
                    argv[index + 2],
                    &player_index,
                    &scheme)) {
                pc_print_usage(argv[0]);
                return 2;
            }
            input.controllerConfigOverride[player_index] = scheme;
            index += 2;
        } else if (strcmp(argv[index], "--headless-move") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_UP;
        } else if (strcmp(argv[index], "--headless-left") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_RIGHT;
        } else if (strcmp(argv[index], "--headless-down") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_DOWN;
        } else if (strcmp(argv[index], "--headless-right") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_LEFT;
        } else if (strcmp(argv[index], "--headless-attack") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_COMBO_NORTH;
        } else if (strcmp(argv[index], "--headless-block") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_BLOCK;
        } else if (strcmp(argv[index], "--headless-lock") == 0) {
            synthetic_input_requested = 1;
            input.headlessBits |= JPB_PAD_LOCK_ON;
        } else if (strcmp(argv[index], "--validate-combat") == 0) {
            input.validateCombat = 1;
        } else if (strcmp(argv[index], "--validate-jump") == 0) {
            input.validateJump = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-multi-enemy") == 0) {
            input.validateMultiEnemy = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-radar") == 0) {
            input.validateRadar = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-radar-1080") == 0) {
            input.validateRadar1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-core") == 0) {
            input.validateHudCore = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-core-1080") == 0) {
            input.validateHudCore1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-normal") == 0) {
            input.validateHudNormal = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-normal-1080") == 0) {
            input.validateHudNormal1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-normal-proof-1080") == 0) {
            input.validateHudNormalProof1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-p2-core") == 0) {
            input.validateHudP2Core = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-p2-core-1080") == 0) {
            input.validateHudP2Core1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-continue") == 0) {
            input.validateHudContinue = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-continue-1080") == 0) {
            input.validateHudContinue1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-rescue") == 0) {
            input.validateHudRescue = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-rescue-1080") == 0) {
            input.validateHudRescue1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-pilot-counter") == 0) {
            input.validateHudPilotCounter = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-pilot-counter-1080") == 0) {
            input.validateHudPilotCounter1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown") == 0) {
            input.validateHudCountdown = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-1080") == 0) {
            input.validateHudCountdown1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-kill") == 0) {
            input.validateHudCountdownKill = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-kill-1080") == 0) {
            input.validateHudCountdownKill1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-success") == 0) {
            input.validateHudCountdownSuccess = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-success-1080") == 0) {
            input.validateHudCountdownSuccess1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-fail") == 0) {
            input.validateHudCountdownFail = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-countdown-fail-1080") == 0) {
            input.validateHudCountdownFail1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-hangar") == 0) {
            input.validateHudHangar = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-hangar-1080") == 0) {
            input.validateHudHangar1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-arena") == 0) {
            input.validateHudArena = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-arena-1080") == 0) {
            input.validateHudArena1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-mini4") == 0) {
            input.validateHudMini4 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-mini4-1080") == 0) {
            input.validateHudMini41080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage") == 0) {
            input.validateHudDamage = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-1080") == 0) {
            input.validateHudDamage1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-compact") == 0) {
            input.validateHudDamageCompact = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-compact-1080") == 0) {
            input.validateHudDamageCompact1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-p2") == 0) {
            input.validateHudDamageP2 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-p2-1080") == 0) {
            input.validateHudDamageP21080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-p2-compact") == 0) {
            input.validateHudDamageP2Compact = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-damage-p2-compact-1080") == 0) {
            input.validateHudDamageP2Compact1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-kadu") == 0) {
            input.validateHudKadu = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-kadu-1080") == 0) {
            input.validateHudKadu1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-offscreen") == 0) {
            input.validateHudOffscreen = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-offscreen-1080") == 0) {
            input.validateHudOffscreen1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-lifetile") == 0) {
            input.validateHudLifeTile = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-lifetile-1080") == 0) {
            input.validateHudLifeTile1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-lifetile-projected") == 0) {
            input.validateHudProjectedLifeTile = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-lifetile-projected-1080") == 0) {
            input.validateHudProjectedLifeTile1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-debug-labels") == 0) {
            input.validateHudDebugLabels = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-debug-labels-1080") == 0) {
            input.validateHudDebugLabels1080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-debug-labels3") == 0) {
            input.validateHudDebugLabels3 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-debug-labels3-1080") == 0) {
            input.validateHudDebugLabels31080 = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-hud-owner-coverage") == 0) {
            input.validateHudOwnerCoverage = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-teleport") == 0) {
            input.validateTeleport = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-death-restart") == 0) {
            input.validateDeathRestart = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-palace-lifecycle") == 0) {
            input.validatePalaceLifecycle = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-camera-follow") == 0) {
            input.validateCameraFollow = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-title-audio") == 0) {
            input.validateTitleAudio = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-title-movie") == 0 &&
                   index + 1 < argc) {
            input.validateTitleMovie = 1;
            input.validateTitleMovieIndex =
                (unsigned)strtoul(argv[++index], NULL, 0);
        } else if (strcmp(
                       argv[index],
                       "--validate-player-saber") == 0) {
            input.validatePlayerSaber = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-player-projectile") == 0) {
            input.validatePlayerProjectile = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-presentation-handoff") == 0) {
            input.validatePresentationHandoff = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-audio-handoff") == 0) {
            input.validateAudioHandoff = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-persistence-handoff") == 0) {
            input.validatePersistenceHandoff = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-neutral-handoff") == 0) {
            input.validateNeutralHandoff = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-player-two-sound") == 0 &&
                   index + 1 < argc) {
            validate_player_two_sound = argv[++index];
        } else if (strcmp(
                       argv[index],
                       "--headless-maximum-progression") == 0) {
            input.headlessMaximumProgression = 1;
        } else if (strcmp(
                       argv[index],
                       "--fed-traversal-harness") == 0) {
            synthetic_input_requested = 1;
            input.fedTraversalHarness = 1;
        } else if (strcmp(
                       argv[index],
                       "--fed-projectile-soak-harness") == 0) {
            synthetic_input_requested = 1;
            input.fedTraversalHarness = 1;
            input.fedProjectileSoakHarness = 1;
        } else if (strcmp(
                       argv[index],
                       "--fed-traversal-target-placement") == 0 &&
                   index + 1 < argc) {
            synthetic_input_requested = 1;
            input.fedTraversalTargetPlacement = atoi(argv[++index]);
            if (input.fedTraversalTargetPlacement < 0) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(
                       argv[index],
                       "--require-fbx-level") == 0) {
            input.requireFbxLevel = 1;
        } else if (strcmp(argv[index], "--spawn-position") == 0 &&
                   index + 3 < argc) {
            const char *arg_x = argv[index + 1];
            const char *arg_y = argv[index + 2];
            const char *arg_z = argv[index + 3];
            char *end_x = NULL;
            char *end_y = NULL;
            char *end_z = NULL;

            spawn_position.vx = (float)strtod(arg_x, &end_x);
            spawn_position.vy = (float)strtod(arg_y, &end_y);
            spawn_position.vz = (float)strtod(arg_z, &end_z);
            if (end_x == arg_x || *end_x != '\0' ||
                end_y == arg_y || *end_y != '\0' ||
                end_z == arg_z || *end_z != '\0') {
                pc_print_usage(argv[0]);
                return 2;
            }
            index += 3;
            spawn_position_explicit = 1;
        } else if (strcmp(argv[index], "--force-enemy-placement") == 0 &&
                   index + 1 < argc) {
            force_enemy_placement = atoi(argv[++index]);
            if (force_enemy_placement < 0) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--review-boss-ending") == 0 &&
                   index + 1 < argc && boss_ending.count < 24) {
            boss_ending.placements[boss_ending.count++] = atoi(argv[++index]);
            invincible = 1;
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-drain") == 0 &&
                   index + 1 < argc) {
            boss_ending.drain = atoi(argv[++index]);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-watch") == 0 &&
                   index + 1 < argc && boss_ending.count < 24) {
            boss_ending.watchOnly[boss_ending.count] = 1;
            boss_ending.placements[boss_ending.count++] =
                atoi(argv[++index]);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-ranged") == 0) {
            boss_ending.ranged = 1;
        } else if (strcmp(argv[index], "--review-boss-flag") == 0 &&
                   index + 1 < argc) {
            boss_ending.flag = atoi(argv[++index]);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-rest-step") == 0 &&
                   index + 1 < argc) {
            boss_ending.restSteps |= UINT32_C(1) << (atoi(argv[++index]) & 31);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-before") == 0 &&
                   index + 3 < argc && boss_ending.beforeCount < 8) {
            FVECTOR *before = &boss_ending.before[boss_ending.beforeCount++];
            before->vx = (float)atof(argv[++index]);
            before->vy = (float)atof(argv[++index]);
            before->vz = (float)atof(argv[++index]);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--review-boss-after") == 0 &&
                   index + 3 < argc && boss_ending.afterCount < 8) {
            FVECTOR *after = &boss_ending.after[boss_ending.afterCount++];
            after->vx = (float)atof(argv[++index]);
            after->vy = (float)atof(argv[++index]);
            after->vz = (float)atof(argv[++index]);
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--invincible") == 0) {
            invincible = 1;
        } else if (strcmp(argv[index], "--game-counter") == 0 &&
                   index + 1 < argc) {
            game_counter = atoi(argv[++index]);
        } else if (strcmp(argv[index], "--force-enemy-mode") == 0 &&
                   index + 1 < argc) {
            force_enemy_mode = atoi(argv[++index]);
        } else if (strcmp(argv[index], "--force-enemy-counter") == 0 &&
                   index + 2 < argc) {
            force_enemy_counter_index = atoi(argv[++index]);
            force_enemy_counter_value = atoi(argv[++index]);
        } else if (strcmp(argv[index], "--force-enemy-energy") == 0 &&
                   index + 1 < argc) {
            synthetic_input_requested = 1;
            force_enemy_energy = atoi(argv[++index]);
            if (force_enemy_energy < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(
                       argv[index],
                       "--validate-enemy-class-placement") == 0 &&
                   index + 1 < argc) {
            validate_enemy_class_placement = atoi(argv[++index]);
            if (validate_enemy_class_placement < 0) {
                pc_print_usage(argv[0]);
                return 2;
            }
            force_enemy_placement = validate_enemy_class_placement;
        } else if (strcmp(
                       argv[index],
                       "--validate-enemy-death-placement") == 0 &&
                   index + 1 < argc) {
            validate_enemy_death_placement = atoi(argv[++index]);
            if (validate_enemy_death_placement < 0) {
                pc_print_usage(argv[0]);
                return 2;
            }
            synthetic_input_requested = 1;
            input.validateCombat = 1;
        } else if (strcmp(
                       argv[index],
                       "--validate-fed-hover-boss-intro") == 0) {
            validate_fed_hover_boss_intro = 1;
            synthetic_input_requested = 1;
        } else if (strcmp(argv[index], "--camera-dolly") == 0 &&
                   index + 1 < argc) {
            camera_dolly_override = atoi(argv[++index]);
            if (camera_dolly_override < 1 ||
                camera_dolly_override > UINT8_MAX) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(
                       argv[index],
                       "--camera-diagnostics") == 0) {
            camera_diagnostics = 1;
        } else if (strcmp(
                       argv[index],
                       "--collision-diagnostics") == 0) {
            collision_diagnostics = 1;
        } else if (strcmp(
                       argv[index],
                       "--camera-region-sweep") == 0 &&
                   index + 1 < argc) {
            camera_region_sweep_path = argv[++index];
        } else if (strcmp(argv[index], "--record-input-trail") == 0 &&
                   index + 1 < argc) {
            input_trail_path = argv[++index];
            camera_diagnostics = 1;
        } else if (strcmp(
                       argv[index],
                       "--replay-retail-input") == 0 &&
                   index + 1 < argc) {
            const char *path = argv[++index];

            if (strlen(path) >= sizeof(input.retailReplayPath)) {
                fputs("retail input replay path is too long\n", stderr);
                return 2;
            }
            (void)snprintf(
                input.retailReplayPath,
                sizeof(input.retailReplayPath),
                "%s",
                path);
            input.retailReplayEnabled = 1;
            synthetic_input_requested = 1;
            camera_diagnostics = 1;
        } else if (strcmp(
                       argv[index],
                       "--cycle-input-phases") == 0) {
            synthetic_input_requested = 1;
            input.cycleInputPhases = 1;
        } else if (strcmp(
                       argv[index],
                       "--headless-stick-pair") == 0 &&
                   index + 5 < argc) {
            PcHeadlessPhase *phase;

            synthetic_input_requested = 1;
            if (input.phaseCount >= PC_HEADLESS_PHASE_CAPACITY) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase = &input.phases[input.phaseCount];
            memset(phase, 0, sizeof(*phase));
            phase->independentPlayers = 1;
            phase->xinputMask = UINT8_C(3);
            if (!pc_parse_i16(
                    argv[++index], &phase->gamepads[0].thumbLX) ||
                !pc_parse_i16(
                    argv[++index], &phase->gamepads[0].thumbLY) ||
                !pc_parse_i16(
                    argv[++index], &phase->gamepads[1].thumbLX) ||
                !pc_parse_i16(
                    argv[++index], &phase->gamepads[1].thumbLY)) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase->frames = atoi(argv[++index]);
            if (phase->frames < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
            ++input.phaseCount;
        } else if (
            strcmp(argv[index], "--headless-keyboard-phase") == 0 &&
            index + 2 < argc) {
            PcHeadlessPhase *phase;

            synthetic_input_requested = 1;
            if (input.phaseCount >= PC_HEADLESS_PHASE_CAPACITY) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase = &input.phases[input.phaseCount];
            memset(phase, 0, sizeof(*phase));
            phase->independentPlayers = 1;
            phase->keyboardMask = UINT8_C(1);
            if (!pc_parse_headless_keyboard(
                    argv[++index], &phase->keyboard)) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase->frames = atoi(argv[++index]);
            if (phase->frames < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
            ++input.phaseCount;
        } else if (
            (strcmp(argv[index], "--headless-xinput-phase") == 0 &&
             index + 2 < argc) ||
            (strcmp(argv[index], "--headless-xinput-phase-pair") == 0 &&
             index + 3 < argc)) {
            PcHeadlessPhase *phase;
            int paired = strcmp(
                argv[index], "--headless-xinput-phase-pair") == 0;

            synthetic_input_requested = 1;
            if (input.phaseCount >= PC_HEADLESS_PHASE_CAPACITY) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase = &input.phases[input.phaseCount];
            memset(phase, 0, sizeof(*phase));
            phase->independentPlayers = 1;
            phase->xinputMask = paired ? UINT8_C(3) : UINT8_C(1);
            if (!pc_parse_headless_xinput_buttons(
                    argv[++index], &phase->gamepads[0]) ||
                (paired && !pc_parse_headless_xinput_buttons(
                    argv[++index], &phase->gamepads[1]))) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase->frames = atoi(argv[++index]);
            if (phase->frames < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
            ++input.phaseCount;
        } else if ((strcmp(
                        argv[index],
                        "--headless-phase-pair") == 0 ||
                    strcmp(
                        argv[index],
                        "--input-phase-pair") == 0) &&
                   index + 3 < argc) {
            PcHeadlessPhase *phase;

            synthetic_input_requested = 1;
            if (input.phaseCount >= PC_HEADLESS_PHASE_CAPACITY) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase = &input.phases[input.phaseCount];
            memset(phase, 0, sizeof(*phase));
            phase->independentPlayers = 1;
            if (!pc_parse_headless_buttons(
                    argv[++index], &phase->bits) ||
                !pc_parse_headless_buttons(
                    argv[++index], &phase->playerTwoBits)) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase->frames = atoi(argv[++index]);
            if (phase->frames < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
            ++input.phaseCount;
        } else if ((strcmp(argv[index], "--headless-phase") == 0 ||
                    strcmp(argv[index], "--headless-phase-p1") == 0 ||
                    strcmp(argv[index], "--headless-phase-p2") == 0 ||
                    strcmp(argv[index], "--input-phase") == 0 ||
                    strcmp(argv[index], "--input-phase-p1") == 0 ||
                    strcmp(argv[index], "--input-phase-p2") == 0) &&
                   index + 2 < argc) {
            PcHeadlessPhase *phase;
            int phase_player =
                (strcmp(argv[index], "--headless-phase-p1") == 0 ||
                 strcmp(argv[index], "--input-phase-p1") == 0)
                    ? 0
                    : ((strcmp(argv[index], "--headless-phase-p2") == 0 ||
                        strcmp(argv[index], "--input-phase-p2") == 0)
                           ? 1 : -1);
            uint32_t phase_bits;

            synthetic_input_requested = 1;
            if (input.phaseCount >=
                PC_HEADLESS_PHASE_CAPACITY) {
                pc_print_usage(argv[0]);
                return 2;
            }
            phase = &input.phases[input.phaseCount];
            memset(phase, 0, sizeof(*phase));
            phase->independentPlayers = phase_player >= 0;
            if (!pc_parse_headless_buttons(
                    argv[++index], &phase_bits)) {
                pc_print_usage(argv[0]);
                return 2;
            }
            if (phase_player < 0) {
                phase->bits = phase_bits;
            } else {
                if (phase_player == 0) {
                    phase->bits = phase_bits;
                } else {
                    phase->playerTwoBits = phase_bits;
                }
            }
            phase->frames = atoi(argv[++index]);
            if (phase->frames < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
            ++input.phaseCount;
        } else if (strcmp(argv[index], "--cad") == 0 &&
                   index + 1 < argc) {
            cad_path = argv[++index];
        } else if (strcmp(argv[index], "--bmd") == 0 &&
                   index + 1 < argc) {
            bmd_path = argv[++index];
        } else if (strcmp(argv[index], "--cmb") == 0 &&
                   index + 1 < argc) {
            cmb_path = argv[++index];
        } else if (strcmp(argv[index], "--player-model") == 0 &&
                   index + 1 < argc) {
            player_model = atoi(argv[++index]);
            player_model_override = 1;
            if (player_model < 0 ||
                (player_model >= JPB_MODEL_NAME_COUNT && !jpb_ModCharacterById(player_model))) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--player-saber-color") == 0 &&
                   index + 1 < argc) {
            if (!pc_parse_player_saber_color_mode(
                    argv[++index], &player_saber_color_mode)) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--player-two-cad") == 0 &&
                   index + 1 < argc) {
            player_two_cad_path = argv[++index];
        } else if (strcmp(argv[index], "--player-two-bmd") == 0 &&
                   index + 1 < argc) {
            player_two_bmd_path = argv[++index];
        } else if (strcmp(argv[index], "--player-two-cmb") == 0 &&
                   index + 1 < argc) {
            player_two_cmb_path = argv[++index];
        } else if (strcmp(argv[index], "--player-two-model") == 0 &&
                   index + 1 < argc) {
            player_two_model = atoi(argv[++index]);
            if (player_two_model < 0 ||
                (player_two_model >= JPB_MODEL_NAME_COUNT && !jpb_ModCharacterById(player_two_model))) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--enemy-cad") == 0 &&
                   index + 1 < argc) {
            enemy_cad_path = argv[++index];
        } else if (strcmp(argv[index], "--enemy-bmd") == 0 &&
                   index + 1 < argc) {
            enemy_bmd_path = argv[++index];
        } else if (strcmp(argv[index], "--animation-blend-ms") == 0 && index + 1 < argc) {
            char *end = NULL;
            double milliseconds = strtod(argv[++index], &end);
            if (end == argv[index] || *end != '\0' || !isfinite(milliseconds) || milliseconds < 0.0 || milliseconds > 250.0) {
                fputs("--animation-blend-ms requires 0..250\n", stderr);
                return 2;
            }
            jpb_AnimationSetBlendSeconds((float)(milliseconds / 1000.0));
        } else if (strcmp(argv[index], "--frames") == 0 &&
                   index + 1 < argc) {
            frame_limit = atoi(argv[++index]);
            if (frame_limit < 1) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[index], "--output") == 0 &&
                   index + 1 < argc) {
            output_path = argv[++index];
        } else if (strcmp(argv[index], "--session-review-prefix") == 0 &&
                   index + 1 < argc) {
            session_review_prefix = argv[++index];
        } else if (strcmp(
                       argv[index], "--load-screen-output") == 0 &&
                   index + 1 < argc) {
            load_screen_output_path = argv[++index];
        } else if (strcmp(argv[index], "--framebuffer-size") == 0 &&
                   index + 2 < argc) {
            framebuffer_size_explicit = 1;
            framebuffer_width = atoi(argv[++index]);
            framebuffer_height = atoi(argv[++index]);
            if (framebuffer_width < 320 ||
                framebuffer_width > 3840 ||
                framebuffer_height < 240 ||
                framebuffer_height > 2160) {
                pc_print_usage(argv[0]);
                return 2;
            }
        } else {
            pc_print_usage(argv[0]);
            return 2;
        }
    }
    jpb_PhysicsSetCollisionDiagnosticsObject(
        collision_diagnostics ? 0 : -1);
    if (quickload_level != NULL) {
        if (title_diagnostic && review_menu < 0) {
            fputs(
                "--quickload cannot be combined with a title "
                "diagnostic switch\n",
                stderr);
            return 2;
        }
        if (!using_installed_assets ||
            !pc_configure_level_asset(
                default_assets.mesh,
                sizeof(default_assets.mesh),
                quickload_level)) {
            fprintf(
                stderr,
                "unknown or unavailable installed level for --quickload: "
                "%s\n",
                quickload_level);
            return 2;
        }
        mesh_path = default_assets.mesh;
        title_active = review_menu >= 0;
        front_end_flow = 0;
    }
    if (player_model_override && using_installed_assets) {
        if (!pc_configure_player_assets(
                &selected_player_assets, player_model)) {
            fprintf(
                stderr,
                "installed player assets are unavailable for model %d\n",
                player_model);
            return 2;
        }
        cad_path = selected_player_assets.cad;
        bmd_path = selected_player_assets.bmd;
        cmb_path = selected_player_assets.cmb;
    }
    if ((quickload_level != NULL &&
         jpb_LevelIndexFromPath(mesh_path) == 25) ||
        review_level_complete == 2 ||
        input.validateHudP2Core ||
        input.validateHudP2Core1080 ||
        input.validateHudDamageP2 ||
        input.validateHudDamageP21080 ||
        input.validateHudDamageP2Compact ||
        input.validateHudDamageP2Compact1080) {
        if (player_two_cad_path == NULL &&
            !pc_configure_player_assets(
                &validation_player_two_assets,
                player_two_model)) {
            fputs(
                "two-player runtime could not resolve installed P2 assets\n",
                stderr);
            return 4;
        }
        if (player_two_cad_path == NULL) {
            player_two_cad_path = validation_player_two_assets.cad;
            player_two_bmd_path = validation_player_two_assets.bmd;
            player_two_cmb_path = validation_player_two_assets.cmb;
        }
    }
    if (jpb_ModCharacterById(player_two_model) != NULL && player_two_cad_path == NULL) {
        if (!pc_configure_player_assets(&validation_player_two_assets, player_two_model)) return 2;
        player_two_cad_path = validation_player_two_assets.cad;
        player_two_bmd_path = validation_player_two_assets.bmd;
        player_two_cmb_path = validation_player_two_assets.cmb;
    }
    jpb_EnemySetFrameProfileEnabled(input.profileRuntime);
    jpb_AnimSetForceProfileEnabled(input.profileRuntime);
    jpb_PlayerSetFrameProfileEnabled(input.profileRuntime);
    if (input.headless && frame_limit == 0) {
        frame_limit = 1;
    }
    if (synthetic_input_requested && !input.scriptedInput) {
        fputs(
            "simulated input switches require --control-harness\n",
            stderr);
        return 2;
    }
    if (review_fed_ending &&
        (quickload_level == NULL || strcmp(quickload_level, "fed") != 0 ||
         force_enemy_placement != 166)) {
        fputs("FED ending review requires --quickload fed and controller 166\n", stderr);
        return 2;
    }
    if (review_fighter_audio && (!input.scriptedInput || quickload_level == NULL ||
        strcmp(quickload_level, "fed") != 0 || force_enemy_placement != 128)) {
        fputs("fighter audio review requires --control-harness --quickload fed --force-enemy-placement 128\n", stderr);
        return 2;
    }
    if (force_enemy_energy >= 0 &&
        (!input.scriptedInput || force_enemy_placement < 0)) {
        fputs(
            "--force-enemy-energy requires a scripted forced placement "
            "with --control-harness\n",
            stderr);
        return 2;
    }
    if (input.retailReplayEnabled &&
        (!input.scriptedInput || quickload_level == NULL ||
         strcmp(quickload_level, "fed") != 0)) {
        fputs(
            "--replay-retail-input requires --control-harness and "
            "--quickload fed\n",
            stderr);
        return 2;
    }
    if (input.retailReplayEnabled && !pc_retail_replay_open(&input)) {
        fprintf(
            stderr,
            "could not load retail input replay: %s\n",
            input.retailReplayPath);
        pc_retail_replay_close(&input);
        return 2;
    }
    if (input.fedTraversalHarness &&
        (!input.headless || !input.scriptedInput ||
         quickload_level == NULL ||
         strcmp(quickload_level, "fed") != 0 ||
         input.phaseCount != 0)) {
        fputs(
            "--fed-traversal-harness requires headless FED quickload, "
            "--control-harness, and no fixed input phases\n",
            stderr);
        return 2;
    }
    if (input.fedTraversalTargetPlacement >= 0 &&
        !input.fedTraversalHarness) {
        fputs(
            "--fed-traversal-target-placement requires "
            "--fed-traversal-harness\n",
            stderr);
        return 2;
    }
    if (input.fedProjectileSoakHarness &&
        (input.fedTraversalTargetPlacement < 0 ||
         force_enemy_placement < 0)) {
        fputs(
            "--fed-projectile-soak-harness requires "
            "--fed-traversal-target-placement and "
            "--force-enemy-placement\n",
            stderr);
        return 2;
    }
    if (input.validateDeathRestart &&
        (!input.headless || !input.scriptedInput ||
         jpb_LevelIndexFromPath(mesh_path) != 1 || frame_limit < 2)) {
        fputs(
            "--validate-death-restart requires a headless FED run of at "
            "least two frames with --control-harness\n",
            stderr);
        return 2;
    }
    if (overlay_mode_override >= 0) {
        OptionStruct.overlayMode = (uint8_t)overlay_mode_override;
        defaultOptionStruct.overlayMode = (uint8_t)overlay_mode_override;
    }
    if (input.headless && input.hiddenWindow) {
        fputs(
            "--hidden-window cannot be combined with --headless\n",
            stderr);
        return 2;
    }
    input.movieAudioOutputEnabled =
        (!input.headless || movie_playback.timingProbe) && !mute && audio_output_enabled;
    if (movie_playback.timingProbe &&
        (!input.scriptedInput || !input.movieAudioOutputEnabled)) {
        fputs("--movie-timing-probe requires --control-harness and audio output\n", stderr);
        return 2;
    }
    if (movie_playback.timingStallMs != 0 && !movie_playback.timingProbe) {
        fputs("--movie-timing-stall-ms requires --movie-timing-probe\n", stderr);
        return 2;
    }
    if (input.validatePresentationHandoff &&
        (input.headless || !input.scriptedInput || frame_limit == 0)) {
        fputs(
            "--validate-presentation-handoff requires a finite "
            "interactive --control-harness run\n",
            stderr);
        return 2;
    }
    if (input.validateAudioHandoff &&
        (!input.validatePresentationHandoff || mute)) {
        fputs(
            "--validate-audio-handoff requires an unmuted "
            "--validate-presentation-handoff run\n",
            stderr);
        return 2;
    }
    if (input.validatePersistenceHandoff &&
        (!input.validatePresentationHandoff ||
         persistence_directory == NULL)) {
        fputs(
            "--validate-persistence-handoff requires "
            "--validate-presentation-handoff and an explicit "
            "--persistence-directory\n",
            stderr);
        return 2;
    }
    if (validate_player_two_sound != NULL &&
        !input.validateAudioHandoff) {
        fputs(
            "--validate-player-two-sound requires "
            "--validate-audio-handoff\n",
            stderr);
        return 2;
    }
    if (input.validateNeutralHandoff &&
        !input.validatePresentationHandoff) {
        fputs(
            "--validate-neutral-handoff requires "
            "--validate-presentation-handoff\n",
            stderr);
        return 2;
    }
    if (!input.headless && !input.hiddenWindow &&
        !framebuffer_size_explicit) {
        framebuffer_width = PC_VISIBLE_FRAMEBUFFER_WIDTH;
        framebuffer_height = PC_VISIBLE_FRAMEBUFFER_HEIGHT;
        jpb_PCLog(
            "visible source framebuffer default "
            "source=%dx%d",
            framebuffer_width,
            framebuffer_height);
    }
    pixels = (uint32_t *)malloc(
        (size_t)framebuffer_width *
        framebuffer_height *
        sizeof(*pixels));
    if (pixels == NULL) {
        fputs("could not allocate PC framebuffer\n", stderr);
        return 3;
    }
    framebuffer.pixels = pixels;
    framebuffer.width = framebuffer_width;
    framebuffer.height = framebuffer_height;
    framebuffer.stridePixels = framebuffer_width;
    pc_update_valid_resolutions();
    if (!pc_select_startup_resolution(
            framebuffer.width, framebuffer.height)) {
        jpb_PCLog(
            "active source framebuffer is not a selectable display mode "
            "source=%dx%d",
            framebuffer.width,
            framebuffer.height);
    }
    input.moviePlayback = &movie_playback;
    input.movieFramebufferWidth = framebuffer.width;
    input.movieFramebufferHeight = framebuffer.height;
    /* Hidden presentation tests omit persistence unless an explicit isolated
     * directory is supplied. They never fall back to the executable's save
     * directory. */
    if (persistence_directory != NULL &&
        !pc_configure_persistence_directory(
            &input, persistence_directory)) {
        fprintf(
            stderr,
            "could not initialize explicit persistence directory: %s\n",
            persistence_directory);
        free(pixels);
        return 3;
    }
    if (!input.headless && persistence_directory == NULL &&
        !input.hiddenWindow && !pc_configure_persistence(&input)) {
        input.noValidGameSave = 1;
        fputs(
            "warning: PC save directory could not be initialized; "
            "continuing without persistence\n",
            stderr);
    }
    if (!input.headless && !input.scriptedInput) {
        unsigned controller_count;

        (void)jpb_PCXInputInit(&input.xinput);
        controller_count = pc_controller_count(&input);
        input.previousControllerMask = input.xinput.connectedMask;
        jpb_PCLog(
            "XInput initialized controllers=%u dynamic_runtime=%d",
            controller_count,
            input.xinput.module != NULL);
    }
    jpb_InputSetProvider(pc_read_pad, &input);
    jpb_InputSetRumbleProvider(pc_set_rumble, &input);
    jpb_InputSetKeyPressedProvider(pc_key_pressed, &input);
    jpb_InputSetJoystickCountProvider(pc_joystick_count, &input);
    jpb_BrainutlSetCheatChordProvider(
        pc_read_brainutl_cheat_chords, &input);
    menu_hooks.activateItem = pc_activate_menu_item;
    menu_hooks.keyboardState = pc_read_keyboard_state;
    menu_hooks.triggerMovie = pc_trigger_movie;
    menu_hooks.saveGameData = pc_save_game_data;
    menu_hooks.saveSettingsData = pc_save_settings_data;
    menu_hooks.controllerCount = pc_controller_count;
    menu_hooks.controllerName = pc_controller_name;
    menu_hooks.openUrl = pc_open_url;
    menu_hooks.requestExit = pc_request_exit;
    menu_hooks.soundCue = pc_menu_sound_cue;
    jpb_MenuSetPlatformHooks(&menu_hooks, &input);
    jpb_WHookSetGetWindowSizeHook(pc_get_window_size, &input);
    if (!pc_apply_player_saber_color_mode(
            player_model, player_saber_color_mode)) {
        fputs(
            "player saber color mode requires a toggleable player model\n",
            stderr);
        jpb_InputSetProvider(NULL, NULL);
        jpb_InputSetRumbleProvider(NULL, NULL);
        jpb_InputSetKeyPressedProvider(NULL, NULL);
        jpb_InputSetJoystickCountProvider(NULL, NULL);
        jpb_BrainutlSetCheatChordProvider(NULL, NULL);
        jpb_MenuSetPlatformHooks(NULL, NULL);
        jpb_PCXInputShutdown(&input.xinput);
        free(pixels);
        return 2;
    }
    /* Headless and hidden diagnostics deliberately do not initialize Steam.
     * Give those process modes the same stateful platform boundary used by
     * explicit control-harness runs so canonical achievement triggers remain
     * observable without dereferencing an unavailable Steam interface. */
    if (input.headless || input.hiddenWindow || input.scriptedInput) {
        achievement_hooks.complete = pc_complete_harness_achievement;
        achievement_hooks.get_complete = pc_get_harness_achievement;
        jpb_PlatformSetAchievementHooks(
            &achievement_hooks, &achievement_harness);
        achievement_harness_installed = 1;
    }
    result = jpb_GameRuntimeInitWithPlayerAssets(
        &runtime, mesh_path, cad_path, bmd_path, player_model);
    if (result != JPB_GAME_RUNTIME_OK) {
        fprintf(
            stderr,
            "game runtime init failed: status=%d stage=%s detail=%s\n",
            result,
            jpb_GameRuntimeLastFailureStage(),
            jpb_GameRuntimeLastFailureDetail());
        jpb_InputSetProvider(NULL, NULL);
        jpb_InputSetRumbleProvider(NULL, NULL);
        jpb_InputSetKeyPressedProvider(NULL, NULL);
        jpb_InputSetJoystickCountProvider(NULL, NULL);
        jpb_BrainutlSetCheatChordProvider(NULL, NULL);
        jpb_MenuSetPlatformHooks(NULL, NULL);
        if (achievement_harness_installed) {
            jpb_PlatformSetAchievementHooks(NULL, NULL);
            achievement_harness_installed = 0;
        }
        jpb_PCXInputShutdown(&input.xinput);
        free(pixels);
        return 4;
    }
    jpb_PCLog("runtime initialized mesh=%s player_cad=%s player_bmd=%s",
        mesh_path,
        cad_path != NULL ? cad_path : "(none)",
        bmd_path != NULL ? bmd_path : "(none)");
    if (camera_dolly_override > 0) {
        runtime.world->overRideDolly =
            (int16_t)camera_dolly_override;
        newcameraflag = 1;
    }
    if (input.headlessMaximumProgression) {
        /*
         * Build the same fully unlocked control surface that a completed
         * save exposes.  Set combo availability before CMB initialization
         * so combo_InitComboData also derives its award thresholds from the
         * complete authored set rather than only the new-game subset.
         */
        memset(
            GameStruct.jediComboMask,
            0xff,
            sizeof(GameStruct.jediComboMask));
        GameStruct.ForceLevel = 9;
        GameStruct.aCharacterData[0].Items = 1;
        GameStruct.aCharacterData[1].Items = 1;
    }
    if (cmb_path != NULL) {
        result = jpb_GameRuntimeAddPlayerComboData(
            &runtime, cmb_path);
        if (result != JPB_GAME_RUNTIME_OK) {
            fprintf(
                stderr,
                "player combo init failed: status=%d\n",
                result);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
    }
    if ((player_two_cad_path == NULL) !=
            (player_two_bmd_path == NULL) ||
        (player_two_cad_path == NULL) !=
            (player_two_cmb_path == NULL)) {
        fputs(
            "player-two CAD, BMD, and CMB must be provided together\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 2;
    }
    if (player_two_cad_path != NULL) {
        menu_setNumPlayers(2);
        menu_setPlayer(1, (unsigned)player_two_model);
        GameStruct.versusModeFlag =
            (int16_t)(jpb_LevelIndexFromPath(mesh_path) == 25);
        result = jpb_GameRuntimeActivateSecondPlayer(
            &runtime,
            player_two_cad_path,
            player_two_bmd_path,
            player_two_model);
        if (result == JPB_GAME_RUNTIME_OK) {
            result = jpb_GameRuntimeAddSecondPlayerComboData(
                &runtime, player_two_cmb_path);
        }
        if (result != JPB_GAME_RUNTIME_OK) {
            fprintf(
                stderr,
                "player-two runtime init failed: status=%d\n",
                result);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        /* jedi_InitPlayer/player_RefreshPlayer initialize P2 after the
         * completed-save fixture above, including its per-player item count.
         * Reapply that fixture at the same post-spawn boundary used by the
         * live character data so both physical controllers expose the full
         * unlocked action surface. */
        if (input.headlessMaximumProgression) {
            GameStruct.aCharacterData[1].Items = 1;
        }
    } else if ((int)(uint8_t)GameStruct.CurrentLevel == 12) {
        /* Mini2 runs the canonical constructor below, whose
         * game_initPerLevel opens the objective menu; publish the
         * front-end bank first, as the menu handoff does after runtime
         * construction. */
        if (!pc_ensure_return_menu_resources(
                &menu_texture_cache, &title_pixels, &framebuffer)) {
            fputs("Mini2 front-end resources failed\n", stderr);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        result = pc_activate_solo_kadu_rider(
            &runtime,
            cad_path,
            bmd_path,
            cmb_path,
            GameStruct.ModelSelect[0]);
        if (result != JPB_GAME_RUNTIME_OK) {
            fprintf(
                stderr,
                "Mini2 CPU rider init failed: status=%d\n",
                result);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
    }
    /* Level cutscenes draw controller icons from the front-end bank
     * (newDrawControllerIcon), which a menu-started level always has. */
    if (quickload_level != NULL && !title_active && !review_level_complete &&
        !pc_ensure_return_menu_resources(
            &menu_texture_cache, &title_pixels, &framebuffer)) {
        fputs("quickload front-end resources failed\n", stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if ((enemy_cad_path == NULL) != (enemy_bmd_path == NULL)) {
        fputs(
            "enemy CAD and BMD must be provided together\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 2;
    }
    /* --quickload skips only the front end.  The recovered 115-entry actor,
     * model, and animation ownership tables now supply the same authored
     * enemy and level-machinery classes as the presentation-owned gameplay
     * path, so suppressing them here would produce an incomplete level. */
    if (enemy_cad_path != NULL) {
        result = jpb_GameRuntimeAddEnemyAssets(
            &runtime, enemy_cad_path, enemy_bmd_path);
        if (result != JPB_GAME_RUNTIME_OK) {
            fprintf(
                stderr,
                "enemy actor init failed: status=%d stage=%s detail=%s\n",
                result,
                jpb_GameRuntimeLastFailureStage(),
                jpb_GameRuntimeLastFailureDetail());
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        if (runtime.enemyState != NULL &&
            (runtime.enemyActorCount != 0 ||
            runtime.enemySpawnCount != 0 ||
            runtime.player == NULL ||
            runtime.inactivePlayer == NULL ||
            runtime.player->target != runtime.inactivePlayer ||
            runtime.inactivePlayer->target != runtime.player)) {
            fputs(
                "enemy asset loading activated a placement or changed "
                "the player-pair target before the authored frame owner\n",
                stderr);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        /* The menu handoff runs the canonical constructor after the rider
         * and enemy classes. Without it, Mini2's mounted riders keep camera
         * type 5, which targets the rider's mount-relative physics position
         * (near the world origin), instead of type 6 on gJarJarPos. Mini2
         * has no FBX, so no level import precedes it. */
        if ((int)(uint8_t)GameStruct.CurrentLevel == 12) {
            result = jpb_GameRuntimeRunCanonicalConstructor(&runtime);
            if (result != JPB_GAME_RUNTIME_OK) {
                fprintf(
                    stderr,
                    "Mini2 canonical constructor failed: status=%d stage=%s\n",
                    result,
                    jpb_GameRuntimeLastFailureStage());
                jpb_GameRuntimeShutdown(&runtime);
                free(pixels);
                return 4;
            }
            /* game_gPlayTheGame's active mode, as after the menu handoff. */
            GameStruct.gameMode = 6;
        }
    }
    if (input.validateMultiEnemy &&
        (!input.headless ||
         enemy_cad_path == NULL ||
         !pc_position_for_multi_enemy_validation(
             &runtime))) {
        fputs(
            "multi-enemy validation could not select an authored "
            "co-resident placement\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if ((input.validateHudKadu ||
         input.validateHudKadu1080) &&
        (!input.headless ||
         (int)(uint8_t)GameStruct.CurrentLevel != 12)) {
        fputs(
            "--validate-hud-kadu requires headless Mini2/Mini2 quickload\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validatePalaceLifecycle &&
        (!input.headless ||
         (int)(uint8_t)GameStruct.CurrentLevel != 4)) {
        fputs(
            "--validate-palace-lifecycle requires headless Palace "
            "gameplay\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if ((input.validateHudCore ||
         input.validateHudP2Core ||
         input.validateHudContinue ||
         input.validateHudRescue ||
         input.validateHudPilotCounter ||
         input.validateHudDamageP2 ||
         input.validateHudCountdown ||
         input.validateHudCountdownKill ||
         input.validateHudCountdownSuccess ||
         input.validateHudCountdownFail ||
         input.validateHudHangar ||
         input.validateHudArena ||
         input.validateHudMini4) &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD overlay validators require headless overlay-mode 2 "
            "at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if ((input.validateHudCore1080 ||
         input.validateHudP2Core1080 ||
         input.validateHudContinue1080 ||
         input.validateHudRescue1080 ||
         input.validateHudPilotCounter1080 ||
         input.validateHudCountdown1080 ||
         input.validateHudCountdownKill1080 ||
         input.validateHudCountdownSuccess1080 ||
         input.validateHudCountdownFail1080 ||
         input.validateHudHangar1080 ||
         input.validateHudArena1080 ||
         input.validateHudMini41080 ||
         input.validateHudDamage1080 ||
         input.validateHudDamageP21080 ||
         input.validateHudKadu1080 ||
         input.validateHudOffscreen1080 ||
         input.validateRadar1080) &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD 1080 overlay validators require headless overlay-mode 2 "
            "at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudLifeTile &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD life-tile validator requires headless overlay-mode 1 "
            "at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudLifeTile1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD life-tile 1080 validator requires headless overlay-mode 1 "
            "at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudNormal &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD normal gameplay validator requires headless "
            "overlay-mode 1 at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudNormal1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD normal gameplay 1080 validator requires headless "
            "overlay-mode 1 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudProjectedLifeTile &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD projected life-tile validator requires headless "
            "overlay-mode 2 at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudProjectedLifeTile1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD projected life-tile 1080 validator requires headless "
            "overlay-mode 2 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDamageCompact &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD compact damage validator requires headless overlay-mode 1 "
            "at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
            return 4;
    }
    if (input.validateHudDamageP2Compact &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD P2 compact damage validator requires headless "
            "overlay-mode 1 at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDamageP2Compact1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD P2 compact damage 1080 validator requires headless "
            "overlay-mode 1 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDamageCompact1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD compact damage 1080 validator requires headless "
            "overlay-mode 1 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDebugLabels &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD debug-label validator requires headless overlay-mode 1 "
            "at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDebugLabels1080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 1 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD debug-label 1080 validator requires headless "
            "overlay-mode 1 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDebugLabels3 &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 960 ||
         framebuffer.height != 540)) {
        fputs(
            "HUD DebugLevel 3 label validator requires headless "
            "overlay-mode 2 at 960x540\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateHudDebugLabels31080 &&
        (!input.headless ||
         OptionStruct.overlayMode != 2 ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080)) {
        fputs(
            "HUD DebugLevel 3 label 1080 validator requires headless "
            "overlay-mode 2 at 1920x1080\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (input.validateRadar || input.validateRadar1080 ||
        input.validateHudProjectedLifeTile ||
        input.validateHudProjectedLifeTile1080 ||
        input.validateHudDebugLabels3 ||
        input.validateHudDebugLabels31080) {
        OptionStruct.DebugLevel = 3;
    }
    if (input.validateHudDebugLabels ||
        input.validateHudDebugLabels1080) {
        OptionStruct.DebugLevel = 2;
    }
    if (input.validateHudDamage ||
        input.validateHudDamage1080 ||
        input.validateHudDamageCompact ||
        input.validateHudDamageCompact1080) {
        pc_seed_hud_damage_validation();
    }
    if (input.validateHudP2Core || input.validateHudP2Core1080) {
        pc_seed_hud_p2_core_validation();
    }
    if (input.validateHudDamageP2 ||
        input.validateHudDamageP21080 ||
        input.validateHudDamageP2Compact ||
        input.validateHudDamageP2Compact1080) {
        pc_seed_hud_p2_damage_validation();
    }
    if (input.validateHudContinue ||
        input.validateHudContinue1080) {
        pc_seed_hud_continue_validation();
    }
    if (input.validateHudRescue ||
        input.validateHudRescue1080) {
        pc_seed_hud_rescue_validation();
    }
    if (input.validateHudPilotCounter ||
        input.validateHudPilotCounter1080) {
        pc_seed_hud_pilot_counter_validation();
    }
    if (input.validateHudCountdown ||
        input.validateHudCountdown1080) {
        pc_seed_hud_countdown_validation();
    }
    if (input.validateHudCountdownKill ||
        input.validateHudCountdownKill1080) {
        pc_seed_hud_countdown_kill_validation();
    }
    if (input.validateHudCountdownSuccess ||
        input.validateHudCountdownSuccess1080) {
        pc_seed_hud_countdown_success_validation();
    }
    if (input.validateHudCountdownFail ||
        input.validateHudCountdownFail1080) {
        pc_seed_hud_countdown_fail_validation();
    }
    if (input.validateHudHangar ||
        input.validateHudHangar1080) {
        pc_seed_hud_hangar_validation();
    }
    if (input.validateHudArena ||
        input.validateHudArena1080) {
        pc_seed_hud_arena_validation();
    }
    if (input.validateHudMini4 ||
        input.validateHudMini41080) {
        pc_seed_hud_mini4_validation();
    }
    if (input.validateHudOffscreen ||
        input.validateHudOffscreen1080) {
        pc_seed_hud_offscreen_validation(&runtime);
    }
    if (spawn_position_explicit) {
        if (!jpb_TestPlacePlayer(
                &runtime, &spawn_position, camera_dolly_override < 0)) {
            fprintf(
                stderr,
                "spawn-position could not update player scene object "
                "(%.1f/%.1f/%.1f)\n",
                spawn_position.vx,
                spawn_position.vy,
                spawn_position.vz);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        jpb_PCLog(
            "spawn-position applied player=%.1f/%.1f/%.1f",
            spawn_position.vx,
            spawn_position.vy,
            spawn_position.vz);
    }
    if (validate_enemy_class_placement >= 0 &&
        !spawn_position_explicit &&
        !pc_position_for_enemy_placement_validation(
            &runtime,
            validate_enemy_class_placement)) {
        fprintf(
            stderr,
            "enemy-class placement could not establish authored camera "
            "state id=%d\n",
            validate_enemy_class_placement);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (validate_fed_hover_boss_intro) {
        pc_isolate_fed_hover_boss_intro(&runtime);
    }
    if (game_counter >= 0) {
        /* Test only: the level's own counter (Theed's rescues), for direct
         * boss starts that skip the part of the level that fills it. */
        GameStruct.Counter = game_counter;
    }
    if (force_enemy_placement >= 0 &&
        !pc_force_enemy_placement(
            &runtime,
            force_enemy_placement)) {
        fprintf(
            stderr,
            "force-enemy-placement could not activate id=%d\n",
            force_enemy_placement);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
    if (force_enemy_placement >= 0 &&
        (force_enemy_mode >= 0 ||
         (force_enemy_counter_index >= 0 &&
          force_enemy_counter_index < 5))) {
        /* Test only: jump the forced placement's script to a later mode,
         * so the end of a long boss phase can be captured unattended. */
        wsl_ENEMY *forced = pc_enemy_for_placement(
            &runtime, force_enemy_placement);

        if (forced != NULL) {
            if (force_enemy_counter_index >= 0 &&
                force_enemy_counter_index < 5) {
                forced->counter[force_enemy_counter_index] =
                    (uint32_t)force_enemy_counter_value;
            }
            if (force_enemy_mode >= 0) {
                bapenemy_changeAIMode(forced, force_enemy_mode);
            }
            jpb_PCLog(
                "force-enemy-mode id=%d mode=%d counter[%d]=%d",
                force_enemy_placement,
                force_enemy_mode,
                force_enemy_counter_index,
                force_enemy_counter_value);
        }
    }
    if (force_enemy_energy >= 0) {
        if (runtime.enemy == NULL || runtime.enemy->pPlayer == NULL ||
            game_gSetEnergy(
                runtime.enemy->pPlayer->playernum,
                force_enemy_energy) < 0) {
            fprintf(
                stderr,
                "force-enemy-energy could not seed placement id=%d\n",
                force_enemy_placement);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        jpb_PCLog(
            "force-enemy-energy applied id=%d energy=%d",
            force_enemy_placement,
            force_enemy_energy);
    }
    initial_position = runtime.physics->pos;
    run_origin = runtime.physics->pos;
    run_origin_facing =
        physics_gGetFacing(&runtime.player->playerRoot);
    if (input.validateTeleport) {
        VECTOR position = runtime.physics->vpos;
        VECTOR offset = {64, 0, 0, 0};

        enemy_SetTeleport(
            &position,
            &offset,
            0,
            INT_MAX);
    }

#if defined(JPB_PC_HAS_UFBX)
    if (!pc_attach_fbx_level(
            mesh_path,
            &runtime,
            &fbx_level,
            &fbx_level_loaded)) {
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
    }
#endif

    if (input.requireFbxLevel) {
#if defined(JPB_PC_HAS_UFBX)
        if (!fbx_level_loaded) {
            fputs(
                "required FBX level sidecar was not loaded\n",
                stderr);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        printf("level_fbx=1 batches=%zu vertices=%zu triangles=%zu\n",
            fbx_level.mesh.batchCount, fbx_level.mesh.vertices,
            fbx_level.mesh.triangles);
#else
        fputs(
            "required FBX level rendering is unavailable; configure "
            "JPB_UFBX_SOURCE_DIR with exact ufbx 0.6.1\n",
            stderr);
        jpb_GameRuntimeShutdown(&runtime);
        free(pixels);
        return 4;
#endif
    }

    /* Load options before front-end constructors publish text/music or save
     * settings. Campaign state must still be loaded after GameStruct reset. */
    if (input.persistenceEnabled) {
        JPBSaveResult options_result =
            jpb_SaveOptionsReadFile(input.optionsPath);
        if (options_result == JPB_SAVE_OK) {
            generateAllText(OptionStruct.Language);
        } else if (options_result != JPB_SAVE_NOT_FOUND) {
            jpb_PCLog(
                "options load failed result=%s path=%s",
                pc_save_result_name(options_result),
                input.optionsPath);
            fprintf(
                stderr,
                "options load failed (%s): %s\n",
                pc_save_result_name(options_result),
                input.optionsPath);
        }
        jpb_PCLog("options loaded result=%s music=%u volume=%u sfx=%u source=%ux%u mode=%u",
            pc_save_result_name(options_result), (unsigned)OptionStruct.Music,
            (unsigned)OptionStruct.musicVolume, (unsigned)OptionStruct.SFXVolume,
            (unsigned)OptionStruct.ScreenWidth, (unsigned)OptionStruct.ScreenHeight,
            (unsigned)OptionStruct.WindowMode);
    }
    /* Resolution indices are machine-dependent. Match persisted dimensions
     * to the current descending retail mode table, not the saved index. */
    {
        int selected = -1;
        int width = framebuffer_size_explicit ? framebuffer.width : (int)OptionStruct.ScreenWidth;
        int height = framebuffer_size_explicit ? framebuffer.height : (int)OptionStruct.ScreenHeight;
        for (int i = 0; i < g_resolutionsCount; ++i) {
            if (g_resolutions[i].width == width && g_resolutions[i].height == height) {
                selected = i;
                break;
            }
        }
        if (selected < 0 && !framebuffer_size_explicit && g_resolutionsCount > 0) selected = 0;
        if (selected >= 0) {
            OptionStruct.ResolutionChanged = (uint32_t)selected;
            OptionStruct.ScreenWidth = (uint32_t)g_resolutions[selected].width;
            OptionStruct.ScreenHeight = (uint32_t)g_resolutions[selected].height;
        }
        if (OptionStruct.WindowMode > 2) OptionStruct.WindowMode = defaultOptionStruct.WindowMode;
        if (!input.headless && (!input.hiddenWindow || input.persistenceEnabled)) {
            UpdateResolution(selected >= 0 ? (int)OptionStruct.ScreenWidth : framebuffer.width,
                selected >= 0 ? (int)OptionStruct.ScreenHeight : framebuffer.height,
                (int)OptionStruct.WindowMode);
        }
    }

    if (title_active || review_level_complete) {
        const char *title_path = resource_getPath(
            "JPB_SplashV3_Sharpened.png",
            JPB_RESOURCE_FRONT);

        menu_texture_cache = (PcMenuTextureCache *)calloc(
            1, sizeof(*menu_texture_cache));
        title_pixels = (uint32_t *)malloc(
            (size_t)framebuffer.width *
            framebuffer.height *
            sizeof(*title_pixels));
        if (menu_texture_cache == NULL || title_pixels == NULL ||
            !jpb_PCLoadImageWIC(
                title_path,
                framebuffer.width,
                framebuffer.height,
                title_pixels,
                framebuffer.stridePixels)) {
            fputs(
                "title presentation could not decode the original splash\n",
                stderr);
            free(title_pixels);
            free(menu_texture_cache);
            jpb_GameRuntimeShutdown(&runtime);
            free(pixels);
            return 4;
        }
        /*
         * The matched menu owner supplies full front-resource paths. WIC is
         * deliberately confined to this Win32 adapter; the recovered menu
         * and the portable renderer see only opaque JPBSoftwareTexture
         * resources through the existing platform seam.
         */
        jpb_TextureSetPlatformHooks(
            pc_load_menu_texture, NULL, menu_texture_cache);
        {
            /* The ending fixture starts with live gameplay actors; menu
             * resource initialization must not erase their health/state. */
            gamestruct gameplay_before_menu = GameStruct;
            menu_mainInitMenu(0);
            jpb_GameRuntimeBeginSession();
            if (review_fed_ending || (review_menu >= 0 && quickload_level != NULL))
                GameStruct = gameplay_before_menu;
        }
        if (menuTexLoaded == 0) {
            fputs(
                "title presentation could not load the original menu bank\n",
                stderr);
            jpb_GameRuntimeShutdown(&runtime);
            pc_release_menu_textures(menu_texture_cache);
            free(menu_texture_cache);
            free(title_pixels);
            free(pixels);
            return 4;
        }
        jpb_PCLog(
            "front end initialized mode=%u stack=%u textures=%zu",
            (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u],
            (unsigned)menuVars.menuModeSP,
            menu_texture_cache->count);
        /* Normal boot retains the canonical prompt/EULA/intro owner.
         * Explicit selector diagnostics still start at the expanded menu. */
        menuVars.menuMode[0] = title_diagnostic ? 0 : 1;
        menuVars.mmSelect1[0] = 0;
        if (title_main_select >= 0) {
            menuVars.mmSelect1[0] = (uint8_t)title_main_select;
        }
        /* Registration targeted a retired external service. Keep the exact
         * no-registration PC title stream instead of exposing a dead route. */
        (void)menu_setCanShowRegisterGame(
            title_diagnostic ? 1 : 0);
        if (title_character_select) {
            menu_setNumPlayers(
                title_character_select == 2 ? 2u : 1u);
            /* Show the selector itself, past the player-two join prompt. */
            p2Connected = title_character_select == 2;
            GameStruct.ModelSelect[0] = 0;
            GameStruct.ModelSelect[1] = 1;
            if (title_character_select_completed) {
                GameStruct.gameCompleted = 1;
            }
            menuVars.menuMode[0] = 0x0e;
        } else if (title_level_select) {
            menu_setNumPlayers(1);
            menuVars.menuMode[0] = 0x1a;
            menu_initLevelSelectScreen();
        }
        if (player_model_override) {
            GameStruct.ModelSelect[0] = (int16_t)player_model;
            newMenu_currentModelSelectBaseP1 = player_model;
        }
        if (jpb_ModCharacterById(player_two_model) != NULL) {
            GameStruct.ModelSelect[1] = (int16_t)player_two_model;
            newMenu_currentModelSelectBaseP2 = player_two_model;
        }
        if (input.validateTitleMovie) {
            pc_trigger_movie(
                input.validateTitleMovieIndex,
                0,
                &input);
        }
    }

    if (review_disable_ai) {
        pc_isolate_fed_hover_boss_intro(&runtime);
        jpb_EnemySetAiSuspended(1);
        jpb_PCLog("diagnostic: AI suspended for collision review");
    }
    if (review_level_complete) {
        /* Process-local fixture using the normal gameplay completion owner. */
        menu_setNumPlayers((unsigned)review_level_complete);
        GameStruct.continueAble = 1;
        GameStruct.CurrentLevel = (uint8_t)review_complete_level;
        LevelSelect = (char)review_complete_level;
        GameStruct.aCharacterData[0].Score = review_score;
        GameStruct.aCharacterData[1].Score = review_score;
        GameStruct.ModelSelect[0] = (int16_t)jpb_ModDonor(player_model);
        GameStruct.ModelSelect[1] = (int16_t)jpb_ModDonor(player_two_model);
        GameStruct.gameMode = 6;
        GameStruct.inMenuFlag = 0;
        nextLevel = review_fed_ending ? 0 : 2;
        if (review_fed_ending && review_level_complete == 2) {
            physics_gSetPosition(&runtime.inactivePlayer->playerRoot,
                -22912, 5376, -9856);
            (void)jpb_PhysicsUpdateSceneObject(runtime.inactivePlayerPhysics);
        }
        title_active = 0;
    }

    /* menu_mainInitMenu clears GameStruct as its retail owner does. Load
     * persisted state after that boundary so Continue and saved selections
     * are visible to the ordinary front-end definitions. Quickload has
     * already initialized its player by this point, so applying campaign
     * state here would restore saved transient powerups after player refresh
     * cleared them. Keep options, but leave quickload gameplay state fresh. */
    if (input.persistenceEnabled) {
        JPBSaveResult game_result = quickload_level == NULL
            ? jpb_SaveGameReadFile(input.saveGamePath)
            : JPB_SAVE_NOT_FOUND;
        input.noValidGameSave = game_result != JPB_SAVE_OK;

        if (game_result != JPB_SAVE_OK &&
            game_result != JPB_SAVE_NOT_FOUND) {
            jpb_PCLog(
                "game load failed result=%s path=%s",
                pc_save_result_name(game_result),
                input.saveGamePath);
            fprintf(
                stderr,
                "game load failed (%s): %s\n",
                pc_save_result_name(game_result),
                input.saveGamePath);
            if (jpb_ModSaveError()[0] != '\0') {
                jpb_PCLog("mod save detail: %s", jpb_ModSaveError());
                fprintf(stderr, "mod save detail: %s\n", jpb_ModSaveError());
            }
        }
    }
    if (title_valid_save) {
        GameStruct.continueAble = 1;
        GameStruct.difficulty = 0;
        input.noValidGameSave = 0;
        jpb_PCLog("title diagnostic forcing valid-save menu branch");
    }
    if (review_menu >= 0) {
        if (review_menu == 14) menu_setNumPlayers(1);
        if (review_menu == 13) menu_setNumPlayers(2);
        introPlayed = 1;
        OptionStruct.EULAaccepted = 1;
        menuVars.menuModeSP = 0;
        menuVars.menuMode[0] = (uint16_t)review_menu;
        GameStruct.inMenuFlag = 1;
        GameStruct.gameMode = quickload_level != NULL ? 6 : 0;
        title_active = quickload_level == NULL;
        menu_initNewMenu();
    }
    /* A command-line scheme is a deterministic diagnostic override. Apply it
     * after persisted options so it is authoritative for this process only;
     * ordinary runs continue to use the saved/menu-selected configuration. */
    pc_apply_control_scheme_overrides(&input);

    if (!input.headless && !input.hiddenWindow) {
        if (!jpb_PlatformInitializeSteamServices()) {
            fputs("Steam platform initialization failed\n", stderr);
            result = JPB_GAME_RUNTIME_LOAD_FAILED;
            goto cleanup;
        }
        steam_services_initialized = 1;
    }

    if (!input.headless && !mute) {
        audio = pc_create_current_game_audio(
            mesh_path,
            player_model_override && using_installed_assets
                ? selected_player_assets.voice
                : cad_path,
            jpb_LevelIndexFromPath(mesh_path),
            audio_output_enabled,
            &audio_generation_count);
        if (audio == NULL) {
            fputs(
                "warning: PC audio bank paths could not be initialized; "
                "continuing without sound\n",
                stderr);
        } else {
            input.currentAudio = audio;
            if (input.moviePending || movie_playback.active) {
                jpb_PCAudioSetMoviePlayback(audio, 1);
            }
        }
    }

    if (review_fighter_audio && audio != NULL && OptionStruct.Music) {
        /* The forced placement skips the encounter's music trigger. */
        playXA(5, (int)OptionStruct.musicVolume * 2, 1);
    }

    if (boss_ending.count != 0) {
        /* Direct level loads sit outside story play; the retail next-level
         * hand-off only runs in story gameplay (mode 6). */
        GameStruct.gameMode = 6;
        GameStruct.inMenuFlag = 0;
    }
    if (input.headless) {
        while (frame_count < frame_limit) {
            int selected_front_end_level = 0;
            int selected_front_end_game_mode = 4;
            int presented_movie_frame = 0;

            pc_begin_input_frame(&input);
            (void)pc_start_pending_movie(&input);
            input.headlessActive = frame_count > 0;
            pc_select_headless_phase(
                &input, boss_ending.quiet ? -1 : frame_count - 1);
            pc_select_fed_traversal_input(
                &input, &runtime, frame_count - 1);
            if (movie_playback.active) {
                /* Probe the real audio device at a paced service interval;
                 * ordinary headless decode tests intentionally run unpaced. */
                if (movie_playback.timingProbe) Sleep(16);
                if (pc_movie_skip_requested(&input, 0)) {
                    ++input.movieSkipCount;
                    jpb_PCLog(
                        "movie skipped frame=%d index=%u",
                        frame_count,
                        input.movieLastIndex);
                    pc_end_movie_playback(&input);
                } else {
                    if (!pc_movie_audio_start(&movie_playback)) {
                        jpb_PCLog(
                            "movie audio start failed frame=%d index=%u "
                            "error=%s",
                            frame_count,
                            input.movieLastIndex,
                            movie_playback.error);
                        result = JPB_GAME_RUNTIME_RENDER_FAILED;
                        break;
                    }
                    (void)pc_movie_present_frame(
                        &movie_playback,
                        &framebuffer,
                        input.validateTitleMovie ? 2000 : 250);
                    if (!movie_playback.active) {
                        pc_end_movie_playback(&input);
                    }
                }
                pc_movie_sync_input_counts(&input);
                result = JPB_GAME_RUNTIME_OK;
                presented_movie_frame = 1;
            } else if (title_active) {
                pc_prepare_title_framebuffer(
                    &framebuffer, title_pixels);
                result = jpb_GameRuntimeTitleFrame(
                    &runtime, &framebuffer);
                /* Retail movie calls block inside the menu owner. Our queue
                 * resumes next iteration: never present the title frame that
                 * requested a movie before the queued legal/intro video. */
                if (result == JPB_GAME_RUNTIME_OK && input.moviePending) {
                    jpb_PCLog("title presentation deferred for movie index=%u", input.movieLastIndex);
                    continue;
                }
            } else {
                if (front_end_playable_handoff &&
                    pc_release_front_end_gameplay_control(
                        &runtime, GameStruct.NumPlayers)) {
                    front_end_playable_handoff = 0;
                }
                if (input.validateDeathRestart &&
                    frame_count == 1 && !death_restart_injected) {
                    if (runtime.player == NULL || runtime.physics == NULL ||
                        runtime.world == NULL || poopArray == NULL ||
                        runtime.powerupCount == 0) {
                        fputs(
                            "death-restart validation could not seed FED "
                            "runtime state\n",
                            stderr);
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    runtime.physics->pos.vx += 512.0f;
                    runtime.physics->vpos.vx =
                        (int32_t)runtime.physics->pos.vx;
                    runtime.physics->vpos.vy =
                        (int32_t)runtime.physics->pos.vy;
                    runtime.physics->vpos.vz =
                        (int32_t)runtime.physics->pos.vz;
                    runtime.physics->snapshotpos = runtime.physics->pos;
                    runtime.physics->lastpos = runtime.physics->pos;
                    runtime.physics->lastpolyhit = NULL;
                    runtime.world->location.vx =
                        runtime.physics->vpos.vx;
                    runtime.world->location.vy =
                        runtime.physics->vpos.vy;
                    runtime.world->location.vz =
                        runtime.physics->vpos.vz;
                    if (jpb_PhysicsUpdateSceneObject(runtime.physics) !=
                        JPB_PHYSICS_RESULT_OK) {
                        fputs(
                            "death-restart validation could not move the "
                            "FED player\n",
                            stderr);
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    death_restart_powerup = &poopArray[0];
                    death_restart_powerup->pos.pad =
                        (int16_t)(
                            (uint16_t)death_restart_powerup->pos.pad |
                            JPB_POWERUP_COLLECTED_FLAG);
                    death_restart_expected_energy =
                        game_gGetMaxEnergy(runtime.player->playernum);
                    death_restart_expected_continues =
                        (int8_t)(
                            (uint8_t)GameStruct.ContinuesUsed + UINT8_C(1));
                    (void)game_gSetEnergy(runtime.player->playernum, 0);
                    player_AfterLife(runtime.player);
                    afterLife = runtime.player;
                    obj_gSetObjectFlag(
                        &runtime.player->playerRoot, 0, UINT32_C(0x20));
                    runtime.player->pFlags |= UINT32_C(0x200);
                    GameStruct.GameState |= UINT32_C(0x20);
                    death_restart_injected = 1;
                }
                if (!pc_retail_replay_prepare_frame(
                        &input, totalframes + 1)) {
                    result = JPB_GAME_RUNTIME_LOAD_FAILED;
                } else {
                    if (invincible) pc_keep_players_at_full_health();
                    pc_review_boss_ending(&boss_ending, &runtime, frame_count);
                    result = jpb_GameRuntimeFrame(
                        &runtime, 1.0f / 60.0f, &framebuffer, &stats);
                    pc_review_boss_ending(&boss_ending, &runtime, frame_count);
                }
                if (result == JPB_GAME_RUNTIME_OK &&
                    front_end_playable_handoff &&
                    pc_release_front_end_gameplay_control(
                        &runtime, GameStruct.NumPlayers)) {
                    front_end_playable_handoff = 0;
                }
                if (result == JPB_GAME_RUNTIME_OK &&
                    (pc_gameplay_enters_score_mode() ||
                     pc_gameplay_requests_title())) {
                    if (!pc_ensure_return_menu_resources(&menu_texture_cache, &title_pixels, &framebuffer))
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                    title_active = result == JPB_GAME_RUNTIME_OK;
                    front_end_flow = 1;
                    front_end_playable_handoff = 0;
                    input.gameplayRumbleEnabled = 0;
                    memset(
                        input.observedPlayerBits,
                        0,
                        sizeof(input.observedPlayerBits));
                    jpb_PCLog(
                        "gameplay returned front-end ownership "
                        "mode=%u stack=%u game_mode=%d",
                        (unsigned)menuVars.menuMode[
                            menuVars.menuModeSP & 7u],
                        (unsigned)menuVars.menuModeSP,
                        (int)GameStruct.gameMode);
                }
                if (result == JPB_GAME_RUNTIME_OK &&
                    death_restart_injected &&
                    !death_restart_observed) {
                    int restart_valid =
                        runtime.physics->pos.vx == initial_position.vx &&
                        runtime.physics->pos.vy == initial_position.vy &&
                        runtime.physics->pos.vz == initial_position.vz &&
                        game_gGetEnergy(runtime.player->playernum) ==
                            death_restart_expected_energy &&
                        GameStruct.StageExit == 0 &&
                        GameStruct.Continuing == 0 &&
                        GameStruct.LevelExit == 0 &&
                        (GameStruct.GameState & UINT32_C(0x20)) == 0 &&
                        (int)GameStruct.ContinuesUsed ==
                            death_restart_expected_continues &&
                        afterLife == NULL &&
                        obj_gCheckObjectFlag(
                            &runtime.player->playerRoot,
                            0,
                            UINT32_C(0x20)) == 0 &&
                        (runtime.player->pFlags & UINT32_C(0x200)) == 0 &&
                        ((uint16_t)death_restart_powerup->pos.pad &
                         JPB_POWERUP_COLLECTED_FLAG) == 0;

                    if (!restart_valid) {
                        fprintf(
                            stderr,
                            "death-restart validation failed: "
                            "position=%.1f/%.1f/%.1f expected=%.1f/%.1f/%.1f "
                            "energy=%d/%d state=%08x stage=%d continuing=%d "
                            "level=%d continues=%d/%d afterlife=%d "
                            "object=%d flags=%08x powerup=%04x\n",
                            runtime.physics->pos.vx,
                            runtime.physics->pos.vy,
                            runtime.physics->pos.vz,
                            initial_position.vx,
                            initial_position.vy,
                            initial_position.vz,
                            game_gGetEnergy(runtime.player->playernum),
                            death_restart_expected_energy,
                            (unsigned)GameStruct.GameState,
                            GameStruct.StageExit,
                            GameStruct.Continuing,
                            GameStruct.LevelExit,
                            (int)GameStruct.ContinuesUsed,
                            death_restart_expected_continues,
                            afterLife != NULL,
                            obj_gCheckObjectFlag(
                                &runtime.player->playerRoot,
                                0,
                                UINT32_C(0x20)),
                            (unsigned)runtime.player->pFlags,
                            (unsigned)(uint16_t)
                                death_restart_powerup->pos.pad);
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    death_restart_observed = 1;
                    printf(
                        "death_restart=(observed=1,position=%.1f/%.1f/%.1f,"
                        "energy=%d,continues=%d,powerup=%04x)\n",
                        runtime.physics->pos.vx,
                        runtime.physics->pos.vy,
                        runtime.physics->pos.vz,
                        game_gGetEnergy(runtime.player->playernum),
                        (int)GameStruct.ContinuesUsed,
                        (unsigned)(uint16_t)
                            death_restart_powerup->pos.pad);
                }
                if (result == JPB_GAME_RUNTIME_OK &&
                    validate_fed_hover_boss_intro) {
                    int dolly = runtime.world != NULL
                        ? runtime.world->currentDolly
                        : -1;
                    JPBGameRuntimeEnemyPlacementState boss_state;
                    wsl_ENEMY *controller =
                        pc_enemy_for_placement(&runtime, 87);

                    pc_report_fed_hover_boss_state(
                        &runtime, frame_count + 1);

                    if (dolly >= 136 && dolly <= 140) {
                        fed_hover_boss_dolly_mask |=
                            UINT32_C(1) << (unsigned)(dolly - 136);
                    }
                    if (runtime.player != NULL &&
                        (runtime.player->pFlags & UINT32_C(2)) != 0) {
                        fed_hover_boss_saw_lock = 1;
                    }
                    if (fed_hover_boss_saw_lock &&
                        dolly == 37 && runtime.world != NULL &&
                        runtime.world->overRideDolly == 0 &&
                        runtime.player != NULL &&
                        (runtime.player->pFlags & UINT32_C(2)) == 0) {
                        fed_hover_boss_saw_release = 1;
                    }
                    if (jpb_GameRuntimeGetEnemyPlacementState(
                            &runtime, 124, &boss_state) &&
                        boss_state.modelId == 30 && boss_state.active == 1) {
                        fed_hover_boss_saw_active = 1;
                    }
                    if (controller != NULL && controller->pPlayer != NULL &&
                        (controller->pPlayer->forceFlags &
                         UINT32_C(0x10)) != 0) {
                        fed_hover_boss_saw_controller_protected = 1;
                    }
                    if (fed_hover_boss_complete_frame < 0 &&
                        (fed_hover_boss_dolly_mask & UINT32_C(0x1f)) ==
                            UINT32_C(0x1f) &&
                        fed_hover_boss_saw_lock &&
                        fed_hover_boss_saw_release &&
                        fed_hover_boss_saw_active &&
                        fed_hover_boss_saw_controller_protected) {
                        fed_hover_boss_complete_frame = frame_count + 1;
                    }
                }
                if (result == JPB_GAME_RUNTIME_OK &&
                    validate_enemy_death_placement >= 0) {
                    JPBGameRuntimeEnemyPlacementState enemy_state;
                    wsl_BAP_PLACEMENT *placement =
                        runtime.world != NULL &&
                        runtime.world->apEnemy != NULL &&
                        validate_enemy_death_placement <
                            runtime.world->nEnemy
                            ? runtime.world->apEnemy[
                                  validate_enemy_death_placement]
                            : NULL;

                    if (placement != NULL && placement->status == 2) {
                        enemy_death_saw_retired = 1;
                        if (enemy_death_complete_frame < 0 &&
                            enemy_death_saw_active &&
                            !enemy_death_identity_mismatch &&
                            enemy_death_initial_energy > 0 &&
                            runtime.enemyDamageProcessedCount != 0) {
                            enemy_death_complete_frame = frame_count + 1;
                        }
                    }
                    if (jpb_GameRuntimeGetEnemyPlacementState(
                            &runtime,
                            validate_enemy_death_placement,
                            &enemy_state) &&
                        enemy_state.active == 1) {
                        enemy_death_saw_active = 1;
                        if (enemy_state.objectId != enemy_state.playerNum) {
                            enemy_death_identity_mismatch = 1;
                        }
                        if (enemy_death_initial_energy < 0) {
                            enemy_death_initial_energy = enemy_state.energy;
                        }
                        if (enemy_state.energy < enemy_death_min_energy) {
                            enemy_death_min_energy = enemy_state.energy;
                        }
                    }
                }
            }
            if (review_level_complete) pc_review_score_trace(frame_count);
            if (camera_diagnostics && !title_active &&
                !presented_movie_frame &&
                result == JPB_GAME_RUNTIME_OK) {
                pc_log_camera_ai_event(
                    frame_count,
                    &camera_ai_event_sequence,
                    runtime.world);
            }
            if (result == JPB_GAME_RUNTIME_OK && !title_active &&
                !presented_movie_frame &&
                !pc_record_headless_input_trail_frame(
                    input_trail_path,
                    &input_trail_file,
                    &input_trail_armed,
                    &input_trail_start_frame,
                    frame_count,
                    &input,
                    &runtime)) {
                result = JPB_GAME_RUNTIME_LOAD_FAILED;
            }
            if (result != JPB_GAME_RUNTIME_OK) {
                break;
            }
            if (fed_hover_boss_complete_frame >= 0 ||
                enemy_death_complete_frame >= 0) {
                ++frame_count;
                break;
            }
            if (presented_movie_frame) {
                if (movie_playback.active) {
                    pc_movie_report_timing(&movie_playback, 0);
                }
                ++frame_count;
                continue;
            }
            if (title_active && front_end_flow &&
                pc_front_end_requests_gameplay(
                    &selected_front_end_level,
                    &selected_front_end_game_mode)) {
                if (!pc_configure_level_asset(
                        default_assets.mesh,
                        sizeof(default_assets.mesh),
                        sLevelNames[selected_front_end_level])) {
                    result = JPB_GAME_RUNTIME_LOAD_FAILED;
                    break;
                }
                mesh_path = default_assets.mesh;
                pc_apply_front_end_player_model_override(
                    player_model_override, player_model);
                result = pc_start_selected_gameplay(
                    &runtime,
                    mesh_path,
                    &selected_player_assets,
                    enemy_cad_path,
                    enemy_bmd_path,
                    selected_front_end_level,
                    selected_front_end_game_mode,
                    &input,
                    NULL,
                    menu_texture_cache,
                    NULL,
                    audio_output_enabled,
                    &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                    , &fbx_level,
                    &fbx_level_loaded
#endif
                    );
                if (result != JPB_GAME_RUNTIME_OK) {
                    break;
                }
                cad_path = selected_player_assets.cad;
                bmd_path = selected_player_assets.bmd;
                cmb_path = selected_player_assets.cmb;
#if defined(JPB_PC_HAS_UFBX)
                if (!pc_attach_fbx_level(
                        mesh_path,
                        &runtime,
                        &fbx_level,
                        &fbx_level_loaded)) {
                    result = JPB_GAME_RUNTIME_LOAD_FAILED;
                    break;
                }
#endif
                initial_position = runtime.physics->pos;
                memset(
                    input.observedPlayerBits,
                    0,
                    sizeof(input.observedPlayerBits));
                title_active = 0;
                front_end_flow = 0;
                front_end_playable_handoff = 1;
                pc_trigger_first_level_movie(
                    &input,
                    selected_front_end_level,
                    "front-end-level-load");
            } else if (title_active && front_end_flow) {
                int selected_level;

                if (pc_front_end_requests_training(&selected_level)) {
                    GameStruct.NumPlayers = 1;
                    if (!pc_configure_level_asset(
                            default_assets.mesh,
                            sizeof(default_assets.mesh),
                            sLevelNames[selected_level])) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    mesh_path = default_assets.mesh;
                    pc_apply_front_end_player_model_override(
                        player_model_override, player_model);
                    result = pc_start_selected_gameplay(
                        &runtime,
                        mesh_path,
                        &selected_player_assets,
                        /* Training levels 3-7 place enemies (droids, Gonks,
                         * droid fighters); they need the enemy classes too. */
                        default_assets.enemyCad,
                        default_assets.enemyBmd,
                        selected_level,
                        2,
                        &input,
                        NULL,
                        menu_texture_cache,
                        NULL,
                        audio_output_enabled,
                        &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                        , &fbx_level,
                        &fbx_level_loaded
#endif
                        );
                    if (result != JPB_GAME_RUNTIME_OK) {
                        break;
                    }
#if defined(JPB_PC_HAS_UFBX)
                    if (!pc_attach_fbx_level(
                            mesh_path,
                            &runtime,
                            &fbx_level,
                            &fbx_level_loaded)) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
#endif
                    cad_path = selected_player_assets.cad;
                    bmd_path = selected_player_assets.bmd;
                    cmb_path = selected_player_assets.cmb;
                    enemy_cad_path = NULL;
                    enemy_bmd_path = NULL;
                    initial_position = runtime.physics->pos;
                    memset(
                        input.observedPlayerBits,
                        0,
                        sizeof(input.observedPlayerBits));
                    title_active = 0;
                    front_end_flow = 0;
                    front_end_playable_handoff = 1;
                } else if (pc_front_end_requests_versus(
                               &selected_level)) {
                    if (!pc_configure_level_asset(
                            default_assets.mesh,
                            sizeof(default_assets.mesh),
                            sLevelNames[selected_level])) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    mesh_path = default_assets.mesh;
                    pc_apply_front_end_player_model_override(
                        player_model_override, player_model);
                    result = pc_start_selected_gameplay(
                        &runtime,
                        mesh_path,
                        &selected_player_assets,
                        NULL,
                        NULL,
                        selected_level,
                        2,
                        &input,
                        NULL,
                        menu_texture_cache,
                        NULL,
                        audio_output_enabled,
                        &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                        , &fbx_level,
                        &fbx_level_loaded
#endif
                        );
                    if (result != JPB_GAME_RUNTIME_OK) {
                        break;
                    }
#if defined(JPB_PC_HAS_UFBX)
                    if (!pc_attach_fbx_level(
                            mesh_path,
                            &runtime,
                            &fbx_level,
                            &fbx_level_loaded)) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
#endif
                    cad_path = selected_player_assets.cad;
                    bmd_path = selected_player_assets.bmd;
                    cmb_path = selected_player_assets.cmb;
                    enemy_cad_path = NULL;
                    enemy_bmd_path = NULL;
                    initial_position = runtime.physics->pos;
                    memset(
                        input.observedPlayerBits,
                        0,
                        sizeof(input.observedPlayerBits));
                    title_active = 0;
                    front_end_flow = 0;
                    front_end_playable_handoff = 1;
                }
            }
            if (title_active) {
                ++frame_count;
                continue;
            }
            if (input.validatePlayerSaber) {
                pc_trace_player_saber_action_frame(
                    &runtime,
                    runtime.player,
                    &saber_action_diagnostics);
                if (runtime.secondPlayerState != NULL) {
                    pc_trace_player_saber_action_frame(
                        &runtime,
                        runtime.inactivePlayer,
                        &second_saber_action_diagnostics);
                }
            }
            if ((input.headlessPhaseBits & JPB_PAD_JUMP) != 0 &&
                runtime.physics->pos.vy > initial_position.vy &&
                runtime.physics->mov.vy > 0.0f) {
                ++jump_airborne_frames;
            }
            if (input.validateCombat &&
                (input.headlessPhaseBits & JPB_PAD_COMBO_NORTH) != 0 &&
                (frame_count == 2 ||
                 (frame_count > 2 && frame_count % 4 == 2)) &&
                runtime.enemy != NULL &&
                pc_enemy_is_active(runtime.enemy) &&
                runtime.enemy->active == 1 &&
                runtime.enemy->ownerType == 2 &&
                !pc_position_for_combat_validation(
                    &runtime,
                    pc_enemy_for_placement(
                        &runtime,
                        validate_enemy_death_placement >= 0
                            ? validate_enemy_death_placement
                            : force_enemy_placement))) {
                result = JPB_GAME_RUNTIME_LOAD_FAILED;
                break;
            }
            ++frame_count;
            if (input.phaseCount != 0) {
                pc_print_headless_phase_boundary(
                    &input, &runtime, frame_count - 1);
            }
        }
    } else {
        HINSTANCE instance = GetModuleHandleA(NULL);
        HWND window = pc_create_window(
            instance,
            0,
            0,
            framebuffer.width,
            framebuffer.height);
        JPBPCD3D11Presenter *presenter = NULL;
        HANDLE frame_timer = NULL;
        PcGameplayLogState gameplay_log_states[2];
        uint32_t previous_menu_key_bits = 0;
        uint16_t logged_menu_mode = title_active
            ? menuVars.menuMode[menuVars.menuModeSP & 7u]
            : UINT16_MAX;
        int logged_gameplay_view = 0;
        double render_seconds = 0.0;
        double present_seconds = 0.0;
        double cap_seconds = 0.0;
        double loop_seconds = 0.0;
        double worst_render_seconds = 0.0;
        double worst_present_seconds = 0.0;
        double worst_cap_seconds = 0.0;
        double worst_frame_interval_seconds = 0.0;
        double last_frame_render_ms = 0.0;
        double last_frame_present_ms = 0.0;
        double last_frame_cap_ms = 0.0;
        unsigned missed_frame_deadlines = 0;
        unsigned frame_interval_count = 0;
        unsigned fps_title_frames = 0;
        double fps_title_worst_interval = 0.0;
        int logged_camera_dolly = -1;
        double logged_camera_distance = -1.0;
        int camera_pulse_initialized = 0;
        float camera_pulse_player_x = 0.0f;
        float camera_pulse_player_y = 0.0f;
        float camera_pulse_player_z = 0.0f;
        int camera_pulse_focus_x = 0;
        int camera_pulse_focus_y = 0;
        int camera_pulse_focus_z = 0;
        LARGE_INTEGER loop_started = {0};
        LARGE_INTEGER fps_title_started = {0};

        input.window = window;
        if (window == NULL) {
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        } else {
            presenter = jpb_PCD3D11PresenterCreate(window);
            if (presenter == NULL) {
                presentation_error = E_FAIL;
                fputs(
                    "could not initialize the D3D11 hardware presenter\n",
                    stderr);
                jpb_PCLog(
                    "D3D11 hardware presenter initialization failed");
                result = JPB_GAME_RUNTIME_RENDER_FAILED;
            }
        }
        if (presenter != NULL) {
            load_screen_presentation.presenter = presenter;
            load_screen_presentation.framebuffer = &framebuffer;
            load_screen_presentation.capturePath =
                load_screen_output_path;
            presentation_hardware = 1;
            snprintf(
                presentation_backend,
                sizeof(presentation_backend),
                "%s",
                jpb_PCD3D11PresenterDescription(presenter));
            if (!pc_set_hardware_render_hooks(
                    &runtime,
                    presenter,
                    &jpx_hardware_level,
                    !title_active)) {
                jpb_PCLog("D3D11 level mesh setup failed");
                result = JPB_GAME_RUNTIME_RENDER_FAILED;
            } else if (!title_active &&
                !pc_prewarm_hardware_level(
                    &runtime, presenter, &framebuffer)) {
                jpb_PCLog("D3D11 level setup/prewarm failed");
                result = JPB_GAME_RUNTIME_RENDER_FAILED;
            }
            memset(
                gameplay_log_states,
                0,
                sizeof(gameplay_log_states));
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&previous);
            loop_started = previous;
            fps_title_started = previous;
            frame_timer = pc_create_frame_timer();
            jpb_PCLog(
                "interactive window created visible=%d scripted=%d "
                "maximize=%d presenter=%s source_framebuffer=%dx%d",
                !input.hiddenWindow,
                input.scriptedInput,
                !input.hiddenWindow,
                presentation_backend,
                framebuffer.width,
                framebuffer.height);
            while (result == JPB_GAME_RUNTIME_OK && pc_running &&
                   (frame_limit == 0 || frame_count < frame_limit)) {
                LARGE_INTEGER current;
                LARGE_INTEGER render_finished;
                LARGE_INTEGER present_started;
                LARGE_INTEGER present_submitted;
                LARGE_INTEGER cap_finished;
                float elapsed;
                int selected_front_end_level = 0;
                int selected_front_end_game_mode = 4;
                int presented_movie_frame = 0;
                uint32_t live_menu_keys;
                uint32_t live_menu_pressed;

                pc_begin_input_frame(&input);
                live_menu_keys = input.scriptedInput
                    ? 0
                    : pc_live_menu_key_bits(&input);
                live_menu_pressed =
                    live_menu_keys & ~previous_menu_key_bits;

                if (input.scriptedInput) {
                    input.headlessActive = frame_count > 0;
                    pc_select_headless_phase(
                        &input, frame_count - 1);
                }

                if (!pc_pump_window_messages()) {
                    break;
                }
                if (resolutionUpdated != 0) {
                    input.resolutionChangePending = 1;
                    input.resolutionWidth = newWidth;
                    input.resolutionHeight = newHeight;
                    input.resolutionWindowMode =
                        (unsigned)newWindowMode;
                    resolutionUpdated = 0;
                }
                if (input.resolutionChangePending &&
                    !pc_apply_pending_resolution(
                        &input,
                        window,
                        &framebuffer,
                        &pixels,
                        &title_pixels)) {
                    jpb_PCLog(
                        "resolution apply failed source=%dx%d "
                        "window_mode=%u",
                        input.resolutionWidth,
                        input.resolutionHeight,
                        input.resolutionWindowMode);
                    result = JPB_GAME_RUNTIME_RENDER_FAILED;
                    break;
                }
                (void)pc_start_pending_movie(&input);
                pc_log_live_menu_key_edges(
                    previous_menu_key_bits,
                    live_menu_keys,
                    frame_count,
                    title_active);
                QueryPerformanceCounter(&current);
                elapsed =
                    (float)((double)(current.QuadPart - previous.QuadPart) /
                            (double)frequency.QuadPart);
                previous = current;
                if (frame_count > 0) {
                    ++frame_interval_count;
                    if (elapsed > worst_frame_interval_seconds) {
                        worst_frame_interval_seconds = elapsed;
                    }
                    if (elapsed > (1.0 / 60.0) * 1.5) {
                        ++missed_frame_deadlines;
                    }
                    if (elapsed > 0.100) {
                        jpb_PCLog(
                            "presentation stall frame=%d interval=%.3fms "
                            "last_render=%.3fms last_present=%.3fms "
                            "last_cap=%.3fms",
                            frame_count,
                            elapsed * 1000.0f,
                            last_frame_render_ms,
                            last_frame_present_ms,
                            last_frame_cap_ms);
                    }
                    ++fps_title_frames;
                    if (elapsed > fps_title_worst_interval) {
                        fps_title_worst_interval = elapsed;
                    }
                    {
                        double title_elapsed =
                            (double)(current.QuadPart -
                                     fps_title_started.QuadPart) /
                            (double)frequency.QuadPart;

                        if (title_elapsed >= 0.25) {
                            pc_update_window_fps_title(
                                window,
                                fps_title_frames / title_elapsed,
                                elapsed * 1000.0f,
                                fps_title_worst_interval * 1000.0);
                            fps_title_started = current;
                            fps_title_frames = 0;
                            fps_title_worst_interval = 0.0;
                        }
                    }
                }
                if (movie_playback.active) {
                    jpb_PCLogSetCheckpoint(
                        "interactive movie frame=%d last=%u presented=%u",
                        frame_count,
                        input.movieLastIndex,
                        input.moviePresentCount);
                    deltaTime = elapsed > 0.1f ? 0.1f : elapsed;
                    if (pc_movie_skip_requested(
                            &input, live_menu_pressed)) {
                        ++input.movieSkipCount;
                        jpb_PCLog(
                            "movie skipped frame=%d index=%u",
                            frame_count,
                            input.movieLastIndex);
                        pc_end_movie_playback(&input);
                    } else {
                        if (!pc_movie_audio_start(&movie_playback)) {
                            jpb_PCLog(
                                "movie audio start failed frame=%d index=%u "
                                "error=%s",
                                frame_count,
                                input.movieLastIndex,
                                movie_playback.error);
                            result = JPB_GAME_RUNTIME_RENDER_FAILED;
                            break;
                        }
                        (void)pc_movie_present_frame(
                            &movie_playback, &framebuffer, 250);
                        if (!movie_playback.active) {
                            pc_end_movie_playback(&input);
                        }
                    }
                    pc_movie_sync_input_counts(&input);
                    result = JPB_GAME_RUNTIME_OK;
                    presented_movie_frame = 1;
                } else if (title_active) {
                    jpb_PCLogSetCheckpoint(
                        "interactive title frame=%d mode=%u stack=%u select=%u",
                        frame_count,
                        (unsigned)menuVars.menuMode[
                            menuVars.menuModeSP & 7u],
                        (unsigned)menuVars.menuModeSP,
                        (unsigned)menuVars.mmSelect1[
                            menuVars.menuModeSP & 7u]);
                    deltaTime = elapsed > 0.1f ? 0.1f : elapsed;
                    pc_prepare_title_framebuffer(
                        &framebuffer, title_pixels);
                    result = jpb_GameRuntimeTitleFrame(
                        &runtime, &framebuffer);
                    /* Match the blocking retail movie boundary: the queued
                     * video must precede this title frame on screen. */
                    if (result == JPB_GAME_RUNTIME_OK && input.moviePending) {
                        jpb_PCLog("title presentation deferred for movie index=%u", input.movieLastIndex);
                        continue;
                    }
                } else {
                    jpb_PCLogSetCheckpoint(
                        "interactive gameplay frame=%d level=%d model=%d motion=%d",
                        frame_count,
                        (int)(uint8_t)GameStruct.CurrentLevel,
                        (int)GameStruct.ModelSelect[0],
                        runtime.player != NULL
                            ? (int)runtime.player->currentMotion
                            : -1);
                    if (front_end_playable_handoff &&
                        pc_release_front_end_gameplay_control(
                            &runtime, GameStruct.NumPlayers)) {
                        front_end_playable_handoff = 0;
                    }
                    if (invincible) pc_keep_players_at_full_health();
                    if (!pc_retail_replay_prepare_frame(
                            &input, totalframes + 1)) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                    } else {
                        result = jpb_GameRuntimeFrame(
                            &runtime, elapsed, &framebuffer, &stats);
                    }
                    if (result == JPB_GAME_RUNTIME_OK &&
                        front_end_playable_handoff &&
                        pc_release_front_end_gameplay_control(
                            &runtime, GameStruct.NumPlayers)) {
                        front_end_playable_handoff = 0;
                    }
                    if (result == JPB_GAME_RUNTIME_OK &&
                        (pc_gameplay_enters_score_mode() ||
                         pc_gameplay_requests_title())) {
                        if (!pc_ensure_return_menu_resources(&menu_texture_cache, &title_pixels, &framebuffer))
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        title_active = result == JPB_GAME_RUNTIME_OK;
                        front_end_flow = 1;
                        front_end_playable_handoff = 0;
                        input.gameplayRumbleEnabled = 0;
                        previous_menu_key_bits = 0;
                        memset(
                            input.observedPlayerBits,
                            0,
                            sizeof(input.observedPlayerBits));
                        jpb_PCLog(
                            "gameplay returned front-end ownership "
                            "mode=%u stack=%u game_mode=%d",
                            (unsigned)menuVars.menuMode[
                                menuVars.menuModeSP & 7u],
                            (unsigned)menuVars.menuModeSP,
                            (int)GameStruct.gameMode);
                    }
                }
                if (review_level_complete) pc_review_score_trace(frame_count);
                if (camera_diagnostics && !title_active &&
                    result == JPB_GAME_RUNTIME_OK) {
                    pc_log_camera_ai_event(
                        frame_count,
                        &camera_ai_event_sequence,
                        runtime.world);
                }
                previous_menu_key_bits = live_menu_keys;
                if (result != JPB_GAME_RUNTIME_OK) {
                    jpb_PCLog(
                        "frame failed frame=%d status=%d title=%d "
                        "runtime_stage=%s detail=%s",
                        frame_count, result, title_active,
                        jpb_GameRuntimeLastFailureStage(),
                        jpb_GameRuntimeLastFailureDetail());
                    break;
                }
                QueryPerformanceCounter(&render_finished);
                {
                    double duration =
                        (double)(render_finished.QuadPart - current.QuadPart) /
                        (double)frequency.QuadPart;

                    render_seconds += duration;
                    last_frame_render_ms = duration * 1000.0;
                    if (duration > worst_render_seconds) {
                        worst_render_seconds = duration;
                    }
                    if (input.profileRuntime &&
                        !title_active && !presented_movie_frame &&
                        duration > 0.025) {
                        JPBEnemyFrameProfile enemy_profile;
                        JPBAnimForceProfile anim_profile;
                        JPBPlayerFrameProfile player_profile;

                        jpb_EnemyGetFrameProfile(&enemy_profile);
                        jpb_AnimGetForceProfile(&anim_profile);
                        jpb_PlayerGetFrameProfile(&player_profile);
                        jpb_PCLog(
                            "runtime stall detail frame=%d total=%.3fms "
                            "camera=%.3fms scene=%.3fms world=%.3fms "
                            "models=%.3fms effects=%.3fms "
                            "scene_parts=(setup=%.3fms,animations=%.3fms,"
                            "overlay=%.3fms,sabre=%.3fms,player=%.3fms,"
                            "powerups=%.3fms,sprites=%.3fms,"
                            "enemies=%.3fms,backdrop=%.3fms,"
                            "physics=%.3fms,owner=%.3fms) "
                            "screen_poly=%.3fms hud=%.3fms "
                            "hud_replay=%.3fms "
                            "composite=%.3f/%.3fms "
                            "player_frame=(total=%.3fms,"
                            "collisions=%.3fms,global=%.3fms,"
                            "triggers=%.3fms,life=%.3fms,debug=%.3fms,"
                            "input=%.3fms,damage=%.3fms,pause=%.3fms,"
                            "control=%.3fms,active=%u/%u,"
                            "control_owner=%d/%d) "
                            "enemy_frame=(total=%.3fms,radar=%.3fms,"
                            "prepare=%.3fms,check=%.3fms,ref=%.3fms,"
                            "kungfu=%.3f/%.3fms,loop=%.3fms,"
                            "pre=%.3fms,parse=%.3fms,post=%.3fms,"
                            "range=%.3fms,processed=%u,"
                            "single_parse=%.3fms/%d/%d,"
                            "opcode=%.3fms/%d/%d/%d/%03x,"
                            "instructions=%u/%u) "
                            "anim_force=(total=%.3fms,recovery=%.3fms,"
                            "activate=%.3fms,motion=%.3fms,"
                            "sound=%.3fms,tween=%.3fms,decode=%.3fms,"
                            "max=%.3fms/%u/%u) "
                            "dolly=%d flags=%08x lead=%d/%d/%d dot=%d "
                            "screen_poly_count=%zu glow=%zu text=%zu "
                            "player_pixels=%zu model_pixels=%zu "
                            "enemy_counts=%zu/%zu/%zu classes=%zu/%zu/%zu/%zu",
                            frame_count,
                            runtime.profileLastFrameSeconds * 1000.0,
                            runtime.profileLastCameraSeconds * 1000.0,
                            runtime.profileLastSceneSeconds * 1000.0,
                            runtime.profileLastWorldSeconds * 1000.0,
                            runtime.profileLastModelsSeconds * 1000.0,
                            runtime.profileLastEffectsSeconds * 1000.0,
                            runtime.profileLastSceneSetupSeconds * 1000.0,
                            runtime.profileLastSceneAnimationsSeconds *
                                1000.0,
                            runtime.profileLastSceneOverlaySeconds * 1000.0,
                            runtime.profileLastSceneSabreSeconds * 1000.0,
                            runtime.profileLastScenePlayerSeconds * 1000.0,
                            runtime.profileLastScenePowerupsSeconds * 1000.0,
                            runtime.profileLastSceneSpritesSeconds * 1000.0,
                            runtime.profileLastSceneEnemiesSeconds * 1000.0,
                            runtime.profileLastSceneBackdropSeconds * 1000.0,
                            runtime.profileLastScenePhysicsSeconds * 1000.0,
                            runtime.profileLastSceneLevelOwnerSeconds *
                                1000.0,
                            runtime.profileLastScreenPolySeconds * 1000.0,
                            runtime.profileLastHudSeconds * 1000.0,
                            runtime.profileLastHudReplaySeconds * 1000.0,
                            runtime.profileLastCompositeUploadSeconds *
                                1000.0,
                            runtime.profileLastCompositeFinishSeconds *
                                1000.0,
                            player_profile.lastTotalSeconds * 1000.0,
                            player_profile.lastCollisionsSeconds * 1000.0,
                            player_profile.lastGlobalBitsSeconds * 1000.0,
                            player_profile.lastMapTriggersSeconds * 1000.0,
                            player_profile.lastLifeTileSeconds * 1000.0,
                            player_profile.lastDebugSeconds * 1000.0,
                            player_profile.lastInputSeconds * 1000.0,
                            player_profile.lastDamageTrackerSeconds * 1000.0,
                            player_profile.lastPauseSeconds * 1000.0,
                            player_profile.lastControlSeconds * 1000.0,
                            (unsigned)player_profile.lastActivePlayers,
                            (unsigned)player_profile.maxActivePlayers,
                            (int)player_profile.maxControlPlayerIndex,
                            (int)player_profile.maxControlPlayerId,
                            enemy_profile.lastTotalSeconds * 1000.0,
                            enemy_profile.lastRadarSeconds * 1000.0,
                            enemy_profile.lastPrepareSeconds * 1000.0,
                            enemy_profile.lastCheckNewSeconds * 1000.0,
                            enemy_profile.lastReferenceSeconds * 1000.0,
                            enemy_profile.lastKungfuStartSeconds * 1000.0,
                            enemy_profile.lastKungfuDoSeconds * 1000.0,
                            enemy_profile.lastLoopSeconds * 1000.0,
                            enemy_profile.lastPreFrameSeconds * 1000.0,
                            enemy_profile.lastParseSeconds * 1000.0,
                            enemy_profile.lastPostFrameSeconds * 1000.0,
                            enemy_profile.lastRangeSeconds * 1000.0,
                            (unsigned)enemy_profile.lastProcessedEnemies,
                            enemy_profile.maxSingleParseSeconds * 1000.0,
                            (int)enemy_profile.maxParseEnemyId,
                            (int)enemy_profile.maxParseAi,
                            enemy_profile.maxSingleOpcodeSeconds * 1000.0,
                            (int)enemy_profile.maxOpcodeEnemyId,
                            (int)enemy_profile.maxOpcodeAi,
                            (int)enemy_profile.maxOpcodeNode,
                            (unsigned)enemy_profile.maxOpcode,
                            (unsigned)enemy_profile.lastParseInstructions,
                            (unsigned)enemy_profile.maxParseInstructions,
                            anim_profile.lastTotalSeconds * 1000.0,
                            anim_profile.lastRecoverySeconds * 1000.0,
                            anim_profile.lastActivateSeconds * 1000.0,
                            anim_profile.lastActivateMotionSeconds * 1000.0,
                            anim_profile.lastActivateSoundSeconds * 1000.0,
                            anim_profile.lastActivateTweenSeconds * 1000.0,
                            anim_profile.lastDecodeStepSeconds * 1000.0,
                            anim_profile.maxTotalSeconds * 1000.0,
                            (unsigned)anim_profile.maxObjectId,
                            (unsigned)anim_profile.maxMotionSeq,
                            (int)runtime.authoredCameraDolly,
                            (unsigned)runtime.authoredCameraDollyFlags,
                            (int)runtime.authoredCameraLeadX,
                            (int)runtime.authoredCameraLeadY,
                            (int)runtime.authoredCameraLeadZ,
                            (int)runtime.authoredCameraLeadDot,
                            runtime.screenPolyDrawCount,
                            runtime.glowDrawCount,
                            runtime.textDrawCount,
                            runtime.playerRenderedPixels,
                            stats.modelPixels,
                            runtime.enemyActorCount,
                            runtime.enemyActorPeakCount,
                            runtime.enemySpawnCount,
                            runtime.enemyLoadedClassCount,
                            runtime.enemyPlacedClassCount,
                            runtime.enemyActiveClassCount,
                            runtime.enemyActiveClassPeakCount);
                    }
                }
                if (!presented_movie_frame &&
                    title_active &&
                    menuVars.menuMode[menuVars.menuModeSP & 7u] !=
                        logged_menu_mode) {
                    logged_menu_mode = menuVars.menuMode[
                        menuVars.menuModeSP & 7u];
                    jpb_PCLog(
                        "menu transition frame=%d mode=%u stack=%u select=%u "
                        "level=%d players=%d models=%d/%d",
                        frame_count,
                        (unsigned)logged_menu_mode,
                        (unsigned)menuVars.menuModeSP,
                        (unsigned)menuVars.mmSelect1[
                            menuVars.menuModeSP & 7u],
                        (int)(uint8_t)LevelSelect,
                        (int)GameStruct.NumPlayers,
                        (int)GameStruct.ModelSelect[0],
                        (int)GameStruct.ModelSelect[1]);
                }
                if (!presented_movie_frame &&
                    title_active && front_end_flow &&
                    pc_front_end_requests_gameplay(
                        &selected_front_end_level,
                        &selected_front_end_game_mode)) {
                    if (!pc_configure_level_asset(
                            default_assets.mesh,
                            sizeof(default_assets.mesh),
                            sLevelNames[selected_front_end_level])) {
                        jpb_PCLog(
                            "gameplay handoff failed stage=resolve-level "
                            "level=%d name=%s",
                            selected_front_end_level,
                            sLevelNames[selected_front_end_level]);
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
                    mesh_path = default_assets.mesh;
                    pc_apply_front_end_player_model_override(
                        player_model_override, player_model);
                    result = pc_start_selected_gameplay(
                        &runtime,
                        mesh_path,
                        &selected_player_assets,
                        enemy_cad_path,
                        enemy_bmd_path,
                        selected_front_end_level,
                        selected_front_end_game_mode,
                        &input,
                        &load_screen_presentation,
                        menu_texture_cache,
                        mute ? NULL : &audio,
                        audio_output_enabled,
                        &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                        , &fbx_level,
                        &fbx_level_loaded
#endif
                        );
                    if (result != JPB_GAME_RUNTIME_OK) {
                        break;
                    }
                    cad_path = selected_player_assets.cad;
                    bmd_path = selected_player_assets.bmd;
                    cmb_path = selected_player_assets.cmb;
#if defined(JPB_PC_HAS_UFBX)
                    if (!pc_attach_fbx_level(
                            mesh_path,
                            &runtime,
                            &fbx_level,
                            &fbx_level_loaded)) {
                        result = JPB_GAME_RUNTIME_LOAD_FAILED;
                        break;
                    }
#endif
                    if (!pc_set_hardware_render_hooks(
                            &runtime,
                            presenter,
                            &jpx_hardware_level,
                            1) ||
                        !pc_prewarm_hardware_level(
                            &runtime, presenter, &framebuffer)) {
                        jpb_PCLog(
                            "D3D11 level setup/prewarm failed "
                            "level=%d",
                            selected_front_end_level);
                        result = JPB_GAME_RUNTIME_RENDER_FAILED;
                        break;
                    }
                    initial_position = runtime.physics->pos;
                    memset(
                        input.observedPlayerBits,
                        0,
                        sizeof(input.observedPlayerBits));
                    title_active = 0;
                    front_end_flow = 0;
                    front_end_playable_handoff = 1;
                    ++gameplay_handoff_count;
                    jpb_PCLog(
                        "front end completed; gameplay initialized "
                        "level=%d name=%s model=%d cad=%s bmd=%s",
                        selected_front_end_level,
                        sLevelNames[selected_front_end_level],
                        (int)GameStruct.ModelSelect[0],
                        cad_path,
                        bmd_path);
                    pc_trigger_first_level_movie(
                        &input,
                        selected_front_end_level,
                        "front-end-level-load");
                } else if (!presented_movie_frame &&
                           title_active && front_end_flow) {
                    int selected_level;

                    if (pc_front_end_requests_training(&selected_level)) {
                        GameStruct.NumPlayers = 1;
                        if (!pc_configure_level_asset(
                                default_assets.mesh,
                                sizeof(default_assets.mesh),
                                sLevelNames[selected_level])) {
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                            break;
                        }
                        mesh_path = default_assets.mesh;
                        pc_apply_front_end_player_model_override(
                            player_model_override, player_model);
                        result = pc_start_selected_gameplay(
                            &runtime,
                            mesh_path,
                            &selected_player_assets,
                            /* Training levels 3-7 place enemies (droids, Gonks,
                             * droid fighters); they need the enemy classes too. */
                            default_assets.enemyCad,
                            default_assets.enemyBmd,
                            selected_level,
                            2,
                            &input,
                            &load_screen_presentation,
                            menu_texture_cache,
                            mute ? NULL : &audio,
                            audio_output_enabled,
                            &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                            , &fbx_level,
                            &fbx_level_loaded
#endif
                            );
                        if (result != JPB_GAME_RUNTIME_OK) {
                            break;
                        }
#if defined(JPB_PC_HAS_UFBX)
                        if (!pc_attach_fbx_level(
                                mesh_path,
                                &runtime,
                                &fbx_level,
                                &fbx_level_loaded)) {
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                            break;
                        }
#endif
                        if (!pc_set_hardware_render_hooks(
                                &runtime,
                                presenter,
                                &jpx_hardware_level,
                                1) ||
                            !pc_prewarm_hardware_level(
                                &runtime, presenter, &framebuffer)) {
                            result = JPB_GAME_RUNTIME_RENDER_FAILED;
                            break;
                        }
                        cad_path = selected_player_assets.cad;
                        bmd_path = selected_player_assets.bmd;
                        cmb_path = selected_player_assets.cmb;
                        enemy_cad_path = NULL;
                        enemy_bmd_path = NULL;
                        initial_position = runtime.physics->pos;
                        memset(
                            input.observedPlayerBits,
                            0,
                            sizeof(input.observedPlayerBits));
                        title_active = 0;
                        front_end_flow = 0;
                        front_end_playable_handoff = 1;
                        ++gameplay_handoff_count;
                        jpb_PCLog(
                            "training gameplay initialized level=%d name=%s",
                            selected_level,
                            sLevelNames[selected_level]);
                    } else if (pc_front_end_requests_versus(
                                   &selected_level)) {
                        if (!pc_configure_level_asset(
                                default_assets.mesh,
                                sizeof(default_assets.mesh),
                                sLevelNames[selected_level])) {
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                            break;
                        }
                        mesh_path = default_assets.mesh;
                        pc_apply_front_end_player_model_override(
                            player_model_override, player_model);
                        result = pc_start_selected_gameplay(
                            &runtime,
                            mesh_path,
                            &selected_player_assets,
                            NULL,
                            NULL,
                            selected_level,
                            2,
                            &input,
                            &load_screen_presentation,
                            menu_texture_cache,
                            mute ? NULL : &audio,
                            audio_output_enabled,
                            &audio_generation_count
#if defined(JPB_PC_HAS_UFBX)
                            , &fbx_level,
                            &fbx_level_loaded
#endif
                            );
                        if (result != JPB_GAME_RUNTIME_OK) {
                            break;
                        }
#if defined(JPB_PC_HAS_UFBX)
                        if (!pc_attach_fbx_level(
                                mesh_path,
                                &runtime,
                                &fbx_level,
                                &fbx_level_loaded)) {
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                            break;
                        }
#endif
                        if (!pc_set_hardware_render_hooks(
                                &runtime,
                                presenter,
                                &jpx_hardware_level,
                                1) ||
                            !pc_prewarm_hardware_level(
                                &runtime, presenter, &framebuffer)) {
                            result = JPB_GAME_RUNTIME_RENDER_FAILED;
                            break;
                        }
                        cad_path = selected_player_assets.cad;
                        bmd_path = selected_player_assets.bmd;
                        cmb_path = selected_player_assets.cmb;
                        enemy_cad_path = NULL;
                        enemy_bmd_path = NULL;
                        initial_position = runtime.physics->pos;
                        memset(
                            input.observedPlayerBits,
                            0,
                            sizeof(input.observedPlayerBits));
                        title_active = 0;
                        front_end_flow = 0;
                        front_end_playable_handoff = 1;
                        ++gameplay_handoff_count;
                        jpb_PCLog(
                            "versus gameplay initialized level=%d name=%s "
                            "p1=%d p2=%d",
                            selected_level,
                            sLevelNames[selected_level],
                            (int)GameStruct.ModelSelect[0],
                            (int)GameStruct.ModelSelect[1]);
                    }
                }
                input.gameplayRumbleEnabled =
                    !title_active && GameStruct.inMenuFlag == 0 &&
                    !input.moviePending && !movie_playback.active;
                if (!presented_movie_frame && !title_active) {
                    if (runtime.physics != NULL) {
                        double camera_dx =
                            (double)runtime.camera.focus.vx -
                            (double)runtime.physics->pos.vx;
                        double camera_dy =
                            (double)runtime.camera.focus.vy -
                            (double)runtime.physics->pos.vy;
                        double camera_dz =
                            (double)runtime.camera.focus.vz -
                            (double)runtime.physics->pos.vz;
                        double camera_distance = sqrt(
                            camera_dx * camera_dx +
                            camera_dy * camera_dy +
                            camera_dz * camera_dz);
                        int dolly = runtime.authoredCameraDolly;
                        int camera_transition =
                            logged_camera_dolly >= 0 &&
                            logged_camera_dolly != dolly;
                        int log_camera =
                            logged_camera_dolly < 0 ||
                            logged_camera_dolly != dolly ||
                            fabs(camera_distance -
                                 logged_camera_distance) >= 1024.0;
                        if (!pc_record_headless_input_trail_frame(
                                input_trail_path,
                                &input_trail_file,
                                &input_trail_armed,
                                &input_trail_start_frame,
                                frame_count,
                                &input,
                                &runtime)) {
                            result = JPB_GAME_RUNTIME_LOAD_FAILED;
                            break;
                        }

                        if (log_camera) {
                            jpb_PCLog(
                                "camera track frame=%d dolly=%d flags=%08x "
                                "distance=%.1f player=(%.1f,%.1f,%.1f) "
                                "camera=(%d,%d,%d) angle=%d,%d,%d "
                                "lead=%d/%d/%d dot=%d target_screen=%d,%d "
                                "onscreen=%u/%u transitions=%u unique=%u",
                                frame_count,
                                dolly,
                                (unsigned)runtime.authoredCameraDollyFlags,
                                camera_distance,
                                runtime.physics->pos.vx,
                                runtime.physics->pos.vy,
                                runtime.physics->pos.vz,
                                runtime.camera.focus.vx,
                                runtime.camera.focus.vy,
                                runtime.camera.focus.vz,
                                runtime.camera.angle.vx,
                                runtime.camera.angle.vy,
                                runtime.camera.angle.vz,
                                (int)runtime.authoredCameraLeadX,
                                (int)runtime.authoredCameraLeadY,
                                (int)runtime.authoredCameraLeadZ,
                                (int)runtime.authoredCameraLeadDot,
                                (int)runtime.playerOffscreenScreenX,
                                (int)runtime.playerOffscreenScreenY,
                                (unsigned)runtime.playerOnscreenFrameCount,
                                (unsigned)runtime.playerOnscreenSampleCount,
                                (unsigned)runtime.authoredCameraDollyTransitionCount,
                                (unsigned)runtime.authoredCameraUniqueDollyCount);
                            logged_camera_dolly = dolly;
                            logged_camera_distance = camera_distance;
                        }
                        if (camera_diagnostics && camera_transition) {
                            pc_log_camera_collision_source(
                                &runtime, frame_count);
                            pc_log_camera_selection_decision(frame_count);
                        }
                        if (camera_diagnostics &&
                            ((input_trail_file != NULL &&
                              (frame_count - input_trail_start_frame) % 60 ==
                                  0) ||
                             (input_trail_path == NULL &&
                              (frame_count % 60 == 0 ||
                               (GameStruct.CurrentLevel == 1 &&
                                frame_count >= 30 &&
                                frame_count <= 70))))) {
                            const physicsObject *second_physics =
                                runtime.inactivePlayerPhysics;
                            const playerObject *second_player =
                                runtime.world != NULL
                                    ? runtime.world->player1
                                    : NULL;
                            const BAP_CAMERADOLLY *pulse_dolly =
                                runtime.world != NULL &&
                                dolly >= 0 && dolly < 256
                                    ? &runtime.world->aDolly[dolly]
                                    : NULL;
                            const BAP_CAMERADOLLY *pulse_backup_dolly =
                                runtime.world != NULL &&
                                dolly >= 0 && dolly < 256
                                    ? &runtime.world->aBkDolly[dolly]
                                    : NULL;
                            int pulse_dolly_changed =
                                pulse_dolly != NULL &&
                                pulse_backup_dolly != NULL &&
                                memcmp(
                                    pulse_dolly,
                                    pulse_backup_dolly,
                                    sizeof(*pulse_dolly)) != 0;
                            float player_dx = 0.0f;
                            float player_dy = 0.0f;
                            float player_dz = 0.0f;
                            int camera_step_x = 0;
                            int camera_step_y = 0;
                            int camera_step_z = 0;
                            const physicsObject *standee =
                                runtime.physics->standee;
                            const physicsObject *solidgrabbed =
                                runtime.physics->solidgrabbed;
                            const wsl_ENEMY *fed_lift_enemy =
                                GameStruct.CurrentLevel == 1
                                    ? pc_enemy_for_placement(&runtime, 150)
                                    : NULL;
                            const sceneObject *fed_lift_scene =
                                fed_lift_enemy != NULL &&
                                fed_lift_enemy->pPlayer != NULL
                                    ? (const sceneObject *)
                                          fed_lift_enemy->pPlayer
                                              ->playerRoot.pParent
                                    : NULL;
                            const physicsObject *fed_lift_physics =
                                fed_lift_scene != NULL
                                    ? (const physicsObject *)
                                          fed_lift_scene->pPhysics
                                    : NULL;
                            const animObject *fed_lift_animation =
                                fed_lift_scene != NULL
                                    ? (const animObject *)fed_lift_scene->pAnim
                                    : NULL;
                            const _animFrame *fed_lift_frame =
                                fed_lift_scene != NULL
                                    ? fed_lift_scene->pKeyFrameModel
                                    : NULL;
                            const modelObject *fed_lift_model =
                                fed_lift_scene != NULL
                                    ? (const modelObject *)fed_lift_scene->pModel
                                    : NULL;
                            const Mnode *fed_lift_root =
                                fed_lift_model != NULL
                                    ? fed_lift_model->pRootNode
                                    : NULL;
                            int fed_lift_min_y = 0;
                            int fed_lift_max_y = 0;
                            if (fed_lift_physics != NULL &&
                                fed_lift_physics->solid != NULL &&
                                fed_lift_physics->solid->coords != NULL &&
                                fed_lift_physics->solid->geometry != NULL) {
                                int coordinate_count =
                                    fed_lift_physics->solid->geometry->numVerts *
                                    3;
                                int coordinate_index;

                                if (coordinate_count > 0) {
                                    fed_lift_min_y =
                                        fed_lift_physics->solid->coords[0].vy;
                                    fed_lift_max_y = fed_lift_min_y;
                                }
                                for (coordinate_index = 1;
                                     coordinate_index < coordinate_count;
                                     ++coordinate_index) {
                                    int y = fed_lift_physics->solid
                                                ->coords[coordinate_index]
                                                .vy;
                                    if (y < fed_lift_min_y) {
                                        fed_lift_min_y = y;
                                    }
                                    if (y > fed_lift_max_y) {
                                        fed_lift_max_y = y;
                                    }
                                }
                            }

                            if (camera_pulse_initialized) {
                                player_dx = runtime.physics->pos.vx -
                                    camera_pulse_player_x;
                                player_dy = runtime.physics->pos.vy -
                                    camera_pulse_player_y;
                                player_dz = runtime.physics->pos.vz -
                                    camera_pulse_player_z;
                                camera_step_x =
                                    (int)runtime.camera.focus.vx -
                                    camera_pulse_focus_x;
                                camera_step_y =
                                    (int)runtime.camera.focus.vy -
                                    camera_pulse_focus_y;
                                camera_step_z =
                                    (int)runtime.camera.focus.vz -
                                    camera_pulse_focus_z;
                            }
                            jpb_PCLog(
                                "camera pulse frame=%d total=%d timer=%u "
                                "type=%d new_camera=%d view=%08x "
                                "dolly=%d override=%d flags=%08x "
                                "backup_flags=%08x dolly_changed=%d "
                                "player=(%.1f,%.1f,%.1f) "
                                "player_vpos=(%d,%d,%d) "
                                "player_delta=(%.1f,%.1f,%.1f) "
                                "movement=(%.1f,%.1f,%.1f) "
                                "player_flags=%08x/%08x "
                                "ground=%.1f/%.1f "
                                "solidgrabbed=(%d,%.1f/%.1f/%.1f) "
                                "standee=(%d,%.1f/%.1f/%.1f,"
                                "%.1f/%.1f/%.1f) "
                                "fed_lift=(%d,%.1f/%.1f/%.1f,"
                                "%.1f/%.1f/%.1f,solid:%d/%08x,y:%d/%d) "
                                "lift_anim=(motion:%d,index:%d,acc:%d,rate:%d,"
                                "tween:%u/%u/%u,root:%d/%d/%d,prev:%d/%d/%d,"
                                "node:%d/%d/%d,snapshot:%d/%d/%d) "
                                "input=%08x/%08x/%08x "
                                "player1=(%.1f,%.1f,%.1f) "
                                "player1_movement=(%.1f,%.1f,%.1f) "
                                "player1_flags=%08x/%08x "
                                "camera=(%d,%d,%d) "
                                "eye=(%d,%d,%d) "
                                "camera_location=(%d,%d,%d) "
                                "camera_delta=(%d,%d,%d) "
                                "destination=(%d,%d,%d) "
                                "remaining=(%d,%d,%d) "
                                "angle=%d,%d,%d destination_angle=%d,%d,%d "
                                "distance=%.1f lead=%d/%d/%d dot=%d "
                                "axis=%.3f/%.3f target_screen=%d,%d "
                                "onscreen=%u/%u transitions=%u unique=%u "
                                "dolly_offset=%d/%d/%d "
                                "slack=%d/%d/%d off=%d/%d/%d",
                                frame_count,
                                totalframes,
                                (unsigned)gGlobalTimer,
                                camera_GetCurrentCameraType(),
                                newcameraflag,
                                (unsigned)runtime.camera.viewType,
                                dolly,
                                runtime.world != NULL
                                    ? (int)runtime.world->overRideDolly : 0,
                                (unsigned)runtime.authoredCameraDollyFlags,
                                pulse_backup_dolly != NULL
                                    ? (unsigned)pulse_backup_dolly->flags : 0U,
                                pulse_dolly_changed,
                                runtime.physics->pos.vx,
                                runtime.physics->pos.vy,
                                runtime.physics->pos.vz,
                                runtime.physics->vpos.vx,
                                runtime.physics->vpos.vy,
                                runtime.physics->vpos.vz,
                                player_dx,
                                player_dy,
                                player_dz,
                                runtime.physics->mov.vx,
                                runtime.physics->mov.vy,
                                runtime.physics->mov.vz,
                                (unsigned)runtime.player->playerRoot.flags,
                                (unsigned)runtime.player->pFlags,
                                runtime.physics->airGround,
                                runtime.physics->validairground,
                                solidgrabbed != NULL
                                    ? solidgrabbed->physicsRoot.objectID : -1,
                                solidgrabbed != NULL
                                    ? solidgrabbed->pos.vx : 0.0f,
                                solidgrabbed != NULL
                                    ? solidgrabbed->pos.vy : 0.0f,
                                solidgrabbed != NULL
                                    ? solidgrabbed->pos.vz : 0.0f,
                                standee != NULL
                                    ? standee->physicsRoot.objectID : -1,
                                standee != NULL ? standee->pos.vx : 0.0f,
                                standee != NULL ? standee->pos.vy : 0.0f,
                                standee != NULL ? standee->pos.vz : 0.0f,
                                standee != NULL ? standee->mov.vx : 0.0f,
                                standee != NULL ? standee->mov.vy : 0.0f,
                                standee != NULL ? standee->mov.vz : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->physicsRoot.objectID
                                    : -1,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->pos.vx : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->pos.vy : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->pos.vz : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->mov.vx : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->mov.vy : 0.0f,
                                fed_lift_physics != NULL
                                    ? fed_lift_physics->mov.vz : 0.0f,
                                fed_lift_physics != NULL &&
                                    fed_lift_physics->solid != NULL,
                                fed_lift_physics != NULL &&
                                        fed_lift_physics->solid != NULL
                                    ? (unsigned)fed_lift_physics->solid->flags
                                    : 0U,
                                fed_lift_min_y,
                                fed_lift_max_y,
                                fed_lift_enemy != NULL &&
                                        fed_lift_enemy->pPlayer != NULL
                                    ? fed_lift_enemy->pPlayer->currentMotion
                                    : -1,
                                fed_lift_animation != NULL
                                    ? fed_lift_animation->animFrameIndex : -1,
                                fed_lift_animation != NULL
                                    ? fed_lift_animation->animFrameAcc : -1,
                                fed_lift_animation != NULL
                                    ? fed_lift_animation->animFrameRate : -1,
                                fed_lift_animation != NULL &&
                                        fed_lift_animation->pMotion != NULL
                                    ? (unsigned)fed_lift_animation->pMotion->twin
                                    : 0U,
                                fed_lift_animation != NULL
                                    ? (unsigned)fed_lift_animation->tweenLevel
                                    : 0U,
                                fed_lift_animation != NULL
                                    ? (unsigned)fed_lift_animation->tweenFramesLeft
                                    : 0U,
                                fed_lift_frame != NULL
                                    ? fed_lift_frame->v3RootTranslation.vx : 0,
                                fed_lift_frame != NULL
                                    ? fed_lift_frame->v3RootTranslation.vy : 0,
                                fed_lift_frame != NULL
                                    ? fed_lift_frame->v3RootTranslation.vz : 0,
                                fed_lift_animation != NULL &&
                                        fed_lift_animation->pPreviousAnimFrame != NULL
                                    ? fed_lift_animation->pPreviousAnimFrame
                                          ->v3RootTranslation.vx
                                    : 0,
                                fed_lift_animation != NULL &&
                                        fed_lift_animation->pPreviousAnimFrame != NULL
                                    ? fed_lift_animation->pPreviousAnimFrame
                                          ->v3RootTranslation.vy
                                    : 0,
                                fed_lift_animation != NULL &&
                                        fed_lift_animation->pPreviousAnimFrame != NULL
                                    ? fed_lift_animation->pPreviousAnimFrame
                                          ->v3RootTranslation.vz
                                    : 0,
                                fed_lift_root != NULL
                                    ? fed_lift_root->v3RotCenter.vx : 0,
                                fed_lift_root != NULL
                                    ? fed_lift_root->v3RotCenter.vy : 0,
                                fed_lift_root != NULL
                                    ? fed_lift_root->v3RotCenter.vz : 0,
                                fed_lift_scene != NULL
                                    ? fed_lift_scene->v3SnapShotPosition.vx : 0,
                                fed_lift_scene != NULL
                                    ? fed_lift_scene->v3SnapShotPosition.vy : 0,
                                fed_lift_scene != NULL
                                    ? fed_lift_scene->v3SnapShotPosition.vz : 0,
                                (unsigned)runtime.player->playerPad.cpad[0],
                                (unsigned)runtime.player->playerPad.cpad[1],
                                (unsigned)runtime.player->heldMask,
                                second_physics != NULL
                                    ? second_physics->pos.vx : 0.0f,
                                second_physics != NULL
                                    ? second_physics->pos.vy : 0.0f,
                                second_physics != NULL
                                    ? second_physics->pos.vz : 0.0f,
                                second_physics != NULL
                                    ? second_physics->mov.vx : 0.0f,
                                second_physics != NULL
                                    ? second_physics->mov.vy : 0.0f,
                                second_physics != NULL
                                    ? second_physics->mov.vz : 0.0f,
                                second_player != NULL
                                    ? (unsigned)second_player->playerRoot.flags
                                    : 0u,
                                second_player != NULL
                                    ? (unsigned)second_player->pFlags
                                    : 0u,
                                runtime.camera.focus.vx,
                                runtime.camera.focus.vy,
                                runtime.camera.focus.vz,
                                cameraposition.vx,
                                cameraposition.vy,
                                cameraposition.vz,
                                cameraLocation.vx,
                                cameraLocation.vy,
                                cameraLocation.vz,
                                camera_step_x,
                                camera_step_y,
                                camera_step_z,
                                runtime.camera.focusDest.vx,
                                runtime.camera.focusDest.vy,
                                runtime.camera.focusDest.vz,
                                (int)runtime.camera.focusDest.vx -
                                    (int)runtime.camera.focus.vx,
                                (int)runtime.camera.focusDest.vy -
                                    (int)runtime.camera.focus.vy,
                                (int)runtime.camera.focusDest.vz -
                                    (int)runtime.camera.focus.vz,
                                runtime.camera.angle.vx,
                                runtime.camera.angle.vy,
                                runtime.camera.angle.vz,
                                runtime.camera.angleDest.vx,
                                runtime.camera.angleDest.vy,
                                runtime.camera.angleDest.vz,
                                camera_distance,
                                (int)runtime.authoredCameraLeadX,
                                (int)runtime.authoredCameraLeadY,
                                (int)runtime.authoredCameraLeadZ,
                                (int)runtime.authoredCameraLeadDot,
                                runtime.lastControlAxisX[0],
                                runtime.lastControlAxisY[0],
                                (int)runtime.playerOffscreenScreenX,
                                (int)runtime.playerOffscreenScreenY,
                                (unsigned)runtime.playerOnscreenFrameCount,
                                (unsigned)runtime.playerOnscreenSampleCount,
                                (unsigned)runtime.authoredCameraDollyTransitionCount,
                                (unsigned)runtime.authoredCameraUniqueDollyCount,
                                pulse_dolly != NULL
                                    ? pulse_dolly->offset.vx : 0,
                                pulse_dolly != NULL
                                    ? pulse_dolly->offset.vy : 0,
                                pulse_dolly != NULL
                                    ? pulse_dolly->offset.vz : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->slackx : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->slacky : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->slackz : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->offx : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->offy : 0,
                                pulse_dolly != NULL
                                    ? (int)pulse_dolly->offz : 0);
                            pc_log_camera_collision_source(
                                &runtime, frame_count);
                            pc_log_camera_selection_decision(frame_count);
                            camera_pulse_initialized = 1;
                            camera_pulse_player_x =
                                runtime.physics->pos.vx;
                            camera_pulse_player_y =
                                runtime.physics->pos.vy;
                            camera_pulse_player_z =
                                runtime.physics->pos.vz;
                            camera_pulse_focus_x =
                                runtime.camera.focus.vx;
                            camera_pulse_focus_y =
                                runtime.camera.focus.vy;
                            camera_pulse_focus_z =
                                runtime.camera.focus.vz;
                        }
                    }
                    if (!logged_gameplay_view && runtime.physics != NULL) {
                        jpb_PCLog(
                            "gameplay view initialized frame=%d "
                            "level=%d model=%d input=%s "
                            "player=(%.1f,%.1f,%.1f,facing=%d) "
                            "target=(%.1f,%.1f,%.1f) "
                            "camera=(focus=%d,%d,%d angle=%d,%d,%d "
                            "dolly=%d authored=%u collision=%.3f)",
                            frame_count,
                            (int)(uint8_t)GameStruct.CurrentLevel,
                            (int)GameStruct.ModelSelect[0],
                            player1InputType == 0
                                ? "keyboard"
                                : "xinput",
                            runtime.physics->pos.vx,
                            runtime.physics->pos.vy,
                            runtime.physics->pos.vz,
                            physics_gGetFacing(&runtime.player->playerRoot),
                            runtime.targetX,
                            runtime.targetY,
                            runtime.targetZ,
                            runtime.camera.focus.vx,
                            runtime.camera.focus.vy,
                            runtime.camera.focus.vz,
                            runtime.camera.angle.vx,
                            runtime.camera.angle.vy,
                            runtime.camera.angle.vz,
                            runtime.authoredCameraDolly,
                            (unsigned)runtime.authoredCameraFrameCount,
                            runtime.cameraCollisionFraction);
                        logged_gameplay_view = 1;
                    }
                    pc_log_gameplay_controls(
                        frame_count,
                        &runtime,
                        gameplay_log_states);
                    jpb_PCAudioUpdate(audio);
                }
                QueryPerformanceCounter(&present_started);
                if (!jpb_PCD3D11PresenterPresent(
                        presenter, &framebuffer)) {
                    presentation_error =
                        jpb_PCD3D11PresenterLastError(presenter);
                    fprintf(
                        stderr,
                        "D3D11 presentation failed (HRESULT=0x%08lx)\n",
                        (unsigned long)presentation_error);
                    jpb_PCLog(
                        "D3D11 presentation failed HRESULT=0x%08lx "
                        "frame=%d",
                        (unsigned long)presentation_error,
                        frame_count);
                    result = JPB_GAME_RUNTIME_RENDER_FAILED;
                    break;
                }
                QueryPerformanceCounter(&present_submitted);
                if (presented_movie_frame && movie_playback.active) {
                    pc_movie_report_timing(&movie_playback, 0);
                }
                pc_cap_frame_rate(frame_timer, current, frequency);
                QueryPerformanceCounter(&cap_finished);
                {
                    double present_duration =
                        (double)(present_submitted.QuadPart -
                                 present_started.QuadPart) /
                        (double)frequency.QuadPart;
                    double cap_duration =
                        (double)(cap_finished.QuadPart -
                                 present_submitted.QuadPart) /
                        (double)frequency.QuadPart;

                    present_seconds += present_duration;
                    cap_seconds += cap_duration;
                    last_frame_present_ms = present_duration * 1000.0;
                    last_frame_cap_ms = cap_duration * 1000.0;
                    if (present_duration > worst_present_seconds) {
                        worst_present_seconds = present_duration;
                    }
                    if (cap_duration > worst_cap_seconds) {
                        worst_cap_seconds = cap_duration;
                    }
                    if (present_duration > 0.100) {
                        jpb_PCLog(
                            "present stall frame=%d present=%.3fms "
                            "render=%.3fms cap=%.3fms",
                            frame_count,
                            present_duration * 1000.0,
                            last_frame_render_ms,
                            cap_duration * 1000.0);
                    }
                }
                ++presentation_frame_count;
                if (session_review_prefix != NULL && input.scriptedInput &&
                    !title_active && !GameStruct.inMenuFlag && runtime.player != NULL) {
                    uint32_t attacks = input.observedGameplayPlayerBits[0] &
                        (JPB_PAD_COMBO_NORTH | JPB_PAD_COMBO_SOUTH | JPB_PAD_COMBO_WEST);
                    int motion = pc_player_active_motion_index(runtime.player);
                    if (attacks != 0 && motion >= 0 &&
                        (motion == pc_player_authored_attack_motion(runtime.player, attacks) ||
                         pc_player_is_authored_combo_motion(runtime.player, motion, attacks)))
                        ++session_attack_frames;
                }
                ++frame_count;
                if (session_review_prefix != NULL && input.scriptedInput) {
                    int phase, boundary = 0;
                    for (phase = 0; phase < input.phaseCount; ++phase) {
                        boundary += input.phases[phase].frames;
                        if (frame_count == boundary) {
                            char capture_path[1024];
                            snprintf(capture_path, sizeof(capture_path),
                                "%s-%03d.ppm", session_review_prefix, phase);
                            if (!title_active && !presented_movie_frame)
                                jpb_PCD3D11PresenterReadbackGameplay(presenter, &framebuffer);
                            pc_write_ppm(capture_path, &framebuffer);
                            jpb_PCLog("session-review phase=%d frame=%d title=%d menu=%u selected=%d package=%d",
                                phase, frame_count, title_active,
                                (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u],
                                (int)GameStruct.ModelSelect[0],
                                jpb_ModPlayerModel(0, GameStruct.ModelSelect[0]));
                            if (!title_active && !presented_movie_frame)
                                pc_review_mod_identity(&runtime);
                            jpb_PCLog("session-combat phase=%d attack_frames=%u",
                                phase, session_attack_frames);
                        }
                    }
                }
            }
            if (presentation_frame_count != 0) {
                LARGE_INTEGER loop_finished;

                QueryPerformanceCounter(&loop_finished);
                loop_seconds =
                    (double)(loop_finished.QuadPart - loop_started.QuadPart) /
                    (double)frequency.QuadPart;
                jpb_PCLog(
                    "presentation timing frames=%u wall=%.3fs fps=%.2f "
                    "render_avg=%.3fms render_max=%.3fms "
                    "present_avg=%.3fms present_max=%.3fms "
                    "cap_avg=%.3fms cap_max=%.3fms "
                    "target_hz=60 missed=%u/%u worst_interval=%.3fms",
                    presentation_frame_count,
                    loop_seconds,
                    loop_seconds > 0.0
                        ? presentation_frame_count / loop_seconds
                        : 0.0,
                    render_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_render_seconds * 1000.0,
                    present_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_present_seconds * 1000.0,
                    cap_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_cap_seconds * 1000.0,
                    missed_frame_deadlines,
                    frame_interval_count,
                    worst_frame_interval_seconds * 1000.0);
                printf(
                    "presentation_timing=(frames=%u,wall=%.3f,fps=%.2f,"
                    "render_avg_ms=%.3f,render_max_ms=%.3f,"
                    "present_avg_ms=%.3f,present_max_ms=%.3f,"
                    "cap_avg_ms=%.3f,cap_max_ms=%.3f)\n",
                    presentation_frame_count,
                    loop_seconds,
                    loop_seconds > 0.0
                        ? presentation_frame_count / loop_seconds
                        : 0.0,
                    render_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_render_seconds * 1000.0,
                    present_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_present_seconds * 1000.0,
                    cap_seconds * 1000.0 /
                        presentation_frame_count,
                    worst_cap_seconds * 1000.0);
                printf(
                    "presentation_cadence=(target_hz=60,intervals=%u,"
                    "missed=%u,worst_ms=%.3f)\n",
                    frame_interval_count,
                    missed_frame_deadlines,
                    worst_frame_interval_seconds * 1000.0);
            }
            {
                unsigned world_frames = 0;
                double world_prepare = 0.0;
                double world_submit = 0.0;
                double world_readback = 0.0;

                jpb_PCD3D11PresenterWorldTiming(
                    presenter, &world_frames, &world_prepare,
                    &world_submit, &world_readback);
                if (world_frames != 0) {
                    jpb_PCLog(
                        "hardware world timing frames=%u prepare=%.3fms "
                        "submit=%.3fms readback=%.3fms total=%.3fms",
                        world_frames,
                        world_prepare * 1000.0 / world_frames,
                        world_submit * 1000.0 / world_frames,
                        world_readback * 1000.0 / world_frames,
                        (world_prepare + world_submit + world_readback) *
                            1000.0 / world_frames);
                    printf(
                        "hardware_world_timing=(frames=%u,"
                        "prepare_avg_ms=%.3f,submit_avg_ms=%.3f,"
                        "readback_avg_ms=%.3f,total_avg_ms=%.3f)\n",
                        world_frames,
                        world_prepare * 1000.0 / world_frames,
                        world_submit * 1000.0 / world_frames,
                        world_readback * 1000.0 / world_frames,
                        (world_prepare + world_submit + world_readback) *
                            1000.0 / world_frames);
                }
            }
            {
                unsigned model_frames = 0;
                double model_upload = 0.0;
                double model_submit = 0.0;
                double model_color_readback = 0.0;
                double model_depth_readback = 0.0;

                jpb_PCD3D11PresenterModelTiming(
                    presenter, &model_frames, &model_upload,
                    &model_submit, &model_color_readback,
                    &model_depth_readback);
                if (model_frames != 0) {
                    jpb_PCLog(
                        "hardware model timing frames=%u upload=%.3fms "
                        "submit=%.3fms color_readback=%.3fms "
                        "depth_readback=%.3fms total=%.3fms",
                        model_frames,
                        model_upload * 1000.0 / model_frames,
                        model_submit * 1000.0 / model_frames,
                        model_color_readback * 1000.0 / model_frames,
                        model_depth_readback * 1000.0 / model_frames,
                        (model_upload + model_submit + model_color_readback +
                         model_depth_readback) *
                            1000.0 / model_frames);
                    printf(
                        "hardware_model_timing=(frames=%u,"
                        "upload_avg_ms=%.3f,submit_avg_ms=%.3f,"
                        "color_readback_avg_ms=%.3f,"
                        "depth_readback_avg_ms=%.3f,total_avg_ms=%.3f)\n",
                        model_frames,
                        model_upload * 1000.0 / model_frames,
                        model_submit * 1000.0 / model_frames,
                        model_color_readback * 1000.0 / model_frames,
                        model_depth_readback * 1000.0 / model_frames,
                        (model_upload + model_submit + model_color_readback +
                         model_depth_readback) *
                            1000.0 / model_frames);
                }
            }
            {
                unsigned title_frames = 0;
                double title_prepare = 0.0;
                double title_submit = 0.0;
                double title_readback = 0.0;

                jpb_PCD3D11PresenterTitleTiming(
                    presenter, &title_frames, &title_prepare,
                    &title_submit, &title_readback);
                if (title_frames != 0) {
                    jpb_PCLog(
                        "hardware title timing frames=%u prepare=%.3fms "
                        "submit=%.3fms readback=%.3fms total=%.3fms",
                        title_frames,
                        title_prepare * 1000.0 / title_frames,
                        title_submit * 1000.0 / title_frames,
                        title_readback * 1000.0 / title_frames,
                        (title_prepare + title_submit + title_readback) *
                            1000.0 / title_frames);
                    printf(
                        "hardware_title_timing=(frames=%u,"
                        "prepare_avg_ms=%.3f,submit_avg_ms=%.3f,"
                        "readback_avg_ms=%.3f,total_avg_ms=%.3f)\n",
                        title_frames,
                        title_prepare * 1000.0 / title_frames,
                        title_submit * 1000.0 / title_frames,
                        title_readback * 1000.0 / title_frames,
                        (title_prepare + title_submit + title_readback) *
                            1000.0 / title_frames);
                }
            }
            if (runtime.profileFrameCount != 0) {
                jpb_PCLog(
                    "runtime phase timing frames=%u world=%.3fms "
                    "models=%.3fms effects=%.3fms remainder=%.3fms",
                    runtime.profileFrameCount,
                    runtime.profileWorldSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileModelsSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileEffectsSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    (render_seconds - runtime.profileWorldSeconds -
                     runtime.profileModelsSeconds -
                     runtime.profileEffectsSeconds) * 1000.0 /
                        runtime.profileFrameCount);
                printf(
                    "runtime_phase_timing=(frames=%u,world_avg_ms=%.3f,"
                    "models_avg_ms=%.3f,effects_avg_ms=%.3f,"
                    "remainder_avg_ms=%.3f)\n",
                    runtime.profileFrameCount,
                    runtime.profileWorldSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileModelsSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileEffectsSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    (render_seconds - runtime.profileWorldSeconds -
                     runtime.profileModelsSeconds -
                     runtime.profileEffectsSeconds) * 1000.0 /
                        runtime.profileFrameCount);
                printf(
                    "runtime_effect_timing=(frames=%u,screen_poly_avg_ms=%.3f,"
                    "hud_avg_ms=%.3f,hud_replay_avg_ms=%.3f,"
                    "composite_upload_avg_ms=%.3f,"
                    "composite_finish_avg_ms=%.3f)\n",
                    runtime.profileFrameCount,
                    runtime.profileScreenPolySeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileHudSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileHudReplaySeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileCompositeUploadSeconds * 1000.0 /
                        runtime.profileFrameCount,
                    runtime.profileCompositeFinishSeconds * 1000.0 /
                        runtime.profileFrameCount);
                printf(
                    "runtime_phase_max=(frame_ms=%.3f,camera_ms=%.3f,"
                    "scene_ms=%.3f,world_ms=%.3f,models_ms=%.3f,"
                    "effects_ms=%.3f,screen_poly_ms=%.3f,"
                    "hud_ms=%.3f,hud_replay_ms=%.3f,"
                    "composite_upload_ms=%.3f,"
                    "composite_finish_ms=%.3f)\n",
                    runtime.profileMaxFrameSeconds * 1000.0,
                    runtime.profileMaxCameraSeconds * 1000.0,
                    runtime.profileMaxSceneSeconds * 1000.0,
                    runtime.profileMaxWorldSeconds * 1000.0,
                    runtime.profileMaxModelsSeconds * 1000.0,
                    runtime.profileMaxEffectsSeconds * 1000.0,
                    runtime.profileMaxScreenPolySeconds * 1000.0,
                    runtime.profileMaxHudSeconds * 1000.0,
                    runtime.profileMaxHudReplaySeconds * 1000.0,
                    runtime.profileMaxCompositeUploadSeconds * 1000.0,
                    runtime.profileMaxCompositeFinishSeconds * 1000.0);
                printf(
                    "runtime_scene_phase_max=(setup_ms=%.3f,"
                    "animations_ms=%.3f,overlay_ms=%.3f,sabre_ms=%.3f,"
                    "player_ms=%.3f,powerups_ms=%.3f,sprites_ms=%.3f,"
                    "enemies_ms=%.3f,backdrop_ms=%.3f,physics_ms=%.3f,"
                    "owner_ms=%.3f)\n",
                    runtime.profileMaxSceneSetupSeconds * 1000.0,
                    runtime.profileMaxSceneAnimationsSeconds * 1000.0,
                    runtime.profileMaxSceneOverlaySeconds * 1000.0,
                    runtime.profileMaxSceneSabreSeconds * 1000.0,
                    runtime.profileMaxScenePlayerSeconds * 1000.0,
                    runtime.profileMaxScenePowerupsSeconds * 1000.0,
                    runtime.profileMaxSceneSpritesSeconds * 1000.0,
                    runtime.profileMaxSceneEnemiesSeconds * 1000.0,
                    runtime.profileMaxSceneBackdropSeconds * 1000.0,
                    runtime.profileMaxScenePhysicsSeconds * 1000.0,
                    runtime.profileMaxSceneLevelOwnerSeconds * 1000.0);
                if (input.profileRuntime) {
                    JPBEnemyFrameProfile enemy_profile;
                    JPBAnimForceProfile anim_profile;
                    JPBPlayerFrameProfile player_profile;

                    jpb_EnemyGetFrameProfile(&enemy_profile);
                    jpb_AnimGetForceProfile(&anim_profile);
                    jpb_PlayerGetFrameProfile(&player_profile);
                    printf(
                        "runtime_player_frame_max=(total_ms=%.3f,"
                        "collisions_ms=%.3f,global_ms=%.3f,"
                        "triggers_ms=%.3f,life_ms=%.3f,debug_ms=%.3f,"
                        "input_ms=%.3f,damage_ms=%.3f,pause_ms=%.3f,"
                        "control_ms=%.3f,active=%u,"
                        "control_owner=%d/%d)\n",
                        player_profile.maxTotalSeconds * 1000.0,
                        player_profile.maxCollisionsSeconds * 1000.0,
                        player_profile.maxGlobalBitsSeconds * 1000.0,
                        player_profile.maxMapTriggersSeconds * 1000.0,
                        player_profile.maxLifeTileSeconds * 1000.0,
                        player_profile.maxDebugSeconds * 1000.0,
                        player_profile.maxInputSeconds * 1000.0,
                        player_profile.maxDamageTrackerSeconds * 1000.0,
                        player_profile.maxPauseSeconds * 1000.0,
                        player_profile.maxControlSeconds * 1000.0,
                        (unsigned)player_profile.maxActivePlayers,
                        (int)player_profile.maxControlPlayerIndex,
                        (int)player_profile.maxControlPlayerId);
                    printf(
                        "runtime_enemy_frame_max=(total_ms=%.3f,"
                        "radar_ms=%.3f,prepare_ms=%.3f,"
                        "check_ms=%.3f,ref_ms=%.3f,"
                        "kungfu_start_ms=%.3f,kungfu_do_ms=%.3f,"
                        "loop_ms=%.3f,pre_ms=%.3f,parse_ms=%.3f,"
                        "post_ms=%.3f,range_ms=%.3f,"
                        "processed=%u/%u,single_parse_ms=%.3f,"
                        "single_parse_enemy=%d,single_parse_ai=%d,"
                        "single_opcode_ms=%.3f,single_opcode_enemy=%d,"
                        "single_opcode_ai=%d,single_opcode_node=%d,"
                        "single_opcode=%03x,instructions=%u/%u)\n",
                        enemy_profile.maxTotalSeconds * 1000.0,
                        enemy_profile.maxRadarSeconds * 1000.0,
                        enemy_profile.maxPrepareSeconds * 1000.0,
                        enemy_profile.maxCheckNewSeconds * 1000.0,
                        enemy_profile.maxReferenceSeconds * 1000.0,
                        enemy_profile.maxKungfuStartSeconds * 1000.0,
                        enemy_profile.maxKungfuDoSeconds * 1000.0,
                        enemy_profile.maxLoopSeconds * 1000.0,
                        enemy_profile.maxPreFrameSeconds * 1000.0,
                        enemy_profile.maxParseSeconds * 1000.0,
                        enemy_profile.maxPostFrameSeconds * 1000.0,
                        enemy_profile.maxRangeSeconds * 1000.0,
                        (unsigned)enemy_profile.lastProcessedEnemies,
                        (unsigned)enemy_profile.maxProcessedEnemies,
                        enemy_profile.maxSingleParseSeconds * 1000.0,
                        (int)enemy_profile.maxParseEnemyId,
                        (int)enemy_profile.maxParseAi,
                        enemy_profile.maxSingleOpcodeSeconds * 1000.0,
                        (int)enemy_profile.maxOpcodeEnemyId,
                        (int)enemy_profile.maxOpcodeAi,
                        (int)enemy_profile.maxOpcodeNode,
                        (unsigned)enemy_profile.maxOpcode,
                        (unsigned)enemy_profile.lastParseInstructions,
                        (unsigned)enemy_profile.maxParseInstructions);
                    printf(
                        "runtime_anim_force_max=(total_ms=%.3f,"
                        "recovery_ms=%.3f,activate_ms=%.3f,"
                        "motion_ms=%.3f,sound_ms=%.3f,tween_ms=%.3f,"
                        "decode_ms=%.3f,object=%u,motion_seq=%u)\n",
                        anim_profile.maxTotalSeconds * 1000.0,
                        anim_profile.maxRecoverySeconds * 1000.0,
                        anim_profile.maxActivateSeconds * 1000.0,
                        anim_profile.maxActivateMotionSeconds * 1000.0,
                        anim_profile.maxActivateSoundSeconds * 1000.0,
                        anim_profile.maxActivateTweenSeconds * 1000.0,
                        anim_profile.maxDecodeStepSeconds * 1000.0,
                        (unsigned)anim_profile.maxObjectId,
                        (unsigned)anim_profile.maxMotionSeq);
                }
            }
            if (result == JPB_GAME_RUNTIME_OK && !title_active &&
                runtime.levelRenderMesh != NULL) {
                hardware_world_depth_valid =
                    jpb_PCD3D11PresenterFinalWorldCoverage(
                        presenter, &hardware_world_depth_pixels);
                if (!hardware_world_depth_valid) {
                    result = JPB_GAME_RUNTIME_RENDER_FAILED;
                } else {
                    printf(
                        "hardware_final_frame=(world_depth_pixels=%zu,"
                        "world_textures=%zu/%u,player_pixels=%zu,"
                        "player_triangles=%zu)\n",
                        hardware_world_depth_pixels,
                        runtime.worldLoadedTextures,
                        (unsigned)runtime.worldDeclaredTextures,
                        runtime.playerRenderedPixels,
                        runtime.playerRenderedTriangles);
                }
            }
            if (result == JPB_GAME_RUNTIME_OK &&
                output_path != NULL && !title_active &&
                runtime.levelRenderMesh != NULL &&
                !jpb_PCD3D11PresenterReadbackGameplay(
                    presenter, &framebuffer)) {
                result = JPB_GAME_RUNTIME_RENDER_FAILED;
            }
            if (review_menu >= 0) {
                size_t draw_index;
                for (draw_index = 0; draw_index < runtime.textDrawCount; ++draw_index) {
                    const JPBGameRuntimeTextDraw *draw = &runtime.textDraws[draw_index];
                    printf("review_text=(index=%zu,x=%d,y=%d,color=%08x,clip=%d:%d/%d/%d/%d,pixels=%zu)\n",
                        draw_index, draw->x, draw->y, (unsigned)draw->color,
                        draw->clipEnabled, draw->clipLeft, draw->clipTop,
                        draw->clipRight, draw->clipBottom, draw->compositePixels);
                }
            }
            presentation_error =
                jpb_PCD3D11PresenterLastError(presenter);
            jpb_GameRuntimeSetLevelRenderHook(&runtime, NULL, NULL);
            jpb_GameRuntimeSetModelRenderHooks(
                &runtime, NULL, NULL, NULL, NULL);
            jpb_GameRuntimeSetScreenPolyRenderHooks(
                &runtime, NULL, NULL, NULL, NULL);
            jpb_GameRuntimeSetTitleScreenDrawRenderHook(
                &runtime, NULL, NULL);
            jpb_GameRuntimeSetGameplayCompositeHook(
                &runtime, NULL, NULL);
            if (frame_timer != NULL) {
                CloseHandle(frame_timer);
                frame_timer = NULL;
            }
            jpb_PCD3D11PresenterDestroy(presenter);
        }
        if (input.exclusiveFullscreenActive) {
            (void)ChangeDisplaySettingsA(NULL, 0);
            input.exclusiveFullscreenActive = 0;
        }
        if (IsWindow(window)) {
            DestroyWindow(window);
        }
    }
    if (overlay_mode_override >= 0) {
        OptionStruct.overlayMode = (uint8_t)overlay_mode_override;
        defaultOptionStruct.overlayMode = (uint8_t)overlay_mode_override;
    }

    if (result != JPB_GAME_RUNTIME_OK) {
        fprintf(
            stderr,
            "game runtime frame failed: status=%d frames=%d stage=%s detail=%s\n",
            result,
            frame_count,
            jpb_GameRuntimeLastFailureStage(),
            jpb_GameRuntimeLastFailureDetail());
    }

    if (result == JPB_GAME_RUNTIME_OK && output_path != NULL &&
        !pc_write_ppm(output_path, &framebuffer)) {
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePresentationHandoff &&
        (!presentation_hardware || title_active ||
         gameplay_handoff_count != 1 ||
         presentation_frame_count != (unsigned)frame_count ||
         !input.gameplayRumbleEnabled ||
         input.nonGameplayRumbleSuppressed == 0 ||
         runtime.loadScreenPresentCount == 0 ||
         runtime.loadScreenPresentCount !=
             load_screen_presentation.presented ||
         load_screen_presentation.failures != 0 ||
         input.movieRequestCount !=
             pc_expected_handoff_movies() ||
         input.movieResolvedCount !=
             pc_expected_handoff_movies() ||
         input.movieLaunchCount !=
             pc_expected_handoff_movies() ||
         input.movieStartFailureCount != 0)) {
        fprintf(
            stderr,
            "interactive presentation handoff validation failed "
            "(hardware=%d title=%d handoffs=%u presents=%u/%d "
            "hidden=%d rumble=%d/%u loads=%zu/%u/%u "
            "movies=%u/%u/%u failures=%u)\n",
            presentation_hardware,
            title_active,
            gameplay_handoff_count,
            presentation_frame_count,
            frame_count,
            input.hiddenWindow,
            input.gameplayRumbleEnabled,
            input.nonGameplayRumbleSuppressed,
            runtime.loadScreenPresentCount,
            load_screen_presentation.presented,
            load_screen_presentation.failures,
            input.movieRequestCount,
            input.movieResolvedCount,
            input.movieLaunchCount,
            input.movieStartFailureCount);
        jpb_PCLog(
            "presentation handoff validation failed hardware=%d "
            "title=%d handoffs=%u presents=%u/%d hidden=%d "
            "rumble=%d/%u loads=%zu/%u/%u "
            "movies=%u/%u/%u failures=%u",
            presentation_hardware,
            title_active,
            gameplay_handoff_count,
            presentation_frame_count,
            frame_count,
            input.hiddenWindow,
            input.gameplayRumbleEnabled,
            input.nonGameplayRumbleSuppressed,
            runtime.loadScreenPresentCount,
            load_screen_presentation.presented,
            load_screen_presentation.failures,
            input.movieRequestCount,
            input.movieResolvedCount,
            input.movieLaunchCount,
            input.movieStartFailureCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    jpb_PCAudioGetStats(audio, &audio_stats);
    if (result == JPB_GAME_RUNTIME_OK && input.validateAudioHandoff &&
        (title_active || gameplay_handoff_count != 1 || audio == NULL ||
         audio_generation_count != 2 ||
         audio_stats.musicRequested == 0 ||
         audio_stats.musicResolved == 0 ||
         ((int)(uint8_t)GameStruct.CurrentLevel == 1 &&
          (audio_stats.movieGateBegins == 0 ||
           audio_stats.movieGateEnds == 0 ||
           audio_stats.musicDeferred == 0 ||
           audio_stats.musicDeferredReleased == 0)))) {
        fprintf(
            stderr,
            "interactive audio handoff validation failed "
            "(title=%d handoffs=%u active=%d generations=%u output=%d "
            "music=%u/%u/%u deferred=%u/%u gate=%u/%u)\n",
            title_active,
            gameplay_handoff_count,
            audio != NULL,
            audio_generation_count,
            audio_output_enabled,
            audio_stats.musicRequested,
            audio_stats.musicResolved,
            audio_stats.musicStarted,
            audio_stats.musicDeferred,
            audio_stats.musicDeferredReleased,
            audio_stats.movieGateBegins,
            audio_stats.movieGateEnds);
        jpb_PCLog(
            "audio handoff validation failed title=%d handoffs=%u "
            "active=%d generations=%u output=%d music=%u/%u/%u "
            "deferred=%u/%u gate=%u/%u",
            title_active,
            gameplay_handoff_count,
            audio != NULL,
            audio_generation_count,
            audio_output_enabled,
            audio_stats.musicRequested,
            audio_stats.musicResolved,
            audio_stats.musicStarted,
            audio_stats.musicDeferred,
            audio_stats.musicDeferredReleased,
            audio_stats.movieGateBegins,
            audio_stats.movieGateEnds);
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        validate_player_two_sound != NULL) {
        DWORD sound_attributes;

        player_two_audio_validated =
            GameStruct.NumPlayers == 2 && audio != NULL &&
            jpb_PCAudioResolveSound(
                audio,
                2,
                validate_player_two_sound,
                validated_player_two_sound_path,
                sizeof(validated_player_two_sound_path));
        sound_attributes = player_two_audio_validated
            ? GetFileAttributesA(validated_player_two_sound_path)
            : INVALID_FILE_ATTRIBUTES;
        if (!player_two_audio_validated ||
            sound_attributes == INVALID_FILE_ATTRIBUTES ||
            (sound_attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            fprintf(
                stderr,
                "player-two audio validation failed "
                "(players=%d sound=%s path=%s)\n",
                (int)GameStruct.NumPlayers,
                validate_player_two_sound,
                validated_player_two_sound_path[0] != '\0'
                    ? validated_player_two_sound_path
                    : "<unresolved>");
            jpb_PCLog(
                "player-two audio validation failed players=%d "
                "sound=%s path=%s",
                (int)GameStruct.NumPlayers,
                validate_player_two_sound,
                validated_player_two_sound_path[0] != '\0'
                    ? validated_player_two_sound_path
                    : "<unresolved>");
            result = JPB_GAME_RUNTIME_LOAD_FAILED;
        } else {
            jpb_PCLog(
                "player-two audio validation complete sound=%s path=%s",
                validate_player_two_sound,
                validated_player_two_sound_path);
        }
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePersistenceHandoff &&
        (!input.noValidGameSave || input.gameSaveWriteCount != 0 ||
         !pc_validate_persistence_round_trip(&input))) {
        fprintf(
            stderr,
            "interactive persistence handoff validation failed "
            "(enabled=%d no_game=%d game_writes=%u path=%s)\n",
            input.persistenceEnabled,
            input.noValidGameSave,
            input.gameSaveWriteCount,
            input.optionsPath);
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK && input.validateNeutralHandoff &&
        (runtime.controlObservedPressedBits[0] != 0 ||
         runtime.controlObservedHeldBits[0] != 0 ||
         (runtime.secondPlayerState != NULL &&
          (runtime.controlObservedPressedBits[1] != 0 ||
           runtime.controlObservedHeldBits[1] != 0)))) {
        fprintf(
            stderr,
            "menu input crossed the gameplay handoff "
            "(p1=%08x/%08x p2=%08x/%08x guard=%02x)\n",
            (unsigned)runtime.controlObservedPressedBits[0],
            (unsigned)runtime.controlObservedHeldBits[0],
            (unsigned)runtime.controlObservedPressedBits[1],
            (unsigned)runtime.controlObservedHeldBits[1],
            (unsigned)input.gameplayHandoffReleaseMask);
        jpb_PCLog(
            "neutral handoff validation failed p1=%08x/%08x "
            "p2=%08x/%08x guard=%02x",
            (unsigned)runtime.controlObservedPressedBits[0],
            (unsigned)runtime.controlObservedHeldBits[0],
            (unsigned)runtime.controlObservedPressedBits[1],
            (unsigned)runtime.controlObservedHeldBits[1],
            (unsigned)input.gameplayHandoffReleaseMask);
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    if (title_active) {
        unsigned title_menu = menuVars.menuMode[
            menuVars.menuModeSP & 7u];

        if (result == JPB_GAME_RUNTIME_OK &&
            title_character_select &&
            (!input.headless ||
             runtime.screenDrawCount <
                 (title_menu == 0x1a
                      ? 2u
                      : (title_character_select == 2
                           ? (title_character_select_completed
                                  ? 26u : 22u)
                           : (title_character_select_completed
                                  ? 21u : 15u))) ||
             runtime.screenDrawDroppedCount != 0 ||
             runtime.screenDrawCompositePixelCount == 0 ||
                 runtime.textDrawCount <
                     (title_menu == 0x1a
                          ? 0u
                          : (title_character_select == 2
                               ? (title_character_select_completed
                                      ? 12u : 8u)
                               : (title_character_select_completed
                                      ? 6u : 4u))))) {
            fprintf(
                stderr,
                "headless character-select presentation did not composite "
                "the recovered menu owner "
                "(screen=%zu/%zu/%zu text=%zu)\n",
                runtime.screenDrawCount,
                runtime.screenDrawDroppedCount,
                runtime.screenDrawCompositePixelCount,
                runtime.textDrawCount);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            input.validateTitleAudio &&
            (!input.headless ||
             title_menu != 0x10 ||
             OptionStruct.Music != 0 ||
             runtime.textDrawCount < 5 ||
             runtime.textDrawDroppedCount != 0)) {
            fprintf(
                stderr,
                "headless title audio-menu validation did not enter "
                "the variable-backed menu and toggle Music "
                "(mode=%u music=%u text=%zu/%zu)\n",
                title_menu,
                (unsigned)OptionStruct.Music,
                runtime.textDrawCount,
                runtime.textDrawDroppedCount);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            input.validateTitleMovie &&
            input.moviePlayback != NULL &&
            input.movieAudioByteCount == 0) {
            DWORD waited_ms = 0;

            while (input.movieAudioByteCount == 0 &&
                   input.moviePlayback->decoder != NULL &&
                   THEORAPLAY_isDecoding(
                       input.moviePlayback->decoder) &&
                   waited_ms < 2000) {
                Sleep(10);
                waited_ms += 10;
                (void)pc_movie_pump_audio(
                    input.moviePlayback,
                    GetTickCount() -
                        input.moviePlayback->playbackStartTicks);
                pc_movie_sync_input_counts(&input);
            }
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            input.validateTitleMovie &&
            (input.movieRequestCount != 1 ||
             input.movieResolvedCount != 1 ||
             input.movieLaunchCount != 1 ||
             input.movieDecodeCount == 0 ||
             input.moviePresentCount == 0 ||
             input.movieAudioByteCount == 0 ||
             input.movieAudioSampleCount == 0 ||
             input.movieStartFailureCount != 0 ||
             input.movieLastIndex != input.validateTitleMovieIndex ||
             input.movieLastPath[0] == '\0')) {
            fprintf(
                stderr,
                "headless title movie validation did not decode "
                "the requested FMV in-window (requested=%u calls=%u "
                "resolved=%u started=%u decoded=%u presented=%u "
                "audio_bytes=%u audio_samples=%u failures=%u "
                "last=%u path=%s error=%s)\n",
                input.validateTitleMovieIndex,
                input.movieRequestCount,
                input.movieResolvedCount,
                input.movieLaunchCount,
                input.movieDecodeCount,
                input.moviePresentCount,
                input.movieAudioByteCount,
                input.movieAudioSampleCount,
                input.movieStartFailureCount,
                input.movieLastIndex,
                input.movieLastPath[0] != '\0'
                    ? input.movieLastPath
                    : "none",
                input.movieLastError[0] != '\0'
                    ? input.movieLastError
                    : "none");
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        printf(
            "menu_state=(active=%d,mode=%u,stack=%u,select=%u,"
            "level=%d,level_box=%d/%u/%u,countdown=%u,open=%u,"
            "preview=%u/fade=%d,selector_offset=%d,"
            "pplayers=%u/%u,subplayers=%u/%u,"
            "current_models=%d/%d/%d/%d,players=%d,models=%d/%d,"
            "framebuffer=%dx%d,scale=%.3f/%.3f,frontRGBoff=%u)\n",
            title_active,
            (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u],
            (unsigned)menuVars.menuModeSP,
            (unsigned)menuVars.mmSelect1[menuVars.menuModeSP & 7u],
            (int)(uint8_t)LevelSelect,
            (int)menuVars.selbox.y,
            (unsigned)(uint16_t)menuVars.selbox.w,
            (unsigned)(uint16_t)menuVars.selbox.h,
            (unsigned)menuVars.selCount,
            (unsigned)menuVars.artload,
            (unsigned)menuVars.artLevel,
            (int)menuVars.artloadPos,
            (int)menuVars.dstSelector,
            (unsigned)menuVars.pplayers[0],
            (unsigned)menuVars.pplayers[1],
            (unsigned)menuVars.subplayers[0],
            (unsigned)menuVars.subplayers[1],
            newMenu_currentModelSelectBaseP1,
            newMenu_currentModelSelectNGPP1,
            newMenu_currentModelSelectBaseP2,
            newMenu_currentModelSelectNGPP2,
            (int)GameStruct.NumPlayers,
            (int)GameStruct.ModelSelect[0],
            (int)GameStruct.ModelSelect[1],
            framebuffer.width,
            framebuffer.height,
            scaleAdjustment,
            scaleAdjustmentMM,
            (unsigned)frontRGBoff);
        printf(
            "versus_state=(requested_players=%d,active=%d,level=%d,"
            "game_mode=%d,runtime_players=%d,models=%d/%d)\n",
            tempPlayersVs,
            (int)GameStruct.versusModeFlag,
            (int)(uint8_t)GameStruct.CurrentLevel,
            (int)GameStruct.gameMode,
            (int)GameStruct.NumPlayers,
            (int)GameStruct.ModelSelect[0],
            (int)GameStruct.ModelSelect[1]);
        printf(
            "frames=%d mode=title title_menu=(%u,music=%u) "
            "running=%d "
            "video=(%u,%u) controls=(%u,%u) language=%u "
            "character=(state=%d,select=%u,players=%d,models=%d/%d,"
            "disconnected=%d/%d,pad=%08x/%08x) "
            "text=%zu/%zu/%zu/%zu/%d/%dx%d "
            "screen=%zu/%zu/%zu menu_textures=%zu\n",
            frame_count,
            title_menu,
            (unsigned)OptionStruct.Music,
            pc_running,
            (unsigned)OptionStruct.WindowMode,
            (unsigned)OptionStruct.ResolutionChanged,
            (unsigned)OptionStruct.ControllerConfig[0],
            (unsigned)OptionStruct.ControllerConfig[1],
            (unsigned)OptionStruct.Language,
            newMenu_state,
            (unsigned)newMenu_select,
            (int)GameStruct.NumPlayers,
            (int)GameStruct.ModelSelect[0],
            (int)GameStruct.ModelSelect[1],
            (int)p1Disconnected,
            (int)p2Disconnected,
            (unsigned)menuVars.pad[0],
            (unsigned)menuVars.pad[1],
            runtime.textDrawCount,
            runtime.textTrueTypeDrawCount,
            runtime.textFailedDrawCount,
            runtime.textDrawCompositePixelCount,
            runtime.maximumTextPointSize,
            runtime.maximumTextMeasuredWidth,
            runtime.maximumTextMeasuredHeight,
            runtime.screenDrawCount,
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            menu_texture_cache != NULL
                ? menu_texture_cache->count
                : 0);
        printf(
            "movie_state=(requests=%u,resolved=%u,launched=%u,"
            "decoded=%u,presented=%u,audio_bytes=%u,"
            "audio_samples=%u,audio_chunks=%u,audio_queued=%u/%u,"
            "audio_prebuffer=%u,"
            "audio_output=%d,skips=%u,failures=%u,last=%u,flags=%d,"
            "path=%s,error=%s)\n",
            input.movieRequestCount,
            input.movieResolvedCount,
            input.movieLaunchCount,
            input.movieDecodeCount,
            input.moviePresentCount,
            input.movieAudioByteCount,
            input.movieAudioSampleCount,
            input.movieAudioChunkCount,
            input.movieAudioQueuedByteCount,
            input.movieAudioQueuedChunkCount,
            input.movieAudioPrebufferByteCount,
            input.movieAudioOutputEnabled,
            input.movieSkipCount,
            input.movieStartFailureCount,
            input.movieLastIndex,
            input.movieLastFlags,
            input.movieLastPath[0] != '\0'
                ? input.movieLastPath
                : "none",
            input.movieLastError[0] != '\0'
                ? input.movieLastError
                : "none");
        pc_print_screen_draw_trace(&runtime);
        pc_print_screen_poly_trace(&runtime);
        pc_print_text_draw_trace(&runtime);
        pc_print_psx_texture_draw_trace(&runtime);
        goto cleanup;
    }
    pc_collect_player_saber_diagnostics(
        &runtime, runtime.player, &saber_diagnostics);
    if (runtime.secondPlayerState != NULL) {
        pc_collect_player_saber_diagnostics(
            &runtime,
            runtime.inactivePlayer,
            &second_saber_diagnostics);
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePlayerSaber &&
        ((!input.headless && !input.hiddenWindow) ||
         runtime.glowDrawDroppedCount != 0 ||
         !pc_validate_player_saber(&saber_diagnostics))) {
        fprintf(
            stderr,
            "%s character-owned saber validation failed "
            "(model=%d expected=%d color=%08x outer=%zu trail=%zu "
            "core=%zu attached=%zu unmatched=%zu "
            "width=%d..%d length=%.1f..%.1f dropped=%zu)\n",
            input.headless ? "headless" : "hidden-window",
            saber_diagnostics.playerModel,
            saber_diagnostics.expectsSaber,
            (unsigned)saber_diagnostics.outerColor,
            saber_diagnostics.outerDrawCount,
            saber_diagnostics.trailDrawCount,
            saber_diagnostics.matchedCoreDrawCount,
            saber_diagnostics.matchedAttachmentDrawCount,
            saber_diagnostics.unmatchedAttachmentDrawCount,
            saber_diagnostics.minimumOuterWidth,
            saber_diagnostics.maximumOuterWidth,
            saber_diagnostics.minimumBladeLength,
            saber_diagnostics.maximumBladeLength,
            runtime.glowDrawDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePlayerSaber &&
        (input.headless || input.hiddenWindow) &&
        runtime.secondPlayerState != NULL &&
        (runtime.glowDrawDroppedCount != 0 ||
         !pc_validate_player_saber(&second_saber_diagnostics))) {
        fprintf(
            stderr,
            "%s second-player character-owned saber validation failed "
            "(model=%d expected=%d color=%08x outer=%zu trail=%zu "
            "core=%zu attached=%zu unmatched=%zu "
            "width=%d..%d length=%.1f..%.1f dropped=%zu)\n",
            input.headless ? "headless" : "hidden-window",
            second_saber_diagnostics.playerModel,
            second_saber_diagnostics.expectsSaber,
            (unsigned)second_saber_diagnostics.outerColor,
            second_saber_diagnostics.outerDrawCount,
            second_saber_diagnostics.trailDrawCount,
            second_saber_diagnostics.matchedCoreDrawCount,
            second_saber_diagnostics.matchedAttachmentDrawCount,
            second_saber_diagnostics.unmatchedAttachmentDrawCount,
            second_saber_diagnostics.minimumOuterWidth,
            second_saber_diagnostics.maximumOuterWidth,
            second_saber_diagnostics.minimumBladeLength,
            second_saber_diagnostics.maximumBladeLength,
            runtime.glowDrawDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePlayerSaber &&
        (input.headless || input.hiddenWindow) &&
        saber_action_diagnostics.actionFrames != 0 &&
        saber_action_diagnostics.invalidActionFrames != 0) {
        fprintf(
            stderr,
            "%s action-window saber validation failed "
            "(model=%d expected=%d frames=%zu valid=%zu invalid=%zu "
            "attached=%zu trails=%zu width=%d..%d length=%.1f..%.1f)\n",
            input.headless ? "headless" : "hidden-window",
            saber_action_diagnostics.playerModel,
            saber_action_diagnostics.expectsSaber,
            saber_action_diagnostics.actionFrames,
            saber_action_diagnostics.validActionFrames,
            saber_action_diagnostics.invalidActionFrames,
            saber_action_diagnostics.attachedBladeDrawCount,
            saber_action_diagnostics.trailDrawCount,
            saber_action_diagnostics.minimumOuterWidth,
            saber_action_diagnostics.maximumOuterWidth,
            saber_action_diagnostics.minimumBladeLength,
            saber_action_diagnostics.maximumBladeLength);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePlayerSaber &&
        (input.headless || input.hiddenWindow) &&
        runtime.secondPlayerState != NULL &&
        second_saber_action_diagnostics.actionFrames != 0 &&
        second_saber_action_diagnostics.invalidActionFrames != 0) {
        fprintf(
            stderr,
            "%s second-player action-window saber validation failed "
            "(model=%d expected=%d frames=%zu valid=%zu invalid=%zu "
            "attached=%zu trails=%zu width=%d..%d length=%.1f..%.1f)\n",
            input.headless ? "headless" : "hidden-window",
            second_saber_action_diagnostics.playerModel,
            second_saber_action_diagnostics.expectsSaber,
            second_saber_action_diagnostics.actionFrames,
            second_saber_action_diagnostics.validActionFrames,
            second_saber_action_diagnostics.invalidActionFrames,
            second_saber_action_diagnostics.attachedBladeDrawCount,
            second_saber_action_diagnostics.trailDrawCount,
            second_saber_action_diagnostics.minimumOuterWidth,
            second_saber_action_diagnostics.maximumOuterWidth,
            second_saber_action_diagnostics.minimumBladeLength,
            second_saber_action_diagnostics.maximumBladeLength);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePlayerProjectile &&
        (!input.headless ||
         runtime.playerProjectileLaunchCount[0] == 0 ||
         runtime.lastPlayerProjectileType[0] < 0 ||
         runtime.lastPlayerProjectileType[0] >=
             JPB_PROJECTILE_GLOBAL_CAPACITY ||
         (runtime.lastPlayerProjectileStart[0].vx ==
              runtime.lastPlayerProjectileTarget[0].vx &&
          runtime.lastPlayerProjectileStart[0].vy ==
              runtime.lastPlayerProjectileTarget[0].vy &&
          runtime.lastPlayerProjectileStart[0].vz ==
              runtime.lastPlayerProjectileTarget[0].vz))) {
        fprintf(
            stderr,
            "headless character-owned projectile validation failed "
            "(model=%d launches=%zu type=%d flags=%08x "
            "start=%d,%d,%d target=%d,%d,%d)\n",
            (int)runtime.player->playerID,
            runtime.playerProjectileLaunchCount[0],
            (int)runtime.lastPlayerProjectileType[0],
            (unsigned)runtime.lastPlayerProjectileFlags[0],
            runtime.lastPlayerProjectileStart[0].vx,
            runtime.lastPlayerProjectileStart[0].vy,
            runtime.lastPlayerProjectileStart[0].vz,
            runtime.lastPlayerProjectileTarget[0].vx,
            runtime.lastPlayerProjectileTarget[0].vy,
            runtime.lastPlayerProjectileTarget[0].vz);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK && input.headless &&
        quickload_level == NULL &&
        stats.triangles > 0 &&
        (stats.pixels == 0 ||
         runtime.worldRenderedPixels == 0 ||
         (runtime.collisionReady &&
          runtime.authoredCameraFrameCount == 0 &&
          !(GameStruct.versusModeFlag != 0 &&
            GameStruct.NumPlayers == 2)) ||
         /* FED is the material/effect reference fixture. Other shipped maps
          * legitimately have no transparent or loose-texture pass, so keep
          * those map-specific assertions from rejecting an otherwise filled
          * and camera-visible gameplay frame. */
         ((uint8_t)GameStruct.CurrentLevel == 0 &&
          (stats.levelTransparentTriangles == 0 ||
           /* The multi-class overlap faces no visible transparent pixels;
            * the ordinary FED smoke retains that material assertion. */
           (!input.validateMultiEnemy &&
            stats.levelTransparentPixels == 0) ||
           runtime.worldLoadedTextures == 0 ||
           (!input.validateCombat &&
            !input.validateMultiEnemy &&
            bmd_path != NULL &&
            (runtime.glowDrawCount < 2 ||
             runtime.glowDrawDroppedCount != 0 ||
             runtime.screenPolyDrawCount <
                 runtime.glowDrawCount * 6 ||
             runtime.screenPolyDroppedCount != 0 ||
             runtime.screenPolyCompositePixelCount == 0)))))) {
        fprintf(
            stderr,
            "headless validation did not produce a textured, filled world "
            "through the selected camera "
            "(level=%u pixels=%zu transparent=%zu world=%zu "
            "textures=%zu glow=%zu/%zu screen_poly=%zu/%zu/%zu "
            "camera=%u)\n",
            (unsigned)(uint8_t)GameStruct.CurrentLevel,
            stats.pixels,
            stats.levelTransparentPixels,
            runtime.worldRenderedPixels,
            runtime.worldLoadedTextures,
            runtime.glowDrawCount,
            runtime.glowDrawDroppedCount,
            runtime.screenPolyDrawCount,
            runtime.screenPolyDroppedCount,
            runtime.screenPolyCompositePixelCount,
            (unsigned)runtime.authoredCameraFrameCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK && input.headless &&
        GameStruct.NumPlayers == 2 &&
        !input.validateHudArena &&
        !input.validateHudArena1080 &&
        (!jpb_GameRuntimeSecondPlayerReady(&runtime) ||
         jpb_GameRuntimeSecondPlayerRenderedTriangles(&runtime) == 0 ||
         jpb_GameRuntimeSecondPlayerRenderedPixels(&runtime) == 0)) {
        fputs(
            "headless two-player validation did not pose and render "
            "the second selected character\n",
            stderr);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.observedGameplayPlayerBits[0] != 0) {
        uint32_t observed_attack_bits =
            input.observedGameplayPlayerBits[0] &
            (JPB_PAD_COMBO_NORTH |
             JPB_PAD_COMBO_SOUTH |
             JPB_PAD_COMBO_WEST);
        uint8_t controller_config = OptionStruct.ControllerConfig[0];
        uint32_t force_modifier =
            controller_config < 5
                ? (uint32_t)gaButtonMap[controller_config][4]
                : JPB_PAD_LEFT_TRIGGER;
        int expected_attack_motion =
            pc_player_authored_attack_motion(
                runtime.player, observed_attack_bits);
        int expected_running_attack_motion =
            pc_player_running_attack_motion(
                observed_attack_bits);
        JPBEnemyVehicleDiagnostics vehicle_diagnostics = {0};
        int observed_vehicle_attach;

        jpb_EnemyGetVehicleDiagnostics(&vehicle_diagnostics);
        observed_vehicle_attach =
            vehicle_diagnostics.stapAttachSuccessCount != 0;
        int observed_locomotion =
            runtime.authoredLocomotionMotionFrameCount != 0 ||
            observed_vehicle_attach ||
            jump_airborne_frames != 0;
        /* The authored frame is posed/rendered before player control selects
         * the next frame. Attack-to-idle after rendering is not a pose loss. */
        int authored_state_invalid =
            !runtime.authoredMotionReady ||
            !runtime.authoredFrameReady ||
            (bmd_path != NULL &&
             (!runtime.authoredPoseReady ||
               runtime.actorModel.pRootNode == NULL ||
               runtime.playerRenderedTriangles == 0));

        if (authored_state_invalid) {
            fputs(
                "headless authored-action validation did not pose the actor\n",
                stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            (input.observedGameplayPlayerBits[0] &
             (JPB_PAD_UP | JPB_PAD_LEFT |
              JPB_PAD_DOWN | JPB_PAD_RIGHT)) != 0 &&
            !observed_locomotion &&
            runtime.physics->pos.vx == initial_position.vx &&
            runtime.physics->pos.vz == initial_position.vz) {
            fputs(
                "headless authored-motion validation did not move the actor\n",
                stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            observed_attack_bits != 0 &&
            /* A long user-driven session can finish with an automatic block
             * or hit reaction after a valid attack. Retain witnessed attack
             * frames instead of requiring that attack to be the final state. */
            !(session_review_prefix != NULL && session_attack_frames != 0) &&
            /* Classic uses LB (logical block) as its Force modifier while
             * Modern uses LT. A fixed LT exclusion misclassified valid
             * Classic Force motions as failed ordinary attacks. */
            (input.observedGameplayPlayerBits[0] & force_modifier) == 0 &&
            ((runtime.authoredRunningAttackFrameCount != 0 &&
              (expected_running_attack_motion < 0 ||
               runtime.lastAuthoredRunningAttackMotion !=
                   expected_running_attack_motion)) ||
             (runtime.authoredRunningAttackFrameCount == 0 &&
              (runtime.player->maxCombos == 0 ||
               runtime.authoredDamageMotionFrameCount == 0 ||
               ((expected_attack_motion < 0 ||
                 runtime.lastAuthoredDamageMotion !=
                     expected_attack_motion) &&
                !pc_player_is_authored_combo_motion(
                    runtime.player,
                    runtime.lastAuthoredDamageMotion,
                    observed_attack_bits)))))) {
            fprintf(
                stderr,
                "headless authored-attack validation failed: "
                "bits=%08x expected_motion=%d observed_motion=%d "
                "running_motion=%d running_frames=%u "
                "damage_frames=%u hot_frames=%u\n",
                (unsigned)observed_attack_bits,
                expected_attack_motion,
                (int)runtime.lastAuthoredDamageMotion,
                (int)runtime.lastAuthoredRunningAttackMotion,
                (unsigned)runtime.authoredRunningAttackFrameCount,
                (unsigned)runtime.authoredDamageMotionFrameCount,
                (unsigned)runtime.authoredHotFrameCount);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            (input.validateCombat ||
             (input.headless && runtime.combatHitCount != 0)) &&
            (!input.headless ||
             enemy_cad_path == NULL ||
             (input.observedGameplayPlayerBits[0] &
              JPB_PAD_COMBO_NORTH) == 0 ||
             runtime.combatHitCount == 0 ||
            runtime.enemyDamageProcessedCount == 0)) {
            fputs(
                "headless authored-combat validation did not process "
                "enemy damage pipeline\n",
                stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
        if (result == JPB_GAME_RUNTIME_OK &&
            input.validateJump &&
            (((input.observedGameplayPlayerBits[0] & JPB_PAD_JUMP) == 0) ||
             runtime.player->pSettings.JumpVel != 0x7a ||
             runtime.player->pSettings.RunningJumpVel != 0x73 ||
             runtime.player->pSettings.dblJumpVel != 0x73 ||
             runtime.player->pSettings.JumpAngle != 0x2f9 ||
             runtime.player->pSettings.RunningJumpAngle != 0x341 ||
             runtime.player->pSettings.dblJumpAngle != 0x35a ||
             runtime.player->pSettings.bkJumpAngle != 0x555 ||
             runtime.player->pSettings.gravity != UINT16_C(0xe314) ||
             runtime.player->pSettings.dblgravity != 0 ||
             runtime.player->pSettings.minClosingDist != 0x14 ||
             jump_airborne_frames == 0 ||
             runtime.physics->pos.vy <= initial_position.vy)) {
            fputs(
                "headless authored-jump validation did not launch "
                "the actor with the recovered Jedi settings\n",
                stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.headless && enemy_cad_path != NULL &&
        quickload_level == NULL &&
        validate_enemy_class_placement < 0) {
        int enemy_state_invalid =
            runtime.enemy == NULL ||
            runtime.enemyPlayer == NULL ||
            runtime.enemy->pPlayer != runtime.enemyPlayer ||
            (!input.validateCombat &&
             !pc_enemy_is_active(runtime.enemy)) ||
            runtime.enemy->pPlace == NULL ||
            runtime.enemy->pPlace->status != 1 ||
            runtime.enemy->pPlace->pLastEnemy ==
                UINT32_MAX ||
            getPtr(
                (int)runtime.enemy->pPlace->pLastEnemy,
                JPB_POINTER_ARRAY_ENEMY) !=
                runtime.enemy ||
            runtime.enemyPlayer->playerID !=
                jpb_GameRuntimeEnemyClassModelId(
                    &runtime,
                    runtime.enemy->pPlace->actorNum) ||
            runtime.enemyMainCallbackFrameCount == 0 ||
            runtime.enemyAuthoredOpcodeFrameCount == 0 ||
            runtime.enemyOpcodeBoundaryFrameCount != 0 ||
            runtime.enemyPlayer->paiMemory == NULL ||
            runtime.enemyAiStorageSize <
                sizeof(aiData) ||
            ai_GetAIHandle(
                runtime.enemy->pPlace->actorNum,
                runtime.enemyAiLevel) !=
                runtime.enemyPlayer->paiMemory ||
            runtime.enemyPlayer->target != runtime.player ||
            !runtime.enemyAuthoredMotionReady ||
            !runtime.enemyAuthoredFrameReady ||
            !runtime.enemyAuthoredPoseReady ||
            runtime.enemyModel.pRootNode == NULL ||
            runtime.enemyRenderedTriangles == 0 ||
            /* The radar gate deliberately enables DebugLevel 3, whose HUD
             * pass may republish the shared scene keyframe pointer after the
             * tracked enemy has already posed and submitted.  Its dedicated
             * assertions cover that presentation pass; exact enemy keyframe
             * ownership remains required by every ordinary enemy run. */
            (!input.validateRadar &&
             !input.validateRadar1080 &&
             !pc_frame_is_authored_pose(
                 runtime.enemyScene->pKeyFrameModel,
                 runtime.enemyAnimation->pCurrentAnimFrame));

        if (enemy_state_invalid) {
            fprintf(
                stderr,
                "headless enemy validation did not own, pose, and submit "
                "the authored enemy (visibility may be world-occluded) "
                "(main=%d authored_ai=%u ai_boundary=%u/0x%03x "
                "kungfu=%d ai=%d ai_size=%zu ai_level=%d "
                "ai_registered=%d actors=%zu/%zu/%zu "
                "owner=%d listed=%d place=%d ptr=%d ids=%d/%d "
                "model=%d/%d target=%d/%d "
                "pose=%d/%d/%d root=%d keyframe=%d submit=%d)\n",
                runtime.enemyMainCallbackFrameCount != 0,
                (unsigned)
                    runtime.enemyAuthoredOpcodeFrameCount,
                (unsigned)
                    runtime.enemyOpcodeBoundaryFrameCount,
                (unsigned)runtime.enemyOpcodeBoundary,
                runtime.enemyKungfuSchedulerFrameCount != 0,
                runtime.enemyPlayer != NULL &&
                    runtime.enemyPlayer->paiMemory != NULL,
                runtime.enemyAiStorageSize,
                (int)runtime.enemyAiLevel,
                runtime.enemyPlayer != NULL &&
                    runtime.enemy != NULL &&
                    runtime.enemy->pPlace != NULL &&
                    ai_GetAIHandle(
                        runtime.enemy->pPlace->actorNum,
                        runtime.enemyAiLevel) ==
                        runtime.enemyPlayer->paiMemory,
                runtime.enemyActorCount,
                runtime.enemyActorPeakCount,
                runtime.enemySpawnCount,
                runtime.enemy != NULL &&
                    runtime.enemy->pPlayer ==
                        runtime.enemyPlayer,
                runtime.enemy != NULL &&
                    pc_enemy_is_active(runtime.enemy),
                runtime.enemy != NULL &&
                    runtime.enemy->pPlace != NULL &&
                    runtime.enemy->pPlace->status == 1,
                runtime.enemy != NULL &&
                    runtime.enemy->pPlace != NULL &&
                    runtime.enemy->pPlace->pLastEnemy !=
                        UINT32_MAX &&
                    getPtr(
                        (int)runtime.enemy->pPlace
                            ->pLastEnemy,
                        JPB_POINTER_ARRAY_ENEMY) ==
                        runtime.enemy,
                runtime.enemy != NULL
                    ? runtime.enemy->enemyID
                    : -1,
                runtime.enemy != NULL
                    ? runtime.enemy->enemyNum
                    : -1,
                runtime.enemyPlayer != NULL
                    ? runtime.enemyPlayer->playerID
                    : -1,
                runtime.enemy != NULL &&
                    runtime.enemy->pPlace != NULL
                    ? jpb_GameRuntimeEnemyClassModelId(
                          &runtime,
                          runtime.enemy->pPlace->actorNum)
                    : -1,
                runtime.enemyPlayer != NULL &&
                    runtime.player->target ==
                        runtime.enemyPlayer,
                runtime.enemyPlayer != NULL &&
                    runtime.enemyPlayer->target ==
                        runtime.player,
                runtime.enemyAuthoredMotionReady,
                runtime.enemyAuthoredFrameReady,
                runtime.enemyAuthoredPoseReady,
                runtime.enemyModel.pRootNode != NULL,
                runtime.enemyScene != NULL &&
                    runtime.enemyAnimation != NULL &&
                    pc_frame_is_authored_pose(
                        runtime.enemyScene->pKeyFrameModel,
                        runtime.enemyAnimation->pCurrentAnimFrame),
                runtime.enemyRenderedTriangles != 0);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateMultiEnemy &&
        (runtime.enemyActorCount < 2 ||
         runtime.enemyActorPeakCount < 2 ||
         runtime.enemySpawnCount < 2 ||
         runtime.enemyLoadedClassCount < 2 ||
         runtime.enemyPlacedClassCount < 2 ||
         runtime.enemyPlacedClassCount >
             runtime.enemyLoadedClassCount ||
         runtime.enemyActiveClassPeakCount < 2 ||
         runtime.enemyActivatedClassCount < 2 ||
         runtime.enemyRenderedClassCount < 2)) {
        fprintf(
            stderr,
            "headless multi-enemy validation did not retain authored "
            "co-resident actors from multiple loader-table classes "
            "(actors=%zu/%zu/%zu "
            "classes=%zu/%zu/%zu/%zu/%zu/%zu)\n",
            runtime.enemyActorCount,
            runtime.enemyActorPeakCount,
            runtime.enemySpawnCount,
            runtime.enemyLoadedClassCount,
            runtime.enemyPlacedClassCount,
            runtime.enemyActiveClassCount,
            runtime.enemyActiveClassPeakCount,
            runtime.enemyActivatedClassCount,
            runtime.enemyRenderedClassCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        validate_enemy_class_placement >= 0) {
        wsl_BAP_PLACEMENT *placement =
            runtime.world != NULL &&
            runtime.world->apEnemy != NULL &&
            validate_enemy_class_placement < runtime.world->nEnemy
                ? runtime.world->apEnemy[
                      validate_enemy_class_placement]
                : NULL;
        int actor_num = placement != NULL
            ? placement->actorNum
            : -1;

        if (placement == NULL ||
            jpb_GameRuntimeEnemyClassModelId(
                &runtime, actor_num) < 0 ||
            !jpb_GameRuntimeEnemyClassWasActive(
                &runtime, actor_num) ||
            !jpb_GameRuntimeEnemyClassWasRendered(
                &runtime, actor_num)) {
            fprintf(
                stderr,
                "enemy-class placement validation failed "
                "(placement=%d actor=%d model=%d active=%d rendered=%d "
                "actors=%zu/%zu/%zu classes=%zu/%zu/%zu/%zu/%zu/%zu)\n",
                validate_enemy_class_placement,
                actor_num,
                jpb_GameRuntimeEnemyClassModelId(
                    &runtime, actor_num),
                jpb_GameRuntimeEnemyClassWasActive(
                    &runtime, actor_num),
                jpb_GameRuntimeEnemyClassWasRendered(
                    &runtime, actor_num),
                runtime.enemyActorCount,
                runtime.enemyActorPeakCount,
                runtime.enemySpawnCount,
                runtime.enemyLoadedClassCount,
                runtime.enemyPlacedClassCount,
                runtime.enemyActiveClassCount,
                runtime.enemyActiveClassPeakCount,
                runtime.enemyActivatedClassCount,
                runtime.enemyRenderedClassCount);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
    }
    if (validate_fed_hover_boss_intro) {
        int valid =
            GameStruct.CurrentLevel == 1 &&
            (fed_hover_boss_dolly_mask & UINT32_C(0x1f)) ==
                UINT32_C(0x1f) &&
            fed_hover_boss_saw_lock &&
            fed_hover_boss_saw_release &&
            fed_hover_boss_saw_active &&
            fed_hover_boss_saw_controller_protected;

        printf(
            "fed_hover_boss_intro=(dollies=%02x,lock=%d,release=%d,"
            "boss_active=%d,controller_protected=%d,complete_frame=%d,"
            "final_dolly=%d,"
            "final_override=%d,valid=%d)\n",
            (unsigned)fed_hover_boss_dolly_mask,
            fed_hover_boss_saw_lock,
            fed_hover_boss_saw_release,
            fed_hover_boss_saw_active,
            fed_hover_boss_saw_controller_protected,
            fed_hover_boss_complete_frame,
            runtime.world != NULL ? runtime.world->currentDolly : -1,
            runtime.world != NULL ? runtime.world->overRideDolly : -1,
            valid);
        if (result == JPB_GAME_RUNTIME_OK && !valid) {
            fputs("FED hover-boss introduction validation failed\n", stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
    }
    if (validate_enemy_death_placement >= 0) {
        int valid =
            enemy_death_saw_active &&
            !enemy_death_identity_mismatch &&
            enemy_death_initial_energy > 0 &&
            enemy_death_saw_retired &&
            runtime.enemyDamageProcessedCount != 0;

        printf(
            "enemy_death_validation=(placement=%d,active=%d,"
            "identity_mismatch=%d,initial=%d,min=%d,retired=%d,"
            "damage=%u,complete_frame=%d,valid=%d)\n",
            validate_enemy_death_placement,
            enemy_death_saw_active,
            enemy_death_identity_mismatch,
            enemy_death_initial_energy,
            enemy_death_min_energy == INT_MAX
                ? -1
                : enemy_death_min_energy,
            enemy_death_saw_retired,
            (unsigned)runtime.enemyDamageProcessedCount,
            enemy_death_complete_frame,
            valid);
        if (result == JPB_GAME_RUNTIME_OK && !valid) {
            fputs("enemy death placement validation failed\n", stderr);
            result = JPB_GAME_RUNTIME_RENDER_FAILED;
        }
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateRadar &&
        (!input.headless ||
         !pc_validate_enemy_radar_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         OptionStruct.ScreenWidth !=
             (uint32_t)framebuffer.width ||
         OptionStruct.ScreenHeight !=
             (uint32_t)framebuffer.height)) {
        fprintf(
            stderr,
            "headless radar validation did not queue and composite "
            "the reviewed 960x540 screen draws "
            "(draws=%zu bg=%zu player=%zu red=%zu green=%zu broad=%zu "
            "dropped=%zu pixels=%zu "
            "screen=%ux%u)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_background_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_player_marker_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_red_marker),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_green_marker),
            pc_count_enemy_radar_draws(&runtime),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            (unsigned)OptionStruct.ScreenWidth,
            (unsigned)OptionStruct.ScreenHeight);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateRadar1080 &&
        (!input.headless ||
         !pc_validate_enemy_radar_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         OptionStruct.ScreenWidth !=
             (uint32_t)framebuffer.width ||
         OptionStruct.ScreenHeight !=
             (uint32_t)framebuffer.height)) {
        fprintf(
            stderr,
            "headless radar validation did not queue and composite "
            "the reviewed 1920x1080 screen draws "
            "(draws=%zu bg=%zu player=%zu red=%zu green=%zu broad=%zu "
            "dropped=%zu pixels=%zu "
            "screen=%ux%u)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_background_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_player_marker_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_red_marker),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_enemy_radar_green_marker),
            pc_count_enemy_radar_draws(&runtime),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            (unsigned)OptionStruct.ScreenWidth,
            (unsigned)OptionStruct.ScreenHeight);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCore &&
        (!input.headless ||
         !pc_validate_core_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless core HUD validation did not publish the "
            "reviewed 960x540 score/item/meter/text owners "
            "(draws=%zu text=%zu score=%zu item=%zu life=%zu "
            "force=%zu alpha=%zu/%zu/%zu/%zu "
            "dropped=%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_score_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_item_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_life_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_force_bar_960),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCore1080 &&
        (!input.headless ||
         !pc_validate_core_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless core HUD validation did not publish the "
            "reviewed 1920x1080 score/item/meter/text owners "
            "(draws=%zu text=%zu sprites=%zu score=%zu item=%zu life=%zu "
            "force=%zu alpha=%zu/%zu/%zu/%zu "
            "dropped=%zu/%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_score_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_item_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_life_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_force_bar_1080),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudNormal &&
        (!input.headless ||
         !pc_validate_normal_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless normal gameplay HUD validation did not publish the "
            "reviewed 960x540 overlayMode 1 score/item/text owners "
            "(draws=%zu text=%zu sprites=%zu score_panel=%zu item=%zu "
            "life=%zu/%zu/%zu force=%zu/%zu/%zu player_hud=%zu/%zu/%zu "
            "alpha=%zu/%zu/%zu/%zu dropped=%zu/%zu/%zu "
            "pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_score_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_normal_item_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_left_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_right_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_left_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_right_960),
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudNormal1080 &&
        (!input.headless ||
         !pc_validate_normal_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless normal gameplay HUD validation did not publish the "
            "reviewed 1920x1080 overlayMode 1 score/item/text owners "
            "(draws=%zu text=%zu sprites=%zu score_panel=%zu item=%zu "
            "life=%zu/%zu/%zu force=%zu/%zu/%zu player_hud=%zu/%zu/%zu "
            "alpha=%zu/%zu/%zu/%zu dropped=%zu/%zu/%zu "
            "pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_score_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_normal_item_panel_proof_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_left_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_right_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_left_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_right_1080),
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudNormalProof1080 &&
        (!input.headless ||
         !pc_validate_normal_hud_proof_1080(&runtime, &framebuffer))) {
        fprintf(
            stderr,
            "headless normal gameplay HUD proof validation did not publish "
            "the reviewed 1920x1080 overlayMode 1 full-frame HUD owners "
            "(draws=%zu text=%zu sprites=%zu score_panel=%zu item=%zu "
            "player_hud=%zu/%zu/%zu alpha=%zu/%zu/%zu/%zu "
            "dropped=%zu/%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_score_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_normal_item_panel_proof_1080),
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudP2Core &&
        (!input.headless ||
         !pc_validate_p2_core_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless P2 core HUD validation did not publish the "
            "reviewed 960x540 mirrored score/item/meter/text owners "
            "(players=%d draws=%zu text=%zu score=%zu item=%zu "
            "life=%zu force=%zu alpha=%zu/%zu/%zu/%zu "
            "dropped=%zu/%zu pixels=%zu/%zu)\n",
            (int)GameStruct.NumPlayers,
            runtime.screenDrawCount,
            runtime.textDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_score_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_item_panel_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_life_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_force_bar_960),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudP2Core1080 &&
        (!input.headless ||
         !pc_validate_p2_core_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless P2 core HUD validation did not publish the "
            "reviewed 1920x1080 mirrored score/item/meter/text owners "
            "(players=%d draws=%zu text=%zu sprites=%zu score=%zu item=%zu "
            "life=%zu force=%zu alpha=%zu/%zu/%zu/%zu "
            "dropped=%zu/%zu/%zu pixels=%zu/%zu)\n",
            (int)GameStruct.NumPlayers,
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_score_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_item_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_life_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_p2_core_force_bar_1080),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudContinue &&
        (!input.headless ||
         !pc_validate_continue_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless continue HUD validation did not publish the "
            "reviewed 960x540 credit wrap owners "
            "(draws=%zu first=%zu second=%zu third=%zu fourth=%zu "
            "fifth=%zu wrapped=%zu dropped=%zu pixels=%zu "
            "screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_first_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_second_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_third_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_fourth_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_fifth_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_wrapped_960),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudContinue1080 &&
        (!input.headless ||
         !pc_validate_continue_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless continue HUD validation did not publish the "
            "reviewed 1920x1080 credit wrap owners "
            "(draws=%zu sprites=%zu first=%zu second=%zu third=%zu "
            "fourth=%zu fifth=%zu wrapped=%zu dropped=%zu/%zu pixels=%zu "
            "screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_first_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_second_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_third_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_fourth_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_fifth_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_continue_credit_wrapped_1080),
            runtime.screenDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudRescue &&
        (!input.headless ||
         !pc_validate_rescue_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless rescue HUD validation did not publish the "
            "reviewed 960x540 maiden counter owner "
            "(draws=%zu text=%zu rescue=%zu dropped=%zu/%zu "
            "pixels=%zu/%zu screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_rescue_counter_960),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudRescue1080 &&
        (!input.headless ||
         !pc_validate_rescue_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless rescue HUD validation did not publish the "
            "reviewed 1920x1080 maiden counter owner "
            "(draws=%zu text=%zu sprites=%zu rescue=%zu dropped=%zu/%zu/%zu "
            "pixels=%zu/%zu screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_rescue_counter_1080),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudPilotCounter &&
        (!input.headless ||
         !pc_validate_pilot_counter_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless pilot-counter HUD validation did not publish the "
            "reviewed 960x540 level-11 pilot counter owner "
            "(draws=%zu text=%zu sprites=%zu pilot=%zu dropped=%zu/%zu/%zu "
            "pixels=%zu/%zu screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_pilot_counter_960),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudPilotCounter1080 &&
        (!input.headless ||
         !pc_validate_pilot_counter_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless pilot-counter HUD validation did not publish the "
            "reviewed 1920x1080 level-11 pilot counter owner "
            "(draws=%zu text=%zu sprites=%zu pilot=%zu dropped=%zu/%zu/%zu "
            "pixels=%zu/%zu screen_alpha=%zu/%zu/%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.textDrawCount,
            runtime.spriteDisplayDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_pilot_counter_1080),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.spriteDisplayDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount,
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdown &&
        (!input.headless ||
         !pc_validate_countdown_hud_960(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 960x540 timer text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdown1080 &&
        (!input.headless ||
         !pc_validate_countdown_hud_1080(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 1920x1080 timer text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownKill &&
        (!input.headless ||
         !pc_validate_countdown_kill_hud_960(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 960x540 kill-counter text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownKill1080 &&
        (!input.headless ||
         !pc_validate_countdown_kill_hud_1080(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 1920x1080 kill-counter text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownSuccess &&
        (!input.headless ||
         !pc_validate_countdown_success_hud_960(
             &runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 960x540 success text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownSuccess1080 &&
        (!input.headless ||
         !pc_validate_countdown_success_hud_1080(
             &runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 1920x1080 success text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownFail &&
        (!input.headless ||
         !pc_validate_countdown_fail_hud_960(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 960x540 fail text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudCountdownFail1080 &&
        (!input.headless ||
         !pc_validate_countdown_fail_hud_1080(
             &runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless countdown HUD validation did not publish the "
            "reviewed 1920x1080 fail text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudHangar &&
        (!input.headless ||
         !pc_validate_hangar_hud_960(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Hangar HUD validation did not publish the "
            "reviewed 960x540 timer text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudHangar1080 &&
        (!input.headless ||
         !pc_validate_hangar_hud_1080(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Hangar HUD validation did not publish the "
            "reviewed 1920x1080 timer text owners "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudArena &&
        (!input.headless ||
         !pc_validate_arena_hud_960(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Arena HUD validation did not publish the "
            "reviewed 960x540 winner text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudArena1080 &&
        (!input.headless ||
         !pc_validate_arena_hud_1080(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Arena HUD validation did not publish the "
            "reviewed 1920x1080 winner text owner "
            "(text=%zu dropped=%zu pixels=%zu level=%u)\n",
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudMini4 &&
        (!input.headless ||
         !pc_validate_mini4_hud(&runtime) ||
         runtime.psxTextureDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Mini4 HUD validation did not publish the "
            "reviewed PSX digit owners "
            "(psx=%zu/%zu text=%zu/%zu pixels=%zu level=%u)\n",
            runtime.psxTextureDrawCount,
            runtime.psxTextureDrawDroppedCount,
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudMini41080 &&
        (!input.headless ||
         !pc_validate_mini4_hud_1080(&runtime, &framebuffer) ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless Mini4 HUD validation did not publish the "
            "reviewed 1920x1080 game_DrawBigNum digit owners "
            "(psx=%zu/%zu text=%zu/%zu pixels=%zu level=%u)\n",
            runtime.psxTextureDrawCount,
            runtime.psxTextureDrawDroppedCount,
            runtime.textDrawCount,
            runtime.textDrawDroppedCount,
            runtime.textDrawCompositePixelCount,
            (unsigned)(uint8_t)LevelSelect);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamage &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_full_960) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD damage validation did not publish the "
            "reviewed 960x540 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_full_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamage1080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_full_1080) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD damage validation did not publish the "
            "reviewed 1920x1080 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_full_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageCompact &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_compact_960) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD compact damage validation did not publish the "
            "reviewed 960x540 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_compact_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageCompact1080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_compact_1080) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD compact damage validation did not publish the "
            "reviewed 1920x1080 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_compact_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageP2 &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_p2_full_960) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD P2 damage validation did not publish the "
            "reviewed 960x540 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_p2_full_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageP21080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_p2_full_1080) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD P2 damage validation did not publish the "
            "reviewed 1920x1080 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_p2_full_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageP2Compact &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_p2_compact_960) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD P2 compact damage validation did not publish "
            "the reviewed 960x540 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_p2_compact_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDamageP2Compact1080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_damage_tracker_p2_compact_1080) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD P2 compact damage validation did not publish "
            "the reviewed 1920x1080 player_DrawDamageTracker rectangle "
            "(draws=%zu damage=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker_p2_compact_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_damage_tracker),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudKadu &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_kadu_race_p1_960) != 1 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_kadu_race_p2_frame10_960) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD Kadu validation did not publish the "
            "reviewed 960x540 ai_Kadu race bars "
            "(draws=%zu p1=%zu p2=%zu broad=%zu dropped=%zu pixels=%zu "
            "level=%u)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_p1_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_p2_frame10_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_bar),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            (unsigned)(uint8_t)GameStruct.CurrentLevel);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudKadu1080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_kadu_race_p1_1080) != 1 ||
         pc_count_screen_draws_matching(
             &runtime,
             pc_screen_draw_is_kadu_race_p2_frame10_1080) != 1 ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD Kadu validation did not publish the "
            "reviewed 1920x1080 ai_Kadu race bars "
            "(draws=%zu p1=%zu p2=%zu broad=%zu dropped=%zu pixels=%zu "
            "level=%u)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_p1_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_p2_frame10_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_kadu_race_bar),
            runtime.screenDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            (unsigned)(uint8_t)GameStruct.CurrentLevel);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudOffscreen &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         pc_count_screen_polys_matching(
             &runtime,
             pc_screen_poly_is_offscreen_arrow_frame1_960) != 1 ||
         runtime.screenPolyDroppedCount != 0)) {
        fprintf(
            stderr,
            "headless HUD offscreen validation did not publish the "
            "reviewed 960x540 playerOffScreenArrow screen poly "
            "(polys=%zu offscreen=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenPolyDrawCount,
            pc_count_screen_polys_matching(
                &runtime,
                pc_screen_poly_is_offscreen_arrow_frame1_960),
            pc_count_screen_polys_matching(
                &runtime,
                pc_screen_poly_is_offscreen_arrow),
            runtime.screenPolyDroppedCount,
            runtime.screenPolyCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudOffscreen1080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         pc_count_screen_polys_matching(
             &runtime,
             pc_screen_poly_is_offscreen_arrow_frame1_1080) != 1 ||
         runtime.screenPolyDroppedCount != 0)) {
        fprintf(
            stderr,
            "headless HUD offscreen validation did not publish the "
            "reviewed 1920x1080 playerOffScreenArrow screen poly "
            "(polys=%zu offscreen=%zu broad=%zu dropped=%zu pixels=%zu)\n",
            runtime.screenPolyDrawCount,
            pc_count_screen_polys_matching(
                &runtime,
                pc_screen_poly_is_offscreen_arrow_frame1_1080),
            pc_count_screen_polys_matching(
                &runtime,
                pc_screen_poly_is_offscreen_arrow),
            runtime.screenPolyDroppedCount,
            runtime.screenPolyCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudLifeTile &&
        (!input.headless ||
         !pc_validate_lifetile_hud_960(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD life-tile validation did not publish the "
            "reviewed 960x540 _AddLifeTile compact-overlay owners "
            "(draws=%zu tiles=%zu/%zu/%zu h=%zu/%zu/%zu f=%zu/%zu/%zu "
            "alpha=%zu/%zu/%zu/%zu dropped=%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_left_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_right_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_left_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_bar_960),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_right_960),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudLifeTile1080 &&
        (!input.headless ||
         !pc_validate_lifetile_hud_1080(&runtime, &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0 ||
         runtime.textDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD life-tile validation did not publish the "
            "reviewed 1920x1080 _AddLifeTile compact-overlay owners "
            "(draws=%zu tiles=%zu/%zu/%zu item=%zu "
            "h=%zu/%zu/%zu f=%zu/%zu/%zu "
            "alpha=%zu/%zu/%zu/%zu dropped=%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_core_item_panel_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_left_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_health_right_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_left_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_bar_1080),
            pc_count_screen_draws_matching(
                &runtime,
                pc_screen_draw_is_lifetile_force_right_1080),
            runtime.screenDrawTextureAlphaModulatedPixelCount,
            runtime.itemHudTextureAlphaModulatedPixelCount,
            runtime.creditHudTextureAlphaModulatedPixelCount,
            runtime.rescueHudTextureAlphaModulatedPixelCount,
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudProjectedLifeTile &&
        (!input.headless ||
         !pc_validate_projected_lifetile_hud_960(
             &runtime,
             &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD projected life-tile validation did not publish "
            "the reviewed 960x540 _AddLifeTile frame-2 owners "
            "(draws=%zu tiles=%zu/%zu/%zu expected=%d/%zu "
            "dropped=%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            pc_runtime_has_expected_player_hud_tiles(
                &runtime,
                kProjectedLifeTile960,
                sizeof(kProjectedLifeTile960) /
                    sizeof(kProjectedLifeTile960[0])),
            sizeof(kProjectedLifeTile960) /
                sizeof(kProjectedLifeTile960[0]),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudProjectedLifeTile1080 &&
        (!input.headless ||
         !pc_validate_projected_lifetile_hud_1080(
             &runtime,
             &framebuffer) ||
         runtime.screenDrawDroppedCount != 0 ||
         runtime.textDrawDroppedCount != 0 ||
         runtime.screenDrawCompositePixelCount == 0)) {
        fprintf(
            stderr,
            "headless HUD projected life-tile 1080 validation did not "
            "publish the reviewed 1920x1080 _AddLifeTile frame-2 owners "
            "(draws=%zu tiles=%zu/%zu/%zu expected=%d/%zu "
            "dropped=%zu/%zu pixels=%zu/%zu)\n",
            runtime.screenDrawCount,
            runtime.playerHudTileDrawCount,
            runtime.playerHudTileDroppedCount,
            runtime.playerHudTileCompositePixelCount,
            pc_runtime_has_expected_player_hud_tiles(
                &runtime,
                kProjectedLifeTile1080,
                sizeof(kProjectedLifeTile1080) /
                    sizeof(kProjectedLifeTile1080[0])),
            sizeof(kProjectedLifeTile1080) /
                sizeof(kProjectedLifeTile1080[0]),
            runtime.screenDrawDroppedCount,
            runtime.textDrawDroppedCount,
            runtime.screenDrawCompositePixelCount,
            runtime.textDrawCompositePixelCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDebugLabels &&
        (!input.headless ||
         !pc_validate_debug_labels_hud_960(&runtime, &framebuffer))) {
        fprintf(
            stderr,
            "headless HUD debug-label validation did not publish the "
            "reviewed DebugLevel 2 scr_debugPrintfXYZ owner "
            "(draw3d=%zu/%zu)\n",
            runtime.draw3dTextDrawCount,
            runtime.draw3dTextDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDebugLabels1080 &&
        (!input.headless ||
         !pc_validate_debug_labels_hud_1080(&runtime, &framebuffer))) {
        fprintf(
            stderr,
            "headless HUD debug-label validation did not publish the "
            "reviewed 1920x1080 DebugLevel 2 scr_debugPrintfXYZ owner "
            "(draw3d=%zu/%zu)\n",
            runtime.draw3dTextDrawCount,
            runtime.draw3dTextDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDebugLabels3 &&
        (!input.headless ||
         framebuffer.width != 960 ||
         framebuffer.height != 540 ||
         !pc_validate_debug_labels3_hud(&runtime))) {
        fprintf(
            stderr,
            "headless HUD DebugLevel 3 validation did not publish the "
            "reviewed frame-2 enemy scr_debugPrintfXYZ owners "
            "(draw3d=%zu/%zu)\n",
            runtime.draw3dTextDrawCount,
            runtime.draw3dTextDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudDebugLabels31080 &&
        (!input.headless ||
         framebuffer.width != 1920 ||
         framebuffer.height != 1080 ||
         !pc_validate_debug_labels3_hud(&runtime))) {
        fprintf(
            stderr,
            "headless HUD DebugLevel 3 1080 validation did not publish "
            "the reviewed frame-2 enemy scr_debugPrintfXYZ owners "
            "(draw3d=%zu/%zu)\n",
            runtime.draw3dTextDrawCount,
            runtime.draw3dTextDroppedCount);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateHudOwnerCoverage &&
        (!input.headless ||
         pc_count_screen_draws_without_recovered_hud_owner(&runtime) != 0 ||
         pc_count_screen_polys_without_recovered_hud_owner(
             &runtime,
             input.validateHudOffscreen ||
                 input.validateHudOffscreen1080) != 0 ||
         pc_count_text_draws_without_recovered_hud_owner(&runtime) != 0 ||
         pc_count_draw3d_text_without_recovered_hud_owner(&runtime) != 0 ||
         pc_count_sprite_displays_without_recovered_hud_owner(&runtime) !=
             0 ||
         pc_count_psx_texture_draws_without_recovered_hud_owner(&runtime) !=
             0)) {
        fprintf(
            stderr,
            "headless HUD owner coverage validation found HUD "
            "submissions outside recovered PDB owner buckets "
            "(screen_draws=%zu unknown_screen_draws=%zu "
            "screen_poly=%zu unknown_screen_poly=%zu "
            "text=%zu unknown_text=%zu "
            "draw3d_text=%zu unknown_draw3d_text=%zu "
            "sprite_display=%zu unknown_sprite_display=%zu "
            "psx_texture=%zu unknown_psx_texture=%zu)\n",
            runtime.screenDrawCount,
            pc_count_screen_draws_without_recovered_hud_owner(&runtime),
            runtime.screenPolyDrawCount,
            pc_count_screen_polys_without_recovered_hud_owner(
                &runtime,
                input.validateHudOffscreen ||
                    input.validateHudOffscreen1080),
            runtime.textDrawCount,
            pc_count_text_draws_without_recovered_hud_owner(&runtime),
            runtime.draw3dTextDrawCount,
            pc_count_draw3d_text_without_recovered_hud_owner(&runtime),
            runtime.spriteDisplayDrawCount,
            pc_count_sprite_displays_without_recovered_hud_owner(&runtime),
            runtime.psxTextureDrawCount,
            pc_count_psx_texture_draws_without_recovered_hud_owner(
                &runtime));
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateDeathRestart &&
        !death_restart_observed) {
        fputs(
            "headless FED death-restart validation did not observe the "
            "canonical stage reset\n",
            stderr);
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validatePalaceLifecycle &&
        !pc_validate_palace_lifecycle(&runtime)) {
        fputs(
            "headless Palace authored activation lifecycle validation "
            "failed\n",
            stderr);
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateTeleport &&
        (!input.headless ||
         tflag != 0 ||
         tele != -1 ||
         runtime.physics->pos.vx !=
             initial_position.vx + 64.0f)) {
        fprintf(
            stderr,
            "headless teleport validation did not apply the deferred "
            "offset (flag=%d target=%d x=%.1f/%.1f)\n",
            tflag,
            tele,
            runtime.physics->pos.vx,
            initial_position.vx + 64.0f);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (!runtime.topView && frame_count > 0) {
        FVECTOR target = {
            runtime.targetX, runtime.targetY, runtime.targetZ
        };

        target_clipped = jpb_ProjectPcToViewport(
            &runtime.environment.matrix,
            &target,
            (float)framebuffer.width,
            (float)framebuffer.height,
            &target_screen);
        fApplyMatrixFV(
            &runtime.environment.matrix, &target, &target_view);
        target_view.vx += (float)runtime.environment.matrix.t[0];
        target_view.vy += (float)runtime.environment.matrix.t[1];
        target_view.vz += (float)runtime.environment.matrix.t[2];
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.validateCameraFollow &&
        (!input.headless ||
         (runtime.camera.viewType & UINT32_C(0x0100)) == 0 ||
         runtime.authoredCameraFrameCount == 0 ||
         target_clipped != 0 ||
         target_screen.vx < 0.0f ||
         target_screen.vx >= (float)framebuffer.width ||
         target_screen.vy < 0.0f ||
         target_screen.vy >= (float)framebuffer.height)) {
        fprintf(
            stderr,
            "headless authored-camera validation did not retain the "
            "recovered slide mode and follow the player "
            "(view=0x%08x authored_gameplay=%u total_frames=%d "
            "target=%d/%.1f,%.1f)\n",
            (unsigned)runtime.camera.viewType,
            (unsigned)runtime.authoredCameraFrameCount,
            frame_count,
            target_clipped,
            target_screen.vx,
            target_screen.vy);
        result = JPB_GAME_RUNTIME_RENDER_FAILED;
    }
    if (camera_diagnostics) {
        pc_print_camera_collision_diagnostics(&runtime);
        if (runtime.player != NULL &&
            runtime.player->pEnemy != NULL &&
            runtime.player->pEnemy->pAI != NULL) {
            wsl_ENEMY *player_enemy = runtime.player->pEnemy;
            BAP_AI *player_ai = player_enemy->pAI;
            int stored_nodes =
                player_ai->numNodes - player_ai->numAvailable;
            int node_index;
            int variable_count =
                (player_ai->bSize -
                 (int)offsetof(BAP_AI, aiNodes) -
                 stored_nodes * (int)sizeof(BAP_AINODE)) /
                (int)sizeof(UDATA);
            UDATA *variables = (UDATA *)getPtr(
                (int)player_ai->pVars, JPB_POINTER_ARRAY_AI);
            int variable_index;

            printf(
                "player_ai_nodes=(enemy=%d,ai=%d,mode=%d,location=%d,"
                "nodes=%d,available=%d,data=",
                player_enemy->enemyID,
                player_enemy->aiNum,
                (int)player_enemy->currAIMode,
                player_enemy->aiLocation,
                player_ai->numNodes,
                player_ai->numAvailable);
            for (node_index = 0;
                 node_index < stored_nodes;
                 ++node_index) {
                BAP_AINODE *node = &player_ai->aiNodes[node_index];

                printf(
                    "%s%d:%d/%d/%d/0x%04x/v:%08x",
                    node_index == 0 ? "" : ",",
                    node_index,
                    (int)node->iParent,
                    (int)node->iChild,
                    (int)node->iSibling,
                    (unsigned)(uint16_t)node->opcode,
                    (unsigned)node->vx.ui);
            }
            puts(")");
            printf("player_ai_vars=(count=%d,data=", variable_count);
            for (variable_index = 0;
                 variables != NULL && variable_index < variable_count;
                 ++variable_index) {
                printf(
                    "%s%d:%08x",
                    variable_index == 0 ? "" : ",",
                    variable_index,
                    (unsigned)variables[variable_index].ui);
            }
            puts(")");
        }
        if (runtime.enemy != NULL && runtime.enemy->pAI != NULL) {
            BAP_AI *ai = runtime.enemy->pAI;
            int stored_nodes = ai->numNodes - ai->numAvailable;
            int node_index;

            printf(
                "enemy_ai_nodes=(enemy=%d,ai=%d,nodes=%d,available=%d,data=",
                runtime.enemy->enemyID,
                runtime.enemy->aiNum,
                ai->numNodes,
                ai->numAvailable);
            for (node_index = 0;
                 node_index < stored_nodes;
                 ++node_index) {
                BAP_AINODE *node = &ai->aiNodes[node_index];

                printf(
                    "%s%d:%d/%d/%d/0x%04x/v:%08x",
                    node_index == 0 ? "" : ",",
                    node_index,
                    (int)node->iParent,
                    (int)node->iChild,
                    (int)node->iSibling,
                    (unsigned)(uint16_t)node->opcode,
                    (unsigned)node->vx.ui);
            }
            puts(")");
            {
                int variable_count =
                    (ai->bSize - (int)offsetof(BAP_AI, aiNodes) -
                     stored_nodes * (int)sizeof(BAP_AINODE)) /
                    (int)sizeof(UDATA);
                UDATA *variables = (UDATA *)getPtr(
                    (int)ai->pVars, JPB_POINTER_ARRAY_AI);
                int variable_index;

                printf("enemy_ai_vars=(count=%d,data=", variable_count);
                for (variable_index = 0;
                     variables != NULL && variable_index < variable_count;
                     ++variable_index) {
                    printf(
                        "%s%d:%08x",
                        variable_index == 0 ? "" : ",",
                        variable_index,
                        (unsigned)variables[variable_index].ui);
                }
                puts(")");
            }
        }
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        camera_region_sweep_path != NULL &&
        !pc_write_camera_region_sweep(
            camera_region_sweep_path, &runtime)) {
        result = JPB_GAME_RUNTIME_LOAD_FAILED;
    }
    printf(
        "menu_state=(active=%d,mode=%u,stack=%u,select=%u,"
        "level=%d,level_box=%d/%u/%u,countdown=%u,open=%u,"
        "preview=%u/fade=%d,selector_offset=%d,"
        "pplayers=%u/%u,subplayers=%u/%u,"
        "current_models=%d/%d/%d/%d,players=%d,models=%d/%d,"
        "framebuffer=%dx%d,scale=%.3f/%.3f,frontRGBoff=%u)\n",
        title_active,
        (unsigned)menuVars.menuMode[menuVars.menuModeSP & 7u],
        (unsigned)menuVars.menuModeSP,
        (unsigned)menuVars.mmSelect1[menuVars.menuModeSP & 7u],
        (int)(uint8_t)LevelSelect,
        (int)menuVars.selbox.y,
        (unsigned)(uint16_t)menuVars.selbox.w,
        (unsigned)(uint16_t)menuVars.selbox.h,
        (unsigned)menuVars.selCount,
        (unsigned)menuVars.artload,
        (unsigned)menuVars.artLevel,
        (int)menuVars.artloadPos,
        (int)menuVars.dstSelector,
        (unsigned)menuVars.pplayers[0],
        (unsigned)menuVars.pplayers[1],
        (unsigned)menuVars.subplayers[0],
        (unsigned)menuVars.subplayers[1],
        newMenu_currentModelSelectBaseP1,
        newMenu_currentModelSelectNGPP1,
        newMenu_currentModelSelectBaseP2,
        newMenu_currentModelSelectNGPP2,
        (int)GameStruct.NumPlayers,
        (int)GameStruct.ModelSelect[0],
        (int)GameStruct.ModelSelect[1],
        framebuffer.width,
        framebuffer.height,
        scaleAdjustment,
        scaleAdjustmentMM,
        (unsigned)frontRGBoff);
    printf(
        "versus_state=(requested_players=%d,active=%d,level=%d,"
        "game_mode=%d,runtime_players=%d,models=%d/%d)\n",
        tempPlayersVs,
        (int)GameStruct.versusModeFlag,
        (int)(uint8_t)GameStruct.CurrentLevel,
        (int)GameStruct.gameMode,
        (int)GameStruct.NumPlayers,
        (int)GameStruct.ModelSelect[0],
        (int)GameStruct.ModelSelect[1]);
    printf(
        "game_state=(level=%u,mode=%d,players=%d,versus=%d)\n",
        (unsigned)(uint8_t)GameStruct.CurrentLevel,
        (int)GameStruct.gameMode,
        (int)GameStruct.NumPlayers,
        (int)GameStruct.versusModeFlag);
    printf(
        "run_origin=(player=%.1f/%.1f/%.1f/facing:%d)\n",
        run_origin.vx,
        run_origin.vy,
        run_origin.vz,
        run_origin_facing);
    printf(
        "spawn_view=(model=%d,input=%s,"
        "player=%.1f/%.1f/%.1f/facing:%d,"
        "target=%.1f/%.1f/%.1f,"
        "camera=%d/%d/%d/angle:%d/%d/%d,"
        "dolly=%d,authored=%u,collision=%.3f)\n",
        (int)GameStruct.ModelSelect[0],
        player1InputType == 0 ? "keyboard" : "xinput",
        runtime.physics->pos.vx,
        runtime.physics->pos.vy,
        runtime.physics->pos.vz,
        physics_gGetFacing(&runtime.player->playerRoot),
        runtime.targetX,
        runtime.targetY,
        runtime.targetZ,
        runtime.camera.focus.vx,
        runtime.camera.focus.vy,
        runtime.camera.focus.vz,
        runtime.camera.angle.vx,
        runtime.camera.angle.vy,
        runtime.camera.angle.vz,
        runtime.authoredCameraDolly,
        (unsigned)runtime.authoredCameraFrameCount,
        runtime.cameraCollisionFraction);
    printf(
        "control_context=(game_flags=%08x,orbit=%.3f,"
        "handoff_guard=%02x,cube_flags=%08x,"
        "p1_root=%08x,p1_scene=%08x,p1_flags=%08x,"
        "p2_root=%08x,p2_scene=%08x,p2_flags=%08x)\n",
        (unsigned)GameStruct.GameState,
        runtime.orbitDistance,
        (unsigned)input.gameplayHandoffReleaseMask,
        (unsigned)jpb_CubeRuntimeFlags,
        (unsigned)runtime.player->playerRoot.flags,
        runtime.actorScene != NULL && runtime.actorScene->pScene != NULL
            ? (unsigned)runtime.actorScene->pScene->flags
            : 0u,
        (unsigned)runtime.player->pFlags,
        runtime.inactivePlayer != NULL
            ? (unsigned)runtime.inactivePlayer->playerRoot.flags
            : 0u,
        runtime.inactivePlayerScene != NULL &&
                runtime.inactivePlayerScene->pScene != NULL
            ? (unsigned)runtime.inactivePlayerScene->pScene->flags
            : 0u,
        runtime.inactivePlayer != NULL
            ? (unsigned)runtime.inactivePlayer->pFlags
            : 0u);
    if (runtime.inactivePlayer != NULL &&
        runtime.inactivePlayerScene != NULL &&
        runtime.inactivePlayerPhysics != NULL) {
        objectRoot *nearest = brainutl_gGetNearestTarget(
            &runtime.player->playerRoot, 2);
        modelObject *second_model =
            (modelObject *)runtime.inactivePlayerScene->pModel;

        printf(
            "control_targets=(nearest=%d,p1_physics=%d/%08x,"
            "p2_physics=%d/%08x,p2_model=%08x,p2_energy=%d,"
            "range=%d)\n",
            nearest != NULL ? nearest->objectID : -1,
            runtime.physics->physicsRoot.objectID,
            (unsigned)runtime.physics->physicsRoot.flags,
            runtime.inactivePlayerPhysics->physicsRoot.objectID,
            (unsigned)runtime.inactivePlayerPhysics->physicsRoot.flags,
            second_model != NULL ? (unsigned)second_model->flags : 0u,
            game_gGetEnergy(runtime.inactivePlayer->playernum),
            physics_gGetRange(
                &runtime.player->playerRoot,
                &runtime.inactivePlayer->playerRoot));
    }
    {
        JPBBrainLockDiagnostics lock_diagnostics;

        jpb_BrainGetLockDiagnostics(&lock_diagnostics);
        printf(
            "control_lock_path=(calls=%u,input=%u,eligible=%u,"
            "searches=%u,found=%u,last=%08x/%d/%d)\n",
            (unsigned)lock_diagnostics.calls,
            (unsigned)lock_diagnostics.inputButtonFrames,
            (unsigned)lock_diagnostics.eligibleFrames,
            (unsigned)lock_diagnostics.targetSearches,
            (unsigned)lock_diagnostics.targetsFound,
            (unsigned)lock_diagnostics.lastPadBits,
            (int)lock_diagnostics.lastLevel,
            (int)lock_diagnostics.lastPlayerId);
    }
    {
        JPBEnemyVehicleDiagnostics vehicle_diagnostics = {0};

        jpb_EnemyGetVehicleDiagnostics(&vehicle_diagnostics);
        printf(
            "vehicle_control=(opcode607=%u,stap_candidates=%u,"
            "attach=%u/%u,indices=%d/%d,"
            "range=%u/%u:last=%d/%d/%d:%d/%d/%.6f/%d,"
            "resolve=%d/%d/%d/%d/%d/%d/stage:%d,"
            "attach_pos=%.1f/%.1f/%.1f->%.1f/%.1f/%.1f)\n",
            (unsigned)vehicle_diagnostics.opcode607Count,
            (unsigned)vehicle_diagnostics.stapCandidateCount,
            (unsigned)vehicle_diagnostics.stapAttachSuccessCount,
            (unsigned)vehicle_diagnostics.stapAttachAttemptCount,
            stapbikeindex[0],
            stapbikeindex[1],
            (unsigned)vehicle_diagnostics.rangeSuccessCount,
            (unsigned)vehicle_diagnostics.rangeEvaluationCount,
            vehicle_diagnostics.lastRangeEnemyID,
            vehicle_diagnostics.lastRangeTarget,
            vehicle_diagnostics.lastRangeCompare,
            vehicle_diagnostics.lastRangeDistance0,
            vehicle_diagnostics.lastRangeDistance1,
            vehicle_diagnostics.lastRangeThreshold,
            vehicle_diagnostics.lastRangeResult,
            vehicle_diagnostics.lastOpcode607SourceID,
            vehicle_diagnostics.lastOpcode607Extension,
            vehicle_diagnostics.lastOpcode607LinkedEnemyID,
            vehicle_diagnostics.lastOpcode607PointerIndex,
            vehicle_diagnostics.lastOpcode607PlayerID,
            vehicle_diagnostics.lastOpcode607CallbackIndex,
            vehicle_diagnostics.lastOpcode607Stage,
            vehicle_diagnostics.lastStapPositionBeforeAttach.vx,
            vehicle_diagnostics.lastStapPositionBeforeAttach.vy,
            vehicle_diagnostics.lastStapPositionBeforeAttach.vz,
            vehicle_diagnostics.lastStapPositionAfterAttach.vx,
            vehicle_diagnostics.lastStapPositionAfterAttach.vy,
            vehicle_diagnostics.lastStapPositionAfterAttach.vz);
    }
    if (enemy_placement_diagnostics) {
        pc_print_enemy_placement_diagnostics(&runtime);
    }
    if (force_enemy_placement >= 0 && runtime.world != NULL &&
        runtime.world->apEnemy != NULL &&
        force_enemy_placement < runtime.world->nEnemy) {
        JPBGameRuntimeEnemyPlacementState placement_state;
        wsl_BAP_PLACEMENT *placement =
            runtime.world->apEnemy[force_enemy_placement];
        int has_runtime_state =
            jpb_GameRuntimeGetEnemyPlacementState(
                &runtime,
                force_enemy_placement,
                &placement_state);

        printf(
            "forced_enemy_state=(placement=%d,status=%d,handle=%u,"
            "runtime=%d,object=%d,player_num=%d,model=%d,"
            "active=%d,energy=%d/%d,"
            "mode=%d,node=%d,motion=%d,flags=%08x,"
            "triangles=%zu,pixels=%zu)\n",
            force_enemy_placement,
            placement != NULL ? placement->status : -1,
            placement != NULL ? placement->pLastEnemy : UINT32_MAX,
            has_runtime_state,
            has_runtime_state ? placement_state.objectId : -1,
            has_runtime_state ? placement_state.playerNum : -1,
            has_runtime_state ? placement_state.modelId : -1,
            has_runtime_state ? placement_state.active : -1,
            has_runtime_state ? placement_state.energy : -1,
            has_runtime_state ? placement_state.maxEnergy : -1,
            has_runtime_state ? placement_state.currentAiMode : -1,
            has_runtime_state ? placement_state.aiNodeIndex : -1,
            has_runtime_state ? placement_state.currentMotion : -1,
            has_runtime_state
                ? (unsigned)placement_state.playerFlags
                : 0u,
            has_runtime_state ? placement_state.renderedTriangles : 0,
            has_runtime_state ? placement_state.renderedPixels : 0);
    }
    printf(
        "presentation=(frames=%u,handoffs=%u,hidden=%d,scripted=%d)\n",
        presentation_frame_count,
        gameplay_handoff_count,
        input.hiddenWindow,
        input.scriptedInput);
    printf(
        "rumble_policy=(gameplay_enabled=%d,"
        "non_gameplay_suppressed=%u)\n",
        input.gameplayRumbleEnabled,
        input.nonGameplayRumbleSuppressed);
    printf(
        "load_screen=(requests=%zu,presented=%u,failures=%u)\n",
        runtime.loadScreenPresentCount,
        load_screen_presentation.presented,
        load_screen_presentation.failures);
    printf(
        "presentation_backend=(hardware=%d,name=%s,last_hresult=0x%08lx,"
        "source=%dx%d)\n",
        presentation_hardware,
        presentation_backend,
        (unsigned long)presentation_error,
        framebuffer.width,
        framebuffer.height);
    jpb_PCAudioGetStats(audio, &audio_stats);
    printf(
        "audio_handoff=(active=%d,generations=%u,output=%d,"
        "music=%u,volume=%u,requests=%u,resolved=%u,started=%u,"
        "deferred=%u/%u,movie_gate=%u/%u,sfx_suppressed=%u,"
        "pause=%u,resume=%u,stop=%u)\n",
        audio != NULL,
        audio_generation_count,
        audio_output_enabled,
        (unsigned)OptionStruct.Music,
        (unsigned)OptionStruct.musicVolume,
        audio_stats.musicRequested,
        audio_stats.musicResolved,
        audio_stats.musicStarted,
        audio_stats.musicDeferred,
        audio_stats.musicDeferredReleased,
        audio_stats.movieGateBegins,
        audio_stats.movieGateEnds,
        audio_stats.movieSfxSuppressed,
        audio_stats.musicPauseRequests,
        audio_stats.musicResumeRequests,
        audio_stats.musicStopRequests);
    printf(
        "player_two_audio=(requested=%s,resolved=%d,path=%s)\n",
        validate_player_two_sound != NULL
            ? validate_player_two_sound
            : "none",
        player_two_audio_validated,
        validated_player_two_sound_path[0] != '\0'
            ? validated_player_two_sound_path
            : "none");
    printf(
        "persistence_handoff=(enabled=%d,no_game=%d,game_writes=%u)\n",
        input.persistenceEnabled,
        input.noValidGameSave,
        input.gameSaveWriteCount);
    printf(
        "player_selection=(models=%d/%d)\n",
        (int)GameStruct.ModelSelect[0],
        (int)GameStruct.ModelSelect[1]);
    printf(
        "player_projectiles=(p1=%zu/type:%d/flags:%08x/"
        "start:%d,%d,%d/target:%d,%d,%d;"
        "p2=%zu/type:%d/flags:%08x/"
        "start:%d,%d,%d/target:%d,%d,%d)\n",
        runtime.playerProjectileLaunchCount[0],
        (int)runtime.lastPlayerProjectileType[0],
        (unsigned)runtime.lastPlayerProjectileFlags[0],
        runtime.lastPlayerProjectileStart[0].vx,
        runtime.lastPlayerProjectileStart[0].vy,
        runtime.lastPlayerProjectileStart[0].vz,
        runtime.lastPlayerProjectileTarget[0].vx,
        runtime.lastPlayerProjectileTarget[0].vy,
        runtime.lastPlayerProjectileTarget[0].vz,
        runtime.playerProjectileLaunchCount[1],
        (int)runtime.lastPlayerProjectileType[1],
        (unsigned)runtime.lastPlayerProjectileFlags[1],
        runtime.lastPlayerProjectileStart[1].vx,
        runtime.lastPlayerProjectileStart[1].vy,
        runtime.lastPlayerProjectileStart[1].vz,
        runtime.lastPlayerProjectileTarget[1].vx,
        runtime.lastPlayerProjectileTarget[1].vy,
        runtime.lastPlayerProjectileTarget[1].vz);
    printf(
        "enemy_projectiles=(count=%zu,last_frame=%u,type:%d,owner:%d/"
        "start:%d,%d,%d/target:%d,%d,%d)\n",
        runtime.enemyProjectileLaunchCount,
        (unsigned)runtime.lastEnemyProjectileLaunchFrame,
        (int)runtime.lastEnemyProjectileType,
        (int)runtime.lastEnemyProjectileOwner,
        runtime.lastEnemyProjectileStart.vx,
        runtime.lastEnemyProjectileStart.vy,
        runtime.lastEnemyProjectileStart.vz,
        runtime.lastEnemyProjectileTarget.vx,
        runtime.lastEnemyProjectileTarget.vy,
        runtime.lastEnemyProjectileTarget.vz);
    {
        JPBBulletDiagnostics bullet_diagnostics = {0};

        jpb_BulletGetDiagnostics(&bullet_diagnostics);
        printf(
            "projectile_lifecycle=(alloc=%zu,fail=%zu,"
            "launch=%zu,free=%zu,outstanding=%zu)\n",
            bullet_diagnostics.allocationAttempts,
            bullet_diagnostics.allocationFailures,
            bullet_diagnostics.successfulLaunches,
            bullet_diagnostics.freeCount,
            bullet_diagnostics.allocationAttempts >=
                    bullet_diagnostics.freeCount
                ? bullet_diagnostics.allocationAttempts -
                      bullet_diagnostics.freeCount
                : 0U);
    }
    printf(
        "player_weapon=(model=%d,saber=%d,color=%08x,"
        "outer=%zu,trail=%zu,core=%zu,attached=%zu,unmatched=%zu,"
        "width=%d..%d,length=%.1f..%.1f)\n",
        saber_diagnostics.playerModel,
        saber_diagnostics.expectsSaber,
        (unsigned)saber_diagnostics.outerColor,
        saber_diagnostics.outerDrawCount,
        saber_diagnostics.trailDrawCount,
        saber_diagnostics.matchedCoreDrawCount,
        saber_diagnostics.matchedAttachmentDrawCount,
        saber_diagnostics.unmatchedAttachmentDrawCount,
        saber_diagnostics.minimumOuterWidth,
        saber_diagnostics.maximumOuterWidth,
        saber_diagnostics.minimumBladeLength,
        saber_diagnostics.maximumBladeLength);
    printf(
        "player_weapon_action=(model=%d,saber=%d,frames=%zu,valid=%zu,"
        "invalid=%zu,attached=%zu,trails=%zu,width=%d..%d,"
        "length=%.1f..%.1f)\n",
        saber_action_diagnostics.playerModel,
        saber_action_diagnostics.expectsSaber,
        saber_action_diagnostics.actionFrames,
        saber_action_diagnostics.validActionFrames,
        saber_action_diagnostics.invalidActionFrames,
        saber_action_diagnostics.attachedBladeDrawCount,
        saber_action_diagnostics.trailDrawCount,
        saber_action_diagnostics.minimumOuterWidth,
        saber_action_diagnostics.maximumOuterWidth,
        saber_action_diagnostics.minimumBladeLength,
        saber_action_diagnostics.maximumBladeLength);
    printf(
        "second_player_weapon=(model=%d,saber=%d,color=%08x,"
        "outer=%zu,trail=%zu,core=%zu,attached=%zu,unmatched=%zu,"
        "width=%d..%d,length=%.1f..%.1f)\n",
        second_saber_diagnostics.playerModel,
        second_saber_diagnostics.expectsSaber,
        (unsigned)second_saber_diagnostics.outerColor,
        second_saber_diagnostics.outerDrawCount,
        second_saber_diagnostics.trailDrawCount,
        second_saber_diagnostics.matchedCoreDrawCount,
        second_saber_diagnostics.matchedAttachmentDrawCount,
        second_saber_diagnostics.unmatchedAttachmentDrawCount,
        second_saber_diagnostics.minimumOuterWidth,
        second_saber_diagnostics.maximumOuterWidth,
        second_saber_diagnostics.minimumBladeLength,
        second_saber_diagnostics.maximumBladeLength);
    printf(
        "second_player_weapon_action=(model=%d,saber=%d,frames=%zu,"
        "valid=%zu,invalid=%zu,attached=%zu,trails=%zu,width=%d..%d,"
        "length=%.1f..%.1f)\n",
        second_saber_action_diagnostics.playerModel,
        second_saber_action_diagnostics.expectsSaber,
        second_saber_action_diagnostics.actionFrames,
        second_saber_action_diagnostics.validActionFrames,
        second_saber_action_diagnostics.invalidActionFrames,
        second_saber_action_diagnostics.attachedBladeDrawCount,
        second_saber_action_diagnostics.trailDrawCount,
        second_saber_action_diagnostics.minimumOuterWidth,
        second_saber_action_diagnostics.maximumOuterWidth,
        second_saber_action_diagnostics.minimumBladeLength,
        second_saber_action_diagnostics.maximumBladeLength);
    printf(
        "second_player=(ready=%d,triangles=%zu,pixels=%zu)\n",
        jpb_GameRuntimeSecondPlayerReady(&runtime),
        jpb_GameRuntimeSecondPlayerRenderedTriangles(&runtime),
        jpb_GameRuntimeSecondPlayerRenderedPixels(&runtime));
    printf(
        "control_sources=(p1=%s,p2=%s,last=%s)\n",
        player1InputType == 0 ? "keyboard" : "xinput",
        player2InputType == 0 ? "keyboard" : "xinput",
        lastUsedInputType == 0 ? "keyboard" : "xinput");
    printf(
        "control_schemes=(p1=%s,p2=%s)\n",
        pc_control_scheme_name(OptionStruct.ControllerConfig[0]),
        pc_control_scheme_name(OptionStruct.ControllerConfig[1]));
    resource_second_player =
        runtime.secondPlayerState != NULL
            ? runtime.inactivePlayer
            : NULL;
    printf(
        "player_resources=(p1=energy:%d/%d,force:%d/%d,items:%d,"
        "force_owner:%s;p2=energy:%d/%d,force:%d/%d,items:%d,"
        "force_owner:%s)\n",
        game_gGetEnergy(runtime.player->playernum),
        game_gGetMaxEnergy(runtime.player->playernum),
        game_gGetForce(runtime.player->playernum),
        game_gGetMaxForce(runtime.player->playernum),
        game_gGetItemCount(runtime.player->playernum),
        pc_force_callback_name(runtime.player->pForceCallBack),
        resource_second_player != NULL
            ? game_gGetEnergy(resource_second_player->playernum)
            : 0,
        resource_second_player != NULL
            ? game_gGetMaxEnergy(resource_second_player->playernum)
            : 0,
        resource_second_player != NULL
            ? game_gGetForce(resource_second_player->playernum)
            : 0,
        resource_second_player != NULL
            ? game_gGetMaxForce(resource_second_player->playernum)
            : 0,
        resource_second_player != NULL
            ? game_gGetItemCount(resource_second_player->playernum)
            : 0,
        pc_force_callback_name(
            resource_second_player != NULL
                ? resource_second_player->pForceCallBack
                : NULL));
    printf(
        "player_lifecycle=(energy=%d/%d,min=%d,zero=%u,"
        "death=%u,afterlife=%u,exit=%u,death_game=%u,"
        "level_exit=%u,ground_delay=%u,timer=%u)\n",
        (int)runtime.playerInitialEnergy,
        game_gGetEnergy(runtime.player->playernum),
        (int)runtime.playerMinimumEnergy,
        (unsigned)runtime.playerEnergyZeroFrame,
        (unsigned)runtime.playerDeathFlagFrame,
        (unsigned)runtime.playerAfterlifeFlagFrame,
        (unsigned)runtime.playerExitFlagFrame,
        (unsigned)runtime.playerDeathGameFlagFrame,
        (unsigned)runtime.levelExitStateFrame,
        (unsigned)runtime.player->groundDelay,
        (unsigned)gGlobalTimer);
    printf(
        "player_collision=(radius=%d,height=%d,maxledge=%d)\n",
        (int)runtime.physics->radius,
        (int)runtime.physics->height,
        (int)runtime.physics->maxledge);
    printf(
        "player_framing=(samples=%u,onscreen=%u,offscreen=%u,"
        "transitions=%u,final=%u,world=%d/%d/%d,"
        "screen=%d/%d,clipped=%d/%d,alpha=%d)\n",
        (unsigned)runtime.playerOnscreenSampleCount,
        (unsigned)runtime.playerOnscreenFrameCount,
        (unsigned)runtime.playerOffscreenFrameCount,
        (unsigned)runtime.playerOnscreenTransitionCount,
        (unsigned)runtime.lastPlayerOnscreen,
        (int)runtime.playerOffscreenWorldX,
        (int)runtime.playerOffscreenWorldY,
        (int)runtime.playerOffscreenWorldZ,
        (int)runtime.playerOffscreenScreenX,
        (int)runtime.playerOffscreenScreenY,
        (int)runtime.playerOffscreenClippedX,
        (int)runtime.playerOffscreenClippedY,
        (int)runtime.playerOffscreenAlpha);
    printf(
        "control_contract=(game_flags=%08x,orbit=%.3f,"
        "p1_source=%s,p2_source=%s,"
        "p1=pressed:%u,held:%u,releases:%u,bits:%08x/%08x/%08x;"
        "p2=pressed:%u,held:%u,releases:%u,bits:%08x/%08x/%08x)\n",
        (unsigned)GameStruct.GameState,
        runtime.orbitDistance,
        player1InputType == 0 ? "keyboard" : "xinput",
        player2InputType == 0 ? "keyboard" : "xinput",
        (unsigned)runtime.controlPressedFrameCount[0],
        (unsigned)runtime.controlHeldFrameCount[0],
        (unsigned)runtime.controlReleaseEventCount[0],
        (unsigned)runtime.controlObservedPressedBits[0],
        (unsigned)runtime.controlObservedHeldBits[0],
        (unsigned)runtime.controlObservedReleasedBits[0],
        (unsigned)runtime.controlPressedFrameCount[1],
        (unsigned)runtime.controlHeldFrameCount[1],
        (unsigned)runtime.controlReleaseEventCount[1],
        (unsigned)runtime.controlObservedPressedBits[1],
        (unsigned)runtime.controlObservedHeldBits[1],
        (unsigned)runtime.controlObservedReleasedBits[1]);
    printf(
        "control_edges=(p1=pressed_frames:%u,held_frames:%u,"
        "release_events:%u,pressed_bits:%08x,held_bits:%08x,"
        "released_bits:%08x,lock_toggles:%u,lock:%u,motion:%d,"
        "locomotion:%u/%d,direction:%u,axis:%.5f/%.5f,"
        "camera:%d,desired:%d,facing:%d;"
        "p2=pressed_frames:%u,held_frames:%u,release_events:%u,"
        "pressed_bits:%08x,held_bits:%08x,released_bits:%08x,"
        "lock_toggles:%u,lock:%u,motion:%d,locomotion:%u/%d,"
        "direction:%u,axis:%.5f/%.5f,camera:%d,desired:%d,"
        "facing:%d)\n",
        (unsigned)runtime.controlPressedFrameCount[0],
        (unsigned)runtime.controlHeldFrameCount[0],
        (unsigned)runtime.controlReleaseEventCount[0],
        (unsigned)runtime.controlObservedPressedBits[0],
        (unsigned)runtime.controlObservedHeldBits[0],
        (unsigned)runtime.controlObservedReleasedBits[0],
        (unsigned)runtime.controlLockToggleCount[0],
        (unsigned)runtime.controlLockActive[0],
        (int)runtime.lastControlMotion[0],
        (unsigned)runtime.controlLocomotionFrameCount[0],
        (int)runtime.lastControlLocomotionMotion[0],
        (unsigned)runtime.controlDirectionalFrameCount[0],
        runtime.lastControlAxisX[0],
        runtime.lastControlAxisY[0],
        (int)runtime.lastControlCameraAngle[0],
        (int)runtime.lastControlDesiredFacing[0],
        (int)runtime.lastControlFacing[0],
        (unsigned)runtime.controlPressedFrameCount[1],
        (unsigned)runtime.controlHeldFrameCount[1],
        (unsigned)runtime.controlReleaseEventCount[1],
        (unsigned)runtime.controlObservedPressedBits[1],
        (unsigned)runtime.controlObservedHeldBits[1],
        (unsigned)runtime.controlObservedReleasedBits[1],
        (unsigned)runtime.controlLockToggleCount[1],
        (unsigned)runtime.controlLockActive[1],
        (int)runtime.lastControlMotion[1],
        (unsigned)runtime.controlLocomotionFrameCount[1],
        (int)runtime.lastControlLocomotionMotion[1],
        (unsigned)runtime.controlDirectionalFrameCount[1],
        runtime.lastControlAxisX[1],
        runtime.lastControlAxisY[1],
        (int)runtime.lastControlCameraAngle[1],
        (int)runtime.lastControlDesiredFacing[1],
        (int)runtime.lastControlFacing[1]);
    printf(
        "frames=%d mode=%s strips=%zu vertices=%zu streets_cull=%d "
        "triangles=%zu lines=%zu pixels=%zu streets_culled=%zu "
        "transparent=(triangles=%zu,pixels=%zu,glass=%zu/%zu) "
        "model_triangles=%zu model_lines=%zu model_pixels=%zu "
        "player_visible_frames=%u "
        "text=%zu/%zu/%zu/%zu/%d/%dx%d "
        "draw3d_text=%zu/%zu "
        "sprite_display=%zu/%zu "
        "psx_texture=%zu/%zu "
        "player_hud=%zu/%zu/%zu "
        "screen_alpha=%zu/%zu/%zu/%zu "
        "saber_glow=%zu/%zu cylinders=%zu "
        "screen_poly=%zu/%zu/%zu capacity=%zu "
        "water_poly=%zu/%zu "
        "powerups=%zu/%zu/%zu/models:%zu/%zu "
        "camera=(dolly=%d,flags=%08x,initial=%d,unique=%u,transitions=%u,"
        "authored=%u,collision=%.4f/%u,lead=%d/%d/%d,dot=%d) "
        "camera_world=(%d,%d,%d) "
        "target=%s(%.1f,%.1f,%.3f) "
        "view=(%.1f,%.1f,%.1f) "
        "camera_state=(type=%d,view=0x%08x,"
        "angles=%d,%d->%d,%d,"
        "focus=%d,%d,%d->%d,%d,%d) "
        "motion=%d authored=%d decoded=%u tween_frames=%u "
        "model_nodes=%zu posed=%d "
        "locomotion_frames=%u last_locomotion_motion=%d "
        "damage_motion_frames=%u last_damage_motion=%d "
        "running_attack_frames=%u last_running_attack_motion=%d "
        "passive_motion_reports=%u "
        "hot_frames=%u hot_peak=%u "
        "hot_target=(distance=%u,radius=%d,nodes=%d/%d) "
        "hot_nodes=(12:%u/%d/%d,17:%u/%d/%d,"
        "18:%u/%d/%d,19:%u/%d/%d) "
        "anim_frame=%d root=(%d,%d,%d) "
        "physics=(%.1f,%.1f,%.1f,facing=%d) "
        "movement=(%.1f,%.1f,%.1f) "
        "current=(%.1f,%.1f,%.1f) constant=(%.1f,%.1f,%.1f) "
        "move_mode=%d flags=%08x pad=(%08x,%08x) lock=%u "
        "player_flags=%08x lock_target=(active=%d,id=%d) "
        "motion0_flags=%08x "
        "motion2=(seq=%u,lock=%u,funct=%d,flags=%08x) "
        "motion15=(flags=%08x,attack=%08x,damage=%u) "
        "motion21=(flags=%08x,attack=%08x,damage=%u) "
        "player_ai=(attached=%d,transitions=%u/%u,last=%d/%d) "
        "player_ai_timing=(frames=%u/%u,ai=%d) "
        "enemy=(actors=%zu/%zu/%zu,"
        "classes=%zu/%zu/%zu/%zu/%zu/%zu,helper_skips=%zu,"
        "id=%d,placement=%d,"
        "motion=%d/anim=%d,"
        "damage_motion=%d,flags=%08x,decoded=%u,scheduler=%u,"
        "authored_ai=%u,boundary=%u/0x%03x,"
        "nodes=%zu,posed=%d,triangles=%zu,pixels=%zu,"
        "physics=%.1f,%.1f,%.1f/mode:%d/flags:%08x/object:%d/"
        "mov:%.1f,%.1f,%.1f/scale:%d,"
        "hits=%u,pending=%u,"
        "damage_processed=%u,energy=%d/%d,"
        "reaction=(motion=%d,frames=%u,recoil=%u/%.1f))\n",
        frame_count,
        runtime.topView ? "top" : "game-camera",
        runtime.scene.strips,
        runtime.scene.vertices,
        runtime.scene.streetsCullMapReady,
        stats.triangles,
        stats.lines,
        stats.pixels,
        stats.levelCulledTriangles,
        stats.levelTransparentTriangles,
        stats.levelTransparentPixels,
        stats.levelGlassTriangles,
        stats.levelGlassPixels,
        stats.modelTriangles,
        stats.modelLines,
        stats.modelPixels,
        (unsigned)runtime.playerVisibleFrameCount,
        runtime.textDrawCount,
        runtime.textTrueTypeDrawCount,
        runtime.textFailedDrawCount,
        runtime.textDrawCompositePixelCount,
        runtime.maximumTextPointSize,
        runtime.maximumTextMeasuredWidth,
        runtime.maximumTextMeasuredHeight,
        runtime.draw3dTextDrawCount,
        runtime.draw3dTextDroppedCount,
        runtime.spriteDisplayDrawCount,
        runtime.spriteDisplayDroppedCount,
        runtime.psxTextureDrawCount,
        runtime.psxTextureDrawDroppedCount,
        runtime.playerHudTileDrawCount,
        runtime.playerHudTileDroppedCount,
        runtime.playerHudTileCompositePixelCount,
        runtime.screenDrawTextureAlphaModulatedPixelCount,
        runtime.itemHudTextureAlphaModulatedPixelCount,
        runtime.creditHudTextureAlphaModulatedPixelCount,
        runtime.rescueHudTextureAlphaModulatedPixelCount,
        runtime.glowDrawCount,
        runtime.glowDrawDroppedCount,
        runtime.cylinderDrawCount,
        runtime.screenPolyDrawCount,
        runtime.screenPolyDroppedCount,
        runtime.screenPolyCompositePixelCount,
        runtime.screenPolyCapacity,
        runtime.waterPolyDrawCount,
        runtime.waterPolyCompositePixelCount,
        runtime.powerupCount,
        runtime.powerupDrawCount,
        runtime.powerupCollectedCount,
        runtime.powerupModelDrawCount,
        runtime.powerupModelPixelCount,
        (int)runtime.authoredCameraDolly,
        (unsigned)runtime.authoredCameraDollyFlags,
        (int)runtime.initialAuthoredCameraDolly,
        (unsigned)runtime.authoredCameraUniqueDollyCount,
        (unsigned)runtime.authoredCameraDollyTransitionCount,
        (unsigned)runtime.authoredCameraFrameCount,
        (double)runtime.cameraCollisionFraction,
        (unsigned)runtime.cameraCollisionFrameCount,
        (int)runtime.authoredCameraLeadX,
        (int)runtime.authoredCameraLeadY,
        (int)runtime.authoredCameraLeadZ,
        (int)runtime.authoredCameraLeadDot,
        -(int)runtime.environment.pos.vx,
        -(int)runtime.environment.pos.vy,
        -(int)runtime.environment.pos.vz,
        target_clipped ? "clipped" : "visible",
        target_screen.vx,
        target_screen.vy,
        target_screen.vz,
        target_view.vx,
        target_view.vy,
        target_view.vz,
        camera_GetCurrentCameraType(),
        (unsigned)runtime.camera.viewType,
        runtime.environment.angle.vx,
        runtime.environment.angle.vy,
        runtime.camera.angleDest.vx,
        runtime.camera.angleDest.vy,
        (int)runtime.camera.focus.vx,
        (int)runtime.camera.focus.vy,
        (int)runtime.camera.focus.vz,
        (int)runtime.camera.focusDest.vx,
        (int)runtime.camera.focusDest.vy,
        (int)runtime.camera.focusDest.vz,
        (int)runtime.player->currentMotion,
        runtime.authoredMotionReady,
        (unsigned)runtime.decodedFrameCount,
        (unsigned)runtime.authoredTweenFrameCount,
        runtime.bmdView.node_count,
        runtime.authoredPoseReady,
        (unsigned)runtime.authoredLocomotionMotionFrameCount,
        (int)runtime.lastAuthoredLocomotionMotion,
        (unsigned)runtime.authoredDamageMotionFrameCount,
        (int)runtime.lastAuthoredDamageMotion,
        (unsigned)runtime.authoredRunningAttackFrameCount,
        (int)runtime.lastAuthoredRunningAttackMotion,
        (unsigned)runtime.passiveMotionReportFrameCount,
        (unsigned)runtime.authoredHotFrameCount,
        (unsigned)runtime.authoredHotNodePeak,
        (unsigned)runtime.closestHotTargetNodeDistance,
        runtime.closestHotTargetCollisionRadius,
        (int)runtime.closestHotNodeId,
        (int)runtime.closestTargetNodeId,
        (unsigned)
            runtime.closestHotTargetDistanceByNode[12],
        runtime.hotTargetCollisionRadiusByNode[12],
        (int)runtime.closestTargetNodeByHotNode[12],
        (unsigned)
            runtime.closestHotTargetDistanceByNode[17],
        runtime.hotTargetCollisionRadiusByNode[17],
        (int)runtime.closestTargetNodeByHotNode[17],
        (unsigned)
            runtime.closestHotTargetDistanceByNode[18],
        runtime.hotTargetCollisionRadiusByNode[18],
        (int)runtime.closestTargetNodeByHotNode[18],
        (unsigned)
            runtime.closestHotTargetDistanceByNode[19],
        runtime.hotTargetCollisionRadiusByNode[19],
        (int)runtime.closestTargetNodeByHotNode[19],
        runtime.animation != NULL
            ? runtime.animation->animFrameIndex /
                  JPB_FIXED_ONE
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->v3RootTranslation.vx
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->v3RootTranslation.vy
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->v3RootTranslation.vz
            : 0,
        runtime.physics->pos.vx,
        runtime.physics->pos.vy,
        runtime.physics->pos.vz,
        runtime.physics->angle.vy,
        runtime.physics->mov.vx,
        runtime.physics->mov.vy,
        runtime.physics->mov.vz,
        runtime.physics->currentmov.vx,
        runtime.physics->currentmov.vy,
        runtime.physics->currentmov.vz,
        runtime.physics->constmov.vx,
        runtime.physics->constmov.vy,
        runtime.physics->constmov.vz,
        (int)runtime.physics->movemode,
        (unsigned)runtime.physics->flags,
        (unsigned)runtime.player->playerPad.cpad[0],
        (unsigned)runtime.player->playerPad.cpad[1],
        (unsigned)runtime.animation->Lock,
        (unsigned)runtime.player->pFlags,
        runtime.player->locked != NULL,
        runtime.player->locked != NULL
            ? (int)runtime.player->locked->playerID
            : -1,
        (unsigned)runtime.player->paMotions[0].motionFlags,
        (unsigned)runtime.player->paMotions[2].Seq,
        (unsigned)runtime.player->paMotions[2].Lock,
        (int)runtime.player->paMotions[2].FunctPtr,
        (unsigned)runtime.player->paMotions[2].motionFlags,
        (unsigned)runtime.player->paMotions[15].motionFlags,
        (unsigned)runtime.player->paMotions[15].attackFlags,
        (unsigned)runtime.player->paMotions[15].Damage,
        (unsigned)runtime.player->paMotions[21].motionFlags,
        (unsigned)runtime.player->paMotions[21].attackFlags,
        (unsigned)runtime.player->paMotions[21].Damage,
        runtime.player->pEnemy != NULL,
        (unsigned)runtime.playerAuthoredAiAttachCount,
        (unsigned)runtime.playerAuthoredAiReleaseCount,
        (int)runtime.lastPlayerAuthoredAiEnemyId,
        (int)runtime.lastPlayerAuthoredAiOwnerType,
        (unsigned)runtime.playerAuthoredAiAttachFrame,
        (unsigned)runtime.playerAuthoredAiReleaseFrame,
        (int)runtime.lastPlayerAuthoredAiNumber,
        runtime.enemyActorCount,
        runtime.enemyActorPeakCount,
        runtime.enemySpawnCount,
        runtime.enemyLoadedClassCount,
        runtime.enemyPlacedClassCount,
        runtime.enemyActiveClassCount,
        runtime.enemyActiveClassPeakCount,
        runtime.enemyActivatedClassCount,
        runtime.enemyRenderedClassCount,
        runtime.enemyHelperRenderSkipCount,
        runtime.enemyPlayer != NULL
            ? (int)runtime.enemyPlayer->playerID
            : -1,
        runtime.enemy != NULL ? runtime.enemy->enemyNum : -1,
        runtime.enemyPlayer != NULL
            ? (int)runtime.enemyPlayer->currentMotion
            : -1,
        (int)runtime.enemyAnimationMotion,
        (int)runtime.lastEnemyDamageMotion,
        runtime.enemyPlayer != NULL
            ? (unsigned)runtime.enemyPlayer->pFlags
            : 0u,
        (unsigned)runtime.enemyDecodedFrameCount,
        (unsigned)runtime.enemyKungfuSchedulerFrameCount,
        (unsigned)runtime.enemyAuthoredOpcodeFrameCount,
        (unsigned)runtime.enemyOpcodeBoundaryFrameCount,
        (unsigned)runtime.enemyOpcodeBoundary,
        runtime.enemyBmdView.node_count,
        runtime.enemyAuthoredPoseReady,
        runtime.enemyRenderedTriangles,
        runtime.enemyRenderedPixels,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->pos.vx
            : 0.0f,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->pos.vy
            : 0.0f,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->pos.vz
            : 0.0f,
        runtime.enemyPhysics != NULL
            ? (int)runtime.enemyPhysics->movemode
            : -1,
        runtime.enemyPhysics != NULL
            ? (unsigned)runtime.enemyPhysics->flags
            : 0u,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->physicsRoot.objectID
            : -1,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->mov.vx
            : 0.0f,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->mov.vy
            : 0.0f,
        runtime.enemyPhysics != NULL
            ? runtime.enemyPhysics->mov.vz
            : 0.0f,
        runtime.enemyModel.v3Scale.vx,
        (unsigned)runtime.combatHitCount,
        runtime.enemyPlayer != NULL
            ? (unsigned)runtime.enemyPlayer->hitNumber
            : 0u,
        (unsigned)runtime.enemyDamageProcessedCount,
        (int)runtime.enemyMinimumEnergy,
        (int)runtime.enemyInitialEnergy,
        (int)runtime.lastEnemyReactionMotion,
        (unsigned)runtime.enemyReactionMotionFrameCount,
        (unsigned)runtime.enemyRecoilReactionCount,
        runtime.lastEnemyRecoil);
    printf(
        "player_pose_heading=(physics=%d,%d,%d,scene=%d,%d,%d,"
        "face=%d,%d,%d,root_joint=%d,%d,%d,"
        "motion=%d,ai=%d,waypoint=%d,destination=%d,%d,%d)\n",
        runtime.physics->angle.vx,
        runtime.physics->angle.vy,
        runtime.physics->angle.vz,
        runtime.actorScene->v3WorldAngle.vx,
        runtime.actorScene->v3WorldAngle.vy,
        runtime.actorScene->v3WorldAngle.vz,
        runtime.physics->face.vx,
        runtime.physics->face.vy,
        runtime.physics->face.vz,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vx
            : 0,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vy
            : 0,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vz
            : 0,
        (int)runtime.player->currentMotion,
        runtime.player->pEnemy != NULL
            ? (int)runtime.player->pEnemy->aiNum
            : -1,
        runtime.player->pEnemy != NULL
            ? runtime.player->pEnemy->lastWayPoint
            : -1,
        runtime.player->pEnemy != NULL
            ? runtime.player->pEnemy->destination.vx
            : 0,
        runtime.player->pEnemy != NULL
            ? runtime.player->pEnemy->destination.vy
            : 0,
        runtime.player->pEnemy != NULL
            ? runtime.player->pEnemy->destination.vz
            : 0);
    printf(
        "player_anim_transition=(motion=%d,previous=%d,sequence=%d,"
        "frame=%d,tween=%u,left=%u,lock=%u,flags=%08x,"
        "joint0=%d,%d,%d,joint1=%d,%d,%d,"
        "model_root_id=%d,model_root_rotation=%d,%d,%d,"
        "idle=twin:%u/twout:%u/cutin:%u/cutout:%u/disp:%u/lock:%u)\n",
        (int)runtime.player->currentMotion,
        (int)runtime.player->previousMotion,
        runtime.animation != NULL &&
                runtime.animation->pMotion != NULL
            ? (int)runtime.animation->pMotion->Seq
            : -1,
        runtime.animation != NULL
            ? runtime.animation->animFrameIndex
            : 0,
        runtime.animation != NULL
            ? (unsigned)runtime.animation->tweenLevel
            : 0u,
        runtime.animation != NULL
            ? (unsigned)runtime.animation->tweenFramesLeft
            : 0u,
        runtime.animation != NULL
            ? (unsigned)runtime.animation->Lock
            : 0u,
        runtime.animation != NULL
            ? (unsigned)runtime.animation->animFlags
            : 0u,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[0].vx
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[0].vy
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[0].vz
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[1].vx
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[1].vy
            : 0,
        runtime.authoredFrameReady
            ? runtime.animation->pCurrentAnimFrame
                  ->av3JointAngle[1].vz
            : 0,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->id
            : -1,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vx
            : 0,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vy
            : 0,
        runtime.actorModel.pRootNode != NULL
            ? runtime.actorModel.pRootNode->v3CurrentRotation.vz
            : 0,
        (unsigned)runtime.player->paMotions[0].twin,
        (unsigned)runtime.player->paMotions[0].twout,
        (unsigned)runtime.player->paMotions[0].cutin,
        (unsigned)runtime.player->paMotions[0].cutout,
        (unsigned)runtime.player->paMotions[0].disp,
        (unsigned)runtime.player->paMotions[0].Lock);
    pc_print_screen_draw_trace(&runtime);
    pc_print_screen_poly_trace(&runtime);
    pc_print_text_draw_trace(&runtime);
    pc_print_draw3d_text_trace(&runtime);
    pc_print_sprite_display_trace(&runtime);
    pc_print_psx_texture_draw_trace(&runtime);
cleanup:
    if (achievement_harness_installed) {
        jpb_PlatformSetAchievementHooks(NULL, NULL);
        achievement_harness_installed = 0;
    }
    if (steam_services_initialized) {
        jpb_PlatformShutdownSteamServices();
        steam_services_initialized = 0;
    }
    pc_retail_replay_close(&input);
    if (input_trail_file != NULL) {
        fclose(input_trail_file);
        input_trail_file = NULL;
    }
    if (result == JPB_GAME_RUNTIME_OK &&
        input.persistenceEnabled) {
        JPBSaveResult save_result =
            jpb_SaveOptionsWriteFile(input.optionsPath);

        if (save_result != JPB_SAVE_OK) {
            fprintf(
                stderr,
                "options save failed (%s): %s\n",
                pc_save_result_name(save_result),
                input.optionsPath);
        }
    }
    jpb_PCAudioDestroy(audio);
    pc_movie_playback_shutdown(&movie_playback);
    jpb_SoftwareFreeOwnedLevelMesh(&jpx_hardware_level);
    jpb_PCLog("animation blending milliseconds=%.1f p1_transitions=%u p2_transitions=%u enemy_transitions=%u",
        jpb_AnimationBlendSeconds() * 1000.0f, runtime.animationBlend.transitions,
        runtime.secondPlayerBlendTransitions, runtime.enemyBlendTransitions);
    jpb_GameRuntimeShutdown(&runtime);
    pc_release_menu_textures(menu_texture_cache);
    free(menu_texture_cache);
#if defined(JPB_PC_HAS_UFBX)
    if (fbx_level_loaded) {
        jpb_PCFreeFbxLevel(&fbx_level);
    }
#endif
    jpb_InputSetProvider(NULL, NULL);
    jpb_InputSetRumbleProvider(NULL, NULL);
    jpb_InputSetKeyPressedProvider(NULL, NULL);
    jpb_InputSetJoystickCountProvider(NULL, NULL);
    jpb_BrainutlSetCheatChordProvider(NULL, NULL);
    jpb_MenuSetPlatformHooks(NULL, NULL);
    jpb_WHookSetGetWindowSizeHook(NULL, NULL);
    jpb_PCXInputShutdown(&input.xinput);
    free(title_pixels);
    free(pixels);
    exit_code = result == JPB_GAME_RUNTIME_OK ? 0 : 5;
    jpb_PCLogStop(exit_code);
    return exit_code;
}
