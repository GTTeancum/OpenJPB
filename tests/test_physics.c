#include "jpb/anim.h"
#include "jpb/bmd.h"
#include "jpb/camera.h"
#include "jpb/collision.h"
#include "jpb/console.h"
#include "jpb/cube.h"
#include "jpb/effects.h"
#include "jpb/flex.h"
#include "jpb/filesys.h"
#include "jpb/game.h"
#include "jpb/globalarrays.h"
#include "jpb/jonny.h"
#include "jpb/physics.h"
#include "jpb/alloc.h"
#include "jpb/model.h"
#include "jpb/player.h"
#include "jpb/scene.h"
#include "jpb/sound.h"
#include "jpb/sprite.h"
#include "jpb/vehicle.h"
#include "jpb/world.h"
#include "jpb/wrender.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(                                                         \
                stderr,                                                      \
                "CHECK failed at %s:%d: %s\n",                               \
                __FILE__,                                                    \
                __LINE__,                                                    \
                #condition);                                                 \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static int32_t pack_solid_vector(int x, int y, int z)
{
    uint32_t packed =
        ((uint32_t)x & UINT32_C(0x3ff)) |
        (((uint32_t)y & UINT32_C(0x3ff)) << 10) |
        (((uint32_t)z & UINT32_C(0x3ff)) << 20);

    return (int32_t)packed;
}

static int test_debug_player_model_owner(void)
{
    physicsObject physics;
    sceneObject scene;
    modelObject model;
    Mnode node;
    int32_t old_scene_ready = gSCENE_READY;
    uint8_t old_ai_debug = OptionStruct.AIDebug;

    memset(&physics, 0, sizeof(physics));
    memset(&scene, 0, sizeof(scene));
    memset(&model, 0, sizeof(model));
    memset(&node, 0, sizeof(node));
    physics.physicsRoot.pParent = &scene.sceneRoot;
    scene.pModel = &model.modelRoot;
    model.modelRoot.objectID = 19;
    node.id = (modelNodeId)(NODE_DYNAMIC | 8);
    coll_gRegisterNode(model.modelRoot.objectID, &node);

    gSCENE_READY = 1;
    OptionStruct.AIDebug = 1;
    DebugPlayer(&physics);
    gSCENE_READY = old_scene_ready;
    OptionStruct.AIDebug = old_ai_debug;
    return 0;
}

static int test_mesh_console_commands(void)
{
    char hide_argument[] = "4";
    char show_argument[] = "5";
    char question_argument[] = "?";
    char *hide_arguments[] = {hide_argument};
    char *show_arguments[] = {show_argument};
    char *question_arguments[] = {question_argument};
    int integer_arguments[] = {4};
    int row;

    cullmesh[4] = 1;
    CHECK(console_HideMeshCommand(
              1, hide_arguments, integer_arguments, NULL) == 4);
    CHECK(cullmesh[4] == 0);
    integer_arguments[0] = 5;
    cullmesh[5] = 0;
    CHECK(console_ShowMeshCommand(
              1, show_arguments, integer_arguments, NULL) == 5);
    CHECK(cullmesh[5] == 1);

    row = jpb_ConsoleBufferRow();
    (void)console_HideMeshCommand(
        1, question_arguments, integer_arguments, NULL);
    CHECK(strcmp(
              jpb_ConsoleBufferLine((size_t)(uint8_t)(row + 1)),
              "usage: hidemesh [n|all]") == 0);
    row = jpb_ConsoleBufferRow();
    (void)console_ShowMeshCommand(0, NULL, integer_arguments, NULL);
    CHECK(strcmp(
              jpb_ConsoleBufferLine((size_t)(uint8_t)(row + 1)),
              "usage: showmesh [n|all]") == 0);
    return 0;
}

static void connect_actor(
    objectRoot *actor, sceneObject *scene, physicsObject *physics)
{
    memset(actor, 0, sizeof(*actor));
    memset(scene, 0, sizeof(*scene));
    memset(physics, 0, sizeof(*physics));
    actor->pParent = &scene->sceneRoot;
    scene->pPhysics = &physics->physicsRoot;
}

static void connect_complete_actor(
    objectRoot *actor,
    sceneObject *scene,
    modelObject *model,
    physicsObject *physics,
    animObject *animation,
    playerObject *player);

static int test_trajectory_callback(
    int32_t *arguments, playerObject *player)
{
    (void)arguments;
    (void)player;
    return 0;
}

typedef struct TestSoundStopCapture {
    uint16_t handles[2];
    int count;
} TestSoundStopCapture;

static void test_sound_stop_hook(
    uint16_t handle, void *user_data)
{
    TestSoundStopCapture *capture =
        (TestSoundStopCapture *)user_data;

    if (capture->count < 2) {
        capture->handles[capture->count] = handle;
    }
    ++capture->count;
}

static int test_public_state_conversion(void)
{
    physicsObject physics;

    memset(&physics, 0x5a, sizeof(physics));
    physics.angle.vx = 0x12345;
    physics.angle.vy = -2;
    physics.angle.vz = 0x7fff;
    physics.pos.vx = 12.75f;
    physics.pos.vy = -8.75f;
    physics.pos.vz = 32767.9f;
    physics.mov.vx = 1.9f;
    physics.mov.vy = -2.9f;
    physics.mov.vz = 3.1f;
    UpdatePublicVars(&physics);

    CHECK(physics.svangle.vx == (int16_t)0x2345);
    CHECK(physics.svangle.vy == -2);
    CHECK(physics.svangle.vz == 0x7fff);
    CHECK(physics.svpos.vx == 12);
    CHECK(physics.svpos.vy == -8);
    CHECK(physics.svpos.vz == 32767);
    CHECK(physics.svmov.vx == 1);
    CHECK(physics.svmov.vy == -2);
    CHECK(physics.svmov.vz == 3);
    CHECK(physics.vpos.vx == 12);
    CHECK(physics.vpos.vy == -8);
    CHECK(physics.vpos.vz == 32767);
    CHECK(physics.vpos.pad == 0x5a5a5a5a);
    return 0;
}

