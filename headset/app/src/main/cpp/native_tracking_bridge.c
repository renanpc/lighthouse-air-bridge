#include <android/log.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "libsurvive/survive.h"
#include "controller_identity.h"

extern int survive_vive_add_usb_fd(SurviveContext *ctx, int file_descriptor);
extern int survive_vive_usb_device_count(SurviveContext *ctx);
extern int survive_vive_release_usb_fd(SurviveContext *ctx, int fd);
extern int survive_vive_has_usb_fd(SurviveContext *ctx, int fd);

#define LOG_TAG "PimaxLHNative"

static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
/* Serialize JNI lifecycle calls without holding the counters lock across a
   libsurvive operation which can itself publish callbacks. */
static pthread_mutex_t api_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t poll_thread;
static SurviveContext *survive_ctx;
static atomic_bool poll_running;
static atomic_bool poll_thread_created;
static unsigned long long pose_count;
static unsigned long long hmd_pose_count;
static unsigned long long left_pose_count;
static unsigned long long right_pose_count;
static unsigned long long input_count;
static unsigned long long usb_adoption_count;
static unsigned long long rejected_pose_count;
static int last_poll_result;
static char last_pose_name[16];
static SurvivePose last_pose;
static uint64_t last_pose_ns[4];
static char source_identity[4][64];
static unsigned long long unassigned_pose_count;
static JavaVM *java_vm;
static jobject java_bridge;
static jmethodID publish_pose_method;
static jmethodID publish_controller_input_method;

static uint64_t tracking_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}

static void publish_controller_state(SurviveObject *object, int event_type) {
    int source = source_for_object(object);
    if (source < 1 || source > 2 || !java_vm || !java_bridge || !publish_controller_input_method) return;

    JNIEnv *env = NULL;
    int attached_here = 0;
    jint env_result = (*java_vm)->GetEnv(java_vm, (void **)&env, JNI_VERSION_1_6);
    if (env_result == JNI_EDETACHED &&
        (*java_vm)->AttachCurrentThread(java_vm, &env, NULL) == JNI_OK) {
        attached_here = 1;
    }
    if (env) {
        jdouble values[16];
        for (int index = 0; index < 16; ++index) values[index] = (jdouble)object->axis[index];
        jdoubleArray axes = (*env)->NewDoubleArray(env, 16);
        if (axes) {
            (*env)->SetDoubleArrayRegion(env, axes, 0, 16, values);
            (*env)->CallVoidMethod(env, java_bridge, publish_controller_input_method,
                                   (jint)source, (jint)event_type,
                                   (jint)object->buttonmask, (jint)object->touchmask,
                                   (jint)object->charge, (jint)(object->ison ? 1 : 0), axes);
            (*env)->DeleteLocalRef(env, axes);
        }
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionDescribe(env);
            (*env)->ExceptionClear(env);
        }
    }
    if (attached_here) (*java_vm)->DetachCurrentThread(java_vm);
}

static void bridge_button(SurviveObject *object, enum SurviveInputEvent event_type,
                          enum SurviveButton button_id, const enum SurviveAxis *axis_ids,
                          const SurviveAxisVal_t *axis_values) {
    if (!object) return;
    survive_default_button_process(object, event_type, button_id, axis_ids, axis_values);
    pthread_mutex_lock(&state_lock);
    input_count++;
    unsigned long long count = input_count;
    pthread_mutex_unlock(&state_lock);
    publish_controller_state(object, (int)event_type);
    if (count <= 12 || count % 200 == 0) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Input %llu %s event=%d button=%d pressed=0x%x touched=0x%x",
                            count, object->codename, (int)event_type, (int)button_id,
                            object->buttonmask, object->touchmask);
    }
}

static void bridge_log(SurviveContext *ctx, SurviveLogLevel level, const char *message) {
    (void)ctx;
    int priority = level <= SURVIVE_LOG_LEVEL_WARNING ? ANDROID_LOG_WARN : ANDROID_LOG_INFO;
    __android_log_print(priority, LOG_TAG, "%s", message ? message : "");
}

