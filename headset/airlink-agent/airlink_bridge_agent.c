#define _GNU_SOURCE
#include <jni.h>
#include <android/log.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "tracking_math.h"

#define LOG_TAG "PimaxLHAirlink"
#define BRIDGE_MAGIC 0x504c4842u
#define FRAME_HEADER_SIZE 22
#define TYPE_TRACKED_POSE 3
#define TYPE_CONTROLLER_INPUT 4
#define POSE_PAYLOAD_SIZE 64
#define INPUT_PAYLOAD_SIZE 144
#define MAX_PAYLOAD 4096
#define FRESH_POSE_NS 750000000ull
#define ROOM_PROFILE_PATH "/data/local/tmp/pimax_lighthouse_room_profile.txt"
#define TEST_MODE_PATH "/data/local/tmp/pimax_lighthouse_test_mode.txt"

typedef struct {
    double p[3];
    double q[4]; /* w, x, y, z */
    double linear_velocity[3];
    double angular_velocity[3];
    uint64_t received_ns;
    int valid;
} Pose;

typedef struct {
    uint32_t buttons;
    uint32_t touches;
    int32_t battery;
    int connected;
    double axes[16];
    uint64_t received_ns;
    int valid;
} ControllerInput;

typedef struct {
    double center_x;
    double center_z;
    double yaw;
    double floor_offset;
    int enabled;
} RoomTransform;

typedef struct { uint8_t bytes[208]; } ControllerState;
typedef ControllerState (*ControllerStateFn)(int, int);

static pthread_mutex_t g_pose_lock = PTHREAD_MUTEX_INITIALIZER;
static Pose g_poses[4];
static TrackingFilter g_filters[4];
static TrackingPose g_observed_head;
static TrackingAlignment g_alignment;
static TrackingAlignment g_alignment_candidate;
static uint64_t g_alignment_start_ns, g_alignment_last_ns;
static unsigned g_alignment_samples;
static TrackingPose g_alignment_head_start, g_alignment_lh_start;
static int g_index_owned[3];
static uint64_t g_output_anchor[2], g_output_anchor_ns[2], g_output_last[2];
static int g_output_anchored[2];
typedef struct {
    float qx, qy, qz, qw, px, py, pz;
    int32_t status;
    int64_t pose_timestamp_ns, pose_fetch_time_ns, expected_display_time_ns;
} HeadPoseState;
_Static_assert(sizeof(HeadPoseState) == 56, "Airlink head-pose ABI");
typedef HeadPoseState (*HeadPoseFn)(float);
static HeadPoseFn g_original_head;
static uint64_t g_head_timestamp;
static ControllerInput g_inputs[3];
static RoomTransform g_room;
static ControllerStateFn g_original_controller;
static void **g_controller_slot;
static int *g_left_handle;
static int *g_right_handle;
static int g_stock_left = -1;
static int g_stock_right = -1;
static volatile unsigned g_controller_calls;
static volatile unsigned g_handle_calls[2];
static volatile uint64_t g_last_stock_timestamp[2];
static uint64_t g_timestamp_anchor[2];
static uint64_t g_monotonic_anchor[2];
static volatile int g_timestamp_anchor_valid[2];
static float g_motion_baseline[2][3];
static volatile int g_motion_baseline_valid[2];
static Pose g_frozen_pose[3];
static volatile int g_frozen_pose_valid[3];
static volatile int g_attach_started;
static volatile int g_test_mode = 0;
static uint64_t g_test_deadline_ns;
static unsigned g_position_calls[2], g_position_applied[2];
static uint64_t g_position_stock_time[2];
static int g_position_stock_connection[2], g_position_stock_valid[2];
static uint32_t g_offset_input_y[2], g_offset_output_y[2];
static int g_handles_overridden[2];

static uint64_t monotonic_ns(void) {
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (uint64_t)value.tv_sec * 1000000000ull + (uint64_t)value.tv_nsec;
}

static uint64_t boot_ns(void) {
    struct timespec value;
    clock_gettime(CLOCK_BOOTTIME, &value);
    return (uint64_t)value.tv_sec * 1000000000ull + (uint64_t)value.tv_nsec;
}

static int current_test_mode(void) {
    int mode = __atomic_load_n(&g_test_mode, __ATOMIC_ACQUIRE);
    if ((mode == 15 || mode == 16) && boot_ns() >= __atomic_load_n(&g_test_deadline_ns, __ATOMIC_ACQUIRE)) return 0;
    return mode;
}

static int uses_head_registration(int mode) { return mode == 14 || mode == 15; }

static HeadPoseState observe_head_pose(float prediction) {
    HeadPoseState stock = g_original_head(prediction);
    if (!uses_head_registration(current_test_mode())) return stock;
    TrackingPose sample = {.p={stock.px,stock.py,stock.pz},
        .q={stock.qw,stock.qx,stock.qy,stock.qz}, .ticks=1, .published_ns=boot_ns()};
    /* Never wait on the render thread. Copy only; registration runs on the
       socket thread. The returned HMD state, including times, is untouched. */
    if (stock.pose_timestamp_ns > 0 && stock.status != 0 && tm_normalize(&sample) &&
        pthread_mutex_trylock(&g_pose_lock) == 0) {
        if ((uint64_t)stock.pose_timestamp_ns > g_head_timestamp) {
            sample.valid = 1;
            g_observed_head = sample;
            g_head_timestamp = (uint64_t)stock.pose_timestamp_ns;
        }
        pthread_mutex_unlock(&g_pose_lock);
    }
    return stock;
}

/* Called with g_pose_lock on the socket thread, never the render thread.
   A held-still registration avoids mixing differently predicted HMD times.
   Hold the transform afterward; never drag controllers with a noisy head pose. */