static int test_update_scene_object(void)
{
    physicsObject *physics;
    physicsObject *target_physics;
    sceneObject *scene;
    sceneObject *target_scene;
    playerObject *player;
    playerObject *target;
    int expected_facing;

    CHECK(jpb_PhysicsUpdateSceneObject(NULL) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);
    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    memset(gaPlayerData, 0, sizeof(gaPlayerData));

    physics = &maPhysicsData[0];
    target_physics = &maPhysicsData[1];
    scene = &maSceneData[0];
    target_scene = &maSceneData[1];
    player = &gaPlayerData[0];
    target = &gaPlayerData[1];

    physics->physicsRoot.objectID = 0;
    physics->physicsRoot.pParent = &scene->sceneRoot;
    scene->pPhysics = &physics->physicsRoot;
    scene->pPlayer = &player->playerRoot;
    player->playerRoot.objectID = 0;
    player->playerRoot.pParent = &scene->sceneRoot;
    player->locked = target;

    target_physics->physicsRoot.objectID = 1;
    target_physics->physicsRoot.pParent =
        &target_scene->sceneRoot;
    target_scene->pPhysics =
        &target_physics->physicsRoot;
    target_scene->pPlayer = &target->playerRoot;
    target->playerRoot.objectID = 1;
    target->playerRoot.pParent =
        &target_scene->sceneRoot;

    physics->vpos.vx = -25;
    physics->vpos.vz = 40;
    target_physics->vpos.vx = 75;
    target_physics->vpos.vz = -60;
    physics->pos.vx = 12.75f;
    physics->pos.vy = 100.5f;
    physics->pos.vz = -30.25f;
    physics->angle.vx = 11;
    physics->angle.vy = 22;
    physics->angle.vz = 33;
    physics->airGround = -100.0f;
    physics->validairground = -500.0f;
    player->pFlags = UINT32_C(0x00400000);
    expected_facing = ratan2(100, -100) & 0x0fff;

    CHECK(jpb_PhysicsUpdateSceneObject(physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics->angle.vy == expected_facing);
    CHECK(physics->vpos.vx == 12);
    CHECK(physics->vpos.vy == 100);
    CHECK(physics->vpos.vz == -30);
    CHECK(scene->v3WorldAngle.vx == 11);
    CHECK(scene->v3WorldAngle.vy ==
          (int16_t)expected_facing);
    CHECK(scene->v3WorldAngle.vz == 33);
    CHECK(scene->v3WorldPosition.vx == 12);
    CHECK(scene->v3WorldPosition.vy == 100);
    CHECK(scene->v3WorldPosition.vz == -30);
    CHECK(physics->validairground == -100.0f);

    player->pFlags = UINT32_C(0x00080000);
    physics->face.vx = 101;
    physics->face.vy = 202;
    physics->face.vz = 303;
    physics->pos.vy = 700.0f;
    physics->airGround = 100.0f;
    physics->validairground = 55.0f;

    CHECK(jpb_PhysicsUpdateSceneObject(physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(scene->v3WorldAngle.vx == 101);
    CHECK(scene->v3WorldAngle.vy == 202);
    CHECK(scene->v3WorldAngle.vz == 303);
    CHECK(physics->validairground == 55.0f);

    physics->physicsRoot.pParent = NULL;
    CHECK(jpb_PhysicsUpdateSceneObject(physics) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);
    return 0;
}

static int test_set_recoil(void)
{
    playerObject player = {0};
    playerObject target = {0};
    sceneObject scene = {0};
    sceneObject target_scene = {0};
    physicsObject physics = {0};
    physicsObject target_physics = {0};
    int expected_facing;

    player.playerRoot.pParent = &scene.sceneRoot;
    scene.pPhysics = &physics.physicsRoot;
    player.target = &target;
    target.playerRoot.pParent = &target_scene.sceneRoot;
    target_scene.pPhysics = &target_physics.physicsRoot;
    physics.vpos.vx = -25;
    physics.vpos.vz = 40;
    target_physics.vpos.vx = 75;
    target_physics.vpos.vz = -60;
    physics.constmov.vz = 10.0f;
    expected_facing = ratan2(100, -100) & 0x0fff;

    physics_gSetRecoil(&player, 12, 7, 0);
    CHECK(physics.angle.vy == expected_facing);
    CHECK(physics.constmov.vz == 22.0f);
    CHECK(physics.accel.vz == 7.0f);

    physics.angle.vy = 123;
    physics_gSetRecoil(&player, 5, -1, 1);
    CHECK(physics.angle.vy == 123);
    CHECK(physics.constmov.vz == 17.0f);
    CHECK(physics.accel.vz == 0.0f);

    player.target = NULL;
    physics_gSetRecoil(&player, 3, 2, 0);
    CHECK(physics.angle.vy == 0);
    CHECK(physics.constmov.vz == 20.0f);
    CHECK(physics.accel.vz == 2.0f);

    physics.flags = UINT32_C(0x00400000);
    physics.angle.vy = 321;
    physics_gSetRecoil(&player, 99, 99, 0);
    CHECK(physics.angle.vy == 321);
    CHECK(physics.constmov.vz == 20.0f);
    CHECK(physics.accel.vz == 2.0f);
    return 0;
}

static int test_driver_state_sync(void)
{
    physicsObject *driver;
    physicsObject *driven;
    playerObject *player;
    int32_t cube = 1;
    int32_t entry = 2;
    int32_t poly = 3;

    physics_gInitObjects(0);
    memset(gaPlayerData, 0, sizeof(gaPlayerData));
    CHECK(jpb_PhysicsSyncDriverState(-1) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);
    CHECK(jpb_PhysicsSyncDriverState(2) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);

    player = &gaPlayerData[0];
    driver = &maPhysicsData[0];
    driven = &maPhysicsData[5];
    player->playerRoot.objectID = 0;
    driver->flags = UINT32_C(0x00000025);
    driven->pos.vx = 10.0f;
    driven->pos.vy = 20.0f;
    driven->pos.vz = 30.0f;
    driven->angle.vx = 100;
    driven->angle.vy = 200;
    driven->angle.vz = 300;
    driven->mov.vx = 1.0f;
    driven->mov.vy = 2.0f;
    driven->mov.vz = 3.0f;
    driven->mapinfo.cube = &cube;
    driven->mapinfo.entry = &entry;
    driven->mapinfo.poly = &poly;

    CHECK(jpb_PhysicsSyncDriverState(0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(driver->pos.vx == 10.0f);
    CHECK(driver->pos.vy == 20.0f);
    CHECK(driver->pos.vz == 30.0f);
    CHECK(driver->angle.vx == 100);
    CHECK(driver->angle.vy == 200);
    CHECK(driver->angle.vz == 300);
    CHECK(driver->mov.vx == 1.0f);
    CHECK(driver->mov.vy == 2.0f);
    CHECK(driver->mov.vz == 3.0f);
    CHECK(driver->mapinfo.cube == &cube);
    CHECK(driver->mapinfo.entry == &entry);
    CHECK(driver->mapinfo.poly == &poly);

    player->pFlags = UINT32_C(0x00000200);
    driver->pos.vx = -1.0f;
    driven->pos.vx = 99.0f;
    CHECK(jpb_PhysicsSyncDriverState(0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(driver->pos.vx == -1.0f);
    return 0;
}

static int test_root_accessors_and_facing_lock(void)
{
    objectRoot actor;
    sceneObject scene;
    physicsObject physics;

    connect_actor(&actor, &scene, &physics);
    CHECK(physics_gGetPosition(NULL) == NULL);
    CHECK(physics_gGetPosition(&actor) == &physics.vpos);
    physics.vpos.vx = 41;
    CHECK(physics_gGetPosition(&actor)->vx == 41);

    physics_gSetConstantVector(&actor, 1.25f, -2.5f, 3.75f);
    CHECK(physics_gGetConstantVector(&actor) == &physics.constmov);
    CHECK(physics.constmov.vx == 1.25f);
    CHECK(physics.constmov.vy == -2.5f);
    CHECK(physics.constmov.vz == 3.75f);
    physics_gClrConstantVector(&actor);
    CHECK(physics.constmov.vx == 0.0f);
    CHECK(physics.constmov.vy == 0.0f);
    CHECK(physics.constmov.vz == 0.0f);

    gSCENE_READY = 0;
    physics.flags = 0x00400000u;
    physics_gSetFacing(&actor, 100);
    CHECK(physics_gGetFacing(&actor) == 100);
    gSCENE_READY = 1;
    physics_gSetFacing(&actor, 200);
    CHECK(physics_gGetFacing(&actor) == 100);
    physics.flags = 0;
    physics_gSetFacing(&actor, 300);
    CHECK(physics_gGetFacing(&actor) == 300);

    scene.pPhysics = NULL;
    CHECK(physics_gGetPosition(&actor) == NULL);
    CHECK(physics_gGetConstantVector(&actor) == NULL);
    physics_gClrConstantVector(&actor);
    CHECK(physics_gGetFacing(&actor) == 0);
    actor.pParent = NULL;
    CHECK(physics_gGetPosition(&actor) == NULL);
    CHECK(physics_gGetFacing(&actor) == 0);
    gSCENE_READY = 0;
    return 0;
}

static int test_pool_initialization(void)
{
    physicsObject before;
    int index;

    memset(maPhysicsData, 0xa5, sizeof(maPhysicsData));
    numsolids = 99;
    physics_gInitObjects(0);
    CHECK(numsolids == 0);
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        physicsObject *physics = &maPhysicsData[index];

        CHECK(physics->physicsRoot.pParent == NULL);
        CHECK(physics->physicsRoot.flags == 0);
        CHECK(physics->physicsRoot.objectID == -1);
        CHECK(memcmp(
                  physics->physicsRoot.objectName,
                  "PHYSICS",
                  sizeof("PHYSICS")) == 0);
        CHECK(physics->matrix.m[0][0] == 0.0f);
        CHECK(physics->angle.vx == 0);
        CHECK(physics->airspeed == 0);
        CHECK(physics->turnspeed == 0x500);
        CHECK(physics->radius == 0x36);
        CHECK(physics->mass == 0x800);
        CHECK(physics->height == 0xdc);
        CHECK(physics->noncollideframes == 0);
        CHECK(physics->solid == NULL);
        CHECK(physics->uservector.vz == 0);
    }

    memset(&before, 0x6b, sizeof(before));
    maPhysicsData[9] = before;
    maPhysicsData[10] = before;
    physics_gInitObjects(10);
    CHECK(memcmp(&maPhysicsData[9], &before, sizeof(before)) == 0);
    CHECK(maPhysicsData[10].physicsRoot.objectID == -1);
    CHECK(maPhysicsData[10].turnspeed == 0x500);

    before = maPhysicsData[0];
    numsolids = 55;
    physics_gInitObjects(-1);
    CHECK(memcmp(&maPhysicsData[0], &before, sizeof(before)) == 0);
    CHECK(numsolids == 0);
    return 0;
}

static int test_pool_allocation_and_cleanup(void)
{
    physicsObject *physics;
    _solid *old_solid;
    _svector *old_coords;
    int index;

    meminit();
    physics_gInitObjects(0);
    physics = physics_gGetNewObject(-1);
    CHECK(physics == &maPhysicsData[0]);
    CHECK(physics->physicsRoot.objectID == 0);
    CHECK(physics_gGetNewObject(-1) == &maPhysicsData[1]);

    physics = physics_gGetNewObject(5);
    CHECK(physics == &maPhysicsData[5]);
    CHECK(physics->physicsRoot.objectID == 5);
    old_solid = (_solid *)memalloc(sizeof(*old_solid));
    old_coords = (_svector *)memalloc(sizeof(*old_coords) * 4);
    CHECK(old_solid != NULL);
    CHECK(old_coords != NULL);
    memset(old_solid, 0, sizeof(*old_solid));
    old_solid->coords = old_coords;
    physics->solid = old_solid;
    physics->flags = UINT32_MAX;
    physics->lastpolyhit = (int32_t *)(uintptr_t)1;
    memset(physics->userdata, 0x7f, sizeof(physics->userdata));
    memset(&physics->uservector, 0x7f, sizeof(physics->uservector));

    CHECK(physics_gGetNewObject(5) == physics);
    CHECK(physics->physicsRoot.objectID == 5);
    CHECK(physics->solid == NULL);
    CHECK(physics->flags == 0);
    CHECK(physics->lastpolyhit == NULL);
    CHECK(physics->userdata[0] == 0);
    CHECK(physics->userdata[1] == 0);
    CHECK(physics->userdata[2] == 0);
    CHECK(physics->uservector.vx == 0);
    CHECK(physics->uservector.vy == 0);
    CHECK(physics->uservector.vz == 0);
    CHECK(physics->uservector.pad == 0);
    CHECK(memalloc(sizeof(*old_solid)) == old_solid);

    CHECK(physics_gGetNewObject(JPB_PHYSICS_CAPACITY) == NULL);
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        maPhysicsData[index].physicsRoot.objectID = index;
    }
    CHECK(physics_gGetNewObject(-1) == NULL);
    return 0;
}

static int test_solid_builder_geometry_and_ownership(void)
{
    sceneObject *other_scene;
    sceneObject *solid_scene;
    physicsObject *other;
    physicsObject *candidate;
    modelObject model;
    playerObject player;
    wsl_ENEMY enemy;
    Mnode node;
    geomData geometry;
    int32_t packed_vertices[3];
    int32_t packed_normals[1];
    _solid *solid;
    _solid *old_solid;
    _svector *old_coords;
    uintptr_t old_solid_address;
    void *reused;

    meminit();
    pointerRegistry_Reset();
    coll_ResetCollisionSystem();
    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    memset(&model, 0, sizeof(model));
    memset(&player, 0, sizeof(player));
    memset(&enemy, 0, sizeof(enemy));
    memset(&node, 0, sizeof(node));
    memset(&geometry, 0, sizeof(geometry));

    other_scene = &maSceneData[0];
    solid_scene = &maSceneData[2];
    other = &maPhysicsData[0];
    candidate = &maPhysicsData[2];

    other_scene->sceneRoot.objectID = 0;
    other_scene->pScene = &other_scene->sceneRoot;
    other_scene->pPhysics = &other->physicsRoot;
    other->physicsRoot.objectID = 0;
    other->physicsRoot.pParent = &other_scene->sceneRoot;
    other->pos.vx = 100.0f;

    solid_scene->sceneRoot.objectID = 2;
    solid_scene->pScene = &solid_scene->sceneRoot;
    solid_scene->pModel = &model.modelRoot;
    solid_scene->pPhysics = &candidate->physicsRoot;
    solid_scene->pPlayer = &player.playerRoot;
    candidate->physicsRoot.objectID = 2;
    candidate->physicsRoot.pParent = &solid_scene->sceneRoot;
    candidate->height = 20;
    model.modelRoot.objectID = 2;
    model.modelRoot.pParent = &solid_scene->sceneRoot;
    model.flags = UINT32_C(2);
    model.v3Scale.vx = JPB_FIXED_ONE;
    model.v3Scale.vy = JPB_FIXED_ONE;
    model.v3Scale.vz = JPB_FIXED_ONE;
    player.playerRoot.objectID = 2;
    player.playerRoot.pParent = &solid_scene->sceneRoot;
    player.pEnemy = &enemy;
    enemy.enemyFlags = UINT32_C(0xc000);

    packed_vertices[0] = pack_solid_vector(1, 2, 3);
    packed_vertices[1] = pack_solid_vector(-4, 5, -6);
    packed_vertices[2] = pack_solid_vector(7, -8, 9);
    packed_normals[0] = pack_solid_vector(0, 1, 0);
    geometry.numVerts = 1;
    geometry.numFaces = 1;
    geometry.pVertex = addPtr(packed_vertices, 0);
    geometry.pNormal = addPtr(packed_normals, 1);
    CHECK(geometry.pVertex >= 0);
    CHECK(geometry.pNormal >= 0);
    node.id = NODE_DYNAMIC;
    node.pGeomData = &geometry;
    node.v3RotCenter.vx = 10;
    node.v3RotCenter.vy = 20;
    node.v3RotCenter.vz = 30;
    coll_gRegisterNode(2, &node);

    gSCENE_READY = 1;
    jpb_PhysicsBuildSolids();
    CHECK(numsolids == 1);
    solid = candidate->solid;
    CHECK(solid != NULL);
    CHECK(solid->object == solid_scene);
    CHECK(solid->modelnode == &node);
    CHECK(solid->geometry == &geometry);
    CHECK(solid->model == &model);
    CHECK(solid->physics == candidate);
    CHECK(solid->node == 0);
    CHECK(solid->flags == UINT32_C(3));
    CHECK((candidate->flags & UINT32_C(0x400)) != 0);
    CHECK(solid->coords != NULL);
    CHECK(solid->normals == solid->coords + 3);
    CHECK(solid->coords[0].vx == 11);
    CHECK(solid->coords[0].vy == 22);
    CHECK(solid->coords[0].vz == 33);
    CHECK(solid->coords[1].vx == 6);
    CHECK(solid->coords[1].vy == 25);
    CHECK(solid->coords[1].vz == 24);
    CHECK(solid->coords[2].vx == 17);
    CHECK(solid->coords[2].vy == 12);
    CHECK(solid->coords[2].vz == 39);
    CHECK(solid->normals[0].vx == 0);
    CHECK(solid->normals[0].vy == 8);
    CHECK(solid->normals[0].vz == 0);
    CHECK(solid->scale.vx == JPB_FIXED_ONE);
    CHECK(solid->scale.vy == JPB_FIXED_ONE);
    CHECK(solid->scale.vz == JPB_FIXED_ONE);

    old_solid = solid;
    old_solid_address = (uintptr_t)(void *)old_solid;
    old_coords = solid->coords;
    node.v3RotCenter.vx = 20;
    jpb_PhysicsBuildSolids();
    CHECK(numsolids == 1);
    CHECK(candidate->solid == old_solid);
    CHECK(candidate->solid->coords == old_coords);
    CHECK(candidate->solid->coords[0].vx == 21);

    other->pos.vx = 10000.0f;
    jpb_PhysicsBuildSolids();
    CHECK(numsolids == 0);
    CHECK(candidate->solid == NULL);
    reused = memalloc((unsigned)sizeof(*old_solid));
    CHECK((uintptr_t)reused == old_solid_address);
    memfree(reused);

    gSCENE_READY = 0;
    pointerRegistry_Reset();
    coll_ResetCollisionSystem();
    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    return 0;
}

static int test_process_physics_objects_scheduler(void)
{
    static WorldData world;
    objectRoot actor0;
    objectRoot actor1;
    modelObject model0;
    animObject animation0;
    physicsObject *physics0 = &maPhysicsData[0];
    physicsObject *physics1 = &maPhysicsData[1];
    playerObject *player0 = &gaPlayerData[0];
    playerObject *player1 = &gaPlayerData[1];
    sceneObject *scene0 = &maSceneData[0];
    sceneObject *scene1 = &maSceneData[1];
    WorldData *old_world = gpWorld;
    gamestruct old_game = GameStruct;
    optionstruct old_options = OptionStruct;
    FVECTOR4 old_collision[6];
    FVECTOR4 old_clipping[6];
    MATRIX old_matrix = *jpb_WRenderCurrentMatrix();
    int old_camera_type = camera_GetCurrentCameraType();
    int old_fixed_frame_rate = gGlobalFrameRate;
    float old_frame_rate = fGlobalFrameRate;
    char old_level = LevelSelect;
    uint8_t old_pause_delay = initialLevelPauseDelay;

    memcpy(
        old_collision,
        collisionfrustrum,
        sizeof(old_collision));
    memcpy(
        old_clipping,
        clippingfrustrum,
        sizeof(old_clipping));
    memset(&world, 0, sizeof(world));
    memset(&actor1, 0, sizeof(actor1));
    memset(collisionfrustrum, 0, sizeof(collisionfrustrum));
    memset(clippingfrustrum, 0, sizeof(clippingfrustrum));
    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    player_gInitPlayers(0);

    connect_complete_actor(
        &actor0,
        scene0,
        &model0,
        physics0,
        &animation0,
        player0);
    actor1.objectID = 1;
    obj_gSetChildObject(scene1, &actor1, 0);
    obj_gSetChildObject(scene1, &player1->playerRoot, 4);
    physics0->movemode = MOVE_FLY;
    physics0->pos.vx = 10.0f;
    physics0->pos.vy = 20.0f;
    physics0->pos.vz = 30.0f;
    physics0->constmov.vx = 2.0f;
    physics0->constmov.vy = 4.0f;
    physics0->constmov.vz = 6.0f;
    physics0->validairground = 12.0f;
    physics1->validairground = 20.0f;
    gpWorld = &world;
    fGlobalFrameRate = 0.5f;
    gGlobalFrameRate = 2048;
    LevelSelect = 0;
    OptionStruct.AIDebug = 0;
    initialLevelPauseDelay = 0;
    GameStruct.GameState = UINT32_C(0x02000000);
    camera_SetCurrentCameraType(1);
    CHECK(jpb_WRenderMatrixStackLevel() == 0);

    gSCENE_READY = 0;
    ProcessPhysicsObjects();
    CHECK(physics0->pos.vx == 10.0f);
    CHECK(jpb_WRenderMatrixStackLevel() == 0);

    gSCENE_READY = 1;
    ProcessPhysicsObjects();
    CHECK(physics0->pos.vx == 11.0f);
    CHECK(physics0->pos.vy == 22.0f);
    CHECK(physics0->pos.vz == 33.0f);
    CHECK(world.p0location.vx == 11);
    CHECK(world.p0location.vy == 22);
    CHECK(world.p0location.vz == 33);
    CHECK(jpb_WRenderMatrixStackLevel() == 0);
    CHECK(memcmp(
              jpb_WRenderCurrentMatrix(),
              &old_matrix,
              sizeof(old_matrix)) == 0);

    initialLevelPauseDelay = 2;
    ProcessPhysicsObjects();
    CHECK(physics0->pos.vx == 11.0f);
    CHECK(physics0->pos.vy == 22.0f);
    CHECK(physics0->pos.vz == 33.0f);

    GameStruct.GameState = 0;
    ProcessPhysicsObjects();
    CHECK(physics0->pos.vx == 12.0f);
    CHECK(physics0->pos.vy == 24.0f);
    CHECK(physics0->pos.vz == 36.0f);
    CHECK(world.p0location.vx == 12);
    CHECK(world.p0location.vy == 24);
    CHECK(world.p0location.vz == 36);
    CHECK(game_gIsGameFlags(UINT32_C(0x02000000)) == 0);

    GameStruct.aCharacterData[0].Energy = 75;
    GameStruct.aCharacterData[0].MaxEnergy = 100;
    GameStruct.aCharacterData[1].Energy = 60;
    GameStruct.aCharacterData[1].MaxEnergy = 100;
    GameStruct.GameState = UINT32_C(0x02000000);
    actor0.flags = 0;
    actor1.flags = 0;
    physics0->flags = UINT32_C(0x000000c0);
    physics1->flags = UINT32_C(0x123456ff);
    maRange[1][4] = 4.0f;
    maRange[1][5] = 5.0f;
    jpb_PhysicsSetStreetsEndingCountdown(gGlobalFrameRate);
    ProcessPhysicsObjects();
    CHECK(jpb_PhysicsGetStreetsEndingCountdown() == 0);
    CHECK(GameStruct.aCharacterData[0].Energy == 0);
    CHECK(GameStruct.aCharacterData[1].Energy == 0);
    CHECK((GameStruct.GameState & UINT32_C(0x00000060)) ==
          UINT32_C(0x00000060));
    CHECK((actor0.flags & UINT32_C(0x00000020)) != 0);
    CHECK((actor1.flags & UINT32_C(0x00000020)) != 0);
    CHECK((physics0->flags & UINT32_C(0x000000ff)) ==
          UINT32_C(0x00000040));
    CHECK(
        physics1->flags ==
        (UINT32_C(0x123456ff) & UINT32_C(0xffffff40)));
    CHECK(maRange[1][4] == 0.0f);
    CHECK(maRange[1][5] == 0.0f);
    CHECK(jpb_WRenderMatrixStackLevel() == 0);

    gSCENE_READY = 0;
    jpb_PhysicsSetStreetsEndingCountdown(0);
    gpWorld = old_world;
    GameStruct = old_game;
    OptionStruct = old_options;
    gGlobalFrameRate = old_fixed_frame_rate;
    fGlobalFrameRate = old_frame_rate;
    LevelSelect = old_level;
    initialLevelPauseDelay = old_pause_delay;
    memcpy(
        collisionfrustrum,
        old_collision,
        sizeof(old_collision));
    memcpy(
        clippingfrustrum,
        old_clipping,
        sizeof(old_clipping));
    camera_SetCurrentCameraType(old_camera_type);
    *jpb_WRenderCurrentMatrix() = old_matrix;
    player_gInitPlayers(0);
    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    return 0;
}

static int test_facing_modification_publication(void)
{
    objectRoot actor;
    sceneObject owner;
    physicsObject *physics;

    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    memset(&actor, 0, sizeof(actor));
    memset(&owner, 0, sizeof(owner));
    physics = &maPhysicsData[0];
    actor.objectID = 0;
    actor.pParent = &owner.sceneRoot;
    owner.pPhysics = &physics->physicsRoot;
    physics->physicsRoot.objectID = 0;
    physics->physicsRoot.pParent = &owner.sceneRoot;
    physics->angle.vx = 0x12345;
    physics->angle.vy = 4000;
    physics->angle.vz = -2;
    physics->pos.vx = 12.75f;
    physics->pos.vy = -8.75f;
    physics->pos.vz = 30.5f;
    gSCENE_READY = 0;

    physics_gModFacing(&actor, 200);
    CHECK(physics->angle.vy == 104);
    CHECK((physics->flags & 0x00001000u) != 0);
    CHECK(maSceneData[0].v3WorldAngle.vx ==
          (int16_t)0x2345);
    CHECK(maSceneData[0].v3WorldAngle.vy == 104);
    CHECK(maSceneData[0].v3WorldAngle.vz == -2);
    CHECK(maSceneData[0].v3WorldPosition.vx == 12);
    CHECK(maSceneData[0].v3WorldPosition.vy == -8);
    CHECK(maSceneData[0].v3WorldPosition.vz == 30);

    gSCENE_READY = 1;
    physics->flags |= 0x00400000u;
    physics_gModFacing(&actor, 300);
    CHECK(physics->angle.vy == 104);
    gSCENE_READY = 0;
    return 0;
}

static int test_turn_to_face(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    gSCENE_READY = 0;
    gGlobalFrameRate = 2048;
    physics.angle.vy = 0;
    physics_gTurnToFace(&actor, 1024, 2);
    CHECK(physics.angle.vy == 256);
    CHECK((physics.flags & 0x00001000u) != 0);

    physics.flags = 0x00000100u;
    physics.angle.vy = 0;
    physics_gTurnToFace(&actor, 100, 2);
    CHECK(physics.angle.vy == 4);

    physics.flags = 0;
    physics.movemode = MOVE_HOVER3D;
    physics.angle.vy = 0;
    gGlobalFrameRate = JPB_FIXED_ONE;
    physics_gTurnToFace(&actor, 1024, 2);
    CHECK(physics.angle.vy == 96);

    player.playerID = 0x43;
    physics.angle.vy = 0;
    physics_gTurnToFace(&actor, 1024, 2);
    CHECK(physics.angle.vy == 12);

    gSCENE_READY = 1;
    physics.flags = 0x00400000u;
    physics.angle.vy = 300;
    physics_gTurnToFace(&actor, 900, 2);
    CHECK(physics.angle.vy == 300);
    gSCENE_READY = 0;
    return 0;
}

static int test_turn_to_attack(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    _animTemplate template_data;
    animListNode current_sequence;
    Motion motion;

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    memset(&template_data, 0, sizeof(template_data));
    memset(&current_sequence, 0, sizeof(current_sequence));
    memset(&motion, 0, sizeof(motion));
    template_data.Lframe = 2;
    current_sequence.pAnimTemplate = &template_data;
    animation.pCurrentAnimSeq = &current_sequence;
    animation.pMotion = &motion;
    animation.animFrameIndex = 0;
    physics.constmov.vz = 1.0f;
    physics.angle.vy = 0;
    gSCENE_READY = 0;
    gGlobalFrameRate = 2048;

    physics_gTurnToAttack(&actor, 1024, 2);
    CHECK(physics.angle.vy == 256);
    CHECK((physics.flags & 0x00001000u) != 0);

    physics.flags = 0;
    animation.tweenFramesLeft = 1;
    physics_gTurnToAttack(&actor, 2048, 2);
    CHECK(physics.angle.vy == 256);

    animation.tweenFramesLeft = 0;
    physics.constmov.vz = 0.0f;
    physics_gTurnToAttack(&actor, 2048, 2);
    CHECK(physics.angle.vy == 256);
    return 0;
}

static void connect_complete_actor(
    objectRoot *actor,
    sceneObject *scene,
    modelObject *model,
    physicsObject *physics,
    animObject *animation,
    playerObject *player)
{
    memset(actor, 0, sizeof(*actor));
    memset(scene, 0, sizeof(*scene));
    memset(model, 0, sizeof(*model));
    memset(physics, 0, sizeof(*physics));
    memset(animation, 0, sizeof(*animation));
    memset(player, 0, sizeof(*player));
    actor->objectID = 0;
    model->modelRoot.objectID = 0;
    physics->physicsRoot.objectID = 0;
    animation->animRoot.objectID = 0;
    player->playerRoot.objectID = 0;
    model->v3Scale.vx = JPB_FIXED_ONE;
    model->v3Scale.vy = JPB_FIXED_ONE;
    model->v3Scale.vz = JPB_FIXED_ONE;
    obj_gSetChildObject(scene, actor, 0);
    obj_gSetChildObject(scene, &model->modelRoot, 1);
    obj_gSetChildObject(scene, &physics->physicsRoot, 2);
    obj_gSetChildObject(scene, &animation->animRoot, 3);
    obj_gSetChildObject(scene, &player->playerRoot, 4);
}

static int test_normal_movement_and_no_contact_commit(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    _solid solid;

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    fGlobalFrameRate = 0.5f;
    globalgravity.vx = 0.0f;
    globalgravity.vy = -11.0f;
    globalgravity.vz = 0.0f;

    physics.constmov.vz = 100.0f;
    physics.accel.vz = 10.0f;
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.constmov.vz == 90.0f);
    CHECK(physics.currentmov.vz == 90.0f);
    CHECK(physics.mov.vx == 0.0f);
    CHECK(physics.mov.vz == 45.0f);
    CHECK((physics.flags & 0x00004800u) == 0x00004800u);
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_ALREADY_PROCESSED);

    CHECK(jpb_PhysicsMoveNoContact(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.pos.vz == 45.0f);
    CHECK((physics.flags & 0x00001800u) == 0);

    jpb_PhysicsBeginObjectFrame(&physics);
    physics.constmov.vz = 100.0f;
    physics.accel.vz = 0.0f;
    physics.angle.vy = 1024;
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx - 50.0f) < 0.001f);
    CHECK(fabsf(physics.mov.vz) < 0.001f);

    jpb_PhysicsBeginObjectFrame(&physics);
    physics.constmov.vx = 0.0f;
    physics.constmov.vy = 0.0f;
    physics.constmov.vz = 0.0f;
    physics.angle.vy = 0;
    physics.airmov.vx = 2.0f;
    physics.airmov.vy = 3.0f;
    physics.airmov.vz = 4.0f;
    player.pFlags = 1;
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.mov.vx == 1.0f);
    CHECK(physics.mov.vy == 1.5f);
    CHECK(physics.mov.vz == 2.0f);
    CHECK(physics.airmov.vy == -2.5f);

    jpb_PhysicsBeginObjectFrame(&physics);
    memset(&solid, 0, sizeof(solid));
    physics.solid = &solid;
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK((physics.flags & 0x00004000u) != 0);
    return 0;
}

static int test_move_player_direct_and_special_paths(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_mapyend = mapyend;
    int old_numsolids = numsolids;
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    int mode;

    CHECK(jpb_PhysicsMovePlayer(NULL) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);
    for (mode = MOVE_FLY; mode <= MOVE_COREDEATH; mode += 2) {
        memset(&physics, 0, sizeof(physics));
        physics.movemode = (MOVE_MODE)mode;
        physics.pos.vx = 10.0f;
        physics.pos.vy = 20.0f;
        physics.pos.vz = 30.0f;
        physics.mov.vx = 1.0f;
        physics.mov.vy = -2.0f;
        physics.mov.vz = 3.0f;
        physics.flags = UINT32_C(0x00011800);

        CHECK(jpb_PhysicsMovePlayer(&physics) ==
              JPB_PHYSICS_RESULT_OK);
        CHECK(physics.pos.vx == 11.0f);
        CHECK(physics.pos.vy == 18.0f);
        CHECK(physics.pos.vz == 33.0f);
        CHECK(physics.flags == UINT32_C(0x00010000));
    }

    physics_gInitObjects(0);
    mapyend = 0;
    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    numsolids = 0;
    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    actor.objectID = 2;
    model.modelRoot.objectID = 2;
    physics.physicsRoot.objectID = 2;
    animation.animRoot.objectID = 2;
    player.playerRoot.objectID = 2;
    physics.movemode = MOVE_HOVER;
    physics.height = 20;
    physics.radius = 2;
    physics.maxledge = 32;
    physics.pos.vx = 10.0f;
    physics.pos.vy = 20.0f;
    physics.pos.vz = 30.0f;
    physics.mov.vx = 1.0f;
    physics.mov.vy = 2.0f;
    physics.mov.vz = 3.0f;
    physics.flags = UINT32_C(0x00011800);

    CHECK(jpb_PhysicsMovePlayer(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.pos.vx == 11.0f);
    CHECK(physics.pos.vy == 22.0f);
    CHECK(physics.pos.vz == 33.0f);
    CHECK(physics.flags == 0);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_NORMAL;
    physics.pos.vx = 10.0f;
    physics.pos.vy = 20.0f;
    physics.pos.vz = 30.0f;
    physics.mov.vx = 1.0f;
    physics.mov.vy = 2.0f;
    physics.mov.vz = 3.0f;
    physics.flags = UINT32_C(0x00011840);
    player.pFlags = UINT32_C(0x40000008);
    player.playerID = 0;
    player.groundDelay = UINT32_C(0xffffffff);

    CHECK(jpb_PhysicsMovePlayer(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.pos.vx == 11.0f);
    CHECK(physics.pos.vy == 22.0f);
    CHECK(physics.pos.vz == 33.0f);
    CHECK(physics.airGround == 22.0f);
    CHECK(physics.flags == UINT32_C(0x00000040));
    CHECK(player.pFlags == 0);
    CHECK(player.groundDelay == 0);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_NORMAL;
    physics.flags = UINT32_C(0x00000040);
    player.currentMotion = 0x3e;
    player.pFlags = UINT32_C(0x40000008);

    CHECK(jpb_PhysicsMovePlayer(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(player.pFlags == UINT32_C(0x40000000));

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_NORMAL;
    physics.ledgepoint.vx = 100.0f;
    physics.ledgepoint.vy = 200.0f;
    physics.ledgepoint.vz = 300.0f;
    physics.angle.vy = 0;
    physics.flags = UINT32_C(0x00010000);
    player.pFlags = UINT32_C(0x04000008);

    CHECK(jpb_PhysicsMovePlayer(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.pos.vx == 100.0f);
    CHECK(physics.pos.vy == 200.0f);
    CHECK(physics.pos.vz == 304.0f);
    CHECK(physics.flags == 0);
    CHECK(player.pFlags == UINT32_C(0x40000000));
    leveldata = old_leveldata;
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    return 0;
}

static int test_normal_movement_surface_forces(void)
{
    enum {
        MAP_INDEX = 4,
        MAP_FLAG_SLOPE = 0x00014000,
        MAP_FLAG_MODE_TRANSITION = 0x00040000,
        MAP_FLAG_CONVEYOR_POS_Z = 0x00200000,
        MAP_FLAG_CONVEYOR_NEG_X = 0x01000000
    };
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    physicsObject platform;
    Mnode platform_node;
    _solid platform_solid;
    int32_t map_storage[16];
    int32_t poly;
    int32_t *old_leveldata = leveldata;
    int32_t old_totalframes = totalframes;
    uint32_t old_global_timer = gGlobalTimer;
    FVECTOR old_gravity = globalgravity;
    float old_frame_rate = fGlobalFrameRate;
    char old_level = LevelSelect;

    memset(map_storage, 0, sizeof(map_storage));
    poly = MAP_INDEX;
    leveldata = map_storage;
    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.currentmapinfo.poly = &poly;
    map_storage[MAP_INDEX] = MAP_FLAG_SLOPE;
    map_storage[MAP_INDEX + 1] = 511;
    physics.constmov.vx = -4.0f;
    physics.constmov.vy = 6.0f;
    physics.constmov.vz = 8.0f;
    player.pFlags = UINT32_C(0x00000008);
    player.runCounter = 7;
    fGlobalFrameRate = 0.5f;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx - 1.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vy - 3.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vz - 4.0f) < 0.00001f);
    CHECK((player.pFlags & UINT32_C(0x10000000)) != 0);
    CHECK((player.pFlags & UINT32_C(0x00000008)) == 0);
    CHECK(player.runCounter == 0);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.currentmapinfo.poly = &poly;
    map_storage[MAP_INDEX] =
        MAP_FLAG_CONVEYOR_POS_Z |
        MAP_FLAG_CONVEYOR_NEG_X;
    physics.constmov.vx = 3.0f;
    physics.constmov.vz = 4.0f;
    fGlobalFrameRate = 0.5f;
    LevelSelect = 1;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx + 9.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vz - 12.5f) < 0.00001f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    memset(&platform, 0, sizeof(platform));
    memset(&platform_node, 0, sizeof(platform_node));
    memset(&platform_solid, 0, sizeof(platform_solid));
    vec_IdentMatrix(&platform_solid.rotmatrix);
    platform_solid.scale.vx = JPB_FIXED_ONE;
    platform_solid.scale.vy = JPB_FIXED_ONE;
    platform_solid.scale.vz = JPB_FIXED_ONE;
    platform_solid.modelnode = &platform_node;
    platform_solid.physics = &platform;
    platform.solid = &platform_solid;
    platform.flags = UINT32_C(0x00004000);
    platform_node.v3RotCenter.vx = 5;
    physics.standee = &platform;
    physics.currentmapinfo.poly = &poly;
    map_storage[MAP_INDEX] =
        MAP_FLAG_CONVEYOR_POS_Z |
        MAP_FLAG_CONVEYOR_NEG_X;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx - 5.0f) < 0.00001f);
    CHECK(physics.mov.vz == 0.0f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.currentmapinfo.poly = &poly;
    map_storage[MAP_INDEX] = 0;
    physics.airmov.vx = 2.0f;
    physics.airmov.vy = 3.0f;
    physics.airmov.vz = 4.0f;
    physics.reversoi = 100;
    player.pFlags = UINT32_C(0x00000001);
    globalgravity.vx = 0.0f;
    globalgravity.vy = 0.0f;
    globalgravity.vz = 0.0f;
    fGlobalFrameRate = 1.0f;
    /* Retail expires the reverse trajectory in timer ticks, not frames. */
    totalframes = 9000;
    gGlobalTimer = 100 + 0x0f00;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.reversoi == 100);
    totalframes = 20;
    ++gGlobalTimer;
    jpb_PhysicsBeginObjectFrame(&physics);

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx + 2.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vy - 3.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vz + 4.0f) < 0.00001f);
    CHECK(physics.reversoi == 0);

    jpb_PhysicsBeginObjectFrame(&physics);
    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vz - 4.0f) < 0.00001f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.currentmapinfo.poly = &poly;
    physics.airGround = 0.0f;
    physics.validairground = -1000.0f;
    physics.pos.vy = 100.0f;
    map_storage[MAP_INDEX] = MAP_FLAG_MODE_TRANSITION;
    LevelSelect = 10;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);
    CHECK((physics.flags & UINT32_C(0x00004000)) == 0);

    leveldata = old_leveldata;
    totalframes = old_totalframes;
    gGlobalTimer = old_global_timer;
    globalgravity = old_gravity;
    fGlobalFrameRate = old_frame_rate;
    LevelSelect = old_level;
    return 0;
}

static int test_blown_movement_state_machine(void)
{
    enum {
        MAP_INDEX = 4,
        MAP_FLAG_MODE_TRANSITION = 0x00040000
    };
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    Motion motions[5];
    int32_t map_storage[16];
    int32_t poly = MAP_INDEX;
    int32_t *old_leveldata = leveldata;
    int32_t old_fixed_frame_rate = gGlobalFrameRate;
    FVECTOR old_gravity = globalgravity;
    float old_frame_rate = fGlobalFrameRate;
    char old_level = LevelSelect;
    JPBPlayerCallback old_callback = funcArray[6];

    memset(motions, 0, sizeof(motions));
    memset(map_storage, 0, sizeof(map_storage));
    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    leveldata = map_storage;
    map_storage[MAP_INDEX] = MAP_FLAG_MODE_TRANSITION;
    map_storage[MAP_INDEX + 1] =
        1 | (0x3fe << 10) | (2 << 20);
    physics.currentmapinfo.poly = &poly;
    physics.airGround = 0.0f;
    physics.pos.vy = 100.0f;
    player.paMotions = motions;
    player.pMotionCallBack = test_trajectory_callback;
    LevelSelect = 2;
    gGlobalFrameRate = JPB_FIXED_ONE;
    fGlobalFrameRate = 1.0f;
    globalgravity.vx = 0.0f;
    globalgravity.vy = -11.0f;
    globalgravity.vz = 0.0f;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.movemode == MOVE_BLOWN);
    CHECK(physics.userdata[0] == 0x200);
    CHECK(physics.uservector.vx == 40);
    CHECK(physics.uservector.vy == -80);
    CHECK(physics.uservector.vz == 80);
    CHECK(fabsf(
              physics.airmov.vx -
              40.0f / 4096.0f) <
          0.000001f);
    CHECK(fabsf(
              physics.airmov.vy -
              -80.0f / 4096.0f) <
          0.000001f);
    CHECK(fabsf(
              physics.airmov.vz -
              80.0f / 4096.0f) <
          0.000001f);
    CHECK(physics.mov.vx == physics.airmov.vx);
    CHECK(physics.mov.vy == physics.airmov.vy);
    CHECK(physics.mov.vz == physics.airmov.vz);
    CHECK((player.pFlags & UINT32_C(0x00000001)) != 0);
    CHECK(player.pMotionCallBack == NULL);

    jpb_PhysicsBeginObjectFrame(&physics);
    physics.userdata[0] = 0x2800;
    physics.airmov.vx = 1.0f;
    physics.airmov.vy = 2.0f;
    physics.airmov.vz = 3.0f;
    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.movemode == MOVE_BLOWN);
    CHECK(physics.userdata[0] == 0x2a00);
    CHECK(physics.airmov.vx == 1.0f);
    CHECK(physics.airmov.vy == -9.0f);
    CHECK(physics.airmov.vz == 3.0f);
    CHECK(physics.mov.vx == 1.0f);
    CHECK(physics.mov.vy == -9.0f);
    CHECK(physics.mov.vz == 3.0f);

    jpb_PhysicsBeginObjectFrame(&physics);
    physics.userdata[0] = 0xa001;
    physics.airTime = 123;
    physics.realAirTime = 456;
    physics.airmov.vx = 2.0f;
    physics.airmov.vy = 3.0f;
    physics.airmov.vz = 4.0f;
    globalgravity.vy = 0.0f;
    funcArray[6] = test_trajectory_callback;
    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.movemode == MOVE_NORMAL);
    CHECK(physics.airTime == 0);
    CHECK(physics.realAirTime == 0);
    CHECK(physics.mov.vx == 2.0f);
    CHECK(physics.mov.vy == 3.0f);
    CHECK(physics.mov.vz == 4.0f);
    CHECK(player.pMotionCallBack ==
          test_trajectory_callback);

    leveldata = old_leveldata;
    gGlobalFrameRate = old_fixed_frame_rate;
    globalgravity = old_gravity;
    fGlobalFrameRate = old_frame_rate;
    LevelSelect = old_level;
    funcArray[6] = old_callback;
    return 0;
}

