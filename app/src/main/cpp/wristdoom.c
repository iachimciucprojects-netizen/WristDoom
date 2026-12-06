// WristDoom: doomgeneric platform layer for a Wear OS watch.
//
// The Kotlin side runs the game loop on its own thread (nativeTick), sends
// abstract gestures from the touch screen and the crown, and analog movement
// from the tilt sensor. This file turns them into Doom key events and ticcmd
// movement, hands finished frames back, and reports when the player is hurt
// so the watch can vibrate.

#include <jni.h>
#include <android/log.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#include "doomstat.h"
#include "d_player.h"

#define TAG "WristDoom"

extern int messageToPrint;
extern boolean messageNeedsInput;

// ---------------------------------------------------------------- logging

static int log_pipe[2];

static void *log_thread(void *arg)
{
    (void) arg;
    char buf[512];
    FILE *in = fdopen(log_pipe[0], "r");
    while (in && fgets(buf, sizeof(buf), in))
    {
        size_t n = strlen(buf);
        if (n && buf[n - 1] == '\n') buf[n - 1] = 0;
        __android_log_write(ANDROID_LOG_INFO, TAG, buf);
    }
    return NULL;
}

static void redirect_stdio_to_logcat(void)
{
    pthread_t t;
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (pipe(log_pipe) != 0) return;
    dup2(log_pipe[1], 1);
    dup2(log_pipe[1], 2);
    pthread_create(&t, NULL, log_thread, NULL);
    pthread_detach(t);
}

// ---------------------------------------------------------------- clock

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;        // input state
static pthread_mutex_t clock_lock = PTHREAD_MUTEX_INITIALIZER;  // pause clock
static uint64_t paused_total_ms;
static uint64_t paused_since_ms;
static int app_paused;

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// Game time stands still while the activity is paused, so Doom doesn't try to
// catch up on minutes of missed tics when the watch wakes again.
uint32_t DG_GetTicksMs(void)
{
    uint64_t now = mono_ms();
    pthread_mutex_lock(&clock_lock);
    uint64_t t = now - paused_total_ms - (app_paused ? now - paused_since_ms : 0);
    pthread_mutex_unlock(&clock_lock);
    return (uint32_t) t;
}

void DG_SleepMs(uint32_t ms)
{
    usleep(ms * 1000);
}

// ---------------------------------------------------------------- key queue

// Each event carries the game time before which it must not be delivered, so a
// quick tap still holds the key down for a couple of tics; otherwise the press
// and release could land in the same tic and Doom would never see the key.
#define QUEUE 64
#define PULSE_MS 70

typedef struct { uint32_t at; unsigned char key; unsigned char pressed; } keyev_t;
static keyev_t queue[QUEUE];
static int q_head, q_tail;
static uint32_t q_last_at;

static void push_key_at(unsigned char key, int pressed, uint32_t at)
{
    int next = (q_tail + 1) % QUEUE;
    if (next == q_head) return;  // full: drop
    if (at < q_last_at) at = q_last_at;
    q_last_at = at;
    queue[q_tail].at = at;
    queue[q_tail].key = key;
    queue[q_tail].pressed = (unsigned char) pressed;
    q_tail = next;
}

static void key_down(unsigned char key) { push_key_at(key, 1, DG_GetTicksMs()); }
static void key_up(unsigned char key) { push_key_at(key, 0, DG_GetTicksMs()); }

static void key_pulse(unsigned char key)
{
    uint32_t now = DG_GetTicksMs();
    push_key_at(key, 1, now);
    push_key_at(key, 0, (now > q_last_at ? now : q_last_at) + PULSE_MS);
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    int got = 0;
    uint32_t now = DG_GetTicksMs();
    pthread_mutex_lock(&lock);
    if (q_head != q_tail && (int32_t) (queue[q_head].at - now) <= 0)
    {
        *pressed = queue[q_head].pressed;
        *key = queue[q_head].key;
        q_head = (q_head + 1) % QUEUE;
        got = 1;
    }
    pthread_mutex_unlock(&lock);
    return got;
}

// ---------------------------------------------------------------- movement

static volatile int move_forward;   // -50..50
static volatile int move_side;      // -40..40
static int turn_pending;            // angleturn units, 65536 = full circle

