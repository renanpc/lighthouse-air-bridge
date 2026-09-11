#include <assert.h>
#include <stdio.h>
#include "../../headset/airlink-agent/airlink_bridge_agent.c"

static void near(double actual,double expected,double tolerance) {
    if (fabs(actual-expected)>tolerance) {
        fprintf(stderr,"Expected %.10f, got %.10f (tolerance %.10f)\n",expected,actual,tolerance);
        abort();
    }
}
static TrackingPose sample(unsigned i,double x) {
    TrackingPose p={.p={x,0,0},.q={1,0,0,0},.ticks=48000000ull+i*48000ull,
        .published_ns=1000000000ull+i*1000000ull,.valid=1};
    return p;
}
static ControllerState fixture;
static ControllerState original_controller(int handle,int prediction) {
    (void)handle; (void)prediction; return fixture;
}
static HeadPoseState head_fixture;
static HeadPoseState original_head(float prediction) { (void)prediction; return head_fixture; }
static float state_float(ControllerState s,size_t offset) {
    float f; memcpy(&f,s.bytes+offset,sizeof(f)); return f;
}
static void test_filter(void) {
    TrackingFilter regular={0},batched={0};
    for (unsigned i=0;i<1000;++i) {
        TrackingPose p=sample(i,i*.001);
        int a=tm_update(&regular,p,p.published_ns);
        int b=tm_update(&batched,p,p.published_ns+(10-i%10)*1000000ull);
        assert(a==b);
    }
    near(regular.pose.velocity[0],1,.005);
    near(batched.pose.velocity[0],regular.pose.velocity[0],1e-12);
    assert(regular.accepted==993);
    uint64_t accepted=regular.accepted;
    TrackingPose p=sample(999,.999);
    assert(!tm_update(&regular,p,p.published_ns));
    assert(regular.reordered==1 && regular.accepted==accepted);
    p=sample(1000,10);
    assert(!tm_update(&regular,p,p.published_ns));
    assert(regular.outliers==1);
    p=sample(1000,NAN);
    assert(!tm_update(&regular,p,p.published_ns));
    p=sample(1000,1);
    assert(!tm_update(&regular,p,p.published_ns+200000000ull));
    p.q[0]=3;
    assert(!tm_update(&regular,p,p.published_ns));
    assert(regular.invalid==3);
    /* A quaternion sign flip is the same rotation, never a spin. */
    p=sample(1000,1); p.q[0]=-1;
    assert(tm_update(&regular,p,p.published_ns));
    near(regular.pose.gyro[0],0,1e-12);
    near(regular.pose.q[0],1,1e-12);
    for (unsigned i=1300;i<1307;++i) {
        p=sample(i,4);
        assert(!tm_update(&regular,p,p.published_ns));
    }
    p=sample(1307,4);
    assert(tm_update(&regular,p,p.published_ns));
    assert(regular.reacquired==1);
    near(regular.pose.velocity[0],0,1e-12);
    /* Small high-frequency stationary noise is attenuated. */
    TrackingFilter still={0};
    double error=0;
    for (unsigned i=0;i<1000;++i) {
        p=sample(i,i%2?.002:-.002);
        tm_update(&still,p,p.published_ns);
        if (i>100) error+=fabs(still.pose.p[0]);
    }
    assert(error/899<.0005);
    puts("PASS hardware-time velocity, packet batching, duplicate/invalid/stale rejection, jump reacquisition, quaternion sign and stationary noise");
}
static void test_spaces(void) {
    TrackingPose p=sample(0,1);
    p.p[1]=2;p.p[2]=3;
    tm_zup_to_yup(&p);
    near(p.p[0],1,1e-12); near(p.p[1],3,1e-12);near(p.p[2],-2,1e-12);
    near(p.q[0],sqrt(.5),1e-12);near(p.q[1],-sqrt(.5),1e-12);
    TrackingPose reference=sample(0,2),target=sample(0,-3);
    reference.p[1]=1;
    target.q[0]=sqrt(.5);target.q[2]=sqrt(.5);
    target.p[2]=4;
    TrackingAlignment a=tm_align(&reference,&target);
    TrackingPose mapped=reference;
    tm_apply_alignment(&a,&mapped);
    for (int i=0;i<3;++i) near(mapped.p[i],target.p[i],1e-12);
    near(tm_angle(mapped.q,target.q),0,1e-7);
    TrackingPose hand=reference;
    hand.p[0]+=.5;
    tm_apply_alignment(&a,&hand);
    near(tm_distance(hand.p,target.p),.5,1e-12);
    near(hand.p[2],target.p[2]-.5,1e-12);
    puts("PASS Z-up world conversion and rigid HMD/controller alignment");
}
static void test_injection(void) {
    g_original_controller=original_controller;
    memset(&fixture,0xa5,sizeof(fixture));
    uint64_t ts=123456789000ull;
    memcpy(fixture.bytes+0x38,&ts,8);
    g_test_mode=0;
    ControllerState unchanged=hooked_controller_state(0,0);
    assert(!memcmp(&unchanged,&fixture,sizeof(fixture)));
    g_test_mode=13;
    unchanged=hooked_controller_state(0,0);
    assert(!memcmp(&unchanged,&fixture,sizeof(fixture))); /* no ownership yet */
    TrackingPose p=sample(0,1);
    p.p[1]=2;p.p[2]=3;p.published_ns=boot_ns();
    p.velocity[0]=1;p.velocity[1]=2;p.velocity[2]=3;
    p.gyro[0]=4;p.gyro[1]=5;p.gyro[2]=6;
    g_filters[1].pose=p;
    ControllerState out=hooked_controller_state(0,0);
    near(state_float(out,0x10),1,1e-6);
    near(state_float(out,0x14),3,1e-6);
    near(state_float(out,0x18),-2,1e-6);
    near(state_float(out,0x1c),0,1e-6);
    near(state_float(out,0x28),4,1e-6);
    near(state_float(out,0x2c),5,1e-6);
    near(state_float(out,0x90),1,1e-6);
    near(state_float(out,0x94),3,1e-6);
    near(state_float(out,0x98),-2,1e-6);
    assert(out.bytes[0x88]==2 && out.bytes[0x8c]==1);
    uint64_t first;memcpy(&first,out.bytes+0x38,8);
    memset(fixture.bytes+0x38,0,8);
    usleep(1000);
    out=hooked_controller_state(0,0);
    uint64_t second;memcpy(&second,out.bytes+0x38,8);
    assert(second>first); /* stock timestamp no longer required */
    g_filters[1].pose.published_ns=boot_ns()-200000000ull;
    out=hooked_controller_state(0,0);
    assert(out.bytes[0x88]==0 && out.bytes[0x8c]==0);
    near(state_float(out,0x90),0,1e-12);
    /* Stale tracking never reintroduces stock fields after Index ownership. */
    near(state_float(out,0x10),0,1e-12);
    g_original_head=original_head;
    head_fixture=(HeadPoseState){.qw=1,.px=2,.py=3,.pz=4,.status=1,.pose_timestamp_ns=ts};
    g_test_mode=14;
    HeadPoseState h=observe_head_pose(10);
    assert(!memcmp(&h,&head_fixture,sizeof(h)));
    assert(g_observed_head.valid);
    pthread_mutex_lock(&g_pose_lock);
    h=observe_head_pose(10); /* trylock must not block rendering */
    pthread_mutex_unlock(&g_pose_lock);
    assert(!memcmp(&h,&head_fixture,sizeof(h)));
    puts("PASS state field layout, stock isolation, timestamp independence, dropout, original HMD passthrough and nonblocking observer");
}
int main(void) {
    test_filter();test_spaces();test_injection();
    puts("All native tracking tests passed.");
    return 0;
}