static int test_hover_movement_state_machine(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    float old_frame_rate = fGlobalFrameRate;
    uint32_t old_cube_flags = jpb_CubeRuntimeFlags;

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000900;
    physics.airGround = 0.0f;
    physics.pos.vy = 89.0f;
    physics.constmov.vx = 1.0f;
    physics.constmov.vy = 2.0f;
    physics.constmov.vz = 4.0f;
    physics.airmov.vx = 2.0f;
    physics.airmov.vy = 30.0f;
    physics.airmov.vz = 3.0f;
    fGlobalFrameRate = 0.5f;
    jpb_CubeRuntimeFlags = 0;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.airmov.vy == 32.0f);
    CHECK(fabsf(physics.mov.vx - 1.5f) < 0.00001f);
    CHECK(fabsf(physics.mov.vy - 17.0f) < 0.00001f);
    CHECK(fabsf(physics.mov.vz - 3.5f) < 0.00001f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000900;
    physics.airGround = 0.0f;
    physics.pos.vy = 90.0f;
    physics.airmov.vy = 20.0f;
    fGlobalFrameRate = 1.0f;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.airmov.vy == 4.0f);
    CHECK(physics.mov.vy == 4.0f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000900;
    physics.airGround = 0.0f;
    physics.pos.vy = 120.0f;
    physics.airmov.vy = -16.0f;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.airmov.vy == 0.0f);
    CHECK(physics.mov.vy == 0.0f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000900;
    physics.airGround = 0.0f;
    physics.pos.vy = 121.0f;
    physics.airmov.vy = -31.0f;
    jpb_CubeRuntimeFlags = 0;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.airmov.vy == -32.0f);
    CHECK(physics.mov.vy == -32.0f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000900;
    physics.airGround = 0.0f;
    physics.pos.vy = 121.0f;
    physics.airmov.vy = -63.0f;
    jpb_CubeRuntimeFlags = UINT32_C(0x00000008);

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.airmov.vy == -64.0f);
    CHECK(physics.mov.vy == -64.0f);

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_HOVER;
    physics.angle.vy = 0x00000a00;
    physics.airGround = 0.0f;
    physics.pos.vy = 100.0f;
    physics.userdata[1] = 1024;
    model.v3Scale.vx = JPB_FIXED_ONE / 2;
    jpb_CubeRuntimeFlags = 0;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(physics.mov.vx - 0.5f) < 0.00001f);
    CHECK(physics.mov.vy == 0.0f);
    CHECK(fabsf(physics.mov.vz) < 0.00001f);

    fGlobalFrameRate = old_frame_rate;
    jpb_CubeRuntimeFlags = old_cube_flags;
    return 0;
}

static int test_flying_movement_state_machine(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    wsl_ENEMY enemy;
    float old_frame_rate = fGlobalFrameRate;
    int mode;

    for (mode = MOVE_HOVER3D; mode <= MOVE_FLY; ++mode) {
        connect_complete_actor(
            &actor,
            &scene,
            &model,
            &physics,
            &animation,
            &player);
        memset(&enemy, 0, sizeof(enemy));
        physics.movemode = (MOVE_MODE)mode;
        physics.pos.vx = 10.0f;
        physics.pos.vy = 20.0f;
        physics.pos.vz = 30.0f;
        physics.constmov.vz = 20.0f;
        enemy.destination.vx = 10;
        enemy.destination.vy = 20;
        enemy.destination.vz = 40;
        player.pEnemy = &enemy;
        model.v3Scale.vx = JPB_FIXED_ONE / 2;
        fGlobalFrameRate = 0.5f;

        CHECK(jpb_PhysicsCalcMovement(&physics) ==
              JPB_PHYSICS_RESULT_OK);
        CHECK(physics.mov.vx == 0.0f);
        CHECK(physics.mov.vy == 0.0f);
        CHECK(fabsf(physics.mov.vz - 5.0f) < 0.00001f);
    }

    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    physics.movemode = MOVE_FLY;
    physics.constmov.vx = 2.0f;
    physics.constmov.vy = 4.0f;
    physics.constmov.vz = 6.0f;
    player.pEnemy = NULL;
    fGlobalFrameRate = 0.5f;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.mov.vx == 1.0f);
    CHECK(physics.mov.vy == 2.0f);
    CHECK(physics.mov.vz == 3.0f);

    fGlobalFrameRate = old_frame_rate;
    return 0;
}

