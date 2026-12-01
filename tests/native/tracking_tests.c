#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
static void test_position_only(void) {
    memset(&fixture,0x5a,sizeof(fixture));
    const float q[4]={0,0,0,1};
    uint64_t ts=123456789000ull;
    int32_t connection=2;
    memcpy(fixture.bytes,q,sizeof(q));
    memcpy(fixture.bytes+0x38,&ts,8);
    memcpy(fixture.bytes+0x88,&connection,4);
    fixture.bytes[0x8c]=1;
    g_test_mode=15;
    g_test_deadline_ns=boot_ns()+30000000000ull;
    g_alignment=(TrackingAlignment){.q={1,0,0,0},.t={.5,1,2},.valid=1};
    g_filters[1].pose=sample(0,1);
    g_filters[1].pose.p[1]=2;
    g_filters[1].pose.p[2]=3;
    g_filters[1].pose.published_ns=boot_ns();
    ControllerState out=hooked_controller_state(0,0), expected=fixture;
    near(state_float(out,0x10),1.5,1e-6);
    near(state_float(out,0x14),4,1e-6);
    near(state_float(out,0x18),0,1e-6);
    memcpy(expected.bytes+0x10,out.bytes+0x10,12);
    assert(!memcmp(&out,&expected,sizeof(out)));
    /* All non-position bytes, including input and prediction/timing fields,
       are preserved, even when their values are unknown to this experiment. */
    pthread_mutex_lock(&g_pose_lock);
    out=hooked_controller_state(0,0);
    pthread_mutex_unlock(&g_pose_lock);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    out=hooked_controller_state(-1,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    g_alignment.valid=0;
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    g_alignment.valid=1;
    g_filters[1].pose.published_ns=boot_ns()-200000000ull;
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    g_filters[1].pose.published_ns=boot_ns();
    memset(fixture.bytes+0x38,0,8);
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    memcpy(fixture.bytes+0x38,&ts,8);
    fixture.bytes[0x8c]=0;
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    fixture.bytes[0x8c]=1;
    connection=0;memcpy(fixture.bytes+0x88,&connection,4);
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    connection=2;memcpy(fixture.bytes+0x88,&connection,4);
    g_test_deadline_ns=boot_ns()-1;
    out=hooked_controller_state(0,0);
    assert(!memcmp(&out,&fixture,sizeof(out)));
    assert(current_test_mode()==0);
    g_test_deadline_ns=boot_ns()+30000000000ull;
    head_fixture.pose_timestamp_ns++;
    HeadPoseState h=observe_head_pose(10);
    assert(!memcmp(&h,&head_fixture,sizeof(h)));
    puts("PASS position-only byte boundary, no blocking, missing/stale state, lease expiry and HMD passthrough");
}
static void test_native_offset(void) {
    memset(&fixture,0x5a,sizeof(fixture));
    const float q[4]={0,0,0,1}, position[3]={1,1.3f,-.9f};
    uint64_t ts=123456789000ull;
    int32_t connection=2;
    memcpy(fixture.bytes,q,sizeof(q));
    memcpy(fixture.bytes+0x10,position,sizeof(position));
    memcpy(fixture.bytes+0x38,&ts,8);
    memcpy(fixture.bytes+0x88,&connection,4);
    fixture.bytes[0x8c]=1;
    g_test_mode=16;
    g_test_deadline_ns=boot_ns()+30000000000ull;
    memset(g_filters,0,sizeof(g_filters));
    memset(&g_alignment,0,sizeof(g_alignment));
    g_room=(RoomTransform){.center_x=100,.floor_offset=100,.enabled=1};
    ControllerState expected=fixture;
    float y=position[1]+.25f;
    memcpy(expected.bytes+0x14,&y,4);
    pthread_mutex_lock(&g_pose_lock);
    for (int handle=0;handle<2;++handle) {
        ControllerState out=hooked_controller_state(handle,17);
        assert(!memcmp(&out,&expected,sizeof(out)));
        out=hooked_controller_state(handle,17);
        assert(!memcmp(&out,&expected,sizeof(out))); /* not cumulative */
    }
    pthread_mutex_unlock(&g_pose_lock);
    for (int handle=-1;handle<=2;handle+=3) {
        ControllerState out=hooked_controller_state(handle,0);
        assert(!memcmp(&out,&fixture,sizeof(out)));
    }
    ControllerState valid=fixture;
    for (int invalid=0;invalid<6;++invalid) {
        fixture=valid;
        if (invalid==0) memset(fixture.bytes+0x38,0,8);
        if (invalid==1) fixture.bytes[0x8c]=0;
        if (invalid==2) memset(fixture.bytes+0x88,0,4);
        if (invalid==3) memset(fixture.bytes,0,16);
        if (invalid>=4) {
            float bad=invalid==4?NAN:INFINITY;
            memcpy(fixture.bytes+0x14,&bad,4);
        }
        ControllerState out=hooked_controller_state(0,0);
        assert(!memcmp(&out,&fixture,sizeof(out)));
    }
    fixture=valid;
    HeadPoseState head=observe_head_pose(10);
    assert(!memcmp(&head,&head_fixture,sizeof(head)));
    g_test_deadline_ns=boot_ns()-1;
    ControllerState expired=hooked_controller_state(0,0);
    assert(current_test_mode()==0 && !memcmp(&expired,&fixture,sizeof(expired)));
    g_room=(RoomTransform){0};
    puts("PASS native offset exactly +25cm Y only, both handles, no accumulation, no Lighthouse/room/lock dependency, invalid-state rejection, HMD passthrough and expiry");
}
static void test_handle_restore(void) {
    int left=7,right=9;
    g_left_handle=&left;g_right_handle=&right;
    g_stock_left=0;g_stock_right=1;
    g_test_mode=0;
    update_controller_handles();
    assert(left==7 && right==9); /* never pin native handles in passthrough */
    set_controller_handle(1,1);
    set_controller_handle(2,1);
    assert(left==0 && right==1);
    update_controller_handles();
    assert(left==7 && right==9);
    left=5;right=6;
    update_controller_handles();
    assert(left==5 && right==6); /* restore once, then relinquish ownership */
    g_test_mode=16;
    g_test_deadline_ns=boot_ns()+30000000000ull;
    update_controller_handles();
    assert(left==5 && right==6); /* native-offset mode never forces handles */
    g_left_handle=g_right_handle=NULL;
    puts("PASS native handle passthrough and one-time restoration");
}
int main(void) {
    test_filter();test_spaces();test_injection();test_position_only();test_native_offset();test_handle_restore();
    puts("All native tracking tests passed.");
    return 0;
}