static void bridge_pose(SurviveObject *object, survive_long_timecode timecode, const SurvivePose *pose) {
    if (!object || !pose) return;
    /* An observer replaces the default callback, not just its notification.
       Preserve OutPose/OutPose_timecode: the Kalman tracker uses them to avoid
       publishing older IMU poses over newer optical solutions. */
    double norm = 0;
    int sane = timecode > object->OutPose_timecode;
    for (int i = 0; i < 3; ++i) sane &= isfinite(pose->Pos[i]);
    for (int i = 0; i < 4; ++i) norm += pose->Rot[i] * pose->Rot[i];
    sane &= isfinite(norm) && norm > 0.8 && norm < 1.2;
    if (!sane) {
        if (++rejected_pose_count <= 5 || rejected_pose_count % 1000 == 0)
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                "Rejected invalid/nonadvancing pose %s ticks=%llu previous=%llu count=%llu",
                object->codename, (unsigned long long)timecode,
                (unsigned long long)object->OutPose_timecode, rejected_pose_count);
        return;
    }
    survive_default_pose_process(object, timecode, pose);
    int source = source_for_object(object);
    pthread_mutex_lock(&state_lock);
    pose_count++;
    unsigned long long hand_pose_count = 0;
    if (source == 3) hmd_pose_count++;
    else if (source == 1) hand_pose_count = ++left_pose_count;
    else if (source == 2) hand_pose_count = ++right_pose_count;
    else unassigned_pose_count++;
    if (source) {
        char identity[64];
        snprintf(identity, sizeof(identity), "%s/%s subtype=%d",
                 object->codename, object->serial_number, (int)object->object_subtype);
        if (strcmp(source_identity[source], identity) != 0) {
            snprintf(source_identity[source], sizeof(source_identity[source]), "%s", identity);
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                "Source identity source=%d %s (model-based routing)", source, identity);
        }
        last_pose_ns[source] = tracking_now_ns();
    }
    snprintf(last_pose_name, sizeof(last_pose_name), "%s", object->codename);
    last_pose = *pose;
    if (pose_count == 1 || pose_count % 500 == 0) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Pose %llu %s position=(%.4f, %.4f, %.4f)",
                            pose_count, object->codename,
                            pose->Pos[0], pose->Pos[1], pose->Pos[2]);
    }
    pthread_mutex_unlock(&state_lock);

    if (hand_pose_count && hand_pose_count % 30 == 0) {
        publish_controller_state(object, 0);
    }

    if (source && java_vm && java_bridge && publish_pose_method) {
        JNIEnv *env = NULL;
        int attached_here = 0;
        jint env_result = (*java_vm)->GetEnv(java_vm, (void **)&env, JNI_VERSION_1_6);
        if (env_result == JNI_EDETACHED &&
            (*java_vm)->AttachCurrentThread(java_vm, &env, NULL) == JNI_OK) {
            attached_here = 1;
        }
        if (env) {
            (*env)->CallVoidMethod(env, java_bridge, publish_pose_method,
                                   (jint)source, (jlong)timecode,
                                   (jdouble)pose->Pos[0], (jdouble)pose->Pos[1], (jdouble)pose->Pos[2],
                                   (jdouble)pose->Rot[0], (jdouble)pose->Rot[1],
                                   (jdouble)pose->Rot[2], (jdouble)pose->Rot[3]);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionDescribe(env);
                (*env)->ExceptionClear(env);
            }
        }
        if (attached_here) (*java_vm)->DetachCurrentThread(java_vm);
    }
}

static void *poll_loop(void *unused) {
    (void)unused;
    while (atomic_load(&poll_running)) {
        int result = survive_poll(survive_ctx);
        if (result != 0) {
            pthread_mutex_lock(&state_lock);
            last_poll_result = result;
            pthread_mutex_unlock(&state_lock);
            break;
        }
    }
    /* survive_poll returns with its semaphore held even on error. Release it
       so pending JNI calls can fail cleanly instead of blocking forever. */
    survive_release_ctx_lock(survive_ctx);
    atomic_store(&poll_running, false);
    return NULL;
}