static void update_alignment(uint64_t now) {
    if (!uses_head_registration(current_test_mode()) || g_alignment.valid) return;
    TrackingPose lh = g_filters[3].pose, head = g_observed_head;
    if (!lh.valid || !head.valid || now < head.published_ns || now < lh.published_ns ||
        now-head.published_ns > 50000000ull || now-lh.published_ns > 50000000ull) {
        g_alignment_samples = 0;
        return;
    }
    tm_zup_to_yup(&lh);
    TrackingAlignment candidate = tm_align(&lh,&head);
    if (!g_alignment_samples || now-g_alignment_last_ns > 100000000ull ||
        tm_distance(head.p,g_alignment_head_start.p) > .015 ||
        tm_angle(head.q,g_alignment_head_start.q) > .04 ||
        tm_distance(lh.p,g_alignment_lh_start.p) > .02 ||
        tm_angle(lh.q,g_alignment_lh_start.q) > .05 ||
        tm_distance(candidate.t,g_alignment_candidate.t) > .04 ||
        tm_angle(candidate.q,g_alignment_candidate.q) > .04) {
        g_alignment_samples = 1;
        g_alignment_start_ns = now;
        g_alignment_candidate = candidate;
        g_alignment_head_start = head;
        g_alignment_lh_start = lh;
    } else {
        double n = ++g_alignment_samples, norm=0, dot=0;
        for (int i=0;i<4;++i) dot += candidate.q[i]*g_alignment_candidate.q[i];
        for (int i=0;i<3;++i) g_alignment_candidate.t[i] += (candidate.t[i]-g_alignment_candidate.t[i])/n;
        for (int i=0;i<4;++i) {
            g_alignment_candidate.q[i] += ((dot<0?-candidate.q[i]:candidate.q[i])-g_alignment_candidate.q[i])/n;
            norm += g_alignment_candidate.q[i]*g_alignment_candidate.q[i];
        }
        for (int i=0;i<4;++i) g_alignment_candidate.q[i] /= sqrt(norm);
        if (now-g_alignment_start_ns >= 1000000000ull && g_alignment_samples >= 60) {
            g_alignment = g_alignment_candidate;
            __android_log_print(ANDROID_LOG_WARN,LOG_TAG,
                "HMD registration ready samples=%u t=(%.3f,%.3f,%.3f); HMD output remains original",
                g_alignment_samples,g_alignment.t[0],g_alignment.t[1],g_alignment.t[2]);
        }
    }
    g_alignment_last_ns = now;
}

static int corrected_pose_locked(int source, int mode, uint64_t now, TrackingPose *out) {
    *out = g_filters[source].pose;
    if (!out->valid || now < out->published_ns || now-out->published_ns > 150000000ull) return 0;
    tm_zup_to_yup(out);
    if (uses_head_registration(mode)) {
        if (!g_alignment.valid) return 0;
        tm_apply_alignment(&g_alignment,out);
    } else if (g_room.enabled) {
        TrackingAlignment room = {.q={cos(g_room.yaw*.5),0,sin(g_room.yaw*.5),0},.valid=1};
        double center[3]={g_room.center_x,0,g_room.center_z};
        tm_rotate(room.q,center,center);
        room.t[0]=-center[0]; room.t[1]=g_room.floor_offset; room.t[2]=-center[2];
        tm_apply_alignment(&room,out);
    }
    return 1;
}

static uint64_t read_be64(const uint8_t *p) {
    uint64_t value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    return value;
}

static uint32_t read_be32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return ntohl(value);
}