static int test_coredeath_movement_state_machine(void)
{
    enum {
        MAP_INDEX = 4,
        MAP_FLAG_MODE_TRANSITION = 0x00040000
    };
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject physics;
    animObject animation;
    playerObject player;
    Motion motions[5];
    TestSoundStopCapture stop_capture;
    CharacterData old_character = GameStruct.aCharacterData[0];
    uint32_t old_game_state = GameStruct.GameState;
    playerObject *old_after_life = afterLife;
    int32_t map_storage[16];
    int32_t poly = MAP_INDEX;
    int32_t *old_leveldata = leveldata;
    float old_frame_rate = fGlobalFrameRate;
    char old_level = LevelSelect;

    memset(motions, 0, sizeof(motions));
    memset(&stop_capture, 0, sizeof(stop_capture));
    memset(map_storage, 0, sizeof(map_storage));
    connect_complete_actor(
        &actor, &scene, &model, &physics, &animation, &player);
    leveldata = map_storage;
    map_storage[MAP_INDEX] = MAP_FLAG_MODE_TRANSITION;
    physics.currentmapinfo.poly = &poly;
    physics.airGround = 0.0f;
    physics.pos.vx = 10.75f;
    physics.pos.vy = 100.0f;
    physics.pos.vz = 20.75f;
    player.paMotions = motions;
    player.playernum = 0;
    animation.loopHandle[0] = 11;
    animation.loopHandle[1] = 22;
    LevelSelect = 10;
    fGlobalFrameRate = 1.0f;
    jpb_SoundSetStopHook(
        test_sound_stop_hook, &stop_capture);

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(physics.movemode == MOVE_COREDEATH);
    CHECK(physics.uservector.vx == 10);
    CHECK(physics.uservector.vz == 20);
    CHECK(physics.userdata[0] == 6);
    CHECK(fabsf(
              physics.mov.vx + 0.70710677f) <
          0.00001f);
    CHECK(physics.mov.vy == 6.0f);
    CHECK(fabsf(
              physics.mov.vz + 0.70710677f) <
          0.00001f);
    CHECK((player.pFlags & UINT32_C(0x00000001)) != 0);

    jpb_PhysicsBeginObjectFrame(&physics);
    physics.userdata[0] = 200;
    player.whohitme = &player;
    GameStruct.aCharacterData[0].Energy = 100;
    GameStruct.aCharacterData[0].MaxEnergy = 100;
    GameStruct.GameState = 0;
    afterLife = NULL;

    CHECK(jpb_PhysicsCalcMovement(&physics) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(stop_capture.count == 2);
    CHECK(stop_capture.handles[0] == 11);
    CHECK(stop_capture.handles[1] == 22);
    CHECK(physics.movemode == MOVE_NORMAL);
    CHECK(physics.userdata[0] == 0);
    CHECK(physics.mov.vy == 96.0f);
    CHECK((player.pFlags & UINT32_C(0x00000200)) != 0);
    CHECK(GameStruct.aCharacterData[0].Energy == 0);
    CHECK((GameStruct.GameState & UINT32_C(0x00000020)) != 0);
    CHECK((actor.flags & UINT32_C(0x00000020)) != 0);
    CHECK(afterLife == &player);
    CHECK(player.whohitme == NULL);

    jpb_SoundSetStopHook(NULL, NULL);
    GameStruct.aCharacterData[0] = old_character;
    GameStruct.GameState = old_game_state;
    afterLife = old_after_life;
    leveldata = old_leveldata;
    fGlobalFrameRate = old_frame_rate;
    LevelSelect = old_level;
    return 0;
}

static int test_solid_relative_world_transforms(void)
{
    _solid solid;
    Mnode node;
    physicsObject platform;
    physicsObject rider;
    FVECTOR world;
    FVECTOR relative;
    FVECTOR restored;

    memset(&solid, 0, sizeof(solid));
    memset(&node, 0, sizeof(node));
    memset(&platform, 0, sizeof(platform));
    memset(&rider, 0, sizeof(rider));
    vec_IdentMatrix(&solid.rotmatrix);
    solid.scale.vx = JPB_FIXED_ONE;
    solid.scale.vy = JPB_FIXED_ONE;
    solid.scale.vz = JPB_FIXED_ONE;
    solid.modelnode = &node;
    solid.physics = &platform;
    node.v3RotCenter.vx = 100;
    node.v3RotCenter.vy = -50;
    node.v3RotCenter.vz = 25;
    world.vx = 110.0f;
    world.vy = -30.0f;
    world.vz = 55.0f;

    CalcRelativePosFromWorld(&solid, &world, &relative);
    CHECK(relative.vx == 10.0f);
    CHECK(relative.vy == 20.0f);
    CHECK(relative.vz == 30.0f);
    CalcWorldPosFromRelative(&solid, &relative, &restored);
    CHECK(restored.vx == world.vx);
    CHECK(restored.vy == world.vy);
    CHECK(restored.vz == world.vz);

    solid.rotmatrix.m[0][0] = 0.0f;
    solid.rotmatrix.m[0][1] = 0.0f;
    solid.rotmatrix.m[0][2] = 1.0f;
    solid.rotmatrix.m[1][0] = 0.0f;
    solid.rotmatrix.m[1][1] = 1.0f;
    solid.rotmatrix.m[1][2] = 0.0f;
    solid.rotmatrix.m[2][0] = -1.0f;
    solid.rotmatrix.m[2][1] = 0.0f;
    solid.rotmatrix.m[2][2] = 0.0f;
    CalcRelativePosFromWorld(&solid, &world, &relative);
    CHECK(relative.vx == -30.0f);
    CHECK(relative.vy == 20.0f);
    CHECK(relative.vz == 10.0f);
    CalcWorldPosFromRelative(&solid, &relative, &restored);
    CHECK(restored.vx == world.vx);
    CHECK(restored.vy == world.vy);
    CHECK(restored.vz == world.vz);

    vec_IdentMatrix(&solid.rotmatrix);
    platform.angle.vx = 100;
    platform.angle.vy = 200;
    platform.angle.vz = 300;
    rider.angle.vx = 140;
    rider.angle.vy = 150;
    rider.angle.vz = 500;
    rider.flags = 0x00011800u;
    CalcSolidRelativePos(&solid, &rider, &world);
    CHECK(rider.localpos.vx == 10.0f);
    CHECK(rider.localpos.vy == 20.0f);
    CHECK(rider.localpos.vz == 30.0f);
    CHECK(rider.localfacing.vx == 40.0f);
    CHECK(rider.localfacing.vy == -50.0f);
    CHECK(rider.localfacing.vz == 200.0f);
    CHECK(rider.flags == 0x00010000u);

    rider.localpos.vx = 91.0f;
    rider.flags = 0;
    CalcSolidRelativePos(&solid, &rider, &world);
    CHECK(rider.localpos.vx == 91.0f);
    return 0;
}

static int test_processed_standee_movement(void)
{
    objectRoot actor;
    sceneObject scene;
    modelObject model;
    physicsObject rider;
    physicsObject platform;
    animObject animation;
    playerObject player;
    objectRoot platform_actor;
    sceneObject platform_scene;
    modelObject platform_model;
    animObject platform_animation;
    playerObject platform_player;
    Mnode platform_node;
    _solid platform_solid;

    connect_complete_actor(
        &actor, &scene, &model, &rider, &animation, &player);
    connect_complete_actor(
        &platform_actor,
        &platform_scene,
        &platform_model,
        &platform,
        &platform_animation,
        &platform_player);
    memset(&platform_node, 0, sizeof(platform_node));
    memset(&platform_solid, 0, sizeof(platform_solid));
    vec_IdentMatrix(&platform_solid.rotmatrix);
    platform_solid.scale.vx = JPB_FIXED_ONE;
    platform_solid.scale.vy = JPB_FIXED_ONE;
    platform_solid.scale.vz = JPB_FIXED_ONE;
    platform_solid.modelnode = &platform_node;
    platform_solid.physics = &platform;
    platform.solid = &platform_solid;
    platform.flags = 0x00004000u;
    platform.angle.vy = 100;
    platform_node.v3RotCenter.vx = 5;

    fGlobalFrameRate = 1.0f;
    rider.standee = &platform;
    rider.localpos.vx = 10.0f;
    rider.newlocalpos.vx = 10.0f;
    rider.localfacing.vy = 20.0f;
    CHECK(jpb_PhysicsCalcMovementNormal(&rider) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(rider.angle.vy == 120);
    CHECK(rider.newlocalpos.vx == 15.0f);
    CHECK(rider.mov.vx == 5.0f);
    CHECK(rider.mov.vy == 0.0f);
    CHECK(rider.mov.vz == 0.0f);

    jpb_PhysicsBeginObjectFrame(&rider);
    jpb_PhysicsBeginObjectFrame(&platform);
    platform.angle.vy = 0;
    platform.constmov.vz = 12.0f;
    platform.accel.vz = 2.0f;
    CHECK(jpb_PhysicsCalcMovementNormal(&rider) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK((rider.flags & 0x00004000u) != 0);
    CHECK((platform.flags & 0x00004000u) != 0);
    CHECK(platform.constmov.vz == 10.0f);
    CHECK(platform.currentmov.vz == 10.0f);
    CHECK(platform.mov.vz == 10.0f);
    return 0;
}

static int test_recursive_standee_cycle_scheduling(void)
{
    objectRoot actor_a;
    objectRoot actor_b;
    sceneObject scene_a;
    sceneObject scene_b;
    modelObject model_a;
    modelObject model_b;
    physicsObject physics_a;
    physicsObject physics_b;
    animObject animation_a;
    animObject animation_b;
    playerObject player_a;
    playerObject player_b;
    Mnode node_a;
    Mnode node_b;
    _solid solid_a;
    _solid solid_b;

    connect_complete_actor(
        &actor_a,
        &scene_a,
        &model_a,
        &physics_a,
        &animation_a,
        &player_a);
    connect_complete_actor(
        &actor_b,
        &scene_b,
        &model_b,
        &physics_b,
        &animation_b,
        &player_b);
    memset(&node_a, 0, sizeof(node_a));
    memset(&node_b, 0, sizeof(node_b));
    memset(&solid_a, 0, sizeof(solid_a));
    memset(&solid_b, 0, sizeof(solid_b));
    vec_IdentMatrix(&solid_a.rotmatrix);
    vec_IdentMatrix(&solid_b.rotmatrix);
    solid_a.scale.vx = JPB_FIXED_ONE;
    solid_a.scale.vy = JPB_FIXED_ONE;
    solid_a.scale.vz = JPB_FIXED_ONE;
    solid_b.scale.vx = JPB_FIXED_ONE;
    solid_b.scale.vy = JPB_FIXED_ONE;
    solid_b.scale.vz = JPB_FIXED_ONE;
    solid_a.modelnode = &node_a;
    solid_a.physics = &physics_a;
    solid_b.modelnode = &node_b;
    solid_b.physics = &physics_b;
    physics_a.solid = &solid_a;
    physics_a.standee = &physics_b;
    physics_b.solid = &solid_b;
    physics_b.standee = &physics_a;
    physics_a.constmov.vz = 10.0f;
    physics_a.accel.vz = 1.0f;
    physics_b.constmov.vz = 20.0f;
    physics_b.accel.vz = 2.0f;
    fGlobalFrameRate = 1.0f;

    CHECK(jpb_PhysicsCalcMovementNormal(&physics_a) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK((physics_a.flags & UINT32_C(0x00004000)) != 0);
    CHECK((physics_b.flags & UINT32_C(0x00004000)) != 0);
    CHECK(physics_a.constmov.vz == 9.0f);
    CHECK(physics_a.mov.vz == 9.0f);
    CHECK(physics_b.constmov.vz == 18.0f);
    CHECK(physics_b.mov.vz == 18.0f);

    CHECK(jpb_PhysicsCalcMovementNormal(&physics_a) ==
          JPB_PHYSICS_RESULT_ALREADY_PROCESSED);
    CHECK(physics_a.constmov.vz == 9.0f);
    CHECK(physics_b.constmov.vz == 18.0f);

    jpb_PhysicsBeginObjectFrame(&physics_a);
    jpb_PhysicsBeginObjectFrame(&physics_b);
    CHECK(jpb_PhysicsCalcMovementNormal(&physics_b) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK((physics_a.flags & UINT32_C(0x00004000)) != 0);
    CHECK((physics_b.flags & UINT32_C(0x00004000)) != 0);
    CHECK(physics_a.constmov.vz == 8.0f);
    CHECK(physics_b.constmov.vz == 16.0f);
    return 0;
}

static int test_contact_geometry_helpers(void)
{
    WorldData world_data;
    WorldData *old_world = gpWorld;
    FVECTOR v;
    FVECTOR normalized;
    FVECTOR4 frustplane[5];
    FVECTOR4 box_planes[4];
    FVECTOR4 collide[5];
    MATRIX matrix;
    VECTOR campos;
    float length;

    v.vx = 3.0f;
    v.vy = 4.0f;
    v.vz = 0.0f;
    length = VectorNormalize(&v);
    CHECK(fabsf(length - 5.0f) < 0.00001f);
    CHECK(fabsf(v.vx - 0.6f) < 0.00001f);
    CHECK(fabsf(v.vy - 0.8f) < 0.00001f);
    CHECK(v.vz == 0.0f);
    v.vx = 0.0f;
    v.vy = 0.0f;
    v.vz = -2.0f;
    CHECK(VectorNormalize2(&v, &normalized) == 2.0f);
    CHECK(normalized.vx == 0.0f);
    CHECK(normalized.vy == 0.0f);
    CHECK(normalized.vz == -1.0f);
    normalized.vx = 99.0f;
    normalized.vy = 99.0f;
    normalized.vz = 99.0f;
    CHECK(VectorNormalize3(0.0f, 0.0f, 0.0f, &normalized) == 0.0f);
    CHECK(normalized.vx == 0.0f);
    CHECK(normalized.vy == 0.0f);
    CHECK(normalized.vz == 0.0f);

    memset(&world_data, 0, sizeof(world_data));
    memset(frustplane, 0, sizeof(frustplane));
    world_data.location.vx = 10;
    world_data.location.vz = 30;
    gpWorld = &world_data;
    frustplane[0].vx = 3.0f;
    frustplane[0].vy = 4.0f;
    frustplane[0].vw = 7.0f;
    frustplane[1].vy = 1.0f;
    frustplane[2].vz = 4.0f;
    frustplane[2].vw = 8.0f;
    frustplane[3].vx = 3.0f;
    frustplane[3].vy = -2.0f;
    frustplane[3].vz = 4.0f;
    frustplane[3].vw = 5.0f;
    CHECK(CalcNewBox(40, frustplane, box_planes) == 16);
    CHECK(box_planes[0].vx == 1.0f);
    CHECK(box_planes[0].vy == 0.0f);
    CHECK(box_planes[0].vz == 0.0f);
    CHECK(box_planes[0].vw == -51.0f);
    CHECK(box_planes[1].vw == 65536.0f);
    CHECK(box_planes[2].vz == 1.0f);
    CHECK(box_planes[2].vw == 2.0f);
    CHECK(fabsf(box_planes[3].vx - 0.6f) < 0.00001f);
    CHECK(fabsf(box_planes[3].vz - 0.8f) < 0.00001f);
    CHECK(box_planes[3].vw == 17.0f);

    vec_IdentMatrix(&matrix);
    memset(&campos, 0, sizeof(campos));
    campos.vx = 10;
    campos.vy = 20;
    campos.vz = 30;
    buildplane(&matrix, &campos, &collide[0], 1.0f, 0.0f, 0.0f);
    CHECK(collide[0].vx == -1.0f);
    CHECK(collide[0].vy == 0.0f);
    CHECK(collide[0].vz == 0.0f);
    CHECK(collide[0].vw == -10.0f);
    buildfrustrum(&matrix, collide, &campos, 100.0f, 320.0f, 240.0f);
    CHECK(fabsf(
              sqrtf(
                  collide[0].vx * collide[0].vx +
                  collide[0].vy * collide[0].vy +
                  collide[0].vz * collide[0].vz) -
              1.0f) <
          0.00001f);
    CHECK(collide[0].vx < 0.0f);
    CHECK(collide[1].vx > 0.0f);
    CHECK(collide[2].vz < 0.0f);
    CHECK(collide[3].vz > 0.0f);
    CHECK(collide[4].vx == 0.0f);
    CHECK(collide[4].vy == -1.0f);
    CHECK(collide[4].vz == 0.0f);
    CHECK(collide[4].vw == -20.0f);
    gpWorld = old_world;
    return 0;
}

static int test_plane_contact_helper(void)
{
    FVECTOR4 plane = {0.0f, 1.0f, 0.0f, 0.0f};

    memset(&mvp, 0, sizeof(mvp));
    memset(&bestinfo, 0, sizeof(bestinfo));
    mvp.movement.vy = -0.5f;
    mvp.startpos.vy = 4.0f;
    mvp.distance = 10.0f;
    mvp.info.flags = 0x1234;
    mvp.info.kisspoint.vx = 11.0f;
    mvp.info.edge = 7;
    bestinfo.dist = 100.0f;

    CHECK(jpb_PhysicsPlaneCheck(1, &plane) == 1);
    CHECK(mvp.radius == 1.0f);
    CHECK(mvp.info.type == 1);
    CHECK(mvp.info.dist == 6.0f);
    CHECK(mvp.info.n.vx == 0.0f);
    CHECK(mvp.info.n.vy == -1.0f);
    CHECK(mvp.info.n.vz == 0.0f);
    CHECK(mvp.info.facenormal.vx == 0.0f);
    CHECK(mvp.info.facenormal.vy == 1.0f);
    CHECK(mvp.info.facenormal.vz == 0.0f);
    CHECK(bestinfo.type == 9);
    CHECK(bestinfo.flags == 0x1234);
    CHECK(bestinfo.dist == 6.0f);
    CHECK(bestinfo.kisspoint.vx == 11.0f);
    CHECK(bestinfo.edge == 7);
    CHECK(bestinfo.washack == 0);

    bestinfo.dist = 5.0f;
    CHECK(jpb_PhysicsPlaneCheck(1, &plane) == 0);
    CHECK(bestinfo.dist == 5.0f);

    mvp.startpos.vy = 0.0f;
    bestinfo.dist = 5.0f;
    CHECK(jpb_PhysicsPlaneCheck(1, &plane) == 1);
    CHECK(bestinfo.dist == 0.0f);

    mvp.movement.vy = 0.5f;
    bestinfo.dist = 5.0f;
    CHECK(jpb_PhysicsPlaneCheck(1, &plane) == 0);
    return 0;
}

static void set_square_contact_packet(float x, float y, float z)
{
    memset(&mvp, 0, sizeof(mvp));
    memset(&cvars, 0, sizeof(cvars));
    mvp.points[0].vx = -10.0f;
    mvp.points[0].vz = -10.0f;
    mvp.points[1].vx = 10.0f;
    mvp.points[1].vz = -10.0f;
    mvp.points[2].vx = 10.0f;
    mvp.points[2].vz = 10.0f;
    mvp.points[3].vx = -10.0f;
    mvp.points[3].vz = 10.0f;
    mvp.facenormal.vy = 1.0f;
    mvp.movement.vy = -1.0f;
    mvp.startpos.vx = x;
    mvp.startpos.vy = y;
    mvp.startpos.vz = z;
    mvp.vmin.vx = -100.0f;
    mvp.vmin.vy = -100.0f;
    mvp.vmin.vz = -100.0f;
    mvp.vmax.vx = 100.0f;
    mvp.vmax.vy = 100.0f;
    mvp.vmax.vz = 100.0f;
    mvp.radius = 1.0f;
    mvp.distance = 10.0f;
    mvp.numsides = 4;
}

static int test_sphere_polygon_contact_kernel(void)
{
    set_square_contact_packet(0.0f, 5.0f, 0.0f);
    CHECK(jpb_PhysicsSphereAndPoly() == 1);
    CHECK(mvp.info.type == 1);
    CHECK(fabsf(mvp.info.dist - 4.0f) < 0.00001f);
    CHECK(mvp.info.kisspoint.vx == 0.0f);
    CHECK(mvp.info.kisspoint.vy == 0.0f);
    CHECK(mvp.info.kisspoint.vz == 0.0f);

    set_square_contact_packet(0.0f, 0.5f, 0.0f);
    CHECK(jpb_PhysicsSphereAndPoly() == 1);
    CHECK(mvp.info.type == 5);
    CHECK(mvp.info.dist == 0.5f);
    CHECK(mvp.info.n.vy == 1.0f);

    set_square_contact_packet(10.5f, 5.0f, 0.0f);
    CHECK(jpb_PhysicsSphereAndPoly() == 1);
    CHECK(mvp.info.type == 2);
    CHECK(mvp.info.edge == 1);
    CHECK(mvp.info.kisspoint.vx == 10.0f);
    CHECK(mvp.info.kisspoint.vy == 0.0f);

    set_square_contact_packet(10.5f, 5.0f, 10.5f);
    CHECK(jpb_PhysicsSphereAndPoly() == 1);
    CHECK(mvp.info.type == 3);
    CHECK(mvp.info.kisspoint.vx == 10.0f);
    CHECK(mvp.info.kisspoint.vy == 0.0f);
    CHECK(mvp.info.kisspoint.vz == 10.0f);

    set_square_contact_packet(0.0f, 5.0f, 0.0f);
    mvp.movement.vy = 1.0f;
    CHECK(jpb_PhysicsSphereAndPoly() == 0);

    set_square_contact_packet(0.0f, 5.0f, 0.0f);
    mvp.vmin.vx = 20.0f;
    mvp.vmax.vx = 30.0f;
    CHECK(jpb_PhysicsSphereAndPoly() == 0);

    set_square_contact_packet(0.0f, 5.0f, 0.0f);
    memset(&bestinfo, 0, sizeof(bestinfo));
    bestinfo.dist = 11.0f;
    CHECK(jpb_PhysicsPolyCollideCheck() == 1);
    CHECK(bestinfo.type == 1);
    CHECK(fabsf(bestinfo.dist - 4.0f) < 0.00001f);

    set_square_contact_packet(0.0f, 5.0f, 0.0f);
    bestinfo.type = 4;
    bestinfo.dist = 0.0f;
    CHECK(jpb_PhysicsPolyCollideCheck() == 0);
    CHECK(bestinfo.type == 4);
    return 0;
}

static int test_general_solid_collision(void)
{
    _solid solid;
    geomData geometry;
    _svector vertices[4];
    _svector normals[1];
    int16_t indices[4] = {0, 1, 3, 2};
    FVECTOR movement = {0.0f, -1.0f, 0.0f};
    FVECTOR from = {0.0f, 5.0f, 0.0f};
    int index_id;

    memset(&solid, 0, sizeof(solid));
    memset(&geometry, 0, sizeof(geometry));
    memset(vertices, 0, sizeof(vertices));
    memset(normals, 0, sizeof(normals));
    pointerRegistry_Reset();

    vertices[0].vx = -10;
    vertices[0].vz = -10;
    vertices[1].vx = 10;
    vertices[1].vz = -10;
    vertices[2].vx = 10;
    vertices[2].vz = 10;
    vertices[3].vx = -10;
    vertices[3].vz = 10;
    normals[0].vy = 4096;
    index_id = addPtr(indices, 4);
    CHECK(index_id >= 0);

    geometry.numFaces = 1;
    geometry.pIndex = index_id;
    solid.geometry = &geometry;
    solid.coords = vertices;
    solid.normals = normals;

    memset(&mvp, 0, sizeof(mvp));
    memset(&bestinfo, 0, sizeof(bestinfo));
    mvp.startpos = from;
    mvp.vmin.vx = -100.0f;
    mvp.vmin.vy = -100.0f;
    mvp.vmin.vz = -100.0f;
    mvp.vmax.vx = 100.0f;
    mvp.vmax.vy = 100.0f;
    mvp.vmax.vz = 100.0f;
    mvp.radius = 1.0f;
    bestinfo.dist = 11.0f;

    CHECK(jpb_PhysicsGeneralCollide(
              &solid, &movement, &from, 10.0f, 1.0f) ==
          1);
    CHECK(mvp.numsides == 4);
    CHECK(mvp.points[2].vx == (float)vertices[2].vx);
    CHECK(mvp.points[2].vz == (float)vertices[2].vz);
    CHECK(mvp.points[3].vx == (float)vertices[3].vx);
    CHECK(mvp.points[3].vz == (float)vertices[3].vz);
    CHECK(mvp.info.flags == 6);
    CHECK(mvp.facenormal.vx == 0.0f);
    CHECK(mvp.facenormal.vy == 1.0f);
    CHECK(mvp.facenormal.vz == 0.0f);
    CHECK(bestinfo.type == 1);
    CHECK(bestinfo.flags == 6);
    CHECK(fabsf(bestinfo.dist - 4.0f) < 0.00001f);
    CHECK(bestinfo.kisspoint.vy == 0.0f);

    movement.vy = 1.0f;
    bestinfo.type = 0;
    bestinfo.dist = 11.0f;
    CHECK(jpb_PhysicsGeneralCollide(
              &solid, &movement, &from, 10.0f, 1.0f) ==
          0);
    pointerRegistry_Reset();
    return 0;
}

static int test_libpart_float_decode(void)
{
    int32_t storage[80];
    int32_t *mapbase = storage + 4;
    int32_t cube = 10;
    int32_t numverts = 0;
    FVECTOR output[16];
    FVECTOR cubeorg = {0.0f, 0.0f, 0.0f};
    uint16_t *packed_vertex;

    memset(storage, 0, sizeof(storage));
    memset(output, 0, sizeof(output));
    mapbase[10] = (1 << 16) | 50;
    mapbase[11] = 1 << 15;
    packed_vertex = (uint16_t *)((uint8_t *)mapbase + 100);
    *packed_vertex = (uint16_t)(2 | (1 << 5) | (1 << 10));

    CHECK(jon_getlibpartfloat(
              output, &cube, &cubeorg, mapbase, &numverts) ==
          &mapbase[10]);
    CHECK(numverts == 9);
    CHECK(output[0].vx == 256.0f);
    CHECK(output[0].vy == 0.0f);
    CHECK(output[0].vz == 0.0f);
    CHECK(output[3].vx == 0.0f);
    CHECK(output[3].vz == 256.0f);
    CHECK(output[4].vy == 512.0f);
    CHECK(output[8].vx == 224.0f);
    CHECK(output[8].vy == 16.0f);
    CHECK(output[8].vz == 16.0f);
    return 0;
}

static int test_newclosest_poly_thin_map(void)
{
    enum {
        MAP_WORDS = 33000,
        NORMAL_INDEX = 100,
        LIB_INDEX = 200,
        CUBE_INDEX = 300,
        CELL_INDEX = 127 * 256 + 128
    };
    static int32_t storage[MAP_WORDS + 4];
    int32_t *old_leveldata = leveldata;
    int32_t old_mapyend = mapyend;
    int32_t old_numsolids = numsolids;
    int32_t *cubehit = (int32_t *)(uintptr_t)1;
    int32_t *entryhit = (int32_t *)(uintptr_t)1;
    int32_t *polyhit = (int32_t *)(uintptr_t)1;
    FVECTOR from = {128.0f, 10.0f, 64.0f};
    FVECTOR to = {128.0f, -10.0f, 64.0f};
    FVECTOR move = {0.0f, -20.0f, 0.0f};
    FVECTOR movenormal = {0.0f, -1.0f, 0.0f};

    memset(storage, 0, sizeof(storage));
    leveldata = storage + 4;
    mapyend = 256;
    physics_gInitObjects(0);
    numsolids = 0;

    leveldata[NORMAL_INDEX] = 0;
    leveldata[NORMAL_INDEX + 1] = 511 << 10;
    leveldata[LIB_INDEX] = 0;
    leveldata[LIB_INDEX + 1] = 0;
    leveldata[LIB_INDEX + 2] =
        (int32_t)(UINT32_C(0x40000000) | NORMAL_INDEX);
    leveldata[LIB_INDEX + 3] =
        (1 << 20) | (2 << 5) | (1 << 10);
    leveldata[CUBE_INDEX] =
        (int32_t)(
            UINT32_C(0x40000000) |
            (UINT32_C(2) << 26) |
            UINT32_C(0x400));
    leveldata[CUBE_INDEX + 1] = 0;
    leveldata[CUBE_INDEX + 2] = LIB_INDEX;
    leveldata[CELL_INDEX] =
        (int32_t)(UINT32_C(0x80000000) | CUBE_INDEX);

    CHECK(newclosestPoly(
              &from,
              &to,
              &move,
              20.0f,
              1.0f,
              &movenormal,
              2,
              &cubehit,
              &entryhit,
              &polyhit) ==
          1);
    CHECK(cubehit == &leveldata[CUBE_INDEX]);
    CHECK(entryhit == &leveldata[CUBE_INDEX + 2]);
    CHECK(polyhit == &leveldata[LIB_INDEX + 2]);
    CHECK(bestinfo.type == 1);
    CHECK(bestinfo.flags == 0);
    CHECK(bestinfo.dist > 9.04f);
    CHECK(bestinfo.dist < 9.05f);
    CHECK(bestinfo.facenormal.vy > 0.99f);
    CHECK(bestinfo.facenormal.vz == 3.0f / 4096.0f);
    CHECK(fabsf(bestinfo.kisspoint.vy) < 0.05f);

    from.vy = -10.0f;
    to.vy = 10.0f;
    move.vy = 20.0f;
    movenormal.vy = 1.0f;
    cubehit = (int32_t *)(uintptr_t)1;
    entryhit = (int32_t *)(uintptr_t)1;
    polyhit = (int32_t *)(uintptr_t)1;
    CHECK(newclosestPoly(
              &from,
              &to,
              &move,
              20.0f,
              1.0f,
              &movenormal,
              2,
              &cubehit,
              &entryhit,
              &polyhit) ==
          0);
    CHECK(cubehit == (int32_t *)(uintptr_t)1);
    CHECK(entryhit == (int32_t *)(uintptr_t)1);
    CHECK(polyhit == (int32_t *)(uintptr_t)1);

    leveldata = old_leveldata;
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    return 0;
}

static int test_newclosest_poly_dynamic_solid(void)
{
    static int32_t storage[33004];
    int32_t *old_leveldata = leveldata;
    int32_t old_mapyend = mapyend;
    int32_t old_numsolids = numsolids;
    sceneObject scene;
    Mnode node;
    _solid solid;
    geomData geometry;
    _svector vertices[4];
    _svector normals[1];
    int16_t indices[4] = {0, 1, 3, 2};
    int32_t *cubehit = (int32_t *)(uintptr_t)1;
    int32_t *entryhit = (int32_t *)(uintptr_t)1;
    int32_t *polyhit = (int32_t *)(uintptr_t)1;
    FVECTOR from = {0.0f, 5.0f, 0.0f};
    FVECTOR to = {0.0f, -5.0f, 0.0f};
    FVECTOR move = {0.0f, -1.0f, 0.0f};
    FVECTOR movenormal = {0.0f, -1.0f, 0.0f};
    int index_id;

    memset(storage, 0, sizeof(storage));
    memset(&scene, 0, sizeof(scene));
    memset(&node, 0, sizeof(node));
    memset(&solid, 0, sizeof(solid));
    memset(&geometry, 0, sizeof(geometry));
    memset(vertices, 0, sizeof(vertices));
    memset(normals, 0, sizeof(normals));
    leveldata = storage + 4;
    mapyend = 256;
    physics_gInitObjects(0);
    pointerRegistry_Reset();

    vertices[0].vx = -10;
    vertices[0].vz = -10;
    vertices[1].vx = 10;
    vertices[1].vz = -10;
    vertices[2].vx = 10;
    vertices[2].vz = 10;
    vertices[3].vx = -10;
    vertices[3].vz = 10;
    normals[0].vy = 4096;
    index_id = addPtr(indices, 4);
    CHECK(index_id >= 0);
    geometry.numFaces = 1;
    geometry.pIndex = index_id;
    solid.flags = 1U << 2;
    solid.modelnode = &node;
    solid.geometry = &geometry;
    solid.coords = vertices;
    solid.normals = normals;

    scene.pScene = &scene.sceneRoot;
    maPhysicsData[0].physicsRoot.objectID = 0;
    maPhysicsData[0].physicsRoot.pParent = &scene.sceneRoot;
    maPhysicsData[0].solid = &solid;
    numsolids = 1;
    CHECK(newclosestPoly(
              &from,
              &to,
              &move,
              10.0f,
              1.0f,
              &movenormal,
              2,
              &cubehit,
              &entryhit,
              &polyhit) ==
          1);
    CHECK(jpb_PhysicsGetWhichSolid() == &solid);
    CHECK(bestinfo.type == 1);
    CHECK(bestinfo.flags == 6);
    CHECK(fabsf(bestinfo.dist - 4.0f) < 0.00001f);
    CHECK(cubehit == NULL);
    CHECK(entryhit == NULL);
    CHECK(polyhit == NULL);

    pointerRegistry_Reset();
    leveldata = old_leveldata;
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    return 0;
}

static int test_world_blocking_core(void)
{
    int32_t map_storage[512] = {0};
    int32_t *old_leveldata = leveldata;
    int old_mapyend = mapyend;
    int old_numsolids = numsolids;
    float old_frame_rate = fGlobalFrameRate;
    playerObject player;
    physicsObject physics;
    wsl_ENEMY enemy;
    sceneObject scene;
    FVECTOR startpos = {0.0f, 20.0f, 0.0f};
    FVECTOR endpos = {1.0f, 2.0f, 3.0f};
    FVECTOR direction = {0.0f, -1.0f, 0.0f};

    memset(&player, 0, sizeof(player));
    memset(&physics, 0, sizeof(physics));
    memset(&enemy, 0, sizeof(enemy));
    memset(&scene, 0, sizeof(scene));
    CHECK(jpb_PhysicsWorldBlocking(
              NULL,
              &physics,
              &startpos,
              &endpos,
              &direction,
              9.0f) ==
          JPB_PHYSICS_RESULT_INVALID_ARGUMENT);

    physics.physicsRoot.objectID = 2;
    physics.mov.vx = 1.0f;
    player.pEnemy = &enemy;
    enemy.enemyFlags = UINT32_C(0xc400);
    CHECK(jpb_PhysicsWorldBlocking(
              &player,
              &physics,
              &startpos,
              &endpos,
              &direction,
              9.0f) == 0);

    player.pEnemy = NULL;
    physics.mov.vx = 0.0f;
    CHECK(jpb_PhysicsWorldBlocking(
              &player,
              &physics,
              &startpos,
              &endpos,
              &direction,
              9.0f) == 0);

    scene.pPhysics = &physics.physicsRoot;
    player.playerRoot.pParent = &scene.sceneRoot;
    physics.physicsRoot.objectID = 2;
    physics.mov.vx = 4.0f;
    physics.height = 20;
    physics.radius = 2;
    physics.maxledge = 32;
    physics.airGround = 77.0f;
    physics.flags = 0;
    player.pFlags = 0;
    mapyend = 0;
    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    numsolids = 0;
    fGlobalFrameRate = 0.5f;
    CHECK(jpb_PhysicsWorldBlocking(
              &player,
              &physics,
              &startpos,
              &endpos,
              &direction,
              4.0f) == 1);
    CHECK((physics.flags & UINT32_C(0x800)) != 0);
    CHECK((player.pFlags & UINT32_C(0x100000)) != 0);
    leveldata = old_leveldata;
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    fGlobalFrameRate = old_frame_rate;
    return 0;
}

static int test_check_cube_blocking_no_contact(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_mapyend = mapyend;
    int old_numsolids = numsolids;
    float old_frame_rate = fGlobalFrameRate;
    sceneObject scene;
    physicsObject physics;
    playerObject player;
    FVECTOR world = {0.0f, 0.0f, 0.0f};
    FVECTOR dir = {4.0f, 0.0f, 0.0f};
    FVECTOR normal = {1.0f, 0.0f, 0.0f};
    float ground = 123.0f;

    memset(&scene, 0, sizeof(scene));
    memset(&physics, 0, sizeof(physics));
    memset(&player, 0, sizeof(player));
    scene.pPhysics = &physics.physicsRoot;
    player.playerRoot.pParent = &scene.sceneRoot;
    physics.physicsRoot.objectID = 2;
    physics.height = 20;
    physics.radius = 2;
    physics.maxledge = 32;
    physics.airGround = 77.0f;
    mapyend = 0;
    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    numsolids = 0;
    fGlobalFrameRate = 0.5f;

    CHECK(jpb_PhysicsCheckCubeBlocking(
              &player, &world, &dir, &normal, 4.0f, &ground) == 1);
    CHECK(world.vx == -4.0f);
    CHECK(world.vy == 0.0f);
    CHECK(world.vz == 0.0f);
    CHECK(ground == 77.0f);
    CHECK(physics.noncollideframes == 1);

    dir.vx = 4.0f;
    dir.vz = 3.0f;
    CHECK(jpb_PhysicsCheckCubeBlocking(
              &player, &world, &dir, &normal, 5.0f, &ground) == 1);
    CHECK(dir.vx == 0.0f);
    CHECK(dir.vz == 0.0f);
    CHECK(ground == 77.0f);

    leveldata = old_leveldata;
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    fGlobalFrameRate = old_frame_rate;
    return 0;
}

static int test_check_cube_blocking_dynamic_contact(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_mapyend = mapyend;
    int old_numsolids = numsolids;
    int old_frame_rate = gGlobalFrameRate;
    sceneObject player_scene;
    sceneObject solid_scene;
    physicsObject physics;
    playerObject player;
    Mnode node;
    _solid solid;
    geomData geometry;
    _svector vertices[4];
    _svector normals[1];
    int16_t indices[4] = {0, 1, 3, 2};
    FVECTOR world = {0.0f, -5.0f, 0.0f};
    FVECTOR dir = {0.0f, -10.0f, 0.0f};
    FVECTOR normal = {0.0f, -1.0f, 0.0f};
    float ground = -32768.0f;
    int index_id;

    memset(&player_scene, 0, sizeof(player_scene));
    memset(&solid_scene, 0, sizeof(solid_scene));
    memset(&physics, 0, sizeof(physics));
    memset(&player, 0, sizeof(player));
    memset(&node, 0, sizeof(node));
    memset(&solid, 0, sizeof(solid));
    memset(&geometry, 0, sizeof(geometry));
    memset(vertices, 0, sizeof(vertices));
    memset(normals, 0, sizeof(normals));
    physics_gInitObjects(0);
    pointerRegistry_Reset();

    player_scene.pPhysics = &physics.physicsRoot;
    player.playerRoot.pParent = &player_scene.sceneRoot;
    player.pFlags = 1;
    physics.physicsRoot.objectID = 2;
    physics.radius = 1;
    physics.maxledge = 64;
    vertices[0].vx = -10;
    vertices[0].vz = -10;
    vertices[1].vx = 10;
    vertices[1].vz = -10;
    vertices[2].vx = 10;
    vertices[2].vz = 10;
    vertices[3].vx = -10;
    vertices[3].vz = 10;
    normals[0].vy = 4096;
    index_id = addPtr(indices, 4);
    CHECK(index_id >= 0);
    geometry.numFaces = 1;
    geometry.pIndex = index_id;
    solid.flags = 1U << 2;
    solid.modelnode = &node;
    solid.geometry = &geometry;
    solid.coords = vertices;
    solid.normals = normals;
    solid_scene.pScene = &solid_scene.sceneRoot;
    maPhysicsData[0].physicsRoot.objectID = 0;
    maPhysicsData[0].physicsRoot.pParent =
        &solid_scene.sceneRoot;
    maPhysicsData[0].solid = &solid;
    numsolids = 1;
    mapyend = 0;
    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    gGlobalFrameRate = 0x100;
    CHECK(jpb_PhysicsCheckCubeBlocking(
              &player, &world, &dir, &normal, 10.0f, &ground) == 1);
    CHECK(jpb_PhysicsGetWhichSolid() == &solid);
    CHECK((bestinfo.flags & 6) == 6);
    CHECK(physics.noncollideframes == 0);
    CHECK(physics.collidetime == UINT32_C(0x100));
    CHECK(physics.anycollidetime == UINT32_C(0x100));
    CHECK(world.vy == 2.0f);
    CHECK(dir.vy == -3.0f);

    leveldata = old_leveldata;
    pointerRegistry_Reset();
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    gGlobalFrameRate = old_frame_rate;
    return 0;
}

static int test_check_cube_blocking_clear_wall_slide(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_mapyend = mapyend;
    int old_numsolids = numsolids;
    sceneObject player_scene;
    sceneObject solid_scene;
    physicsObject physics;
    playerObject player;
    Mnode node;
    _solid solid;
    geomData geometry;
    _svector vertices[4];
    _svector normals[1];
    int16_t indices[4] = {0, 1, 3, 2};
    FVECTOR world = {-5.0f, 11.0f, 0.0f};
    FVECTOR dir = {-10.0f, 10.0f, 0.0f};
    FVECTOR normal = {-0.70710677f, 0.70710677f, 0.0f};
    float ground = -32768.0f;
    int index_id;

    memset(&player_scene, 0, sizeof(player_scene));
    memset(&solid_scene, 0, sizeof(solid_scene));
    memset(&physics, 0, sizeof(physics));
    memset(&player, 0, sizeof(player));
    memset(&node, 0, sizeof(node));
    memset(&solid, 0, sizeof(solid));
    memset(&geometry, 0, sizeof(geometry));
    memset(vertices, 0, sizeof(vertices));
    memset(normals, 0, sizeof(normals));
    physics_gInitObjects(0);
    pointerRegistry_Reset();

    player_scene.pPhysics = &physics.physicsRoot;
    player.playerRoot.pParent = &player_scene.sceneRoot;
    player.pFlags = 1;
    physics.physicsRoot.objectID = 2;
    physics.radius = 1;
    physics.movemode = MOVE_HOVER;
    physics.pos = (FVECTOR){5.0f, 1.0f, 0.0f};
    physics.mov = dir;
    vertices[0] = (_svector){0, -20, -20};
    vertices[1] = (_svector){0, -20, 20};
    vertices[2] = (_svector){0, 20, 20};
    vertices[3] = (_svector){0, 20, -20};
    normals[0].vx = 4096;
    index_id = addPtr(indices, 4);
    CHECK(index_id >= 0);
    geometry.numFaces = 1;
    geometry.pIndex = index_id;
    solid.flags = 1U << 2;
    solid.modelnode = &node;
    solid.geometry = &geometry;
    solid.coords = vertices;
    solid.normals = normals;
    solid_scene.pScene = &solid_scene.sceneRoot;
    maPhysicsData[0].physicsRoot.objectID = 0;
    maPhysicsData[0].physicsRoot.pParent = &solid_scene.sceneRoot;
    maPhysicsData[0].solid = &solid;
    numsolids = 1;
    mapyend = 0;
    leveldata = map_storage + 4;
    leveldata[-2] = 0;

    /* Retail keeps the candidate endpoint when the post-contact sweep is
     * clear; stopping at the first contact leaves world.vy near 5 instead. */
    CHECK(jpb_PhysicsCheckCubeBlocking(
              &player, &world, &dir, &normal, 14.1421356f, &ground) == 1);
    CHECK(world.vx > 0.0f);
    CHECK(world.vy > 6.5f);

    leveldata = old_leveldata;
    pointerRegistry_Reset();
    mapyend = old_mapyend;
    numsolids = old_numsolids;
    return 0;
}

static int map_sound_calls;
static VECTOR map_sound_position;
static int map_sound_bank;
static char *map_sound_name;
static uint32_t map_sound_flag;

static uint16_t test_map_sound_hook(
    void *chunk,
    int loops,
    VECTOR *position,
    int bank,
    char *sound,
    uint32_t flag,
    void *user_data)
{
    (void)chunk;
    (void)loops;
    (void)user_data;
    ++map_sound_calls;
    map_sound_position = *position;
    map_sound_bank = bank;
    map_sound_name = sound;
    map_sound_flag = flag;
    return 1;
}

static void reset_map_effect_observations(void)
{
    map_sound_calls = 0;
    memset(&map_sound_position, 0, sizeof(map_sound_position));
    map_sound_bank = -1;
    map_sound_name = NULL;
    map_sound_flag = UINT32_MAX;
}

static int test_reset_jedi_complete(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_numsolids = numsolids;
    char old_level = LevelSelect;
    gamestruct old_game = GameStruct;
    objectRoot actor;
    modelObject model;
    animObject animation;
    physicsObject *physics = &maPhysicsData[0];
    playerObject *player = &gaPlayerData[0];
    sceneObject *scene = &maSceneData[0];
    int index;

    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    player_gInitPlayers(0);
    connect_complete_actor(
        &actor, scene, &model, physics, &animation, player);
    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    numsolids = 0;
    LevelSelect = 1;
    memset(&GameStruct, 0, sizeof(GameStruct));
    GameStruct.NumPlayers = 2;

    physics->flags = UINT32_MAX;
    physics->movemode = MOVE_COREDEATH;
    physics->pos.vy = 1234.0f;
    physics->solidgrabbed = &maPhysicsData[1];
    physics->noncollideframes = 9;
    physics->collidetime = 10;
    physics->anycollidetime = 11;
    physics->reversoi = 12;
    physics->clipcode = 13;
    physics->hangcheck = 14;
    physics->standee = &maPhysicsData[1];
    physics->airTime = 15;
    physics->airmov.vx = 16.0f;
    physics->airmov.vy = 17.0f;
    physics->airmov.vz = 18.0f;
    player->pFlags = UINT32_MAX;
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        maPhysicsData[index].userdata[0] = index + 1;
    }

    physics_ResetJedi(0);
    CHECK(physics->flags == UINT32_C(0xffe4bfc0));
    CHECK(physics->movemode == MOVE_NORMAL);
    CHECK(physics->pos.vy == -32760.0f);
    CHECK(physics->solidgrabbed == NULL);
    CHECK(physics->noncollideframes == 0);
    CHECK(physics->collidetime == 0);
    CHECK(physics->anycollidetime == 0);
    CHECK(physics->reversoi == 0);
    CHECK(physics->clipcode == 0);
    CHECK(physics->hangcheck == 0);
    CHECK(physics->standee == NULL);
    CHECK(physics->airTime == 0);
    CHECK(physics->airmov.vx == 0.0f);
    CHECK(physics->airmov.vy == 0.0f);
    CHECK(physics->airmov.vz == 0.0f);
    CHECK(player->pFlags == UINT32_C(0xfffffffe));
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        CHECK(maPhysicsData[index].userdata[0] == 0);
    }

    LevelSelect = 10;
    GameStruct.NumPlayers = 2;
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        maPhysicsData[index].userdata[0] = index + 20;
        gaPlayerData[index].playerID =
            (int16_t)((index & 1) == 0 ? 0x4c : 0x4b);
    }
    physics_ResetJedi(0);
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        CHECK(
            maPhysicsData[index].userdata[0] ==
            ((index & 1) == 0 ? index + 20 : 0));
    }

    GameStruct.NumPlayers = 0;
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        maPhysicsData[index].userdata[0] = index + 40;
    }
    physics_ResetJedi(0);
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        CHECK(maPhysicsData[index].userdata[0] == index + 40);
    }

    GameStruct.NumPlayers = 1;
    physics_ResetJedi(0);
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        CHECK(maPhysicsData[index].userdata[0] == 0);
    }

    GameStruct = old_game;
    LevelSelect = old_level;
    numsolids = old_numsolids;
    leveldata = old_leveldata;
    return 0;
}