static jboolean native_start_impl(JNIEnv *env, jobject instance, jstring config_dir) {
    pthread_mutex_lock(&state_lock);
    if (survive_ctx) {
        pthread_mutex_unlock(&state_lock);
        return atomic_load(&poll_running) ? JNI_TRUE : JNI_FALSE;
    }
    pose_count = hmd_pose_count = left_pose_count = right_pose_count = input_count = 0;
    rejected_pose_count = 0;
    usb_adoption_count = 0;
    last_poll_result = 0;
    last_pose_name[0] = 0;
    memset(last_pose_ns, 0, sizeof(last_pose_ns));
    memset(source_identity, 0, sizeof(source_identity));
    unassigned_pose_count = 0;
    if ((*env)->GetJavaVM(env, &java_vm) != JNI_OK) {
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    jclass bridge_class = (*env)->GetObjectClass(env, instance);
    publish_pose_method = (*env)->GetMethodID(env, bridge_class, "publishNativePose", "(IJDDDDDDD)V");
    publish_controller_input_method = (*env)->GetMethodID(
            env, bridge_class, "publishNativeControllerInput", "(IIIIII[D)V");
    (*env)->DeleteLocalRef(env, bridge_class);
    if (!publish_pose_method || !publish_controller_input_method) {
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    java_bridge = (*env)->NewGlobalRef(env, instance);
    if (!java_bridge) {
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    char config_file[1024] = {0};
    if (config_dir) {
        const char *path = (*env)->GetStringUTFChars(env, config_dir, NULL);
        if (path) {
            snprintf(config_file, sizeof(config_file), "%s/libsurvive-config.json", path);
            (*env)->ReleaseStringUTFChars(env, config_dir, path);
        }
    }
    char *argv[] = {"pimax-lighthouse-bridge", "--configfile", config_file};
    int argc = config_file[0] ? 3 : 1;
    survive_ctx = survive_init_with_logger(argc, argv, NULL, bridge_log);
    if (!survive_ctx) {
        (*env)->DeleteGlobalRef(env, java_bridge);
        java_bridge = NULL;
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    /* Do not keep moving the shared tracking origin during a runtime session.
       This is only a session override; it neither deletes calibration nor
       prevents an uncalibrated installation from learning its base stations. */
    int calibrated_stations = 0;
    for (int i = 0; i < NUM_GEN2_LIGHTHOUSES; ++i) {
        const BaseStationData *station = &survive_ctx->bsd[i];
        double norm = 0;
        int sane = station->PositionSet && station->OOTXSet;
        for (int axis = 0; axis < 3; ++axis)
            sane &= isfinite(station->Pose.Pos[axis]) && fabs(station->Pose.Pos[axis]) < 50;
        for (int axis = 0; axis < 4; ++axis) norm += station->Pose.Rot[axis] * station->Pose.Rot[axis];
        if (sane && isfinite(norm) && norm > 0.8 && norm < 1.2) calibrated_stations++;
    }
    if (calibrated_stations >= 2) {
        survive_configi(survive_ctx, "globalscenesolver", SC_SET | SC_OVERRIDE, 0);
        survive_configi(survive_ctx, "disable-calibrate", SC_SET | SC_OVERRIDE, 1);
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
            "Runtime calibration locked to %d saved base-station poses; no automatic origin/floor changes",
            calibrated_stations);
    } else {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
            "Only %d saved base stations: automatic calibration still active; world may move", calibrated_stations);
    }
    int startup_result = survive_startup(survive_ctx);
    if (startup_result != 0) {
        survive_close(survive_ctx);
        survive_ctx = NULL;
        (*env)->DeleteGlobalRef(env, java_bridge);
        java_bridge = NULL;
        last_poll_result = startup_result;
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    // Startup installs the default callbacks, so our observer must be installed
    // afterward (the same ordering used by libsurvive's simple API).
    survive_install_pose_fn(survive_ctx, bridge_pose);
    survive_install_button_fn(survive_ctx, bridge_button);
    atomic_store(&poll_running, true);
    if (pthread_create(&poll_thread, NULL, poll_loop, NULL) != 0) {
        atomic_store(&poll_running, false);
        survive_close(survive_ctx);
        survive_ctx = NULL;
        (*env)->DeleteGlobalRef(env, java_bridge);
        java_bridge = NULL;
        pthread_mutex_unlock(&state_lock);
        return JNI_FALSE;
    }
    atomic_store(&poll_thread_created, true);
    pthread_mutex_unlock(&state_lock);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeStart(JNIEnv *env, jobject instance, jstring config_dir) {
    pthread_mutex_lock(&api_lock);
    jboolean result = native_start_impl(env, instance, config_dir);
    pthread_mutex_unlock(&api_lock);
    return result;
}

JNIEXPORT jboolean JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeIsRunning(JNIEnv *env, jclass type) {
    (void)env; (void)type;
    return atomic_load(&poll_running) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeAdoptUsbFd(JNIEnv *env, jclass type, jint fd) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&api_lock);
    pthread_mutex_lock(&state_lock);
    SurviveContext *ctx = survive_ctx;
    pthread_mutex_unlock(&state_lock);
    if (!ctx || fd < 0 || !atomic_load(&poll_running)) {
        pthread_mutex_unlock(&api_lock);
        return -2;
    }
    int result = survive_vive_add_usb_fd(ctx, fd);
    if (result == 0) {
        pthread_mutex_lock(&state_lock);
        usb_adoption_count++;
        pthread_mutex_unlock(&state_lock);
    }
    pthread_mutex_unlock(&api_lock);
    return result;
}

JNIEXPORT void JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeReleaseUsbFd(JNIEnv *env, jclass type, jint fd) {
    (void)env; (void)type;
    pthread_mutex_lock(&api_lock);
    if (survive_ctx && atomic_load(&poll_running)) survive_vive_release_usb_fd(survive_ctx, fd);
    pthread_mutex_unlock(&api_lock);
}

JNIEXPORT jboolean JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeHasUsbFd(JNIEnv *env, jclass type, jint fd) {
    (void)env; (void)type;
    pthread_mutex_lock(&api_lock);
    int present = survive_ctx && atomic_load(&poll_running) && survive_vive_has_usb_fd(survive_ctx, fd);
    pthread_mutex_unlock(&api_lock);
    return present ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeStatus(JNIEnv *env, jclass type) {
    (void)type;
    char text[1024];
    pthread_mutex_lock(&api_lock);
    pthread_mutex_lock(&state_lock);
    SurviveContext *ctx = survive_ctx;
    int live_usb_devices = ctx ? survive_vive_usb_device_count(ctx) : 0;
    uint64_t now = tracking_now_ns();
    long long age[4];
    for (int i=1;i<=3;++i) age[i] = last_pose_ns[i] ? (long long)((now-last_pose_ns[i])/1000000ull) : -1;
    snprintf(text, sizeof(text),
             "Native solver: %s, USB devices=%d (adoptions=%llu), poses=%llu (HMD=%llu, left=%llu, right=%llu), inputs=%llu, poll=%d%s%s\nPose age ms: HMD=%lld, left=%lld, right=%lld (-1=no samples)\nModel identity (last seen): left=%s; right=%s; unassigned poses=%llu",
             survive_ctx ? (atomic_load(&poll_running) ? "running" : "stopped") : "inactive",
             live_usb_devices, usb_adoption_count, pose_count, hmd_pose_count, left_pose_count, right_pose_count,
             input_count, last_poll_result, last_pose_name[0] ? ", latest=" : "", last_pose_name,
             age[3], age[1], age[2],
             source_identity[1][0] ? source_identity[1] : "unassigned",
             source_identity[2][0] ? source_identity[2] : "unassigned", unassigned_pose_count);
    pthread_mutex_unlock(&state_lock);
    pthread_mutex_unlock(&api_lock);
    return (*env)->NewStringUTF(env, text);
}

JNIEXPORT void JNICALL
Java_com_pimax_lighthousebridge_NativeTrackingBridge_nativeStop(JNIEnv *env, jclass type) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&api_lock);
    atomic_store(&poll_running, false);
    if (atomic_exchange(&poll_thread_created, false)) {
        pthread_join(poll_thread, NULL);
    }
    pthread_mutex_lock(&state_lock);
    SurviveContext *ctx = survive_ctx;
    survive_ctx = NULL;
    pthread_mutex_unlock(&state_lock);
    if (ctx) {
        survive_get_ctx_lock(ctx); /* poll_loop relinquished its semaphore */
        survive_close(ctx);
    }
    pthread_mutex_lock(&state_lock);
    jobject bridge = java_bridge;
    java_bridge = NULL;
    publish_pose_method = NULL;
    publish_controller_input_method = NULL;
    pthread_mutex_unlock(&state_lock);
    if (bridge) (*env)->DeleteGlobalRef(env, bridge);
    pthread_mutex_unlock(&api_lock);
}