static double read_be_double(const uint8_t *p) {
    uint64_t bits = read_be64(p);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static float clamp_float(double value, float minimum, float maximum) {
    if (!isfinite(value)) return minimum;
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return (float)value;
}

static int read_exact(int fd, void *buffer, size_t length) {
    uint8_t *out = (uint8_t *)buffer;
    while (length) {
        ssize_t count = recv(fd, out, length, 0);
        if (count == 0) return -1;
        if (count < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        out += count;
        length -= (size_t)count;
    }
    return 0;
}

static void quat_multiply(const double a[4], const double b[4], double out[4]) {
    out[0] = a[0]*b[0] - a[1]*b[1] - a[2]*b[2] - a[3]*b[3];
    out[1] = a[0]*b[1] + a[1]*b[0] + a[2]*b[3] - a[3]*b[2];
    out[2] = a[0]*b[2] - a[1]*b[3] + a[2]*b[0] + a[3]*b[1];
    out[3] = a[0]*b[3] + a[1]*b[2] - a[2]*b[1] + a[3]*b[0];
}

static void derive_velocity(const Pose *previous, Pose *sample) {
    if (!previous->valid || sample->received_ns <= previous->received_ns) return;
    double dt = (double)(sample->received_ns - previous->received_ns) / 1000000000.0;
    if (dt < 0.001 || dt > 0.1) return;
    for (int i = 0; i < 3; ++i) {
        double value = (sample->p[i] - previous->p[i]) / dt;
        sample->linear_velocity[i] = fmax(-10.0, fmin(10.0, value));
    }
    double conjugate[4] = {previous->q[0], -previous->q[1], -previous->q[2], -previous->q[3]};
    double delta[4];
    quat_multiply(sample->q, conjugate, delta);
    if (delta[0] < 0.0) for (int i = 0; i < 4; ++i) delta[i] = -delta[i];
    double vector_norm = sqrt(delta[1]*delta[1] + delta[2]*delta[2] + delta[3]*delta[3]);
    if (vector_norm > 1e-6) {
        double angle = 2.0 * atan2(vector_norm, fmax(-1.0, fmin(1.0, delta[0])));
        for (int i = 0; i < 3; ++i) {
            double value = delta[i + 1] / vector_norm * angle / dt;
            sample->angular_velocity[i] = fmax(-30.0, fmin(30.0, value));
        }
    }
}

static int get_fresh_pose(int source, Pose *out) {
    uint64_t now = monotonic_ns();
    pthread_mutex_lock(&g_pose_lock);
    *out = g_poses[source];
    pthread_mutex_unlock(&g_pose_lock);
    return out->valid && now >= out->received_ns && now - out->received_ns < FRESH_POSE_NS;
}

static int get_room_pose(int source, Pose *out) {
    Pose sample;
    RoomTransform room;
    if (!get_fresh_pose(source, &sample)) return 0;
    pthread_mutex_lock(&g_pose_lock);
    room = g_room;
    pthread_mutex_unlock(&g_pose_lock);
    if (!room.enabled) {
        *out = sample;
        return 1;
    }

    double c = cos(room.yaw);
    double s = sin(room.yaw);
    double dx = sample.p[0] - room.center_x;
    double dz = sample.p[2] - room.center_z;
    *out = sample;
    out->p[0] = c * dx + s * dz;
    out->p[1] = sample.p[1] + room.floor_offset;
    out->p[2] = -s * dx + c * dz;
    out->linear_velocity[0] = c * sample.linear_velocity[0] + s * sample.linear_velocity[2];
    out->linear_velocity[1] = sample.linear_velocity[1];
    out->linear_velocity[2] = -s * sample.linear_velocity[0] + c * sample.linear_velocity[2];
    out->angular_velocity[0] = c * sample.angular_velocity[0] + s * sample.angular_velocity[2];
    out->angular_velocity[1] = sample.angular_velocity[1];
    out->angular_velocity[2] = -s * sample.angular_velocity[0] + c * sample.angular_velocity[2];
    double yaw_q[4] = {cos(room.yaw * 0.5), 0.0, sin(room.yaw * 0.5), 0.0};
    quat_multiply(yaw_q, sample.q, out->q);
    return 1;
}

static void set_controller_handle(int source, int override) {
    int *slot = source == 1 ? g_left_handle : g_right_handle;
    int *original = source == 1 ? &g_stock_left : &g_stock_right;
    if (!slot) return;
    if (override) {
        if (!g_handles_overridden[source-1]) *original = __atomic_load_n(slot, __ATOMIC_SEQ_CST);
        __atomic_store_n(slot, source-1, __ATOMIC_SEQ_CST);
        g_handles_overridden[source-1] = 1;
    } else if (g_handles_overridden[source-1]) {
        __atomic_store_n(slot, *original, __ATOMIC_SEQ_CST);
        g_handles_overridden[source-1] = 0;
    }
}

static void update_controller_handles(void) {
    int mode = current_test_mode();
    /* Passthrough and the position diagnostic must not continuously write old
       handle values over changes made by Pimax's own connection lifecycle. */
    if (mode == 0 || mode == 15 || mode == 16) {
        pthread_mutex_lock(&g_pose_lock);
        set_controller_handle(1, 0);
        set_controller_handle(2, 0);
        pthread_mutex_unlock(&g_pose_lock);
        return;
    }
    if (mode >= 13 || mode == 0) {
        uint64_t now = boot_ns();
        pthread_mutex_lock(&g_pose_lock);
        for (int source=1;source<=2;++source) {
            TrackingPose ignored;
            if (mode >= 13 && corrected_pose_locked(source,mode,now,&ignored)) g_index_owned[source]=1;
            set_controller_handle(source, mode>=13 && g_index_owned[source]);
        }
        pthread_mutex_unlock(&g_pose_lock);
        return;
    }
    Pose ignored;
    int left_fresh = get_fresh_pose(1, &ignored), right_fresh = get_fresh_pose(2, &ignored);
    pthread_mutex_lock(&g_pose_lock);
    set_controller_handle(1, left_fresh);
    set_controller_handle(2, right_fresh);
    pthread_mutex_unlock(&g_pose_lock);
}

static ControllerState position_only_state(ControllerState stock, int handle, int mode) {
    if (handle < 0 || handle > 1) return stock;
    uint64_t timestamp;
    int32_t connection;
    float q[4];
    memcpy(&timestamp, stock.bytes+0x38, sizeof(timestamp));
    memcpy(&connection, stock.bytes+0x88, sizeof(connection));
    memcpy(q, stock.bytes, sizeof(q));
    __atomic_add_fetch(&g_position_calls[handle], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_position_stock_time[handle], timestamp, __ATOMIC_RELAXED);
    __atomic_store_n(&g_position_stock_connection[handle], connection, __ATOMIC_RELAXED);
    __atomic_store_n(&g_position_stock_valid[handle], stock.bytes[0x8c], __ATOMIC_RELAXED);
    double norm = 0;
    for (int i=0;i<4;++i) norm += (double)q[i]*q[i];
    /* This experiment only replaces 12 position bytes in a usable original
       state. Missing native timing/presence is a separate experiment, not an
       excuse to synthesize a full state here. Never wait on the upload thread. */
    if (!timestamp || connection != 2 || !stock.bytes[0x8c] ||
        !isfinite(norm) || norm < .8 || norm > 1.2) return stock;
    if (mode == 16) {
        /* Native-path control experiment: exactly +25 cm on native Y. No
           Lighthouse samples, registration, room transform, or pose lock. */
        float position[3];
        memcpy(position, stock.bytes+0x10, sizeof(position));
        for (int i=0;i<3;++i)
            if (!isfinite(position[i]) || fabsf(position[i]) > 1000.f) return stock;
        uint32_t input_bits, output_bits;
        memcpy(&input_bits, &position[1], 4);
        position[1] += .25f;
        memcpy(&output_bits, &position[1], 4);
        if (current_test_mode() != 16) return stock;
        memcpy(stock.bytes+0x14, &position[1], 4);
        __atomic_store_n(&g_offset_input_y[handle], input_bits, __ATOMIC_RELAXED);
        __atomic_store_n(&g_offset_output_y[handle], output_bits, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_position_applied[handle], 1, __ATOMIC_RELAXED);
        return stock;
    }
    if (pthread_mutex_trylock(&g_pose_lock) != 0) return stock;
    TrackingPose corrected;
    int fresh = corrected_pose_locked(handle+1, 15, boot_ns(), &corrected);
    pthread_mutex_unlock(&g_pose_lock);
    if (fresh && current_test_mode() == 15) {
        float position[3] = {(float)corrected.p[0], (float)corrected.p[1], (float)corrected.p[2]};
        memcpy(stock.bytes+0x10, position, sizeof(position));
        __atomic_add_fetch(&g_position_applied[handle], 1, __ATOMIC_RELAXED);
    }
    return stock;
}

static ControllerState hooked_controller_state(int handle, int prediction) {
    ControllerState stock = g_original_controller(handle, prediction);
    int mode = current_test_mode();
    if (mode == 0) return stock;
    if (mode == 15 || mode == 16) return position_only_state(stock, handle, mode);
    uint64_t stock_timestamp = 0;
    float stock_position[3] = {0};
    float stock_linear_velocity[3] = {0};
    float stock_motion_velocity[3] = {0};
    memcpy(&stock_timestamp, stock.bytes + 0x38, sizeof(stock_timestamp));
    memcpy(stock_position, stock.bytes + 0x10, sizeof(stock_position));
    memcpy(stock_linear_velocity, stock.bytes + 0x28, sizeof(stock_linear_velocity));
    memcpy(stock_motion_velocity, stock.bytes + 0x90, sizeof(stock_motion_velocity));
    TrackingPose corrected = {0};
    int corrected_fresh = 0;
    uint64_t output_timestamp = stock_timestamp;
    if (mode >= 13) {
        if (handle < 0 || handle > 1) return stock;
        uint64_t now = monotonic_ns();
        uint64_t boot = boot_ns();
        pthread_mutex_lock(&g_pose_lock);
        corrected_fresh = corrected_pose_locked(handle+1,mode,boot,&corrected);
        if (corrected_fresh) g_index_owned[handle+1] = 1;
        if (!g_index_owned[handle+1]) {
            pthread_mutex_unlock(&g_pose_lock);
            return stock; /* Only take ownership after usable tracking exists. */
        }
        uint64_t anchor = stock_timestamp;
        if (!anchor && mode == 14 && boot >= g_observed_head.published_ns &&
            boot-g_observed_head.published_ns < 50000000ull) anchor = g_head_timestamp;
        if (!g_output_anchored[handle] && anchor) {
            g_output_anchor[handle] = anchor;
            g_output_anchor_ns[handle] = now;
            g_output_anchored[handle] = 1;
        }
        if (g_output_anchored[handle]) {
            /* Continue after stock controllers power off, even when their
               timestamp becomes zero. No other stock fields are retained. */
            output_timestamp = g_output_anchor[handle]+now-g_output_anchor_ns[handle];
            if (output_timestamp < g_output_last[handle]) output_timestamp=g_output_last[handle];
            g_output_last[handle] = output_timestamp;
        } else {
            corrected_fresh = 0; /* Unknown timestamp domain: do not guess. */
        }
        pthread_mutex_unlock(&g_pose_lock);
    }
    if (mode >= 11 && mode < 13 && handle >= 0 && handle <= 1 && stock_timestamp != 0) {
        uint64_t now = monotonic_ns();
        if (!__atomic_load_n(&g_timestamp_anchor_valid[handle], __ATOMIC_ACQUIRE)) {
            g_timestamp_anchor[handle] = stock_timestamp;
            g_monotonic_anchor[handle] = now;
            __atomic_store_n(&g_timestamp_anchor_valid[handle], 1, __ATOMIC_RELEASE);
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                "captured timestamp anchor handle=%d timestamp=%llu monotonic=%llu offset=%lld",
                handle, (unsigned long long)stock_timestamp, (unsigned long long)now,
                (long long)(stock_timestamp - now));
        }
        uint64_t elapsed = now - g_monotonic_anchor[handle];
        output_timestamp = g_timestamp_anchor[handle] + (elapsed / 4000000ull) * 4000000ull;
    }
    if (mode >= 8) {
        memset(&stock, 0, sizeof(stock));
        memcpy(stock.bytes + 0x38, &output_timestamp, sizeof(output_timestamp));
    }
    if (mode == 0) return stock;
    if (mode == 1) {
        float shifted_x;
        memcpy(&shifted_x, stock.bytes + 0x10, sizeof(shifted_x));
        shifted_x += 0.05f;
        memcpy(stock.bytes + 0x10, &shifted_x, sizeof(shifted_x));
        return stock;
    }
    int source = handle == 0 ? 1 : handle == 1 ? 2 : 0;
    Pose lighthouse;
    int fresh = mode >= 13 ? corrected_fresh : source && get_room_pose(source, &lighthouse);
    if (mode >= 13 && fresh) {
        memset(&lighthouse,0,sizeof(lighthouse));
        memcpy(lighthouse.p,corrected.p,sizeof(lighthouse.p));
        memcpy(lighthouse.q,corrected.q,sizeof(lighthouse.q));
        memcpy(lighthouse.linear_velocity,corrected.velocity,sizeof(lighthouse.linear_velocity));
        memcpy(lighthouse.angular_velocity,corrected.gyro,sizeof(lighthouse.angular_velocity));
    }
    if (fresh && mode == 9) {
        pthread_mutex_lock(&g_pose_lock);
        if (!g_frozen_pose_valid[source]) {
            g_frozen_pose[source] = lighthouse;
            memset(g_frozen_pose[source].linear_velocity, 0,
                   sizeof(g_frozen_pose[source].linear_velocity));
            memset(g_frozen_pose[source].angular_velocity, 0,
                   sizeof(g_frozen_pose[source].angular_velocity));
            g_frozen_pose_valid[source] = 1;
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                "captured frozen Lighthouse pose source=%d p=(%.3f,%.3f,%.3f)",
                source, lighthouse.p[0], lighthouse.p[1], lighthouse.p[2]);
        }
        lighthouse = g_frozen_pose[source];
        pthread_mutex_unlock(&g_pose_lock);
    }
    float p[3];
    if (fresh) {
        float q[4] = {
            (float)lighthouse.q[1],
            (float)lighthouse.q[2],
            (float)lighthouse.q[3],
            (float)lighthouse.q[0]
        };
        p[0] = (float)lighthouse.p[0];
        p[1] = (float)lighthouse.p[1];
        p[2] = (float)lighthouse.p[2];
        memcpy(stock.bytes + 0x10, p, sizeof(p));
        if (mode >= 3) memcpy(stock.bytes, q, sizeof(q));

        if (mode >= 6 && mode < 13) {
            float angular_velocity[3];
            float linear_velocity[3];
            for (int i = 0; i < 3; ++i) {
                angular_velocity[i] = (float)lighthouse.angular_velocity[i];
                linear_velocity[i] = (float)lighthouse.linear_velocity[i];
            }
            memcpy(stock.bytes + 0x1c, angular_velocity, sizeof(angular_velocity));
            memcpy(stock.bytes + 0x28, linear_velocity, sizeof(linear_velocity));
        }
        if (mode >= 7 && mode < 13 && handle >= 0 && handle <= 1) {
            if (!__atomic_load_n(&g_motion_baseline_valid[handle], __ATOMIC_ACQUIRE)) {
                memcpy(g_motion_baseline[handle], stock_motion_velocity,
                       sizeof(g_motion_baseline[handle]));
                __atomic_store_n(&g_motion_baseline_valid[handle], 1, __ATOMIC_RELEASE);
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                    "captured stock motion baseline handle=%d v=(%.4f,%.4f,%.4f)",
                    handle, g_motion_baseline[handle][0], g_motion_baseline[handle][1],
                    g_motion_baseline[handle][2]);
            }
            memcpy(stock.bytes + 0x90, g_motion_baseline[handle],
                   sizeof(g_motion_baseline[handle]));
        }
        if (mode == 12) {
            float lighthouse_velocity[3];
            for (int i = 0; i < 3; ++i)
                lighthouse_velocity[i] = (float)lighthouse.linear_velocity[i];
            memcpy(stock.bytes + 0x90, lighthouse_velocity,
                   sizeof(lighthouse_velocity));
        }
        if (mode >= 13) {
            float gyro[3],velocity[3];
            for (int i=0;i<3;++i) {
                gyro[i]=(float)corrected.gyro[i];
                velocity[i]=(float)corrected.velocity[i];
            }
            /* Verified sxrControllerState layout / UploadControlDof constructor.
               Acceleration stays zero until its gravity convention is verified. */
            memcpy(stock.bytes+0x28,gyro,sizeof(gyro));
            memcpy(stock.bytes+0x90,velocity,sizeof(velocity));
        }
        if (mode == 9 || mode == 10) {
            const float stopped[3] = {0.0f, 0.0f, 0.0f};
            memcpy(stock.bytes + 0x1c, stopped, sizeof(stopped));
            memcpy(stock.bytes + 0x28, stopped, sizeof(stopped));
            memcpy(stock.bytes + 0x90, stopped, sizeof(stopped));
        }
        if (mode < 4) return stock;

        ControllerInput input;
        pthread_mutex_lock(&g_pose_lock);
        input = g_inputs[source];
        pthread_mutex_unlock(&g_pose_lock);
        if (mode >= 13 && (!input.valid || monotonic_ns() < input.received_ns ||
            monotonic_ns()-input.received_ns > 250000000ull)) memset(&input,0,sizeof(input));
        uint32_t pimax_buttons = 0;
        uint32_t pimax_touches = 0;
        if (input.buttons & (1u << 4)) pimax_buttons |= 1u;
        if (input.buttons & (1u << 5)) pimax_buttons |= 2u;
        if (input.buttons & (1u << 3)) pimax_buttons |= 256u;
        if (input.buttons & (1u << 6)) pimax_buttons |= 512u;
        if (input.buttons & (1u << 0)) pimax_buttons |= 8192u;
        if (input.buttons & (1u << 7)) pimax_buttons |= 16384u;
        if (input.buttons & (1u << 2)) pimax_buttons |= 32768u;
        if (input.buttons & (1u << 1)) pimax_buttons |= 8388608u;
        if (input.touches & (1u << 4)) pimax_touches |= 1u;
        if (input.touches & (1u << 5)) pimax_touches |= 2u;
        if (input.touches & (1u << 2)) pimax_touches |= 16u;
        if (input.touches & (1u << 0)) pimax_touches |= 8192u;
        if (input.touches & (1u << 7)) pimax_touches |= 16384u;
        memcpy(stock.bytes + 0x40, &pimax_buttons, sizeof(pimax_buttons));
        memcpy(stock.bytes + 0x84, &pimax_touches, sizeof(pimax_touches));
        int32_t connection = 2;
        uint8_t position_valid = 1;
        memcpy(stock.bytes + 0x88, &connection, sizeof(connection));
        memcpy(stock.bytes + 0x8c, &position_valid, sizeof(position_valid));
        if (mode < 5) return stock;
        float primary_2d[2] = {
            128.0f + 127.0f * clamp_float(input.axes[10], -1.0f, 1.0f),
            128.0f + 127.0f * clamp_float(input.axes[11], -1.0f, 1.0f)
        };
        float secondary_2d[2] = {
            128.0f + 127.0f * clamp_float(input.axes[2], -1.0f, 1.0f),
            128.0f + 127.0f * clamp_float(input.axes[3], -1.0f, 1.0f)
        };
        float primary_index = 255.0f * clamp_float(input.axes[1], 0.0f, 1.0f);
        float primary_hand = 255.0f * clamp_float(input.axes[8], 0.0f, 1.0f);
        float secondary_index = 255.0f * clamp_float(input.axes[9], 0.0f, 1.0f);
        float secondary_hand = 255.0f * clamp_float(
            (input.axes[4] + input.axes[5] + input.axes[6]) / 3.0, 0.0f, 1.0f);
        int32_t battery = input.battery >= 0 ? input.battery : 100;
        if (battery < 0) battery = 0;
        if (battery > 100) battery = 100;
        memcpy(stock.bytes + 0x44, primary_2d, sizeof(primary_2d));
        memcpy(stock.bytes + 0x4c, secondary_2d, sizeof(secondary_2d));
        memcpy(stock.bytes + 0x64, &primary_index, sizeof(primary_index));
        memcpy(stock.bytes + 0x6c, &primary_hand, sizeof(primary_hand));
        memcpy(stock.bytes + 0x74, &secondary_index, sizeof(secondary_index));
        memcpy(stock.bytes + 0x7c, &secondary_hand, sizeof(secondary_hand));
        memcpy(stock.bytes + 0xb8, &battery, sizeof(battery));
    } else {
        memcpy(p, stock.bytes + 0x10, sizeof(p));
    }
    unsigned calls = __atomic_add_fetch(&g_controller_calls, 1, __ATOMIC_RELAXED);
    int handle_index = handle >= 0 && handle <= 1 ? handle : -1;
    unsigned handle_calls = handle_index >= 0
        ? __atomic_add_fetch(&g_handle_calls[handle_index], 1, __ATOMIC_RELAXED) : 0;
    uint64_t previous_timestamp = handle_index >= 0
        ? __atomic_exchange_n(&g_last_stock_timestamp[handle_index], stock_timestamp, __ATOMIC_RELAXED) : 0;
    if (calls <= 8 || calls % 3000 == 0)
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
            "controller room-pose handle=%d call=%u fresh=%d p=(%.3f,%.3f,%.3f)",
            handle, calls, fresh, p[0], p[1], p[2]);
    if (handle_index >= 0 && (handle_calls <= 4 || handle_calls % 18000 == 0))
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
            "timing handle=%d calls=%u prediction=%d timestamp=%llu delta=%lld stock-p=(%.3f,%.3f,%.3f) stock-gyro=(%.3f,%.3f,%.3f) stock-v=(%.3f,%.3f,%.3f)",
            handle, handle_calls, prediction, (unsigned long long)stock_timestamp,
            (long long)(stock_timestamp - previous_timestamp),
            stock_position[0], stock_position[1], stock_position[2],
            stock_linear_velocity[0], stock_linear_velocity[1], stock_linear_velocity[2],
            stock_motion_velocity[0], stock_motion_velocity[1], stock_motion_velocity[2]);
    return stock;
}