static int test_streets_ending_collision_trigger(void)
{
    int32_t map_storage[8] = {0};
    int32_t *old_leveldata = leveldata;
    int old_numsolids = numsolids;
    int old_totalframes = totalframes;
    char old_level = LevelSelect;
    gamestruct old_game = GameStruct;
    uint32_t old_cube_flags = jpb_CubeRuntimeFlags;
    int32_t old_stapbikeindex[2] = {
        stapbikeindex[0], stapbikeindex[1]
    };
    uint16_t old_stapsound = stapsound;
    EffectHeader *old_effect = paEffects[18];
    EffectHeader effect;
    objectRoot actors[2];
    modelObject models[2];
    animObject animations[2];
    TestSoundStopCapture stop_capture;
    physicsObject *physics0 = &maPhysicsData[0];
    physicsObject *physics1 = &maPhysicsData[1];
    playerObject *player0 = &gaPlayerData[0];
    playerObject *player1 = &gaPlayerData[1];
    sceneObject *scene0 = &maSceneData[0];
    sceneObject *scene1 = &maSceneData[1];

    memset(&effect, 0, sizeof(effect));
    memset(&stop_capture, 0, sizeof(stop_capture));
    physics_gInitObjects(0);
    jpb_SceneInitPool(0);
    player_gInitPlayers(0);
    connect_complete_actor(
        &actors[0],
        scene0,
        &models[0],
        physics0,
        &animations[0],
        player0);
    connect_complete_actor(
        &actors[1],
        scene1,
        &models[1],
        physics1,
        &animations[1],
        player1);
    actors[1].objectID = 1;
    models[1].modelRoot.objectID = 1;
    physics1->physicsRoot.objectID = 1;
    animations[1].animRoot.objectID = 1;
    player1->playerRoot.objectID = 1;

    leveldata = map_storage + 4;
    leveldata[-2] = 0;
    numsolids = 0;
    LevelSelect = 8;
    totalframes = 0x21;
    memset(&GameStruct, 0, sizeof(GameStruct));
    GameStruct.NumPlayers = 1;
    jpb_CubeRuntimeFlags = 0;
    GameStruct.difficulty = 0;
    stapbikeindex[0] = 1;
    stapbikeindex[1] = 0;
    stapsound = 77;
    paEffects[18] = &effect;
    physics0->pos.vx = 10.0f;
    physics0->pos.vy = 20.0f;
    physics0->pos.vz = 30.0f;
    physics0->vpos.vx = 10;
    physics0->vpos.vy = 20;
    physics0->vpos.vz = 30;
    physics0->anycollidetime = UINT32_C(0x0001e000);
    physics0->userdata[0] = 5;
    physics1->userdata[0] = 6;
    bestinfo.flags = 0;
    bestinfo.facenormal.vx = 0.9f;
    jpb_PhysicsSetStreetsEndingCountdown(0);
    reset_map_effect_observations();
    CHECK(sound_LoadBank("resident", 0) == 0);
    jpb_SoundSetPlaySfxHook(test_map_sound_hook, NULL);
    jpb_SoundSetStopHook(
        test_sound_stop_hook, &stop_capture);

    CHECK(jpb_PhysicsTryStartStreetsEnding(
              physics0, 1) == 0);
    CHECK(jpb_PhysicsGetStreetsEndingCountdown() == 0);
    GameStruct.difficulty = 1;
    CHECK(jpb_PhysicsTryStartStreetsEnding(
              physics0, 1) == 1);
    CHECK(jpb_PhysicsGetStreetsEndingCountdown() == 0x13800);
    CHECK((jpb_CubeRuntimeFlags & UINT32_C(8)) != 0);
    CHECK((actors[0].flags & UINT32_C(0x20)) != 0);
    CHECK(stapbikeindex[0] == 0);
    CHECK(stapbikeindex[1] == 0);
    CHECK(stapsound == 0);
    CHECK(stop_capture.count == 1);
    CHECK(stop_capture.handles[0] == 77);
    CHECK(map_sound_calls == 1);
    CHECK(map_sound_bank == 0);
    CHECK(strcmp(map_sound_name, "explomed") == 0);
    CHECK(map_sound_flag == 0);
    CHECK(physics0->userdata[0] == 0);
    CHECK(physics1->userdata[0] == 0);
    CHECK(physics0->anycollidetime == 0);
    CHECK(physics0->collidetime == 0);
    CHECK(player0->pFlags == 0);
    CHECK(player1->pFlags == 0);
    CHECK(jpb_PhysicsTryStartStreetsEnding(
              physics0, 1) == 0);

    jpb_SoundSetPlaySfxHook(NULL, NULL);
    sound_FreeBank(0);
    jpb_SoundSetStopHook(NULL, NULL);
    paEffects[18] = old_effect;
    stapsound = old_stapsound;
    stapbikeindex[0] = old_stapbikeindex[0];
    stapbikeindex[1] = old_stapbikeindex[1];
    jpb_CubeRuntimeFlags = old_cube_flags;
    GameStruct = old_game;
    totalframes = old_totalframes;
    LevelSelect = old_level;
    numsolids = old_numsolids;
    leveldata = old_leveldata;
    jpb_PhysicsSetStreetsEndingCountdown(0);
    return 0;
}

static int test_launch_splash(void)
{
    int32_t map_storage[260] = {0};
    int32_t *old_leveldata = leveldata;
    int old_numsolids = numsolids;
    EffectHeader effect;
    EffectHeader *old_effect = paEffects[61];
    _Material material;
    _Material *old_material = effects1Handle[0];
    char old_level = LevelSelect;
    uint32_t old_game_state = GameStruct.GameState;
    uint8_t old_fun_factor = OptionStruct.FunFactor;
    physicsObject physics;
    SCB *scb;

    memset(&effect, 0, sizeof(effect));
    memset(&material, 0, sizeof(material));
    memset(&physics, 0, sizeof(physics));
    effect.num = 1;
    effect.aEffects[0].bank = 1;
    effect.aEffects[0].type = 0;
    material.iw = 8;
    material.ih = 6;
    paEffects[61] = &effect;
    effects1Handle[0] = &material;
    LevelSelect = 1;
    GameStruct.GameState &= ~UINT32_C(0x02000000);
    OptionStruct.FunFactor &= UINT8_C(0xfe);
    leveldata = map_storage + 4;
    leveldata[-2] = 1 << 10;
    numsolids = 0;
    physics.pos.vx = 32768.0f;
    physics.pos.vy = 100.0f;
    physics.pos.vz = -32512.0f;
    meminit();
    sprite_gInitSprites();
    reset_map_effect_observations();
    CHECK(sound_LoadBank("ruins", 3) == 0);
    jpb_SoundSetPlaySfxHook(test_map_sound_hook, NULL);

    jpb_PhysicsLaunchSplash(&physics);
    CHECK(physics.airTime == 0xf000);
    CHECK(mSCBDraw[0].head != NULL);
    scb = (SCB *)mSCBDraw[0].head;
    CHECK(scb->scb_Texture == &material);
    CHECK(scb->scb_vertex0.vx == -32512.0f);
    CHECK(scb->scb_vertex0.vy == -32763.0f);
    CHECK(scb->scb_vertex0.vz == 32764.0f);
    CHECK(map_sound_calls == 1);
    CHECK(map_sound_bank == 3);
    CHECK(strcmp(map_sound_name, "splash") == 0);
    CHECK(map_sound_flag == 0);
    CHECK(map_sound_position.vx == 32768);
    CHECK(map_sound_position.vy == 100);
    CHECK(map_sound_position.vz == -32512);

    jpb_SoundSetPlaySfxHook(NULL, NULL);
    sound_FreeBank(3);
    paEffects[61] = old_effect;
    effects1Handle[0] = old_material;
    LevelSelect = old_level;
    GameStruct.GameState = old_game_state;
    OptionStruct.FunFactor = old_fun_factor;
    leveldata = old_leveldata;
    numsolids = old_numsolids;
    return 0;
}

static int test_target_facing_helpers(void)
{
    objectRoot player = {0};
    objectRoot target = {0};
    sceneObject player_scene = {0};
    sceneObject target_scene = {0};
    physicsObject player_physics = {0};
    physicsObject target_physics = {0};

    player.pParent = &player_scene.sceneRoot;
    target.pParent = &target_scene.sceneRoot;
    player_scene.pPhysics = &player_physics.physicsRoot;
    target_scene.pPhysics = &target_physics.physicsRoot;
    player_physics.vpos.vx = 10;
    player_physics.vpos.vz = 20;
    target_physics.vpos.vx = 110;
    target_physics.vpos.vz = 20;

    CHECK(physics_gFaceTarget(&player, &target) == 1023);
    CHECK(physics_gFaceTarget(&player, NULL) == 0);
    CHECK(physics_gFaceTarget(NULL, &target) == 0);
    player_physics.face.vy = -1;
    CHECK(physics_ForceFaceLock(&player, &target) == 0);
    CHECK(player_physics.face.vy == 1023);
    player_physics.face.vy = -1;
    CHECK(physics_ForceFaceLock(&player, NULL) == 0);
    CHECK(player_physics.face.vy == 0);

    player_physics.angle.vy = 3000;
    CHECK(
        physics_gGetFaceTargetDelta(&player, &target) ==
        1977);
    CHECK(physics_gForceFaceTarget(&player, &target) == 0);
    CHECK(player_physics.angle.vy == 1023);

    player_physics.flags = UINT32_C(0x400000);
    player_physics.angle.vy = 333;
    CHECK(physics_gForceFaceTarget(&player, &target) == 0);
    CHECK(player_physics.angle.vy == 333);

    target_scene.pPhysics = NULL;
    CHECK(physics_gFaceTarget(&player, &target) == 0);
    CHECK(physics_gGetFaceTargetDelta(&player, &target) == 333);
    CHECK(physics_gForceFaceTarget(&player, &target) == 0);
    CHECK(player_physics.angle.vy == 333);

    player_scene.pPhysics = NULL;
    CHECK(physics_gFaceTarget(&player, &target) == 0);
    CHECK(physics_gGetFaceTargetDelta(&player, &target) == 0);
    CHECK(physics_gForceFaceTarget(&player, &target) == 0);
    return 0;
}

static int test_ground_target_and_object_owners(void)
{
    int32_t map_words[4] = {0};
    int32_t polygon = 1;
    int32_t *old_leveldata = leveldata;
    sceneObject *scene;
    physicsObject *physics;
    playerObject *player0 = &gaPlayerData[0];
    playerObject *player1 = &gaPlayerData[1];
    VECTOR target_offset = {11, 22, 33, 0x12345678};
    int row;
    int column;

    for (row = 0; row < JPB_PHYSICS_CAPACITY; ++row) {
        for (column = 0;
             column < JPB_PHYSICS_CAPACITY;
             ++column) {
            maRange[row][column] = 12.0f;
        }
    }
    physics_InitPhysics();
    for (row = 0; row < JPB_PHYSICS_CAPACITY; ++row) {
        for (column = 0;
             column < JPB_PHYSICS_CAPACITY;
             ++column) {
            CHECK(maRange[row][column] == -1.0f);
        }
    }
    CHECK(physics_MapAnimCallBack(NULL, NULL) == 0);

    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    player_gInitPlayers(0);
    scene = scene_gGetNewSceneObject(4);
    CHECK(scene == &maSceneData[4]);
    physics = physics_gCreateObject(scene);
    CHECK(physics == &maPhysicsData[4]);
    CHECK(scene->pPhysics == &physics->physicsRoot);
    CHECK(physics->physicsRoot.pParent == &scene->sceneRoot);
    CHECK(physics->maxledge == 0x10000);
    physics->lastpolyhit = &polygon;
    CHECK(physics_GetPoly(&physics->physicsRoot) == &polygon);

    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    player_gInitPlayers(0);
    maSceneData[0].sceneRoot.objectID = 0;
    maSceneData[0].pScene = &maSceneData[0].sceneRoot;
    maSceneData[0].pPhysics = &maPhysicsData[0].physicsRoot;
    maSceneData[0].pPlayer = &player0->playerRoot;
    maPhysicsData[0].physicsRoot.objectID = 0;
    maPhysicsData[0].physicsRoot.pParent =
        &maSceneData[0].sceneRoot;
    player0->playerRoot.objectID = 0;
    player0->playerRoot.pParent = &maSceneData[0].sceneRoot;
    maSceneData[1].sceneRoot.objectID = 1;
    maSceneData[1].pScene = &maSceneData[1].sceneRoot;
    maSceneData[1].pPhysics = &maPhysicsData[1].physicsRoot;
    maSceneData[1].pPlayer = &player1->playerRoot;
    maPhysicsData[1].physicsRoot.objectID = 1;
    maPhysicsData[1].physicsRoot.pParent =
        &maSceneData[1].sceneRoot;
    player1->playerRoot.objectID = 1;
    player1->playerRoot.pParent = &maSceneData[1].sceneRoot;

    leveldata = map_words;
    maPhysicsData[0].mapinfo.poly = &polygon;
    map_words[1] = INT32_C(0x20000);
    CHECK(physics_gCheckGround(player0) == 1);
    map_words[1] = 0;
    maPhysicsData[0].pos.vy = 132.9f;
    maPhysicsData[0].airGround = 100.0f;
    CHECK(physics_gCheckGround(player0) == 0);
    maPhysicsData[0].pos.vy = 133.0f;
    CHECK(physics_gCheckGround(player0) == 1);
    player0->pFlags = UINT32_C(1);
    maPhysicsData[0].height = 8;
    maPhysicsData[0].pos.vy = 131.0f;
    CHECK(physics_gCheckGround(player0) == 1);
    player0->pFlags = 0;

    maPhysicsData[0].angle = (VECTOR){0, 0, 0, 0};
    maPhysicsData[0].pos =
        (FVECTOR){100.75f, 200.25f, -50.9f};
    maPhysicsData[0].constmov =
        (FVECTOR){4.0f, 5.0f, 6.0f};
    maPhysicsData[1].mov =
        (FVECTOR){1.5f, -2.0f, 3.9f};
    maPhysicsData[1].constmov =
        (FVECTOR){7.0f, 8.0f, 9.0f};
    physics_gCalcTargetPos(0, &target_offset);
    CHECK(target_offset.vx == 109);
    CHECK(target_offset.vy == 224);
    CHECK(target_offset.vz == -21);
    CHECK(target_offset.pad == 0x12345678);
    CHECK(maPhysicsData[1].pos.vx == 109.0f);
    CHECK(maPhysicsData[1].pos.vy == 224.0f);
    CHECK(maPhysicsData[1].pos.vz == -21.0f);
    CHECK(maPhysicsData[0].constmov.vx == 0.0f);
    CHECK(maPhysicsData[0].constmov.vy == 0.0f);
    CHECK(maPhysicsData[0].constmov.vz == 0.0f);
    CHECK(maPhysicsData[1].constmov.vx == 0.0f);
    CHECK(maPhysicsData[1].constmov.vy == 0.0f);
    CHECK(maPhysicsData[1].constmov.vz == 0.0f);
    CHECK(maSceneData[1].v3WorldPosition.vx == 109);
    CHECK(maSceneData[1].v3WorldPosition.vy == 224);
    CHECK(maSceneData[1].v3WorldPosition.vz == -21);
    leveldata = old_leveldata;
    return 0;
}

static int test_nearest_physics_target(void)
{
    wsl_ENEMY enemies[4];
    wsl_BAP_PLACEMENT placements[4];
    const int candidate_ids[4] = {2, 3, 4, 5};
    int index;

    memset(enemies, 0, sizeof(enemies));
    memset(placements, 0, sizeof(placements));
    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    player_gInitPlayers(0);
    physics_InitPhysics();

    maSceneData[0].sceneRoot.objectID = 0;
    maSceneData[0].pScene = &maSceneData[0].sceneRoot;
    maSceneData[0].pPhysics = &maPhysicsData[0].physicsRoot;
    maPhysicsData[0].physicsRoot.objectID = 0;
    maPhysicsData[0].physicsRoot.pParent =
        &maSceneData[0].sceneRoot;

    for (index = 0; index < 4; ++index) {
        int id = candidate_ids[index];
        playerObject *player = &gaPlayerData[id];

        maSceneData[id].sceneRoot.objectID = id;
        maSceneData[id].pScene = &maSceneData[id].sceneRoot;
        maSceneData[id].pPhysics =
            &maPhysicsData[id].physicsRoot;
        maSceneData[id].pPlayer = &player->playerRoot;
        maPhysicsData[id].physicsRoot.objectID = id;
        maPhysicsData[id].physicsRoot.pParent =
            &maSceneData[id].sceneRoot;
        player->playerRoot.objectID = id;
        player->playerRoot.pParent =
            &maSceneData[id].sceneRoot;
        player->pEnemy = &enemies[index];
        enemies[index].pPlace = &placements[index];
        placements[index].aiDf.ownerType = 7;
    }
    placements[3].aiDf.ownerType = 8;
    maSceneData[4].sceneRoot.flags = UINT32_C(0x20);
    maRange[0][2] = 500.0f;
    maRange[0][3] = 100.0f;
    maRange[0][4] = 25.0f;
    maRange[0][5] = 10.0f;

    CHECK(physics_gGetNearestTarget(
              &maPhysicsData[0].physicsRoot, 7) ==
          &maPhysicsData[3].physicsRoot);
    maSceneData[3].sceneRoot.flags = UINT32_C(0x20);
    CHECK(physics_gGetNearestTarget(
              &maPhysicsData[0].physicsRoot, 7) ==
          &maPhysicsData[2].physicsRoot);
    maRange[0][2] = 0.0f;
    CHECK(physics_gGetNearestTarget(
              &maPhysicsData[0].physicsRoot, 7) == NULL);
    return 0;
}

