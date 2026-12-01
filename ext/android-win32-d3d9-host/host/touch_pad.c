/* The on-screen pad's JNI: GameActivity reads whether the player is in gameplay (port_game_state) and
 * sends the pad's state, which input.c merges into XInput controller 0. */
#include "host.h"
#include "input.h"

#ifdef PORT_ANDROID_APP
#include <jni.h>

extern int void_input_touchpad_set(int active, uint32_t buttons, uint32_t left, uint32_t right,
                                   int lx, int ly, int rx, int ry);

/* PORT_STATE_* bits; PORT_STATE_GAMEPLAY when the player has control, -1 before the game is readable. */
JNIEXPORT jint JNICALL PORT_JNI(GameActivity, nativeTouchPadState)(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return port_game_state();
}

JNIEXPORT jboolean JNICALL PORT_JNI(GameActivity, nativeTouchPad)(JNIEnv *env, jclass cls,
    jboolean active, jint buttons, jint left, jint right, jint lx, jint ly, jint rx, jint ry)
{
    (void)env; (void)cls;
    return void_input_touchpad_set(active != JNI_FALSE, (uint32_t)buttons, (uint32_t)left, (uint32_t)right,
                                   lx, ly, rx, ry) ? JNI_TRUE : JNI_FALSE;
}
/* A menu swipe: the mouse wheel, WHEEL_DELTA (120) a notch, positive away from the user. */
JNIEXPORT void JNICALL PORT_JNI(GameActivity, nativeMouseWheel)(JNIEnv *env, jclass cls, jint delta)
{
    (void)env; (void)cls;
    if (delta >= -1200 && delta <= 1200 && delta) void_input_mouse_wheel(delta);
}
#endif