static int read_room_profile(RoomTransform *room) {
    FILE *file = fopen(ROOM_PROFILE_PATH, "r");
    if (!file) return -1;
    int schema = 0;
    RoomTransform parsed = {0};
    int count = fscanf(file, "%d %lf %lf %lf %lf", &schema,
        &parsed.center_x, &parsed.center_z, &parsed.yaw, &parsed.floor_offset);
    fclose(file);
    if (count != 5 || schema != 1 || !isfinite(parsed.center_x) ||
        !isfinite(parsed.center_z) || !isfinite(parsed.yaw) ||
        !isfinite(parsed.floor_offset)) return -1;
    parsed.enabled = 1;
    *room = parsed;
    return 0;
}

static int read_test_mode(void) {
    FILE *file = fopen(TEST_MODE_PATH, "r");
    if (!file) return 0;
    int mode = 0;
    unsigned long long deadline = 0;
    int count = fscanf(file, "%d %llu", &mode, &deadline);
    fclose(file);
    if (count < 1 || mode < 0 || mode > 16) return 0;
    if (mode == 15 || mode == 16) {
        uint64_t now = boot_ns();
        if (count != 2 || deadline <= now || deadline-now > 60000000000ull) return 0;
        __atomic_store_n(&g_test_deadline_ns, deadline, __ATOMIC_RELEASE);
    }
    return mode;
}