static int test_launch_map_anim_effects(void)
{
    EffectHeader effect;
    EffectHeader *old_effect = paEffects[10];
    _Material material;
    _Material *old_material = effects1Handle[0];
    playerObject old_players[JPB_PLAYER_CAPACITY - 2];
    physicsObject old_physics[JPB_PLAYER_CAPACITY - 2];
    char old_level = LevelSelect;
    uint32_t old_game_state = GameStruct.GameState;
    uint8_t old_fun_factor = OptionStruct.FunFactor;
    VECTOR worldpos = {11, 22, 33, 0};
    int32_t events[2] = {
        (int32_t)(
            (UINT32_C(1) << 24) |
            (UINT32_C(3) << 16) |
            (UINT32_C(4) << 8) |
            UINT32_C(2)),
        (int32_t)(UINT32_C(14) << 24)
    };
    int i;
    Node *last_effect_scb;

    memset(&effect, 0, sizeof(effect));
    memset(&material, 0, sizeof(material));
    effect.num = 2;
    effect.aEffects[0].bank = 1;
    effect.aEffects[0].type = 0;
    material.iw = 8;
    material.ih = 6;
    paEffects[10] = &effect;
    effects1Handle[0] = &material;
    CHECK(sound_LoadBank("resident", 3) == 0);
    jpb_SoundSetPlaySfxHook(test_map_sound_hook, NULL);
    GameStruct.GameState &= ~UINT32_C(0x02000000);
    OptionStruct.FunFactor &= UINT8_C(0xfe);
    meminit();
    sprite_gInitSprites();

    reset_map_effect_observations();
    cullmesh[0] = 1;
    cullmesh[1] = 0;
    LevelSelect = 1;
    LaunchMapAnimEffects(2, &worldpos, events);
    CHECK(mSCBDraw[0].head != NULL);
    CHECK(((SCB *)mSCBDraw[0].head)->scb_Texture == &material);
    CHECK(((SCB *)mSCBDraw[0].head)->scb_vertex0.vx == 33.0f);
    CHECK(((SCB *)mSCBDraw[0].head)->scb_vertex0.vy == 19.0f);
    CHECK(((SCB *)mSCBDraw[0].head)->scb_vertex0.vz == 7.0f);
    CHECK(map_sound_calls == 1);
    CHECK(map_sound_bank == 3);
    CHECK(strcmp(map_sound_name, "explosm") == 0);
    CHECK(map_sound_flag == 0);
    CHECK(map_sound_position.vx == 0x7e80);
    CHECK(map_sound_position.vy == 0x380);
    CHECK(map_sound_position.vz == 0x8580);
    CHECK(cullmesh[0] == 0);
    CHECK(cullmesh[1] == 1);
    last_effect_scb = mSCBDraw[0].tail;

    reset_map_effect_observations();
    LevelSelect = 4;
    LaunchMapAnimEffects(2, &worldpos, events);
    CHECK(mSCBDraw[0].tail == last_effect_scb);
    CHECK(map_sound_calls == 0);

    reset_map_effect_observations();
    events[0] = (int32_t)(UINT32_C(2) << 24);
    cullmesh[3] = 0;
    cullmesh[4] = 1;
    LevelSelect = 8;
    LaunchMapAnimEffects(1, &worldpos, events);
    CHECK(mSCBDraw[0].tail != last_effect_scb);
    CHECK(cullmesh[3] == 1);
    CHECK(cullmesh[4] == 0);

    memcpy(
        old_players,
        &gaPlayerData[2],
        sizeof(old_players));
    memcpy(
        old_physics,
        &maPhysicsData[2],
        sizeof(old_physics));
    memset(
        &gaPlayerData[2],
        0,
        sizeof(old_players));
    memset(
        &maPhysicsData[2],
        0,
        sizeof(old_physics));
    for (i = 2; i < JPB_PLAYER_CAPACITY; ++i) {
        gaPlayerData[i].playerRoot.objectID = -1;
    }
    gaPlayerData[2].playerRoot.objectID = 0;
    gaPlayerData[2].playerID = 0x4c;
    maPhysicsData[2].pos.vx = 10.0f;
    gaPlayerData[3].playerRoot.objectID = 0;
    gaPlayerData[3].playerID = 0x4c;
    maPhysicsData[3].pos.vx = 20.0f;
    events[0] = (int32_t)(UINT32_C(3) << 24);
    LevelSelect = 10;
    LaunchMapAnimEffects(1, &worldpos, events);
    CHECK(maPhysicsData[2].userdata[0] == 1);
    CHECK(maPhysicsData[3].userdata[0] == 0);
    memcpy(
        &gaPlayerData[2],
        old_players,
        sizeof(old_players));
    memcpy(
        &maPhysicsData[2],
        old_physics,
        sizeof(old_physics));

    jpb_SoundSetPlaySfxHook(NULL, NULL);
    sound_FreeBank(3);
    paEffects[10] = old_effect;
    effects1Handle[0] = old_material;
    LevelSelect = old_level;
    GameStruct.GameState = old_game_state;
    OptionStruct.FunFactor = old_fun_factor;
    return 0;
}

static int test_map_event_tables(void)
{
    static const char *const expected_sounds[16] = {
        "explosm",
        "break1",
        "break2",
        "walbreak",
        "lgspark",
        "explomed",
        "glasbrk1",
        "trap",
        "walbreak",
        "brk_pole",
        "trap",
        "beam_on",
        "lasrgate",
        "forcefld1",
        "explosm",
        "sabrhit7"
    };
    int level;
    int event;

    for (event = 0; event < 15; ++event) {
        CHECK(eventarray[0][event] == 0);
    }
    for (level = 1; level < 30; ++level) {
        CHECK(eventarray[level][0] == 0);
        CHECK(eventarray[level][14] == 0);
        for (event = 1; event < 14; ++event) {
            uint16_t expected =
                level == 4 && event == 1
                    ? UINT16_C(0x0e1e)
                    : UINT16_C(0x0e0a);

            CHECK(eventarray[level][event] == expected);
        }
    }
    for (event = 0; event < 16; ++event) {
        CHECK(strcmp(maphitsounds[event], expected_sounds[event]) == 0);
    }
    return 0;
}

static int test_snapshot_position(void)
{
    sceneObject *scene;
    physicsObject *physics;
    playerObject player;
    modelObject model;
    Mnode pelvis;

    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    coll_ResetCollisionSystem();
    scene = &maSceneData[0];
    physics = &maPhysicsData[0];
    memset(&player, 0, sizeof(player));
    memset(&model, 0, sizeof(model));
    memset(&pelvis, 0, sizeof(pelvis));

    scene->sceneRoot.objectID = 0;
    scene->pScene = &scene->sceneRoot;
    scene->pModel = &model.modelRoot;
    scene->pPhysics = &physics->physicsRoot;
    scene->pPlayer = &player.playerRoot;
    physics->physicsRoot.objectID = 0;
    physics->physicsRoot.pParent = &scene->sceneRoot;
    player.playerRoot.objectID = 0;
    player.playerRoot.pParent = &scene->sceneRoot;
    model.modelRoot.objectID = 0;
    model.modelRoot.pParent = &scene->sceneRoot;

    scene->v3WorldPosition.vx = 10;
    scene->v3WorldPosition.vy = 20;
    scene->v3WorldPosition.vz = 30;
    scene->v3SnapShotPosition.vx = 100;
    scene->v3SnapShotPosition.vy = 200;
    scene->v3SnapShotPosition.vz = 300;
    physics_gSnapShotPosition(&player.playerRoot, 60);
    CHECK(physics->pos.vx == 10.0f);
    CHECK(physics->pos.vy == 80.0f);
    CHECK(physics->pos.vz == 30.0f);
    CHECK(physics->snapshotpos.vx == 100.0f);
    CHECK(physics->snapshotpos.vy == 200.0f);
    CHECK(physics->snapshotpos.vz == 300.0f);

    player.playernum = 2;
    model.flags = UINT32_C(0x20);
    pelvis.id = NODE_DYNAMIC;
    pelvis.v3RotCenter.vy = 777;
    coll_gRegisterNode(player.playernum, &pelvis);
    physics_gSnapShotPosition(&player.playerRoot, 60);
    CHECK(physics->pos.vy == 777.0f);

    player.pFlags = UINT32_C(0x2000);
    physics->pos.vx = -1.0f;
    physics->snapshotpos.vy = -2.0f;
    physics_gSnapShotPosition(&player.playerRoot, 60);
    CHECK(physics->pos.vx == -1.0f);
    CHECK(physics->snapshotpos.vy == -2.0f);

    player.pFlags = 0;
    scene->sceneRoot.flags = UINT32_C(0x20);
    physics->pos.vx = -3.0f;
    physics_gSnapShotPosition(&player.playerRoot, 60);
    CHECK(physics->pos.vx == -3.0f);
    return 0;
}

