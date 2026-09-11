#ifndef PIMAX_TRACKING_MATH_H
#define PIMAX_TRACKING_MATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

/* PLHB v1 is libsurvive's raw Z-up world, metres, quaternion wxyz.
   All attached Vive/Watchman devices use a 48 MHz hardware timebase. */
typedef struct {
    double p[3], q[4], velocity[3], gyro[3];
    uint64_t ticks, published_ns;
    int valid;
} TrackingPose;

typedef struct {
    TrackingPose pose, candidate, last_raw;
    unsigned candidate_count;
    uint64_t accepted, invalid, reordered, outliers, reacquired;
} TrackingFilter;

static inline void tm_multiply(const double a[4], const double b[4], double out[4]) {
    double r[4] = {a[0]*b[0]-a[1]*b[1]-a[2]*b[2]-a[3]*b[3],
        a[0]*b[1]+a[1]*b[0]+a[2]*b[3]-a[3]*b[2],
        a[0]*b[2]-a[1]*b[3]+a[2]*b[0]+a[3]*b[1],
        a[0]*b[3]+a[1]*b[2]-a[2]*b[1]+a[3]*b[0]};
    memcpy(out, r, sizeof(r));
}
static inline void tm_rotate(const double q[4], const double v[3], double out[3]) {
    double t[3] = {2*(q[2]*v[2]-q[3]*v[1]), 2*(q[3]*v[0]-q[1]*v[2]),
        2*(q[1]*v[1]-q[2]*v[0])};
    double r[3] = {v[0]+q[0]*t[0]+q[2]*t[2]-q[3]*t[1],
        v[1]+q[0]*t[1]+q[3]*t[0]-q[1]*t[2],
        v[2]+q[0]*t[2]+q[1]*t[1]-q[2]*t[0]};
    memcpy(out, r, sizeof(r));
}
static inline double tm_distance(const double a[3], const double b[3]) {
    return sqrt((a[0]-b[0])*(a[0]-b[0])+(a[1]-b[1])*(a[1]-b[1])+(a[2]-b[2])*(a[2]-b[2]));
}
static inline double tm_angle(const double a[4], const double b[4]) {
    double dot = 0;
    for (int i = 0; i < 4; ++i) dot += a[i]*b[i];
    return 2*acos(fmin(1.0, fabs(dot)));
}
static inline int tm_normalize(TrackingPose *p) {
    double norm = 0;
    for (int i = 0; i < 3; ++i)
        if (!isfinite(p->p[i]) || fabs(p->p[i]) > 50) return 0;
    for (int i = 0; i < 4; ++i) norm += p->q[i]*p->q[i];
    if (!isfinite(norm) || norm < .8 || norm > 1.2) return 0;
    norm = sqrt(norm);
    for (int i = 0; i < 4; ++i) p->q[i] /= norm;
    return p->ticks != 0;
}
static inline void tm_zup_to_yup(TrackingPose *p) {
    const double basis[4] = {.7071067811865475244, -.7071067811865475244, 0, 0};
    tm_rotate(basis, p->p, p->p);
    tm_rotate(basis, p->velocity, p->velocity);
    /* Change world axes only. Device-local axes and body-space gyro stay put. */
    tm_multiply(basis, p->q, p->q);
}
static inline int tm_continuous(const TrackingPose *a, const TrackingPose *b, double dt) {
    return dt > 0 && dt <= .25 && tm_distance(a->p,b->p) <= .04 + 12*dt &&
        tm_angle(a->q,b->q) <= .10 + 25*dt;
}
static inline void tm_limit(double v[3], double limit) {
    const double zero[3] = {0};
    double n = tm_distance(v, zero);
    if (n > limit) for (int i = 0; i < 3; ++i) v[i] *= limit/n;
}
static inline int tm_update(TrackingFilter *f, TrackingPose raw, uint64_t now_boot_ns) {
    /* Android elapsedRealtimeNanos and CLOCK_BOOTTIME share a suspend-aware
       clock. Packet receipt time cannot be used as the sample interval. */
    if (!tm_normalize(&raw) || now_boot_ns < raw.published_ns ||
        now_boot_ns-raw.published_ns > 150000000ull) { f->invalid++; return 0; }
    if (f->pose.valid && raw.published_ns < f->pose.published_ns) { f->reordered++; return 0; }
    if (f->pose.valid && raw.ticks <= f->pose.ticks &&
        raw.published_ns-f->pose.published_ns < 1000000000ull) { f->reordered++; return 0; }
    double dt = f->pose.valid && raw.ticks > f->pose.ticks
        ? (raw.ticks-f->pose.ticks)/48000000.0 : 0;
    int reseed = !f->pose.valid || dt > .25 ||
        raw.published_ns-f->pose.published_ns > 250000000ull;
    if (reseed) {
        double cdt = raw.ticks > f->candidate.ticks
            ? (raw.ticks-f->candidate.ticks)/48000000.0 : 0;
        if (!f->candidate_count || !tm_continuous(&f->candidate,&raw,cdt)) f->candidate_count = 0;
        f->candidate = raw;
        /* Require a run of plausible new samples, not one jump after a gap. */
        if (++f->candidate_count < 8) return 0;
        raw.valid = 1;
        memset(raw.velocity, 0, sizeof(raw.velocity));
        memset(raw.gyro, 0, sizeof(raw.gyro));
        if (f->pose.valid) f->reacquired++;
        f->pose = raw;
        f->last_raw = raw;
        f->candidate_count = 0;
        f->accepted++;
        return 1;
    }
    if (!tm_continuous(&f->last_raw,&raw,dt)) { f->outliers++; return 0; }
    if (dt < .00005) { f->reordered++; return 0; }
    TrackingPose next = raw;
    double speed = tm_distance(raw.p,f->pose.p)/dt;
    double cutoff = fmin(35.0, 8.0+4.0*speed);
    double alpha = 1-exp(-6.283185307179586*cutoff*dt);
    double motion_alpha = 1-exp(-6.283185307179586*20*dt);
    double dot = 0, norm = 0;
    for (int i=0;i<4;++i) dot += raw.q[i]*f->pose.q[i];
    for (int i=0;i<4;++i) {
        next.q[i] = f->pose.q[i]+alpha*((dot < 0 ? -raw.q[i] : raw.q[i])-f->pose.q[i]);
        norm += next.q[i]*next.q[i];
    }
    norm = sqrt(norm);
    for (int i=0;i<4;++i) next.q[i] /= norm;
    for (int i=0;i<3;++i) {
        next.p[i] = f->pose.p[i]+alpha*(raw.p[i]-f->pose.p[i]);
        double velocity = (next.p[i]-f->pose.p[i])/dt;
        next.velocity[i] = f->pose.velocity[i]+motion_alpha*(velocity-f->pose.velocity[i]);
    }
    double inv[4] = {f->pose.q[0],-f->pose.q[1],-f->pose.q[2],-f->pose.q[3]}, delta[4];
    tm_multiply(inv,next.q,delta); /* body-space angular velocity, radians/s */
    if (delta[0]<0) for (int i=0;i<4;++i) delta[i] = -delta[i];
    double vn = sqrt(delta[1]*delta[1]+delta[2]*delta[2]+delta[3]*delta[3]);
    double scale = vn > 1e-9 ? 2*atan2(vn,delta[0])/(vn*dt) : 0;
    for (int i=0;i<3;++i)
        next.gyro[i] = f->pose.gyro[i]+motion_alpha*(delta[i+1]*scale-f->pose.gyro[i]);
    tm_limit(next.velocity,12);
    tm_limit(next.gyro,25);
    next.valid = 1;
    f->pose = next;
    f->last_raw = raw;
    f->accepted++;
    return 1;
}

typedef struct { double q[4], t[3]; int valid; } TrackingAlignment;
static inline TrackingAlignment tm_align(const TrackingPose *lh, const TrackingPose *pimax) {
    TrackingAlignment out = {0};
    double inverse[4] = {lh->q[0],-lh->q[1],-lh->q[2],-lh->q[3]}, rotated[3];
    tm_multiply(pimax->q,inverse,out.q);
    tm_rotate(out.q,lh->p,rotated);
    for (int i=0;i<3;++i) out.t[i] = pimax->p[i]-rotated[i];
    out.valid = lh->valid && pimax->valid;
    return out;
}
static inline void tm_apply_alignment(const TrackingAlignment *a, TrackingPose *p) {
    tm_rotate(a->q,p->p,p->p);
    for (int i=0;i<3;++i) p->p[i] += a->t[i];
    tm_rotate(a->q,p->velocity,p->velocity);
    tm_multiply(a->q,p->q,p->q);
}
#endif