static void *room_profile_thread(void *unused) {
    (void)unused;
    RoomTransform previous = {0};
    int previous_mode = -1;
    for (;;) {
        RoomTransform room;
        if (read_room_profile(&room) == 0) {
            pthread_mutex_lock(&g_pose_lock);
            g_room = room;
            pthread_mutex_unlock(&g_pose_lock);
            if (!previous.enabled || memcmp(&previous, &room, sizeof(room)) != 0) {
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                    "room profile loaded center=(%.3f,%.3f) yaw=%.3f floor=%.3f",
                    room.center_x, room.center_z, room.yaw, room.floor_offset);
                previous = room;
            }
        }
        int mode = read_test_mode();
        if (mode != previous_mode) {
            pthread_mutex_lock(&g_pose_lock);
            memset(g_frozen_pose, 0, sizeof(g_frozen_pose));
            memset((void *)g_frozen_pose_valid, 0, sizeof(g_frozen_pose_valid));
            memset(g_index_owned,0,sizeof(g_index_owned));
            memset(g_output_anchored,0,sizeof(g_output_anchored));
            memset(g_output_last,0,sizeof(g_output_last));
            memset(&g_alignment,0,sizeof(g_alignment));
            g_alignment_samples=0;
            __atomic_store_n(&g_test_mode, mode, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&g_pose_lock);
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                "controller injection mode changed to %d", mode);
            previous_mode = mode;
        }
        update_controller_handles();
        if (mode == 15 || mode == 16) {
            for (int hand=0;hand<2;++hand) {
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                    "position-only hand=%d calls=%u applied=%u stock-time=%llu stock-connection=%d stock-valid=%d",
                    hand+1, __atomic_load_n(&g_position_calls[hand],__ATOMIC_RELAXED),
                    __atomic_load_n(&g_position_applied[hand],__ATOMIC_RELAXED),
                    (unsigned long long)__atomic_load_n(&g_position_stock_time[hand],__ATOMIC_RELAXED),
                    __atomic_load_n(&g_position_stock_connection[hand],__ATOMIC_RELAXED),
                    __atomic_load_n(&g_position_stock_valid[hand],__ATOMIC_RELAXED));
                if (mode == 16) {
                    uint32_t in_bits=__atomic_load_n(&g_offset_input_y[hand],__ATOMIC_RELAXED);
                    uint32_t out_bits=__atomic_load_n(&g_offset_output_y[hand],__ATOMIC_RELAXED);
                    float input_y, output_y;
                    memcpy(&input_y,&in_bits,4); memcpy(&output_y,&out_bits,4);
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "native-offset hand=%d delta-y=0.250 last-input-y=%.4f last-output-y=%.4f",
                        hand+1,input_y,output_y);
                }
            }
        }
        static unsigned heartbeat;
        if (mode >= 13 && mode != 16 && ++heartbeat % 5 == 0) {
            pthread_mutex_lock(&g_pose_lock);
            for (int source=1;source<=3;++source) {
                TrackingFilter *f=&g_filters[source];
                __android_log_print(ANDROID_LOG_INFO,LOG_TAG,
                    "filter source=%d accepted=%llu invalid=%llu reordered=%llu jumps=%llu reacquired=%llu age-ms=%.1f alignment=%d samples=%u",
                    source,(unsigned long long)f->accepted,(unsigned long long)f->invalid,
                    (unsigned long long)f->reordered,(unsigned long long)f->outliers,
                    (unsigned long long)f->reacquired,f->pose.valid?(boot_ns()-f->pose.published_ns)/1e6:-1.,
                    g_alignment.valid,g_alignment_samples);
            }
            pthread_mutex_unlock(&g_pose_lock);
        }
        sleep(1);
    }
}