static int test_character_blocking_kernel(void)
{
    playerObject player0;
    playerObject player1;
    sceneObject scene1;
    physicsObject p0;
    physicsObject p1;
    FVECTOR testpos0 = {0.0f, 0.0f, 0.0f};
    float range = -1.0f;

    memset(&player0, 0, sizeof(player0));
    memset(&player1, 0, sizeof(player1));
    memset(&scene1, 0, sizeof(scene1));
    memset(&p0, 0, sizeof(p0));
    memset(&p1, 0, sizeof(p1));
    p1.physicsRoot.pParent = &scene1.sceneRoot;
    scene1.pPlayer = &player1.playerRoot;
    p0.radius = 10;
    p1.radius = 10;
    p0.height = 20;
    p1.height = 20;
    p0.mass = 10;
    p1.mass = 30;
    p1.pos.vx = 5.0f;

    CHECK(jpb_PhysicsCharBlockingState(
              &player0,
              &p0,
              &p1,
              &testpos0,
              &range) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(range - 5.0f) < 0.00001f);
    CHECK(fabsf(p0.mov.vx - -11.25f) < 0.00001f);
    CHECK(fabsf(p1.mov.vx - 3.75f) < 0.00001f);
    CHECK(p0.mov.vy == 0.0f);
    CHECK(p1.mov.vy == 0.0f);
    CHECK(p0.mov.vz == 0.0f);
    CHECK(p1.mov.vz == 0.0f);
    CHECK((p0.flags & UINT32_C(0x80800)) ==
          UINT32_C(0x80800));
    CHECK((p1.flags & UINT32_C(0x80800)) ==
          UINT32_C(0x80800));

    memset(&p0.mov, 0, sizeof(p0.mov));
    memset(&p1.mov, 0, sizeof(p1.mov));
    p0.flags = UINT32_C(0x2000);
    p1.flags = UINT32_C(0x2000);
    p0.mass = 10;
    p1.mass = 30;
    p0.radius = 10;
    p1.radius = 10;
    p1.pos.vx = 5.0f;
    p1.pos.vy = 5.0f;
    CHECK(jpb_PhysicsCharBlockingState(
              &player0,
              &p0,
              &p1,
              &testpos0,
              &range) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(range - sqrtf(50.0f)) < 0.00001f);
    CHECK(fabsf(p0.mov.vx - -7.9549513f) < 0.0001f);
    CHECK(fabsf(p0.mov.vy - 7.9549513f) < 0.0001f);
    CHECK(fabsf(p1.mov.vx - 2.6516504f) < 0.0001f);
    CHECK(fabsf(p1.mov.vy - 2.6516504f) < 0.0001f);

    memset(&p0.mov, 0, sizeof(p0.mov));
    memset(&p1.mov, 0, sizeof(p1.mov));
    p1.pos.vy = 0.0f;
    p0.flags = 0;
    p1.flags = 0;
    p0.mass = INT16_MAX;
    p1.mass = 10;
    p0.radius = 100;
    p1.radius = 100;
    p1.pos.vx = 1.0f;
    CHECK(jpb_PhysicsCharBlockingState(
              &player0,
              &p0,
              &p1,
              &testpos0,
              &range) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(p0.mov.vx == 0.0f);
    CHECK(p1.mov.vx == 48.0f);

    memset(&p0.mov, 0, sizeof(p0.mov));
    memset(&p1.mov, 0, sizeof(p1.mov));
    p0.flags = 0;
    p1.flags = UINT32_C(0x20);
    p0.mass = 10;
    p1.mass = 30;
    p0.radius = 10;
    p1.radius = 10;
    p1.pos.vx = 5.0f;
    CHECK(jpb_PhysicsCharBlockingState(
              &player0,
              &p0,
              &p1,
              &testpos0,
              &range) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(p0.mov.vx == 0.0f);
    CHECK(p1.mov.vx == 0.0f);
    CHECK(p0.flags == 0);
    CHECK(p1.flags == UINT32_C(0x20));

    p1.flags = 0;
    p1.pos.vy = 100.0f;
    CHECK(jpb_PhysicsCharBlockingState(
              &player0,
              &p0,
              &p1,
              &testpos0,
              &range) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(range - sqrtf(10025.0f)) < 0.00001f);
    CHECK(p0.mov.vx == 0.0f);
    CHECK(p1.mov.vx == 0.0f);
    return 0;
}

static int test_move_character_contact_sweep(void)
{
    sceneObject *scene0;
    sceneObject *scene1;
    physicsObject *p0;
    physicsObject *p1;
    playerObject *player0;
    playerObject *player1;
    int index;

    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    player_gInitPlayers(0);
    scene0 = &maSceneData[0];
    scene1 = &maSceneData[1];
    p0 = &maPhysicsData[0];
    p1 = &maPhysicsData[1];
    player0 = &gaPlayerData[0];
    player1 = &gaPlayerData[1];

    scene0->sceneRoot.objectID = 0;
    scene0->pScene = &scene0->sceneRoot;
    scene0->pPhysics = &p0->physicsRoot;
    scene0->pPlayer = &player0->playerRoot;
    p0->physicsRoot.objectID = 0;
    p0->physicsRoot.pParent = &scene0->sceneRoot;
    player0->playerRoot.objectID = 0;
    player0->playerRoot.pParent = &scene0->sceneRoot;

    scene1->sceneRoot.objectID = 1;
    scene1->pScene = &scene1->sceneRoot;
    scene1->pPhysics = &p1->physicsRoot;
    scene1->pPlayer = &player1->playerRoot;
    p1->physicsRoot.objectID = 1;
    p1->physicsRoot.pParent = &scene1->sceneRoot;
    player1->playerRoot.objectID = 1;
    player1->playerRoot.pParent = &scene1->sceneRoot;

    p0->radius = 10;
    p1->radius = 10;
    p0->height = 20;
    p1->height = 20;
    p0->mass = 10;
    p1->mass = 30;
    p1->pos.vx = 5.0f;
    for (index = 0; index < JPB_PHYSICS_CAPACITY; ++index) {
        maRange[0][index] = 123.0f;
    }

    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(fabsf(maRange[0][1] - 5.0f) < 0.00001f);
    for (index = 2; index < JPB_PHYSICS_CAPACITY; ++index) {
        CHECK(maRange[0][index] == -1.0f);
    }
    CHECK(fabsf(p0->mov.vx - -11.25f) < 0.00001f);
    CHECK(fabsf(p1->mov.vx - 3.75f) < 0.00001f);

    memset(&p0->mov, 0, sizeof(p0->mov));
    memset(&p1->mov, 0, sizeof(p1->mov));
    p0->flags = 0;
    p1->flags = 0;
    player1->pFlags = UINT32_C(0x0800);
    maRange[0][1] = 123.0f;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(maRange[0][1] == -1.0f);
    CHECK(p0->mov.vx == 0.0f);
    CHECK(p1->mov.vx == 0.0f);

    player1->pFlags = 0;
    p1->flags = UINT32_C(0x00800000);
    player1->playerID = 12;
    maRange[0][1] = 123.0f;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(maRange[0][1] == -1.0f);

    p1->flags = 0;
    player0->pFlags = UINT32_C(0x04000000);
    maRange[0][1] = 123.0f;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(maRange[0][1] == 123.0f);
    return 0;
}

static int test_move_large_character_node_contacts(void)
{
    sceneObject *scene0;
    sceneObject *scene1;
    physicsObject *p0;
    physicsObject *p1;
    playerObject *player0;
    playerObject *player1;
    Mnode nodes[6];
    int index;

    static const int desert_node_ids[4] = {
        0x00, 0x0e, 0x14, 0x15
    };
    static const int worm_node_ids[6] = {
        0x00, 0x0e, 0x0f, 0x17, 0x19, 0x1a
    };

    CHECK(maDesert_BNodeSizes[0].radius1 == 0x100);
    CHECK(maDesert_BNodeSizes[0].id == 0);
    CHECK(maDesert_BNodeSizes[2].radius1 == 0x80);
    CHECK(maDesert_BNodeSizes[3].id == 0x15);
    CHECK(maWormNodeSizes[0].id == 0);
    CHECK(maWormNodeSizes[2].radius1 == 0x100);
    CHECK(maWormNodeSizes[4].id == 0x19);
    CHECK(maWormNodeSizes[5].radius1 == 0x66);

    jpb_SceneInitPool(0);
    physics_gInitObjects(0);
    player_gInitPlayers(0);
    coll_ResetCollisionSystem();
    scene0 = &maSceneData[0];
    scene1 = &maSceneData[1];
    p0 = &maPhysicsData[0];
    p1 = &maPhysicsData[1];
    player0 = &gaPlayerData[0];
    player1 = &gaPlayerData[1];

    scene0->sceneRoot.objectID = 0;
    scene0->pScene = &scene0->sceneRoot;
    scene0->pPhysics = &p0->physicsRoot;
    scene0->pPlayer = &player0->playerRoot;
    p0->physicsRoot.objectID = 0;
    p0->physicsRoot.pParent = &scene0->sceneRoot;
    player0->playerRoot.objectID = 0;
    player0->playerRoot.pParent = &scene0->sceneRoot;

    scene1->sceneRoot.objectID = 1;
    scene1->pScene = &scene1->sceneRoot;
    scene1->pPhysics = &p1->physicsRoot;
    scene1->pPlayer = &player1->playerRoot;
    p1->physicsRoot.objectID = 1;
    p1->physicsRoot.pParent = &scene1->sceneRoot;
    player1->playerRoot.objectID = 1;
    player1->playerRoot.pParent = &scene1->sceneRoot;

    p0->radius = 10;
    p0->pos.vx = 20.0f;
    p0->pos.vy = 10.0f;
    p1->flags = UINT32_C(0x00800000);
    player1->playerID = JPB_PLAYER_ID_DESERT_BEAST;

    memset(nodes, 0, sizeof(nodes));
    for (index = 0; index < 4; ++index) {
        nodes[index].id =
            (modelNodeId)(
                NODE_DYNAMIC |
                (unsigned)desert_node_ids[index]);
        nodes[index].v3RotCenter.vx = 1000;
        nodes[index].v3RotCenter.vy = 10;
        coll_gRegisterNode(1, &nodes[index]);
    }
    nodes[2].v3RotCenter.vx = 10;
    maRange[0][1] = 123.0f;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(maRange[0][1] == -1.0f);
    CHECK(fabsf(p0->mov.vx - 128.0f) < 0.00001f);
    CHECK(p0->mov.vy == 0.0f);
    CHECK(p0->mov.vz == 0.0f);
    CHECK((p0->flags & UINT32_C(0x80800)) ==
          UINT32_C(0x80800));
    CHECK(p1->mov.vx == 0.0f);

    memset(&p0->mov, 0, sizeof(p0->mov));
    p0->flags = 0;
    nodes[2].flags = 1;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(p0->mov.vx == 0.0f);
    CHECK(p0->flags == 0);

    nodes[2].flags = 0;
    nodes[2].v3RotCenter.vy = -119;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(p0->mov.vx == 0.0f);
    CHECK(p0->flags == 0);

    coll_ResetCollisionSystem();
    memset(nodes, 0, sizeof(nodes));
    for (index = 0; index < 6; ++index) {
        int node_id = worm_node_ids[index];

        nodes[index].id =
            (modelNodeId)(NODE_DYNAMIC | (unsigned)node_id);
        nodes[index].v3RotCenter.vx = 1000;
        nodes[index].v3RotCenter.vy = 10;
        coll_gRegisterNode(1, &nodes[index]);
    }
    nodes[4].v3RotCenter.vx = 12;
    memset(&p0->mov, 0, sizeof(p0->mov));
    p0->flags = 0;
    player1->playerID = JPB_PLAYER_ID_WORM;
    CHECK(jpb_PhysicsMoveCharacterContacts(p0) ==
          JPB_PHYSICS_RESULT_OK);
    CHECK(maRange[0][1] == -1.0f);
    CHECK(fabsf(p0->mov.vx - 104.0f) < 0.00001f);
    CHECK(p0->mov.vy == 0.0f);
    CHECK(p0->mov.vz == 0.0f);
    CHECK((p0->flags & UINT32_C(0x80800)) ==
          UINT32_C(0x80800));
    return 0;
}

static int test_range_cache_hit_and_miss(void)
{
    sceneObject scene0;
    sceneObject scene1;
    physicsObject p0;
    physicsObject p1;

    memset(&scene0, 0, sizeof(scene0));
    memset(&scene1, 0, sizeof(scene1));
    memset(&p0, 0, sizeof(p0));
    memset(&p1, 0, sizeof(p1));
    p0.physicsRoot.objectID = 2;
    p1.physicsRoot.objectID = 5;
    p0.physicsRoot.pParent = &scene0.sceneRoot;
    p1.physicsRoot.pParent = &scene1.sceneRoot;
    scene0.pPhysics = &p0.physicsRoot;
    scene1.pPhysics = &p1.physicsRoot;

    maRange[2][5] = 77.9f;
    CHECK(physics_gGetRange(
              &p0.physicsRoot,
              &p1.physicsRoot) == 77);
    CHECK(physics_gGetRange(
              &p1.physicsRoot,
              &p0.physicsRoot) == 77);

    maRange[2][5] = -1.0f;
    p0.vpos.vx = 0;
    p0.vpos.vy = 0;
    p0.vpos.vz = 0;
    p1.vpos.vx = 3;
    p1.vpos.vy = 4;
    p1.vpos.vz = 12;
    CHECK(physics_gGetRange(
              &p0.physicsRoot,
              &p1.physicsRoot) == 13);
    p1.physicsRoot.objectID = -1;
    CHECK(physics_gGetRange(
              &p0.physicsRoot,
              &p1.physicsRoot) == -1);
    return 0;
}

#if defined(_WIN32)
static uint32_t physics_retail_random_state = UINT32_C(0x50485953);

static uint32_t physics_retail_random(void)
{
    physics_retail_random_state =
        physics_retail_random_state * UINT32_C(1664525) +
        UINT32_C(1013904223);
    return physics_retail_random_state;
}

static float physics_retail_random_float(float low, float high)
{
    float unit =
        (float)(physics_retail_random() & UINT32_C(0x00ffffff)) /
        16777215.0f;

    return low + (high - low) * unit;
}

static uint8_t *physics_load_fed_collision(
    const char *executable_path, size_t *size)
{
    char path[MAX_PATH];
    const char *slash = strrchr(executable_path, '\\');
    const char *forward_slash = strrchr(executable_path, '/');
    const char suffix[] = "res\\level\\W3D\\fed.j3d";
    FILE *file;
    long file_size;
    uint8_t *storage;
    size_t prefix;

    if (forward_slash != NULL &&
        (slash == NULL || forward_slash > slash)) {
        slash = forward_slash;
    }
    if (slash == NULL) {
        return NULL;
    }
    prefix = (size_t)(slash - executable_path) + 1;
    if (prefix + sizeof(suffix) > sizeof(path)) {
        return NULL;
    }
    memcpy(path, executable_path, prefix);
    memcpy(path + prefix, suffix, sizeof(suffix));
    file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0 ||
        (file_size = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    storage = (uint8_t *)malloc((size_t)file_size);
    if (storage == NULL ||
        fread(storage, 1, (size_t)file_size, file) !=
            (size_t)file_size) {
        free(storage);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size = (size_t)file_size;
    return storage;
}

static int test_retail_collision_differential(const char *path)
{
    typedef int (*RetailSphereAndPoly)(void);
    typedef int (*RetailPolyCollideCheck)(void);
    typedef int (*RetailNewClosestPoly)(
        FVECTOR *,
        FVECTOR *,
        FVECTOR *,
        float,
        float,
        FVECTOR *,
        int,
        int32_t **,
        int32_t **,
        int32_t **);
    typedef int (*RetailFindWalkHeight)(
        VECTOR *, VECTOR *, objectRoot *, unsigned);
    typedef int (*RetailCheckCubeBlocking)(
        playerObject *, FVECTOR *, FVECTOR *, FVECTOR *, float, float *);
    typedef float (*RetailVectorNormalize)(FVECTOR *);
    enum {
        RETAIL_VECTOR_NORMALIZE_RVA = 0x9A470,
        RETAIL_FIND_WALK_HEIGHT_RVA = 0xB0470,
        RETAIL_CHECK_CUBE_BLOCKING_RVA = 0xDC5F0,
        RETAIL_NEW_CLOSEST_POLY_RVA = 0xDFB00,
        RETAIL_GPWORLD_RVA = 0x4AFDA0,
        RETAIL_GLOBAL_FRAME_RATE_RVA = 0x4CC0A0,
        RETAIL_FLOAT_FRAME_RATE_RVA = 0x4CC0A4,
        RETAIL_UBER_X_RANGE_RVA = 0x4F1AB8,
        RETAIL_UBER_Z_RANGE_RVA = 0x4F1ABC,
        RETAIL_UBER_LOCK_RVA = 0x4F1AC0,
        RETAIL_POLY_COLLIDE_CHECK_RVA = 0xE20B0,
        RETAIL_SPHERE_AND_POLY_RVA = 0xE22B0,
        RETAIL_BESTINFO_RVA = 0x53A4E0,
        RETAIL_EDGE_START_RVA = 0x53A520,
        RETAIL_EDGE_END_RVA = 0x53A530,
        RETAIL_LEVELDATA_RVA = 0x537C88,
        RETAIL_LEVEL_SELECT_RVA = 0x537DEA,
        RETAIL_TOTAL_FRAMES_RVA = 0x547B48,
        RETAIL_CVARS_RVA = 0x951AA0,
        RETAIL_NUMSOLIDS_RVA = 0x951B90,
        RETAIL_PHYSICS_DATA_RVA = 0x951BA0,
        RETAIL_MVP_RVA = 0x954320,
        RETAIL_CAMERA_RVA = 0x10DE6A0,
        RETAIL_MAPYEND_RVA = 0x10DBEE0
    };
    HMODULE image = LoadLibraryExA(
        path, NULL, DONT_RESOLVE_DLL_REFERENCES);
    uint8_t *base;
    RetailVectorNormalize retail_vector_normalize;
    RetailPolyCollideCheck retail_poly_collide_check;
    RetailNewClosestPoly retail_new_closest_poly;
    RetailFindWalkHeight retail_find_walk_height;
    RetailCheckCubeBlocking retail_check_cube_blocking;
    RetailSphereAndPoly retail_sphere_and_poly;
    _collide_info *retail_bestinfo;
    FVECTOR *retail_edge_start;
    FVECTOR *retail_edge_end;
    _movement_packet *retail_mvp;
    _collidevars *retail_cvars;
    int32_t **retail_leveldata;
    int32_t *retail_numsolids;
    int32_t *retail_mapyend;
    WorldData **retail_world;
    int32_t *retail_global_frame_rate;
    float *retail_float_frame_rate;
    int32_t *retail_uber_x_range;
    int32_t *retail_uber_z_range;
    int32_t *retail_uber_lock;
    char *retail_level_select;
    int32_t *retail_total_frames;
    physicsObject *retail_physics_data;
    Camera *retail_camera;
    int iteration;

    CHECK(image != NULL);
    base = (uint8_t *)(void *)image;
    retail_vector_normalize = (RetailVectorNormalize)(void *)(
        base + RETAIL_VECTOR_NORMALIZE_RVA);
    retail_poly_collide_check = (RetailPolyCollideCheck)(void *)(
        base + RETAIL_POLY_COLLIDE_CHECK_RVA);
    retail_new_closest_poly = (RetailNewClosestPoly)(void *)(
        base + RETAIL_NEW_CLOSEST_POLY_RVA);
    retail_find_walk_height = (RetailFindWalkHeight)(void *)(
        base + RETAIL_FIND_WALK_HEIGHT_RVA);
    retail_check_cube_blocking = (RetailCheckCubeBlocking)(void *)(
        base + RETAIL_CHECK_CUBE_BLOCKING_RVA);
    retail_sphere_and_poly = (RetailSphereAndPoly)(void *)(
        base + RETAIL_SPHERE_AND_POLY_RVA);
    retail_bestinfo = (_collide_info *)(void *)(
        base + RETAIL_BESTINFO_RVA);
    retail_edge_start = (FVECTOR *)(void *)(
        base + RETAIL_EDGE_START_RVA);
    retail_edge_end = (FVECTOR *)(void *)(
        base + RETAIL_EDGE_END_RVA);
    retail_cvars = (_collidevars *)(void *)(base + RETAIL_CVARS_RVA);
    retail_mvp = (_movement_packet *)(void *)(base + RETAIL_MVP_RVA);
    retail_leveldata = (int32_t **)(void *)(
        base + RETAIL_LEVELDATA_RVA);
    retail_numsolids = (int32_t *)(void *)(
        base + RETAIL_NUMSOLIDS_RVA);
    retail_mapyend = (int32_t *)(void *)(base + RETAIL_MAPYEND_RVA);
    retail_world = (WorldData **)(void *)(base + RETAIL_GPWORLD_RVA);
    retail_global_frame_rate = (int32_t *)(void *)(
        base + RETAIL_GLOBAL_FRAME_RATE_RVA);
    retail_float_frame_rate = (float *)(void *)(
        base + RETAIL_FLOAT_FRAME_RATE_RVA);
    retail_uber_x_range = (int32_t *)(void *)(
        base + RETAIL_UBER_X_RANGE_RVA);
    retail_uber_z_range = (int32_t *)(void *)(
        base + RETAIL_UBER_Z_RANGE_RVA);
    retail_uber_lock = (int32_t *)(void *)(
        base + RETAIL_UBER_LOCK_RVA);
    retail_level_select = (char *)(void *)(
        base + RETAIL_LEVEL_SELECT_RVA);
    retail_total_frames = (int32_t *)(void *)(
        base + RETAIL_TOTAL_FRAMES_RVA);
    retail_physics_data = (physicsObject *)(void *)(
        base + RETAIL_PHYSICS_DATA_RVA);
    retail_camera = (Camera *)(void *)(base + RETAIL_CAMERA_RVA);

    {
        _movement_packet initial;
        _collide_info reconstructed_info;
        int reconstructed_result;
        int retail_result;

        memset(&initial, 0, sizeof(initial));
        initial.points[0] = (FVECTOR){10240.0f, 4096.0f, -6656.0f};
        initial.points[1] = (FVECTOR){10240.0f, 3840.0f, -6656.0f};
        initial.points[2] = (FVECTOR){10496.0f, 3840.0f, -6912.0f};
        initial.points[3] = (FVECTOR){10496.0f, 4096.0f, -6912.0f};
        initial.facenormal = (FVECTOR){
            -0x1.69p-1f, 0.0f, -0x1.69p-1f
        };
        initial.movement = (FVECTOR){
            0x1.2f44d8p-3f,
            0x1.d81d72p-1f,
            0x1.6e13dp-2f
        };
        initial.startpos = (FVECTOR){
            0x1.44dp+13f,
            0x1.e6ep+11f,
            -0x1.ae6p+12f
        };
        initial.to = (FVECTOR){
            0x1.44f1e6p+13f,
            0x1.ea2c6p+11f,
            -0x1.adbc52p+12f
        };
        initial.radius = 54.0f;
        initial.distance = 0x1.c9dac2p+4f;
        initial.numsides = 4;
        initial.vmin.vx = fminf(
            initial.startpos.vx, initial.to.vx) - initial.radius;
        initial.vmin.vy = fminf(
            initial.startpos.vy, initial.to.vy) - initial.radius;
        initial.vmin.vz = fminf(
            initial.startpos.vz, initial.to.vz) - initial.radius;
        initial.vmax.vx = fmaxf(
            initial.startpos.vx, initial.to.vx) + initial.radius;
        initial.vmax.vy = fmaxf(
            initial.startpos.vy, initial.to.vy) + initial.radius;
        initial.vmax.vz = fmaxf(
            initial.startpos.vz, initial.to.vz) + initial.radius;

        mvp = initial;
        memset(&cvars, 0, sizeof(cvars));
        reconstructed_result = jpb_PhysicsSphereAndPoly();
        reconstructed_info = mvp.info;

        *retail_mvp = initial;
        memset(retail_cvars, 0, sizeof(*retail_cvars));
        retail_result = retail_sphere_and_poly();
        if (reconstructed_result != retail_result ||
            memcmp(
                &reconstructed_info,
                &retail_mvp->info,
                sizeof(reconstructed_info)) != 0) {
            fprintf(
                stderr,
                "FED wall sphere mismatch result=%d/%d type=%d/%d "
                "dist=%a/%a kiss=%a/%a/%a|%a/%a/%a\n",
                reconstructed_result,
                retail_result,
                (int)reconstructed_info.type,
                (int)retail_mvp->info.type,
                (double)reconstructed_info.dist,
                (double)retail_mvp->info.dist,
                (double)reconstructed_info.kisspoint.vx,
                (double)reconstructed_info.kisspoint.vy,
                (double)reconstructed_info.kisspoint.vz,
                (double)retail_mvp->info.kisspoint.vx,
                (double)retail_mvp->info.kisspoint.vy,
                (double)retail_mvp->info.kisspoint.vz);
            FreeLibrary(image);
            return 1;
        }
    }

    for (iteration = 0; iteration < 4096; ++iteration) {
        FVECTOR reconstructed = {
            physics_retail_random_float(-4096.0f, 4096.0f),
            physics_retail_random_float(-4096.0f, 4096.0f),
            physics_retail_random_float(-4096.0f, 4096.0f)
        };
        FVECTOR retail = reconstructed;
        float reconstructed_length = VectorNormalize(&reconstructed);
        float retail_length = retail_vector_normalize(&retail);

        if (memcmp(&reconstructed_length, &retail_length, sizeof(float)) != 0 ||
            memcmp(&reconstructed, &retail, sizeof(reconstructed)) != 0) {
            fprintf(
                stderr,
                "VectorNormalize retail mismatch iteration=%d "
                "length=%a/%a vector=%a/%a/%a|%a/%a/%a\n",
                iteration,
                (double)reconstructed_length,
                (double)retail_length,
                (double)reconstructed.vx,
                (double)reconstructed.vy,
                (double)reconstructed.vz,
                (double)retail.vx,
                (double)retail.vy,
                (double)retail.vz);
            FreeLibrary(image);
            return 1;
        }
    }

    for (iteration = 0; iteration < 4096; ++iteration) {
        _movement_packet initial;
        _collide_info initial_best;
        _collide_info reconstructed_info;
        _collide_info reconstructed_best;
        FVECTOR initial_edge_start;
        FVECTOR initial_edge_end;
        FVECTOR reconstructed_edge_start;
        FVECTOR reconstructed_edge_end;
        int reconstructed_result;
        int retail_result;
        float half_x = physics_retail_random_float(8.0f, 512.0f);
        float half_z = physics_retail_random_float(8.0f, 512.0f);
        float start_x = physics_retail_random_float(
            -half_x * 1.5f, half_x * 1.5f);
        float start_z = physics_retail_random_float(
            -half_z * 1.5f, half_z * 1.5f);
        float radius = physics_retail_random_float(1.0f, 96.0f);
        float start_y = physics_retail_random_float(
            radius * 0.25f, radius + 256.0f);
        float distance = physics_retail_random_float(0.25f, 384.0f);

        memset(&initial, 0, sizeof(initial));
        initial.points[0].vx = -half_x;
        initial.points[0].vz = -half_z;
        initial.points[1].vx = half_x;
        initial.points[1].vz = -half_z;
        initial.points[2].vx = half_x;
        initial.points[2].vz = half_z;
        initial.points[3].vx = -half_x;
        initial.points[3].vz = half_z;
        initial.facenormal.vy = 1.0f;
        initial.movement.vx = physics_retail_random_float(-0.75f, 0.75f);
        initial.movement.vy = -physics_retail_random_float(0.05f, 1.0f);
        initial.movement.vz = physics_retail_random_float(-0.75f, 0.75f);
        VectorNormalize(&initial.movement);
        initial.startpos.vx = start_x;
        initial.startpos.vy = start_y;
        initial.startpos.vz = start_z;
        initial.to.vx =
            start_x + initial.movement.vx * distance;
        initial.to.vy =
            start_y + initial.movement.vy * distance;
        initial.to.vz =
            start_z + initial.movement.vz * distance;
        initial.vmin.vx = -1024.0f;
        initial.vmin.vy = -1024.0f;
        initial.vmin.vz = -1024.0f;
        initial.vmax.vx = 1024.0f;
        initial.vmax.vy = 1024.0f;
        initial.vmax.vz = 1024.0f;
        initial.radius = radius;
        initial.distance = distance;
        initial.numsides = 4;

        mvp = initial;
        memset(&cvars, 0, sizeof(cvars));
        reconstructed_result = jpb_PhysicsSphereAndPoly();
        reconstructed_info = mvp.info;

        *retail_mvp = initial;
        memset(retail_cvars, 0, sizeof(*retail_cvars));
        retail_result = retail_sphere_and_poly();
        if (reconstructed_result != retail_result ||
            memcmp(
                &reconstructed_info,
                &retail_mvp->info,
                sizeof(reconstructed_info)) != 0) {
            fprintf(
                stderr,
                "sphereAndPoly retail mismatch iteration=%d "
                "result=%d/%d type=%d/%d dist=%a/%a "
                "radius=%a distance=%a start=%a/%a/%a "
                "move=%a/%a/%a half=%a/%a edge=%d/%d "
                "kiss=%a/%a/%a|%a/%a/%a\n",
                iteration,
                reconstructed_result,
                retail_result,
                (int)reconstructed_info.type,
                (int)retail_mvp->info.type,
                (double)reconstructed_info.dist,
                (double)retail_mvp->info.dist,
                (double)initial.radius,
                (double)initial.distance,
                (double)initial.startpos.vx,
                (double)initial.startpos.vy,
                (double)initial.startpos.vz,
                (double)initial.movement.vx,
                (double)initial.movement.vy,
                (double)initial.movement.vz,
                (double)half_x,
                (double)half_z,
                reconstructed_info.edge,
                retail_mvp->info.edge,
                (double)reconstructed_info.kisspoint.vx,
                (double)reconstructed_info.kisspoint.vy,
                (double)reconstructed_info.kisspoint.vz,
                (double)retail_mvp->info.kisspoint.vx,
                (double)retail_mvp->info.kisspoint.vy,
                (double)retail_mvp->info.kisspoint.vz);
            fprintf(
                stderr,
                "cvars plane=%a/%a rsq=%a/%a best=%a/%a "
                "edge0=%a/%a/%a|%a/%a/%a "
                "normal0=%a/%a/%a|%a/%a/%a\n",
                (double)cvars.distToPlane,
                (double)retail_cvars->distToPlane,
                (double)cvars.rsquared,
                (double)retail_cvars->rsquared,
                (double)cvars.bestDist,
                (double)retail_cvars->bestDist,
                (double)cvars.edge[0].vx,
                (double)cvars.edge[0].vy,
                (double)cvars.edge[0].vz,
                (double)retail_cvars->edge[0].vx,
                (double)retail_cvars->edge[0].vy,
                (double)retail_cvars->edge[0].vz,
                (double)cvars.edgenormal[0].vx,
                (double)cvars.edgenormal[0].vy,
                (double)cvars.edgenormal[0].vz,
                (double)retail_cvars->edgenormal[0].vx,
                (double)retail_cvars->edgenormal[0].vy,
                (double)retail_cvars->edgenormal[0].vz);
            {
                FVECTOR reconstructed_normal = cvars.edgenormal[0];
                FVECTOR retail_normal = retail_cvars->edgenormal[0];
                float reconstructed_length =
                    VectorNormalize(&reconstructed_normal);
                float retail_length =
                    retail_vector_normalize(&retail_normal);

                fprintf(
                    stderr,
                    "normalized edge0 len=%a/%a value=%a/%a/%a|%a/%a/%a\n",
                    (double)reconstructed_length,
                    (double)retail_length,
                    (double)reconstructed_normal.vx,
                    (double)reconstructed_normal.vy,
                    (double)reconstructed_normal.vz,
                    (double)retail_normal.vx,
                    (double)retail_normal.vy,
                    (double)retail_normal.vz);
            }
            FreeLibrary(image);
            return 1;
        }

        memset(&initial_best, 0, sizeof(initial_best));
        initial_best.type = (int16_t)(
            (int[]){0, 1, 2, 4}[physics_retail_random() & 3U]);
        initial_best.flags = (int16_t)physics_retail_random();
        initial_best.dist = physics_retail_random_float(-8.0f, 512.0f);
        initial_best.edge = (int32_t)(physics_retail_random() & 3U);
        initial_best.facenormal.vy =
            physics_retail_random_float(-1.0f, 1.0f);
        initial_edge_start = (FVECTOR){11.0f, 12.0f, 13.0f};
        initial_edge_end = (FVECTOR){21.0f, 22.0f, 23.0f};

        mvp = initial;
        memset(&cvars, 0, sizeof(cvars));
        bestinfo = initial_best;
        jpb_PhysicsSetSelectedEdge(
            &initial_edge_start, &initial_edge_end);
        reconstructed_result = jpb_PhysicsPolyCollideCheck();
        reconstructed_info = mvp.info;
        reconstructed_best = bestinfo;
        jpb_PhysicsGetSelectedEdge(
            &reconstructed_edge_start, &reconstructed_edge_end);

        *retail_mvp = initial;
        memset(retail_cvars, 0, sizeof(*retail_cvars));
        *retail_bestinfo = initial_best;
        *retail_edge_start = initial_edge_start;
        *retail_edge_end = initial_edge_end;
        retail_result = retail_poly_collide_check();
        if (reconstructed_result != retail_result ||
            memcmp(
                &reconstructed_info,
                &retail_mvp->info,
                sizeof(reconstructed_info)) != 0 ||
            memcmp(
                &reconstructed_best,
                retail_bestinfo,
                sizeof(reconstructed_best)) != 0 ||
            memcmp(
                &reconstructed_edge_start,
                retail_edge_start,
                sizeof(reconstructed_edge_start)) != 0 ||
            memcmp(
                &reconstructed_edge_end,
                retail_edge_end,
                sizeof(reconstructed_edge_end)) != 0) {
            fprintf(
                stderr,
                "polycollidecheck retail mismatch iteration=%d "
                "result=%d/%d info=%d/%d,%a/%a "
                "best=%d/%d,%a/%a edge=%d/%d\n",
                iteration,
                reconstructed_result,
                retail_result,
                (int)reconstructed_info.type,
                (int)retail_mvp->info.type,
                (double)reconstructed_info.dist,
                (double)retail_mvp->info.dist,
                (int)reconstructed_best.type,
                (int)retail_bestinfo->type,
                (double)reconstructed_best.dist,
                (double)retail_bestinfo->dist,
                reconstructed_best.edge,
                retail_bestinfo->edge);
            FreeLibrary(image);
            return 1;
        }
    }

    {
        uint8_t *collision_storage;
        size_t collision_size = 0;
        uint8_t *end_cursor = NULL;
        WorldData *saved_world = gpWorld;
        int32_t *saved_leveldata = leveldata;
        int32_t saved_mapyend = mapyend;
        int32_t saved_numsolids = numsolids;
        char *saved_jonnylevel = jonnylevel;
        WorldData *collision_world =
            (WorldData *)calloc(1, sizeof(*collision_world));

        collision_storage = physics_load_fed_collision(
            path, &collision_size);
        CHECK(collision_storage != NULL);
        CHECK(collision_world != NULL);
        gpWorld = collision_world;
        CHECK(file_RelocateChunks(
                  collision_storage,
                  collision_size,
                  &end_cursor) == JPB_CHUNKS_OK);
        CHECK(end_cursor == collision_storage + collision_size);
        CHECK(leveldata != NULL);

        *retail_leveldata = leveldata;
        *retail_mapyend = mapyend;
        *retail_numsolids = 0;
        numsolids = 0;
        maPhysicsData[2].airstick = 0;

        for (iteration = 0; iteration < 4096; ++iteration) {
            VECTOR position = {
                (int32_t)physics_retail_random_float(
                    9400.0f, 10800.0f),
                (int32_t)physics_retail_random_float(
                    3200.0f, 4800.0f),
                (int32_t)physics_retail_random_float(
                    -8000.0f, -6400.0f),
                0
            };
            VECTOR reconstructed_normal = {
                INT32_C(0x11111111),
                INT32_C(0x22222222),
                INT32_C(0x33333333),
                INT32_C(0x44444444)
            };
            VECTOR retail_normal = reconstructed_normal;
            _jheightstuff reconstructed_height;
            _jheightstuff retail_height;
            int reconstructed_result;
            int retail_result;

            memset(&reconstructed_height, 0x5a, sizeof(reconstructed_height));
            retail_height = reconstructed_height;
            reconstructed_result = intersec_FindWalkHeight(
                &position,
                &reconstructed_normal,
                (objectRoot *)(void *)&reconstructed_height,
                1);
            retail_result = retail_find_walk_height(
                &position,
                &retail_normal,
                (objectRoot *)(void *)&retail_height,
                1);
            if (reconstructed_result != retail_result ||
                memcmp(
                    &reconstructed_normal,
                    &retail_normal,
                    sizeof(reconstructed_normal)) != 0 ||
                memcmp(
                    &reconstructed_height,
                    &retail_height,
                    sizeof(reconstructed_height)) != 0) {
                fprintf(
                    stderr,
                    "FED FindWalkHeight retail mismatch iteration=%d "
                    "position=%d/%d/%d height=%d/%d "
                    "normal=%d/%d/%d|%d/%d/%d "
                    "map=%p/%p,%p/%p,%p/%p\n",
                    iteration,
                    position.vx,
                    position.vy,
                    position.vz,
                    reconstructed_result,
                    retail_result,
                    reconstructed_normal.vx,
                    reconstructed_normal.vy,
                    reconstructed_normal.vz,
                    retail_normal.vx,
                    retail_normal.vy,
                    retail_normal.vz,
                    (void *)reconstructed_height.cube,
                    (void *)retail_height.cube,
                    (void *)reconstructed_height.entry,
                    (void *)retail_height.entry,
                    (void *)reconstructed_height.poly,
                    (void *)retail_height.poly);
                FreeLibrary(image);
                return 1;
            }
        }

        for (iteration = -1; iteration < 4096; ++iteration) {
            FVECTOR from;
            FVECTOR to;
            FVECTOR move;
            FVECTOR reconstructed_from;
            FVECTOR reconstructed_to;
            FVECTOR reconstructed_move;
            FVECTOR retail_from;
            FVECTOR retail_to;
            FVECTOR retail_move;
            float distance;
            float radius;
            int32_t *reconstructed_cube = NULL;
            int32_t *reconstructed_entry = NULL;
            int32_t *reconstructed_poly = NULL;
            int32_t *retail_cube = NULL;
            int32_t *retail_entry = NULL;
            int32_t *retail_poly = NULL;
            _movement_packet reconstructed_mvp;
            _collide_info reconstructed_best;
            int reconstructed_result;
            int retail_result;

            if (iteration < 0) {
                from = (FVECTOR){
                    0x1.401444p+13f,
                    0x1.ddap+11f,
                    -0x1.c35172p+12f
                };
                to = (FVECTOR){
                    0x1.408e96p+13f,
                    0x1.ddap+11f,
                    -0x1.c34638p+12f
                };
                move = (FVECTOR){
                    0x1.ff762ep-1f,
                    0.0f,
                    0x1.77933ap-5f
                };
                distance = 0x1.e9c9dep+3f;
                radius = 54.0f;
            } else {
                from = (FVECTOR){
                    physics_retail_random_float(9600.0f, 10600.0f),
                    physics_retail_random_float(3500.0f, 4500.0f),
                    physics_retail_random_float(-7600.0f, -6500.0f)
                };
                move = (FVECTOR){
                    physics_retail_random_float(-1.0f, 1.0f),
                    physics_retail_random_float(-1.0f, 1.0f),
                    physics_retail_random_float(-1.0f, 1.0f)
                };
                (void)VectorNormalize(&move);
                distance = physics_retail_random_float(0.25f, 256.0f);
                radius = physics_retail_random_float(24.0f, 96.0f);
                to.vx = from.vx + move.vx * distance;
                to.vy = from.vy + move.vy * distance;
                to.vz = from.vz + move.vz * distance;
            }
            reconstructed_from = from;
            reconstructed_to = to;
            reconstructed_move = move;
            retail_from = from;
            retail_to = to;
            retail_move = move;

            memset(&mvp, 0, sizeof(mvp));
            memset(&cvars, 0, sizeof(cvars));
            memset(&bestinfo, 0, sizeof(bestinfo));
            reconstructed_result = newclosestPoly(
                &reconstructed_from,
                &reconstructed_to,
                &reconstructed_move,
                distance,
                radius,
                &reconstructed_move,
                2,
                &reconstructed_cube,
                &reconstructed_entry,
                &reconstructed_poly);
            reconstructed_mvp = mvp;
            reconstructed_best = bestinfo;

            memset(retail_mvp, 0, sizeof(*retail_mvp));
            memset(retail_cvars, 0, sizeof(*retail_cvars));
            memset(retail_bestinfo, 0, sizeof(*retail_bestinfo));
            retail_result = retail_new_closest_poly(
                &retail_from,
                &retail_to,
                &retail_move,
                distance,
                radius,
                &retail_move,
                2,
                &retail_cube,
                &retail_entry,
                &retail_poly);

            if (reconstructed_result != retail_result ||
                memcmp(
                    &reconstructed_mvp,
                    retail_mvp,
                    sizeof(reconstructed_mvp)) != 0 ||
                memcmp(
                    &reconstructed_best,
                    retail_bestinfo,
                    sizeof(reconstructed_best)) != 0 ||
                memcmp(
                    &reconstructed_from,
                    &retail_from,
                    sizeof(reconstructed_from)) != 0 ||
                memcmp(
                    &reconstructed_to,
                    &retail_to,
                    sizeof(reconstructed_to)) != 0 ||
                memcmp(
                    &reconstructed_move,
                    &retail_move,
                    sizeof(reconstructed_move)) != 0 ||
                reconstructed_cube != retail_cube ||
                reconstructed_entry != retail_entry ||
                reconstructed_poly != retail_poly) {
                size_t mvp_difference = 0;
                size_t best_difference = 0;

                while (mvp_difference < sizeof(reconstructed_mvp) &&
                       ((const uint8_t *)&reconstructed_mvp)[mvp_difference] ==
                           ((const uint8_t *)retail_mvp)[mvp_difference]) {
                    ++mvp_difference;
                }
                while (best_difference < sizeof(reconstructed_best) &&
                       ((const uint8_t *)&reconstructed_best)[best_difference] ==
                           ((const uint8_t *)retail_bestinfo)[best_difference]) {
                    ++best_difference;
                }
                fprintf(
                    stderr,
                    "FED newclosestPoly retail mismatch iteration=%d "
                    "result=%d/%d type=%d/%d dist=%a/%a "
                    "cube=%p/%p entry=%p/%p poly=%p/%p "
                    "mvp_diff=%zu best_diff=%zu "
                    "face=%a/%a/%a|%a/%a/%a "
                    "best_n=%a/%a/%a|%a/%a/%a "
                    "best_face=%a/%a/%a|%a/%a/%a\n",
                    iteration,
                    reconstructed_result,
                    retail_result,
                    (int)reconstructed_best.type,
                    (int)retail_bestinfo->type,
                    (double)reconstructed_best.dist,
                    (double)retail_bestinfo->dist,
                    (void *)reconstructed_cube,
                    (void *)retail_cube,
                    (void *)reconstructed_entry,
                    (void *)retail_entry,
                    (void *)reconstructed_poly,
                    (void *)retail_poly,
                    mvp_difference,
                    best_difference,
                    (double)reconstructed_mvp.facenormal.vx,
                    (double)reconstructed_mvp.facenormal.vy,
                    (double)reconstructed_mvp.facenormal.vz,
                    (double)retail_mvp->facenormal.vx,
                    (double)retail_mvp->facenormal.vy,
                    (double)retail_mvp->facenormal.vz,
                    (double)reconstructed_best.n.vx,
                    (double)reconstructed_best.n.vy,
                    (double)reconstructed_best.n.vz,
                    (double)retail_bestinfo->n.vx,
                    (double)retail_bestinfo->n.vy,
                    (double)retail_bestinfo->n.vz,
                    (double)reconstructed_best.facenormal.vx,
                    (double)reconstructed_best.facenormal.vy,
                    (double)reconstructed_best.facenormal.vz,
                    (double)retail_bestinfo->facenormal.vx,
                    (double)retail_bestinfo->facenormal.vy,
                    (double)retail_bestinfo->facenormal.vz);
                FreeLibrary(image);
                return 1;
            }
        }

        /* Flat blocks: a one-cell map whose block has no library parts. */
        {
            enum { FAT_WORDS = 0x100 * 4 + 64, FAT_CUBE = 0x100 * 4,
                   FAT_POLY = FAT_CUBE + 8, FAT_NORMAL = FAT_POLY + 12 };
            int32_t *fat_storage =
                (int32_t *)calloc(FAT_WORDS + 4, sizeof(int32_t));
            int32_t *fat_map = fat_storage + 4;
            int32_t *world_map = leveldata;
            int32_t world_rows = mapyend;
            int hits = 0;

            CHECK(fat_storage != NULL);
            fat_map[-4] = FAT_POLY << 11;
            fat_map[-2] = 4 << 10;
            fat_map[0x7f + 2 * 0x100] = (int32_t)(
                UINT32_C(0x80000000) | FAT_CUBE);
            fat_map[FAT_CUBE] = INT32_C(0x40000000) | (7 << 7);
            fat_map[FAT_POLY] = FAT_NORMAL;
            fat_map[FAT_NORMAL + 1] = 511 << 10;
            leveldata = fat_map;
            mapyend = 4;
            *retail_leveldata = fat_map;
            *retail_mapyend = 4;
            for (iteration = 0; iteration < 4096; ++iteration) {
                FVECTOR from = {
                    physics_retail_random_float(280.0f, 480.0f),
                    physics_retail_random_float(20.0f, 260.0f),
                    physics_retail_random_float(-31980.0f, -31780.0f)};
                FVECTOR move = {
                    physics_retail_random_float(-0.6f, 0.6f),
                    -1.0f,
                    physics_retail_random_float(-0.6f, 0.6f)};
                float distance =
                    physics_retail_random_float(0.25f, 256.0f);
                float radius = physics_retail_random_float(24.0f, 60.0f);
                FVECTOR to;
                _movement_packet our_mvp;
                _collide_info our_best;
                int32_t *cubes[2] = {NULL, NULL};
                int32_t *entries[2] = {NULL, NULL};
                int32_t *polys[2] = {NULL, NULL};
                int results[2];
                int y1 = (int)(physics_retail_random() % 3U) * 8;

                /* Corner 0 reads a whole word, so its Y includes corner 1. */
                fat_map[FAT_POLY + 3] =
                    (int)(physics_retail_random() & 31U) |
                    ((iteration & 1) != 0 ? y1 << 16 : 0);
                fat_map[FAT_POLY + 4] =
                    (int)(physics_retail_random() & 31U);
                fat_map[FAT_POLY + 5] = 0x8000 | (0x0200 << 16);
                fat_map[FAT_POLY + 6] = 0x7f00 | (0x0200 << 16);
                fat_map[FAT_POLY + 7] = 0x8000 | (0x0300 << 16);
                fat_map[FAT_POLY + 8] = 0x7f00 | (0x0300 << 16);
                (void)VectorNormalize(&move);
                to.vx = from.vx + move.vx * distance;
                to.vy = from.vy + move.vy * distance;
                to.vz = from.vz + move.vz * distance;
                memset(&mvp, 0, sizeof(mvp));
                memset(&cvars, 0, sizeof(cvars));
                memset(&bestinfo, 0, sizeof(bestinfo));
                results[0] = newclosestPoly(
                    &from, &to, &move, distance, radius, &move, 2,
                    &cubes[0], &entries[0], &polys[0]);
                our_mvp = mvp;
                our_best = bestinfo;
                memset(retail_mvp, 0, sizeof(*retail_mvp));
                memset(retail_cvars, 0, sizeof(*retail_cvars));
                memset(retail_bestinfo, 0, sizeof(*retail_bestinfo));
                results[1] = retail_new_closest_poly(
                    &from, &to, &move, distance, radius, &move, 2,
                    &cubes[1], &entries[1], &polys[1]);
                CHECK(results[0] == results[1]);
                CHECK(memcmp(&our_mvp, retail_mvp, sizeof(our_mvp)) == 0);
                CHECK(memcmp(
                          &our_best, retail_bestinfo,
                          sizeof(our_best)) == 0);
                CHECK(cubes[0] == cubes[1]);
                CHECK(entries[0] == entries[1]);
                CHECK(polys[0] == polys[1]);
                hits += results[0];
            }
            CHECK(hits > 256);
            leveldata = world_map;
            mapyend = world_rows;
            *retail_leveldata = world_map;
            *retail_mapyend = world_rows;
            free(fat_storage);
        }

        {
            playerObject reconstructed_player;
            playerObject retail_player;
            sceneObject reconstructed_scene;
            sceneObject retail_scene;
            physicsObject reconstructed_physics;
            physicsObject retail_physics;
            Camera saved_camera = gCamera;
            int32_t saved_global_frame_rate = gGlobalFrameRate;
            float saved_float_frame_rate = fGlobalFrameRate;
            char saved_level_select = LevelSelect;
            int32_t saved_total_frames = totalframes;
            int retail_ledge_grabs = 0;

            memset(&gCamera, 0, sizeof(gCamera));
            gCamera.viewType = 6;
            gGlobalFrameRate = 2048;
            fGlobalFrameRate = 0.5f;
            LevelSelect = 0;
            totalframes = 100;
            uberXRange = 0;
            uberZRange = 0;
            uberLock = 0;
            memset(&maPhysicsData[2], 0, sizeof(maPhysicsData[2]));
            maPhysicsData[2].physicsRoot.objectID = 2;

            *retail_world = collision_world;
            *retail_global_frame_rate = gGlobalFrameRate;
            *retail_float_frame_rate = fGlobalFrameRate;
            *retail_uber_x_range = 0;
            *retail_uber_z_range = 0;
            *retail_uber_lock = 0;
            *retail_level_select = LevelSelect;
            *retail_total_frames = totalframes;
            memset(
                &retail_physics_data[2],
                0,
                sizeof(retail_physics_data[2]));
            retail_physics_data[2].physicsRoot.objectID = 2;
            memset(retail_camera, 0, sizeof(*retail_camera));
            retail_camera->viewType = 6;

            for (iteration = -1; iteration < 6152; ++iteration) {
                FVECTOR reconstructed_direction;
                FVECTOR retail_direction;
                FVECTOR reconstructed_direction_normal;
                FVECTOR retail_direction_normal;
                FVECTOR reconstructed_world;
                FVECTOR retail_world_position;
                float reconstructed_ground = -32768.0f;
                float retail_ground = reconstructed_ground;
                float input_distance;
                int reconstructed_result;
                int retail_result;
                physicsObject reconstructed_physics_state;
                physicsObject retail_physics_state;
                playerObject reconstructed_player_state;
                playerObject retail_player_state;

                memset(
                    &reconstructed_player,
                    0,
                    sizeof(reconstructed_player));
                memset(
                    &reconstructed_scene,
                    0,
                    sizeof(reconstructed_scene));
                memset(
                    &reconstructed_physics,
                    0,
                    sizeof(reconstructed_physics));
                reconstructed_player.playerRoot.objectID = -1;
                reconstructed_player.playerRoot.pParent =
                    &reconstructed_scene.sceneRoot;
                reconstructed_player.playerID = 2;
                reconstructed_player.playernum = 2;
                reconstructed_scene.sceneRoot.objectID = 2;
                reconstructed_scene.pPlayer =
                    &reconstructed_player.playerRoot;
                reconstructed_scene.pPhysics =
                    &reconstructed_physics.physicsRoot;
                reconstructed_physics.physicsRoot.objectID = 2;
                reconstructed_physics.physicsRoot.pParent =
                    &reconstructed_scene.sceneRoot;
                reconstructed_physics.radius = 54;
                reconstructed_physics.height = 220;
                reconstructed_physics.maxledge = 256;

                if (iteration < 0) {
                    reconstructed_physics.pos = (FVECTOR){
                        0x1.401444p+13f,
                        3711.0f,
                        -0x1.c35172p+12f
                    };
                    reconstructed_direction = (FVECTOR){
                        0x1.e9bd48p+3f,
                        0.0f,
                        0x1.6a446p-1f
                    };
                    reconstructed_direction_normal = (FVECTOR){
                        0x1.ff762ep-1f,
                        0.0f,
                        0x1.77933ap-5f
                    };
                    reconstructed_world = (FVECTOR){
                        0x1.408e96p+13f,
                        3711.0f,
                        -0x1.c34638p+12f
                    };
                    reconstructed_physics.movemode = MOVE_NORMAL;
                    input_distance = 0x1.e9c9dep+3f;
                } else {
                    reconstructed_physics.pos = (FVECTOR){
                        physics_retail_random_float(
                            9400.0f, 10800.0f),
                        physics_retail_random_float(
                            3400.0f, 4400.0f),
                        physics_retail_random_float(
                            -7600.0f, -6500.0f)
                    };
                    reconstructed_direction = (FVECTOR){
                        physics_retail_random_float(-96.0f, 96.0f),
                        physics_retail_random_float(-24.0f, 24.0f),
                        physics_retail_random_float(-96.0f, 96.0f)
                    };
                    reconstructed_direction_normal =
                        reconstructed_direction;
                    input_distance = VectorNormalize(
                        &reconstructed_direction_normal);
                    if (input_distance == 0.0f) {
                        reconstructed_direction.vx = 1.0f;
                        reconstructed_direction_normal.vx = 1.0f;
                        input_distance = 1.0f;
                    }
                    reconstructed_world.vx =
                        reconstructed_physics.pos.vx +
                        reconstructed_direction.vx;
                    reconstructed_world.vy =
                        reconstructed_physics.pos.vy +
                        reconstructed_direction.vy;
                    reconstructed_world.vz =
                        reconstructed_physics.pos.vz +
                        reconstructed_direction.vz;
                    reconstructed_player.pFlags =
                        physics_retail_random() & 1U;
                    reconstructed_physics.movemode =
                        (physics_retail_random() & 1U) != 0
                            ? MOVE_NORMAL
                            : MOVE_HOVER;
                    if (iteration >= 2048) {
                        /* User-confirmed FED semicircle: sample grounded tier
                         * edges using the actual collision bank and compare
                         * the entire response to the shipped routine. */
                        FVECTOR probe;
                        int floor_height;
                        reconstructed_physics.pos.vx = physics_retail_random_float(-7000.0f, -1000.0f);
                        reconstructed_physics.pos.vz = physics_retail_random_float(-13500.0f, -9500.0f);
                        probe = reconstructed_physics.pos;
                        probe.vy = 6100.0f;
                        floor_height = intersec_FindWalkHeightFV(
                            &probe, NULL, &reconstructed_player.playerRoot, 0);
                        if (floor_height <= -32768) continue;
                        reconstructed_physics.pos.vy = (float)floor_height;
                        reconstructed_physics.maxledge = 65536;
                        reconstructed_physics.movemode = MOVE_NORMAL;
                        reconstructed_player.pFlags = 0;
                        reconstructed_direction.vy = 0.0f;
                        if (iteration >= 4096) {
                            reconstructed_player.pFlags = 1;
                            reconstructed_player.playernum = 0;
                            reconstructed_physics.physicsRoot.objectID = 0;
                            reconstructed_physics.angle.vy =
                                (int32_t)(physics_retail_random() & 4095U);
                            reconstructed_physics.face.vy =
                                (int32_t)(physics_retail_random() & 4095U);
                            reconstructed_physics.pos.vy +=
                                physics_retail_random_float(-64.0f, 160.0f);
                            reconstructed_direction.vy =
                                physics_retail_random_float(-48.0f, 8.0f);
                        }
                        reconstructed_direction_normal = reconstructed_direction;
                        input_distance = VectorNormalize(&reconstructed_direction_normal);
                        reconstructed_world = reconstructed_physics.pos;
                        reconstructed_world.vx += reconstructed_direction.vx;
                        reconstructed_world.vy += reconstructed_direction.vy;
                        reconstructed_world.vz += reconstructed_direction.vz;
                    }

                }
                reconstructed_physics.mov = reconstructed_direction;
                reconstructed_physics.mov.vy = 0.0f;
                if (iteration >= 4096) {
                    reconstructed_physics.mov.vy = reconstructed_direction.vy;
                    reconstructed_physics.airmov.vy = -40.0f;
                }
                reconstructed_physics.airGround =
                    reconstructed_physics.pos.vy;

                if (iteration >= 6144) {
                    /* Retain a previously detected ledge through a clear sweep.
                     * Actual yaw and desired facing disagree in both directions. */
                    reconstructed_physics.pos = (FVECTOR){-2688.0f, 6000.0f, -11392.0f};
                    reconstructed_physics.flags = UINT32_C(0x100000);
                    reconstructed_physics.ledgepoint = (FVECTOR){-2688.0f, 6071.0f, -11392.0f};
                    reconstructed_physics.ledgeangle = 0;
                    reconstructed_physics.angle.vy = (iteration & 1) ? 2048 : 0;
                    reconstructed_physics.face.vy = (iteration & 1) ? 0 : 2048;
                    reconstructed_direction = (FVECTOR){0};
                    reconstructed_direction_normal = (FVECTOR){0};
                    reconstructed_physics.mov = (FVECTOR){0};
                    reconstructed_world = reconstructed_physics.pos;
                    input_distance = 0.0f;
                }

                retail_direction = reconstructed_direction;
                retail_direction_normal =
                    reconstructed_direction_normal;
                retail_world_position = reconstructed_world;
                retail_player = reconstructed_player;
                retail_scene = reconstructed_scene;
                retail_physics = reconstructed_physics;
                retail_player.playerRoot.pParent =
                    &retail_scene.sceneRoot;
                retail_scene.pPlayer = &retail_player.playerRoot;
                retail_scene.pPhysics = &retail_physics.physicsRoot;
                retail_physics.physicsRoot.pParent =
                    &retail_scene.sceneRoot;
                memset(&maPhysicsData[2], 0, sizeof(maPhysicsData[2]));
                maPhysicsData[2].physicsRoot.objectID = 2;
                memset(
                    &retail_physics_data[2],
                    0,
                    sizeof(retail_physics_data[2]));
                retail_physics_data[2].physicsRoot.objectID = 2;

                reconstructed_result = jpb_PhysicsCheckCubeBlocking(
                    &reconstructed_player,
                    &reconstructed_world,
                    &reconstructed_direction,
                    &reconstructed_direction_normal,
                    input_distance,
                    &reconstructed_ground);
                retail_result = retail_check_cube_blocking(
                    &retail_player,
                    &retail_world_position,
                    &retail_direction,
                    &retail_direction_normal,
                    input_distance,
                    &retail_ground);
                reconstructed_physics_state = reconstructed_physics;
                if ((retail_player.pFlags & UINT32_C(0x04000000)) != 0) {
                    ++retail_ledge_grabs;
                }
                retail_physics_state = retail_physics;
                reconstructed_physics_state.physicsRoot.pParent = NULL;
                retail_physics_state.physicsRoot.pParent = NULL;
                reconstructed_player_state = reconstructed_player;
                retail_player_state = retail_player;
                reconstructed_player_state.playerRoot.pParent = NULL;
                retail_player_state.playerRoot.pParent = NULL;

                if (reconstructed_result != retail_result ||
                    memcmp(
                        &reconstructed_world,
                        &retail_world_position,
                        sizeof(reconstructed_world)) != 0 ||
                    memcmp(
                        &reconstructed_direction,
                        &retail_direction,
                        sizeof(reconstructed_direction)) != 0 ||
                    memcmp(
                        &reconstructed_direction_normal,
                        &retail_direction_normal,
                        sizeof(reconstructed_direction_normal)) != 0 ||
                    memcmp(
                        &reconstructed_ground,
                        &retail_ground,
                        sizeof(reconstructed_ground)) != 0 ||
                    memcmp(
                        &reconstructed_physics_state,
                        &retail_physics_state,
                        sizeof(reconstructed_physics_state)) != 0 ||
                    memcmp(
                        &reconstructed_player_state,
                        &retail_player_state,
                        sizeof(reconstructed_player_state)) != 0) {
                    size_t byte;
                    for (byte = 0; byte < sizeof(reconstructed_physics_state); ++byte) {
                        if (((unsigned char *)&reconstructed_physics_state)[byte] !=
                            ((unsigned char *)&retail_physics_state)[byte]) {
                            fprintf(stderr, "physics byte %zx: %02x/%02x\n", byte,
                                ((unsigned char *)&reconstructed_physics_state)[byte],
                                ((unsigned char *)&retail_physics_state)[byte]);
                        }
                    }
                    fprintf(
                        stderr,
                        "FED CheckCubeBlocking retail mismatch iteration=%d "
                        "result=%d/%d world=%a/%a/%a|%a/%a/%a "
                        "move=%a/%a/%a|%a/%a/%a ground=%a/%a "
                        "retail_best=%d/%x/%a\n",
                        iteration,
                        reconstructed_result,
                        retail_result,
                        (double)reconstructed_world.vx,
                        (double)reconstructed_world.vy,
                        (double)reconstructed_world.vz,
                        (double)retail_world_position.vx,
                        (double)retail_world_position.vy,
                        (double)retail_world_position.vz,
                        (double)reconstructed_direction.vx,
                        (double)reconstructed_direction.vy,
                        (double)reconstructed_direction.vz,
                        (double)retail_direction.vx,
                        (double)retail_direction.vy,
                        (double)retail_direction.vz,
                        (double)reconstructed_ground,
                        (double)retail_ground,
                        (int)retail_bestinfo->type,
                        (unsigned)retail_bestinfo->flags,
                        (double)retail_bestinfo->dist);
                    FreeLibrary(image);
                    return 1;
                }
            }

            gCamera = saved_camera;
            CHECK(retail_ledge_grabs == 4);
            gGlobalFrameRate = saved_global_frame_rate;
            fGlobalFrameRate = saved_float_frame_rate;
            LevelSelect = saved_level_select;
            totalframes = saved_total_frames;
        }

        gpWorld = saved_world;
        leveldata = saved_leveldata;
        mapyend = saved_mapyend;
        numsolids = saved_numsolids;
        jonnylevel = saved_jonnylevel;
        free(collision_world);
        free(collision_storage);
    }

    FreeLibrary(image);
    return 0;
}
#endif

/* The Core finale repositions Maul's freed slot (object ID -1). Its own
 * position may change, but nothing in front of the tables may. This reads (never
 * writes) the bytes in front of the scene table. */
static int test_set_position_ignores_freed_slot(void)
{
    static uint8_t before[sizeof(sceneObject)];
    sceneObject *scene = &maSceneData[1];
    physicsObject *physics = &maPhysicsData[1];
    objectRoot root;
    uint8_t *front = (uint8_t *)(void *)(
        (uintptr_t)(void *)maSceneData - sizeof(sceneObject));
    volatile uint8_t *front_bytes = front;
    size_t index;

    memset(&root, 0, sizeof(root));
    memset(scene, 0, sizeof(*scene));
    memset(physics, 0, sizeof(*physics));
    root.pParent = (void *)scene;
    scene->pPhysics = (void *)physics;
    physics->physicsRoot.objectID = -1;
    for (index = 0; index < sizeof(before); ++index) {
        before[index] = front_bytes[index];
    }
    physics_gSetPosition(&root, 0x7989, 0x0a00, -0x3558);
    CHECK(physics->pos.vx == 31113.0f);
    CHECK(physics->pos.vy == 2560.0f);
    for (index = 0; index < sizeof(before); ++index) {
        CHECK(before[index] == front_bytes[index]);
    }
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(test_debug_player_model_owner() == 0);
    CHECK(test_mesh_console_commands() == 0);
    CHECK(test_public_state_conversion() == 0);
    CHECK(test_update_scene_object() == 0);
    CHECK(test_set_recoil() == 0);
    CHECK(test_driver_state_sync() == 0);
    CHECK(test_root_accessors_and_facing_lock() == 0);
    CHECK(test_pool_initialization() == 0);
    CHECK(test_pool_allocation_and_cleanup() == 0);
    CHECK(test_solid_builder_geometry_and_ownership() == 0);
    CHECK(test_facing_modification_publication() == 0);
    CHECK(test_turn_to_face() == 0);
    CHECK(test_turn_to_attack() == 0);
    CHECK(test_normal_movement_and_no_contact_commit() == 0);
    CHECK(test_move_player_direct_and_special_paths() == 0);
    CHECK(test_normal_movement_surface_forces() == 0);
    CHECK(test_blown_movement_state_machine() == 0);
    CHECK(test_hover_movement_state_machine() == 0);
    CHECK(test_flying_movement_state_machine() == 0);
    CHECK(test_coredeath_movement_state_machine() == 0);
    CHECK(test_solid_relative_world_transforms() == 0);
    CHECK(test_processed_standee_movement() == 0);
    CHECK(test_recursive_standee_cycle_scheduling() == 0);
    CHECK(test_contact_geometry_helpers() == 0);
    CHECK(test_plane_contact_helper() == 0);
    CHECK(test_sphere_polygon_contact_kernel() == 0);
    CHECK(test_general_solid_collision() == 0);
    CHECK(test_libpart_float_decode() == 0);
    CHECK(test_newclosest_poly_thin_map() == 0);
    CHECK(test_newclosest_poly_dynamic_solid() == 0);
    CHECK(test_world_blocking_core() == 0);
    CHECK(test_check_cube_blocking_no_contact() == 0);
    CHECK(test_check_cube_blocking_dynamic_contact() == 0);
    CHECK(test_check_cube_blocking_clear_wall_slide() == 0);
    CHECK(test_map_event_tables() == 0);
    CHECK(test_launch_splash() == 0);
    CHECK(test_target_facing_helpers() == 0);
    CHECK(test_ground_target_and_object_owners() == 0);
    CHECK(test_nearest_physics_target() == 0);
    CHECK(test_snapshot_position() == 0);
    CHECK(test_character_blocking_kernel() == 0);
    CHECK(test_move_character_contact_sweep() == 0);
    CHECK(test_move_large_character_node_contacts() == 0);
    CHECK(test_range_cache_hit_and_miss() == 0);
#if defined(_WIN32)
    if (argc > 1) {
        CHECK(test_retail_collision_differential(argv[1]) == 0);
    }
#else
    (void)argc;
    (void)argv;
#endif
    CHECK(test_launch_map_anim_effects() == 0);
    CHECK(test_process_physics_objects_scheduler() == 0);
    CHECK(test_reset_jedi_complete() == 0);
    CHECK(test_set_position_ignores_freed_slot() == 0);
    CHECK(test_streets_ending_collision_trigger() == 0);
    puts("physics tests passed");
    return 0;
}