static int playing(void)
{
    return gamestate == GS_LEVEL && !menuactive && !demoplayback && !paused;
}

void DG_ApplyMove(int *forward, int *side, short *angleturn)
{
    pthread_mutex_lock(&lock);
    int take = turn_pending;
    if (take > 12000) take = 12000;
    if (take < -12000) take = -12000;
    turn_pending -= take;
    pthread_mutex_unlock(&lock);

    if (!playing()) return;
    *forward += move_forward;
    *side += move_side;
    *angleturn += (short) take;
}

// ---------------------------------------------------------------- frames

static volatile int frame_ready;
static int last_damage;
static int damage_events;
static jmp_buf quit_jmp;
static int quit_requested;

void DG_Init(void) {}

void DG_DrawFrame(void)
{
    frame_ready = 1;

    // Watch the player's damage counter: when it jumps up, the player was hit.
    if (gamestate == GS_LEVEL && !demoplayback)
    {
        player_t *p = &players[consoleplayer];
        if (p->damagecount > last_damage) damage_events += p->damagecount - last_damage;
        last_damage = p->damagecount;
    }
    else
    {
        last_damage = 0;
    }
}

void DG_SetWindowTitle(const char *title) { (void) title; }

void DG_Quit(void)
{
    quit_requested = 1;
    longjmp(quit_jmp, 1);
}

void DG_Error(const char *msg)
{
    __android_log_print(ANDROID_LOG_ERROR, TAG, "I_Error: %s", msg);
    exit(1);
}

// ---------------------------------------------------------------- JNI

#define FLAG_FRAME 1
#define FLAG_QUIT 2
#define FLAG_MENU 4
#define FLAG_PLAYING 8

JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativeStart(JNIEnv *env, jclass cls, jstring dir, jstring iwad)
{
    (void) cls;
    static char *argv[16];
    static char dirbuf[512], iwadbuf[128];
    const char *d = (*env)->GetStringUTFChars(env, dir, NULL);
    const char *w = (*env)->GetStringUTFChars(env, iwad, NULL);
    snprintf(dirbuf, sizeof dirbuf, "%s", d);
    snprintf(iwadbuf, sizeof iwadbuf, "%s", w);
    (*env)->ReleaseStringUTFChars(env, dir, d);
    (*env)->ReleaseStringUTFChars(env, iwad, w);

    redirect_stdio_to_logcat();
    chdir(dirbuf);
    setenv("HOME", dirbuf, 1);

    int argc = 0;
    argv[argc++] = "wristdoom";
    argv[argc++] = "-iwad";
    argv[argc++] = iwadbuf;
    argv[argc++] = "-nogui";
    argv[argc] = NULL;

    if (setjmp(quit_jmp) == 0)
    {
        doomgeneric_Create(argc, argv);
    }
}

JNIEXPORT jint JNICALL
Java_com_wristdoom_Engine_nativeTick(JNIEnv *env, jclass cls, jintArray out)
{
    (void) cls;
    static uint32_t argb[DOOMGENERIC_RESX * DOOMGENERIC_RESY];
    int flags = 0;

    if (!quit_requested && setjmp(quit_jmp) == 0)
    {
        doomgeneric_Tick();
    }
    if (quit_requested) return FLAG_QUIT;

    if (frame_ready)
    {
        frame_ready = 0;
        const uint32_t *src = (const uint32_t *) DG_ScreenBuffer;
        for (int i = 0; i < DOOMGENERIC_RESX * DOOMGENERIC_RESY; i++)
            argb[i] = src[i] | 0xFF000000u;
        (*env)->SetIntArrayRegion(env, out, 0, DOOMGENERIC_RESX * DOOMGENERIC_RESY, (const jint *) argb);
        flags |= FLAG_FRAME;
    }
    if (menuactive) flags |= FLAG_MENU;
    if (playing()) flags |= FLAG_PLAYING;

    int dmg = damage_events;
    damage_events = 0;
    if (dmg > 255) dmg = 255;
    return flags | (dmg << 8);
}

JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativePause(JNIEnv *env, jclass cls, jboolean p)
{
    (void) env; (void) cls;
    extern void DG_AudioPause(int pause);
    uint64_t now = mono_ms();
    pthread_mutex_lock(&clock_lock);
    if (p && !app_paused)
    {
        app_paused = 1;
        paused_since_ms = now;
    }
    else if (!p && app_paused)
    {
        app_paused = 0;
        paused_total_ms += now - paused_since_ms;
    }
    pthread_mutex_unlock(&clock_lock);
    DG_AudioPause(p);
}

JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativeSetMove(JNIEnv *env, jclass cls, jint forward, jint side)
{
    (void) env; (void) cls;
    move_forward = forward;
    move_side = side;
}

// Gestures, decided on the Kotlin side.
#define G_FIRE_DOWN 1   // finger held: start firing
#define G_FIRE_UP 2     // held finger lifted
#define G_TAP 3         // short tap
#define G_DOUBLE 4      // second tap of a double tap
#define G_SWIPE_LEFT 5
#define G_SWIPE_RIGHT 6
#define G_SWIPE_UP 7
#define G_SWIPE_DOWN 8

static int fire_held;
static float crown_menu_acc;

JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativeGesture(JNIEnv *env, jclass cls, jint g)
{
    (void) env; (void) cls;
    pthread_mutex_lock(&lock);

    if (g == G_FIRE_UP && fire_held)
    {
        key_up(KEY_FIRE);
        fire_held = 0;
        pthread_mutex_unlock(&lock);
        return;
    }

    if (menuactive)
    {
        int asking = messageToPrint && messageNeedsInput;
        switch (g)
        {
        case G_TAP: case G_FIRE_UP: case G_DOUBLE:
            key_pulse(asking ? 'y' : KEY_ENTER); break;
        case G_SWIPE_DOWN: key_pulse(asking ? 'n' : KEY_ESCAPE); break;
        case G_SWIPE_UP: key_pulse(KEY_BACKSPACE); break;
        case G_SWIPE_LEFT: key_pulse(KEY_LEFTARROW); break;
        case G_SWIPE_RIGHT: key_pulse(KEY_RIGHTARROW); break;
        }
    }
    else if (gamestate == GS_LEVEL && !demoplayback)
    {
        int dead = players[consoleplayer].playerstate == PST_DEAD;
        switch (g)
        {
        case G_FIRE_DOWN:
            if (!dead) { key_down(KEY_FIRE); fire_held = 1; }
            break;
        case G_TAP: case G_FIRE_UP:
            key_pulse(dead ? KEY_USE : KEY_FIRE); break;
        case G_DOUBLE: key_pulse(KEY_USE); break;
        case G_SWIPE_LEFT: key_pulse('['); break;
        case G_SWIPE_RIGHT: key_pulse(']'); break;
        case G_SWIPE_UP: key_pulse(KEY_TAB); break;
        case G_SWIPE_DOWN: key_pulse(KEY_ESCAPE); break;
        }
    }
    else
    {
        // Title screen, demos, intermission, finale: any tap moves things along.
        switch (g)
        {
        case G_TAP: case G_FIRE_UP: case G_DOUBLE: key_pulse(KEY_FIRE); break;
        case G_SWIPE_DOWN: key_pulse(KEY_ESCAPE); break;
        }
    }
    pthread_mutex_unlock(&lock);
}

// Crown rotation in degrees of turn; clockwise (positive) turns right.
// In the menu it steps through the items instead.
JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativeCrown(JNIEnv *env, jclass cls, jfloat degrees, jfloat menuSteps)
{
    (void) env; (void) cls;
    pthread_mutex_lock(&lock);
    if (menuactive)
    {
        crown_menu_acc += menuSteps;
        while (crown_menu_acc >= 1.0f) { key_pulse(KEY_DOWNARROW); crown_menu_acc -= 1.0f; }
        while (crown_menu_acc <= -1.0f) { key_pulse(KEY_UPARROW); crown_menu_acc += 1.0f; }
    }
    else
    {
        crown_menu_acc = 0;
        turn_pending -= (int) (degrees * 65536.0f / 360.0f);
    }
    pthread_mutex_unlock(&lock);
}

// A raw Doom key press, for the adb remote control (e.g. KEY_PAUSE = 255).
JNIEXPORT void JNICALL
Java_com_wristdoom_Engine_nativeKey(JNIEnv *env, jclass cls, jint key)
{
    (void) env; (void) cls;
    pthread_mutex_lock(&lock);
    key_pulse((unsigned char) key);
    pthread_mutex_unlock(&lock);
}