static int connect_bridge(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    const char name[] = "pimax.lighthousebridge.v1";
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path + 1, name, sizeof(name) - 1);
    socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(name) - 1);
    if (connect(fd, (struct sockaddr *)&address, length) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void consume_bridge(int fd) {
    uint8_t header[FRAME_HEADER_SIZE];
    uint8_t payload[MAX_PAYLOAD];
    while (read_exact(fd, header, sizeof(header)) == 0) {
        uint32_t magic;
        memcpy(&magic, header, 4);
        magic = ntohl(magic);
        uint16_t payload_length;
        memcpy(&payload_length, header + 20, 2);
        payload_length = ntohs(payload_length);
        if (magic != BRIDGE_MAGIC || header[4] != 1 || payload_length > MAX_PAYLOAD ||
            read_exact(fd, payload, payload_length) != 0) return;
        int type = header[5];
        int source = header[6];
        if (type == TYPE_TRACKED_POSE && payload_length == POSE_PAYLOAD_SIZE &&
            source >= 1 && source <= 3) {
            Pose sample = {0};
            for (int i = 0; i < 3; ++i) sample.p[i] = read_be_double(payload + 8 + i * 8);
            for (int i = 0; i < 4; ++i) sample.q[i] = read_be_double(payload + 32 + i * 8);
            double norm = sample.q[0]*sample.q[0] + sample.q[1]*sample.q[1] +
                          sample.q[2]*sample.q[2] + sample.q[3]*sample.q[3];
            sample.received_ns = monotonic_ns();
            sample.valid = isfinite(norm) && norm > 0.8 && norm < 1.2;
            pthread_mutex_lock(&g_pose_lock);
            derive_velocity(&g_poses[source], &sample);
            g_poses[source] = sample;
            TrackingPose raw = {.ticks=read_be64(payload),.published_ns=read_be64(header+12)};
            memcpy(raw.p,sample.p,sizeof(raw.p));
            memcpy(raw.q,sample.q,sizeof(raw.q));
            uint64_t now = boot_ns();
            uint64_t reacquired = g_filters[source].reacquired;
            if (tm_update(&g_filters[source],raw,now) && source==3) {
                if (g_filters[source].reacquired != reacquired) {
                    memset(&g_alignment,0,sizeof(g_alignment));
                    g_alignment_samples=0;
                }
                update_alignment(now);
            }
            pthread_mutex_unlock(&g_pose_lock);
            if (source <= 2) update_controller_handles();
        } else if (type == TYPE_CONTROLLER_INPUT && payload_length == INPUT_PAYLOAD_SIZE &&
                   source >= 1 && source <= 2) {
            ControllerInput input = {0};
            input.buttons = read_be32(payload);
            input.touches = read_be32(payload + 4);
            input.battery = (int32_t)read_be32(payload + 8);
            input.connected = read_be32(payload + 12) != 0;
            for (int i = 0; i < 16; ++i) input.axes[i] = read_be_double(payload + 16 + i * 8);
            input.received_ns = monotonic_ns();
            uint64_t published = read_be64(header+12), now = boot_ns();
            input.valid = now >= published && now-published < 150000000ull;
            pthread_mutex_lock(&g_pose_lock);
            g_inputs[source] = input;
            pthread_mutex_unlock(&g_pose_lock);
        }
    }
}

static void *bridge_reader_thread(void *unused) {
    (void)unused;
    for (;;) {
        int fd = connect_bridge();
        if (fd < 0) {
            sleep(1);
            continue;
        }
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "connected to Lighthouse pose stream");
        consume_bridge(fd);
        close(fd);
        pthread_mutex_lock(&g_pose_lock);
        memset(g_poses, 0, sizeof(g_poses));
        memset(g_inputs, 0, sizeof(g_inputs));
        memset(g_filters,0,sizeof(g_filters));
        memset(&g_alignment,0,sizeof(g_alignment));
        g_alignment_samples=0;
        pthread_mutex_unlock(&g_pose_lock);
        update_controller_handles();
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "Lighthouse pose stream disconnected; modes 13/14 retain Index ownership but report tracking unavailable");
        sleep(1);
    }
}

typedef struct { const char *suffix; const char *symbol; void **slot; uintptr_t module_base; } HookSearch;

static int ends_with(const char *text, const char *suffix) {
    size_t a = text ? strlen(text) : 0, b = suffix ? strlen(suffix) : 0;
    return a >= b && memcmp(text + a - b, suffix, b) == 0;
}

static uintptr_t dynamic_pointer(uintptr_t base, ElfW(Addr) value) {
    return value >= base ? (uintptr_t)value : base + (uintptr_t)value;
}

static int find_slot(struct dl_phdr_info *info, size_t size, void *opaque) {
    (void)size;
    HookSearch *search = (HookSearch *)opaque;
    if (!ends_with(info->dlpi_name, search->suffix)) return 0;
    search->module_base = (uintptr_t)info->dlpi_addr;
    const ElfW(Phdr) *dynamic_phdr = NULL;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) { dynamic_phdr = &info->dlpi_phdr[i]; break; }
    if (!dynamic_phdr) return 0;
    uintptr_t base = (uintptr_t)info->dlpi_addr;
    ElfW(Dyn) *dynamic = (ElfW(Dyn) *)(base + dynamic_phdr->p_vaddr);
    ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    ElfW(Rela) *rela = NULL;
    size_t rela_size = 0;
    for (ElfW(Dyn) *item = dynamic; item->d_tag != DT_NULL; ++item) {
        if (item->d_tag == DT_SYMTAB) symtab = (ElfW(Sym) *)dynamic_pointer(base, item->d_un.d_ptr);
        else if (item->d_tag == DT_STRTAB) strtab = (const char *)dynamic_pointer(base, item->d_un.d_ptr);
        else if (item->d_tag == DT_JMPREL) rela = (ElfW(Rela) *)dynamic_pointer(base, item->d_un.d_ptr);
        else if (item->d_tag == DT_PLTRELSZ) rela_size = (size_t)item->d_un.d_val;
    }
    if (!symtab || !strtab || !rela) return 0;
    for (size_t i = 0; i < rela_size / sizeof(ElfW(Rela)); ++i) {
        size_t index = ELF64_R_SYM(rela[i].r_info);
        if (strcmp(strtab + symtab[index].st_name, search->symbol) == 0) {
            search->slot = (void **)(base + rela[i].r_offset);
            return 1;
        }
    }
    return 0;
}

static int replace_slot(void **slot, void *value) {
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)slot & ~((uintptr_t)page_size - 1u);
    if (mprotect((void *)page, (size_t)page_size, PROT_READ | PROT_WRITE) != 0) return -1;
    __atomic_store_n(slot, value, __ATOMIC_SEQ_CST);
    mprotect((void *)page, (size_t)page_size, PROT_READ);
    return 0;
}

static void *install_thread(void *unused) {
    (void)unused;
    __atomic_store_n(&g_test_mode, read_test_mode(), __ATOMIC_RELEASE);
    for (int attempt = 0;; ++attempt) {
        void *pxr = dlopen("libpxrapi.so", RTLD_NOW | RTLD_NOLOAD);
        void *streaming = dlopen("libvrstreaming.so", RTLD_NOW | RTLD_NOLOAD);
        if (pxr) {
            g_original_controller = (ControllerStateFn)dlsym(pxr, "sxrControllerGetState");
            g_original_head = (HeadPoseFn)dlsym(pxr,"sxrGetPredictedHeadPose");
        }
        if (streaming) {
            g_left_handle = (int *)dlsym(streaming, "gControllerLeft");
            g_right_handle = (int *)dlsym(streaming, "gControllerRight");
        }
        HookSearch controller = {"/libvrstreaming.so", "sxrControllerGetState", NULL, 0};
        dl_iterate_phdr(find_slot, &controller);
        HookSearch head = {"/libvrstreaming.so","sxrGetPredictedHeadPose",NULL,0};
        dl_iterate_phdr(find_slot,&head);
        if (g_original_controller && controller.slot && g_left_handle && g_right_handle) {
            /* Do not stack a new adapter over an earlier experiment. Android's
               system Airlink UID cannot be inspected with run-as from ADB;
               check the actual import slots inside the target process. */
            if (__atomic_load_n(controller.slot,__ATOMIC_SEQ_CST) != (void *)g_original_controller ||
                (head.slot && g_original_head &&
                 __atomic_load_n(head.slot,__ATOMIC_SEQ_CST) != (void *)g_original_head)) {
                __android_log_print(ANDROID_LOG_ERROR,LOG_TAG,
                    "position diagnostic refused: existing/unexpected hook; restart Airlink");
                return NULL;
            }
            g_stock_left = __atomic_load_n(g_left_handle, __ATOMIC_SEQ_CST);
            g_stock_right = __atomic_load_n(g_right_handle, __ATOMIC_SEQ_CST);
            if (replace_slot(controller.slot, (void *)hooked_controller_state) != 0) {
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "failed to install Airlink hooks");
                return NULL;
            }
            g_controller_slot = controller.slot;
            int head_observer = g_original_head && head.slot &&
                replace_slot(head.slot,(void *)observe_head_pose)==0;
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                "controller hook installed; HMD output unchanged; observer=%d mode=%d; stock handles left=%d right=%d",
                head_observer,__atomic_load_n(&g_test_mode, __ATOMIC_ACQUIRE), g_stock_left, g_stock_right);
            Dl_info own_library = {0};
            if (head_observer && dladdr((void *)install_thread,&own_library) && own_library.dli_fname)
                __android_log_print(ANDROID_LOG_WARN,LOG_TAG,
                    "position diagnostic ready library=%s", own_library.dli_fname);
            pthread_t reader;
            if (pthread_create(&reader, NULL, bridge_reader_thread, NULL) == 0) pthread_detach(reader);
            pthread_t profile_reader;
            if (pthread_create(&profile_reader, NULL, room_profile_thread, NULL) == 0) pthread_detach(profile_reader);
            return NULL;
        }
        if (attempt == 0 || attempt % 300 == 0)
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "waiting for an active Airlink streaming session");
        usleep(100000);
    }
}

JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM *vm, char *options, void *reserved) {
    (void)vm; (void)options; (void)reserved;
    if (__atomic_exchange_n(&g_attach_started, 1, __ATOMIC_SEQ_CST)) return JNI_OK;
    pthread_t thread;
    if (pthread_create(&thread, NULL, install_thread, NULL) != 0) return JNI_ERR;
    pthread_detach(thread);
    return JNI_OK;
}
