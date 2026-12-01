#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>

#define PIMAX_LAYER_TESTING
#include "../../src/OpenXrLayer/openxr_layer.cpp"

namespace {

XrInstance instance_handle = reinterpret_cast<XrInstance>(0x1000);
XrActionSet action_set_handle = reinterpret_cast<XrActionSet>(0x1800);
XrAction action_handle = reinterpret_cast<XrAction>(0x1900);
XrSession session_handle = reinterpret_cast<XrSession>(0x2000);
XrSpace action_space_handle = reinterpret_cast<XrSpace>(0x3000);
XrSpace reference_space_handle = reinterpret_cast<XrSpace>(0x4000);
XrSpace view_space_handle = reinterpret_cast<XrSpace>(0x4500);
bool valid_location = true;
int locate_calls{};
int locate_view_calls{};
bool emit_origin_change{};

XrResult XRAPI_CALL stub_destroy_instance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL stub_poll_event(XrInstance, XrEventDataBuffer* buffer) {
    if (!emit_origin_change) return XR_EVENT_UNAVAILABLE;
    emit_origin_change = false;
    XrEventDataReferenceSpaceChangePending event{XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
    event.session = session_handle;
    event.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    event.changeTime = 100;
    std::memcpy(buffer, &event, sizeof(event));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_create_action_set(
        XrInstance, const XrActionSetCreateInfo*, XrActionSet* action_set) {
    *action_set = action_set_handle;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_destroy_action_set(XrActionSet) { return XR_SUCCESS; }
XrResult XRAPI_CALL stub_create_action(
        XrActionSet, const XrActionCreateInfo*, XrAction* action) {
    *action = action_handle;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_destroy_action(XrAction) { return XR_SUCCESS; }
XrResult XRAPI_CALL stub_create_session(XrInstance, const XrSessionCreateInfo*, XrSession* session) {
    *session = session_handle;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_destroy_session(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL stub_create_reference_space(
        XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
    *space = info && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW
        ? view_space_handle : reference_space_handle;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_create_action_space(
        XrSession, const XrActionSpaceCreateInfo*, XrSpace* space) {
    *space = action_space_handle;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL stub_destroy_space(XrSpace) { return XR_SUCCESS; }
XrResult XRAPI_CALL stub_locate_space(XrSpace, XrSpace, XrTime, XrSpaceLocation* location) {
    ++locate_calls;
    location->locationFlags = valid_location
        ? XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
          XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT : 0;
    location->pose.orientation = {0, 0, 0, 1};
    location->pose.position = {1, 2, 3};
    return XR_SUCCESS;
}

XrResult XRAPI_CALL stub_locate_views(
        XrSession, const XrViewLocateInfo*, XrViewState* state,
        uint32_t capacity, uint32_t* count, XrView* views) {
    ++locate_view_calls;
    *count = 2;
    state->viewStateFlags = XR_VIEW_STATE_POSITION_VALID_BIT |
        XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_TRACKED_BIT |
        XR_VIEW_STATE_ORIENTATION_TRACKED_BIT;
    if (capacity >= 2 && views) {
        constexpr float half_angle = 0.13052619f;  // sin(15 / 2 degrees)
        constexpr float cosine = 0.99144486f;
        views[0] = {XR_TYPE_VIEW};
        views[0].pose.position = {-0.03f, 1.6f, 0.2f};
        views[0].pose.orientation = {0, half_angle, 0, cosine};
        views[1] = {XR_TYPE_VIEW};
        views[1].pose.position = {0.03f, 1.6f, 0.2f};
        views[1].pose.orientation = {0, -half_angle, 0, cosine};
    }
    return XR_SUCCESS;
}

XrResult XRAPI_CALL stub_get_action_state_pose(
        XrSession, const XrActionStateGetInfo*, XrActionStatePose* state) {
    state->isActive = XR_FALSE;
    return XR_SUCCESS;
}

XrResult XRAPI_CALL stub_path_to_string(
        XrInstance, XrPath path, uint32_t capacity, uint32_t* count, char* buffer) {
    const char* value = path == static_cast<XrPath>(1) ? "/user/hand/left" : "/user/hand/right";
    const auto required = static_cast<uint32_t>(std::strlen(value) + 1);
    *count = required;
    if (capacity == 0) return XR_SUCCESS;
    if (capacity < required) return XR_ERROR_SIZE_INSUFFICIENT;
    strcpy_s(buffer, capacity, value);
    return XR_SUCCESS;
}

XrResult XRAPI_CALL stub_get_instance_proc_addr(
        XrInstance, const char* name, PFN_xrVoidFunction* function) {
#define STUB(openxr_name, stub_name) if (std::strcmp(name, #openxr_name) == 0) { \
    *function = reinterpret_cast<PFN_xrVoidFunction>(stub_##stub_name); return XR_SUCCESS; }
    STUB(xrDestroyInstance, destroy_instance)
    STUB(xrPollEvent, poll_event)
    STUB(xrCreateActionSet, create_action_set)
    STUB(xrDestroyActionSet, destroy_action_set)
    STUB(xrCreateAction, create_action)
    STUB(xrDestroyAction, destroy_action)
    STUB(xrCreateSession, create_session)
    STUB(xrDestroySession, destroy_session)
    STUB(xrCreateReferenceSpace, create_reference_space)
    STUB(xrCreateActionSpace, create_action_space)
    STUB(xrDestroySpace, destroy_space)
    STUB(xrLocateSpace, locate_space)
    STUB(xrLocateViews, locate_views)
    STUB(xrGetActionStatePose, get_action_state_pose)
    STUB(xrPathToString, path_to_string)
#undef STUB
    *function = nullptr;
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XrResult XRAPI_CALL stub_create_layer_instance(
        const XrInstanceCreateInfo*, const XrApiLayerCreateInfo* info, XrInstance* instance) {
    assert(info->nextInfo == nullptr);
    *instance = instance_handle;
    return XR_SUCCESS;
}

void expect_near(float actual, float expected) { assert(std::abs(actual - expected) < 1e-6f); }

}  // namespace

int main() {
    using pimax_lighthouse_layer::reset_for_tests;
    assert(pimax_lighthouse_layer::infer_hand_from_action_name(
        "left-controller-grip-pose") == pimax_lighthouse_layer::HandRole::Left);
    assert(pimax_lighthouse_layer::infer_hand_from_action_name(
        "right-controller-aim-pose") == pimax_lighthouse_layer::HandRole::Right);
    assert(pimax_lighthouse_layer::infer_hand_from_action_name(
        "openxreyetrackeraction") == pimax_lighthouse_layer::HandRole::None);
    pimax_lighthouse_layer::BridgeSnapshot snapshot{};
    snapshot.magic = pimax_lighthouse_layer::kBridgeMagic;
    snapshot.version = pimax_lighthouse_layer::kBridgeVersion;
    snapshot.size = sizeof(snapshot);
    snapshot.flags = pimax_lighthouse_layer::kSnapshotEnabled | pimax_lighthouse_layer::kStreamConnected;
    snapshot.qpc_frequency = 10'000;
    snapshot.left.flags = pimax_lighthouse_layer::kPoseValid;
    snapshot.left.pc_qpc = 20'000;
    snapshot.left.x = 1.0;
    snapshot.left.qw = 1.0;
    snapshot.headset.flags = pimax_lighthouse_layer::kPoseValid;
    snapshot.headset.pc_qpc = 20'000;
    snapshot.headset.qw = 1.0;
    assert(pimax_lighthouse_layer::valid_snapshot_header(snapshot));
    assert(pimax_lighthouse_layer::pose_is_fresh(snapshot, snapshot.left, 22'500));
    assert(!pimax_lighthouse_layer::pose_is_fresh(snapshot, snapshot.left, 22'501));
    snapshot.flags = pimax_lighthouse_layer::kSnapshotEnabled;
    assert(!pimax_lighthouse_layer::pose_is_fresh(snapshot, snapshot.left, 20'001));
    pimax_lighthouse_layer::LayerControlBlock control{};
    control.magic = pimax_lighthouse_layer::kControlMagic;
    control.version = pimax_lighthouse_layer::kControlVersion;
    control.size = sizeof(control);
    control.mode = pimax_lighthouse_layer::ControlMode::Offset;
    control.expires_qpc = 30'000;
    control.qpc_frequency = 10'000;
    assert(pimax_lighthouse_layer::valid_control(
        control, 20'000, pimax_lighthouse_layer::ControlMode::Offset));
    assert(!pimax_lighthouse_layer::valid_control(
        control, 30'001, pimax_lighthouse_layer::ControlMode::Offset));
    assert(!pimax_lighthouse_layer::valid_control(
        control, 20'000, pimax_lighthouse_layer::ControlMode::Bridge));
    bool environment_enabled{};
    _putenv_s(pimax_lighthouse_layer::kUseBridgeEnvironment, "");
    assert(!pimax_lighthouse_layer::bridge_environment_override(environment_enabled));
    _putenv_s(pimax_lighthouse_layer::kUseBridgeEnvironment, "0");
    assert(pimax_lighthouse_layer::bridge_environment_override(environment_enabled));
    assert(!environment_enabled);
    _putenv_s(pimax_lighthouse_layer::kUseBridgeEnvironment, "1");
    assert(pimax_lighthouse_layer::bridge_environment_override(environment_enabled));
    assert(environment_enabled);
    _putenv_s(pimax_lighthouse_layer::kUseBridgeEnvironment, "");
    snapshot.flags = pimax_lighthouse_layer::kSnapshotEnabled | pimax_lighthouse_layer::kStreamConnected;
    pimax_lighthouse_layer::SpaceRecord left_record{
        instance_handle, session_handle, true, pimax_lighthouse_layer::HandRole::Left};
    constexpr double half_sqrt_two = 0.7071067811865475244;
    snapshot.headset.qw = snapshot.headset.qx = half_sqrt_two;
    snapshot.left.qw = snapshot.left.qx = half_sqrt_two;
    pimax_lighthouse_layer::RigidPose alignment{};
    XrSpaceVelocity bridge_velocity{XR_TYPE_SPACE_VELOCITY};
    bridge_velocity.velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT |
        XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
    bridge_velocity.linearVelocity = {4, 5, 6};
    XrSpaceLocation bridge_location{XR_TYPE_SPACE_LOCATION, &bridge_velocity};
    assert(pimax_lighthouse_layer::apply_bridge_snapshot(
        snapshot, left_record, 20'001, alignment, bridge_location));
    expect_near(bridge_location.pose.position.x, 1.0f);
    expect_near(bridge_location.pose.position.y, 0.0f);
    expect_near(bridge_location.pose.position.z, 0.0f);
    expect_near(bridge_location.pose.orientation.w, 1.0f);
    assert(bridge_velocity.velocityFlags == 0);
    expect_near(bridge_velocity.linearVelocity.x, 0.0f);
    left_record.offset.position.x = 0.25f;
    assert(pimax_lighthouse_layer::apply_bridge_snapshot(
        snapshot, left_record, 20'001, alignment, bridge_location));
    expect_near(bridge_location.pose.position.x, 1.25f);
    snapshot.room.center[0] = 0.5;
    snapshot.room.floor_offset = 0.2;
    snapshot.room.forward[0] = 1.0;
    snapshot.room.forward[2] = 0.0;
    assert(pimax_lighthouse_layer::apply_bridge_snapshot(
        snapshot, left_record, 20'001, alignment, bridge_location));
    expect_near(bridge_location.pose.position.x, 0.0f);
    expect_near(bridge_location.pose.position.y, 0.2f);
    expect_near(bridge_location.pose.position.z, -0.75f);
    snapshot.room = {};
    left_record.offset.position.x = 0.0f;

    pimax_lighthouse_layer::AlignmentRecord calibration{};
    pimax_lighthouse_layer::NativeViewSample sample{reference_space_handle, 1'000'000'000,
        {{0, 0, 0, 1}, {0, 0, 0}}, 20'000, true};
    snapshot.stream_epoch = 1;
    snapshot.headset.android_monotonic_nanos = 1'000'000'000;
    assert(!pimax_lighthouse_layer::update_alignment(calibration, snapshot, sample,
        reference_space_handle, sample.display_time + 40'000'000, 0, sample.pc_qpc));
    assert(calibration.first_view_qpc == 0);
    for (int i = 0; i <= 3; ++i) {
        sample.pc_qpc = 20'000 + i * 500;
        sample.display_time = 1'000'000'000 + i * 50'000'000;
        snapshot.headset.pc_qpc = sample.pc_qpc;
        snapshot.headset.android_monotonic_nanos = sample.display_time;
        assert(pimax_lighthouse_layer::update_alignment(calibration, snapshot, sample,
            reference_space_handle, sample.display_time, 0, sample.pc_qpc) == (i == 3));
    }
    sample.pose.position.x = 0.1f;
    assert(pimax_lighthouse_layer::update_alignment(calibration, snapshot, sample,
        reference_space_handle, sample.display_time, 0, sample.pc_qpc));
    assert(pimax_lighthouse_layer::apply_bridge_snapshot(
        snapshot, left_record, sample.pc_qpc, calibration.base_from_lighthouse, bridge_location));
    expect_near(bridge_location.pose.position.x, 1.0f);
    snapshot.stream_epoch++;
    assert(!pimax_lighthouse_layer::update_alignment(calibration, snapshot, sample,
        reference_space_handle, sample.display_time, 0, sample.pc_qpc));
    assert(!calibration.ready);
    snapshot.headset.pc_qpc = 20'000;
    pimax_lighthouse_layer::ActionRecord left_pose_record{
        instance_handle, action_set_handle, XR_ACTION_TYPE_POSE_INPUT,
        pimax_lighthouse_layer::HandRole::Left, "left-controller-grip-pose", "Left grip"};
    XrActionStatePose pose_state{XR_TYPE_ACTION_STATE_POSE};
    assert(pimax_lighthouse_layer::activate_bridge_pose_action(
        snapshot, left_pose_record, 20'001, pose_state));
    assert(pose_state.isActive == XR_TRUE);
    left_pose_record.hand = pimax_lighthouse_layer::HandRole::Right;
    pose_state.isActive = XR_FALSE;
    assert(!pimax_lighthouse_layer::activate_bridge_pose_action(
        snapshot, left_pose_record, 20'001, pose_state));
    assert(pose_state.isActive == XR_FALSE);
    XrView canted_views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    canted_views[0].pose.position = {-0.03f, 1.6f, 0.2f};
    canted_views[0].pose.orientation = {0, 0.13052619f, 0, 0.99144486f};
    canted_views[1].pose.position = {0.03f, 1.6f, 0.2f};
    canted_views[1].pose.orientation = {0, -0.13052619f, 0, 0.99144486f};
    XrPosef midpoint{};
    assert(pimax_lighthouse_layer::midpoint_view_pose(canted_views, 2, midpoint));
    expect_near(midpoint.position.x, 0.0f);
    expect_near(midpoint.position.y, 1.6f);
    expect_near(midpoint.position.z, 0.2f);
    expect_near(midpoint.orientation.x, 0.0f);
    expect_near(midpoint.orientation.y, 0.0f);
    expect_near(midpoint.orientation.z, 0.0f);
    expect_near(midpoint.orientation.w, 1.0f);

    reset_for_tests();
    XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO,
        XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo), 1, 1,
        XR_MAKE_VERSION(1, 0, 0), XR_CURRENT_API_VERSION};
    XrNegotiateApiLayerRequest request{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST,
        XR_API_LAYER_INFO_STRUCT_VERSION, sizeof(XrNegotiateApiLayerRequest)};
    assert(xrNegotiateLoaderApiLayerInterface(&loader,
        pimax_lighthouse_layer::kLayerName, &request) == XR_SUCCESS);
    assert(request.getInstanceProcAddr && request.createApiLayerInstance);

    XrApiLayerNextInfo next{XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO,
        XR_API_LAYER_NEXT_INFO_STRUCT_VERSION, sizeof(XrApiLayerNextInfo)};
    strcpy_s(next.layerName, "stub");
    next.nextGetInstanceProcAddr = stub_get_instance_proc_addr;
    next.nextCreateApiLayerInstance = stub_create_layer_instance;
    XrApiLayerCreateInfo layer{XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO,
        XR_API_LAYER_CREATE_INFO_STRUCT_VERSION, sizeof(XrApiLayerCreateInfo)};
    layer.nextInfo = &next;
    XrInstanceCreateInfo instance_info{XR_TYPE_INSTANCE_CREATE_INFO};
    XrInstance instance{};
    assert(request.createApiLayerInstance(&instance_info, &layer, &instance) == XR_SUCCESS);

    PFN_xrVoidFunction raw{};
    assert(request.getInstanceProcAddr(instance, "xrCreateActionSet", &raw) == XR_SUCCESS);
    auto create_action_set = reinterpret_cast<PFN_xrCreateActionSet>(raw);
    XrActionSetCreateInfo action_set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy_s(action_set_info.actionSetName, "hands");
    strcpy_s(action_set_info.localizedActionSetName, "Hands");
    XrActionSet action_set{};
    assert(create_action_set(instance, &action_set_info, &action_set) == XR_SUCCESS);

    assert(request.getInstanceProcAddr(instance, "xrCreateAction", &raw) == XR_SUCCESS);
    auto create_action = reinterpret_cast<PFN_xrCreateAction>(raw);
    const XrPath left_path = static_cast<XrPath>(1);
    XrActionCreateInfo pose_action_info{XR_TYPE_ACTION_CREATE_INFO};
    strcpy_s(pose_action_info.actionName, "left_pose");
    strcpy_s(pose_action_info.localizedActionName, "Left pose");
    pose_action_info.actionType = XR_ACTION_TYPE_POSE_INPUT;
    pose_action_info.countSubactionPaths = 1;
    pose_action_info.subactionPaths = &left_path;
    XrAction pose_action{};
    assert(create_action(action_set, &pose_action_info, &pose_action) == XR_SUCCESS);

    assert(request.getInstanceProcAddr(instance, "xrCreateSession", &raw) == XR_SUCCESS);
    auto create_session = reinterpret_cast<PFN_xrCreateSession>(raw);
    XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO};
    XrSession session{};
    assert(create_session(instance, &session_info, &session) == XR_SUCCESS);

    XrReferenceSpaceCreateInfo reference_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    reference_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    reference_info.poseInReferenceSpace.orientation.w = 1;
    XrSpace reference{};
    assert(xrCreateReferenceSpace(session, &reference_info, &reference) == XR_SUCCESS);
    XrReferenceSpaceCreateInfo view_reference_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    view_reference_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    view_reference_info.poseInReferenceSpace.orientation.w = 1;
    XrSpace view_reference{};
    assert(xrCreateReferenceSpace(session, &view_reference_info, &view_reference) == XR_SUCCESS);
    XrSpaceLocation native_view_location{XR_TYPE_SPACE_LOCATION};
    assert(xrLocateSpace(view_reference, reference, 1, &native_view_location) == XR_SUCCESS);
    pimax_lighthouse_layer::SessionRecord reference_cached_session{};
    pimax_lighthouse_layer::Dispatch reference_cached_dispatch{};
    assert(pimax_lighthouse_layer::lookup_session(
        session, reference_cached_session, reference_cached_dispatch));
    assert(reference_cached_session.native_view.valid);
    assert(reference_cached_session.native_view.base_space == reference);
    expect_near(reference_cached_session.native_view.pose.position.x, 1.0f);
    expect_near(reference_cached_session.native_view.pose.position.y, 2.0f);
    expect_near(reference_cached_session.native_view.pose.position.z, 3.0f);
    XrActionSpaceCreateInfo action_info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    action_info.action = pose_action;
    action_info.subactionPath = XR_NULL_PATH;  // Hand is recovered from the action's sole subaction path.
    action_info.poseInActionSpace.orientation.w = 1;
    action_info.poseInActionSpace.position.x = 0.25f;
    XrSpace action{};
    assert(xrCreateActionSpace(session, &action_info, &action) == XR_SUCCESS);
    pimax_lighthouse_layer::SpaceRecord action_space_record{};
    assert(pimax_lighthouse_layer::lookup_space(action, action_space_record, reference_cached_dispatch));
    expect_near(action_space_record.offset.position.x, 0.25f);

    XrViewLocateInfo view_info{XR_TYPE_VIEW_LOCATE_INFO};
    view_info.displayTime = 10;
    view_info.space = reference;
    XrViewState view_state{XR_TYPE_VIEW_STATE};
    uint32_t view_count{};
    XrView located_views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    assert(xrLocateViews(session, &view_info, &view_state, 2, &view_count, located_views) == XR_SUCCESS);
    assert(view_count == 2);
    pimax_lighthouse_layer::SessionRecord cached_session{};
    pimax_lighthouse_layer::Dispatch cached_dispatch{};
    assert(pimax_lighthouse_layer::lookup_session(session, cached_session, cached_dispatch));
    assert(cached_session.native_view.valid);
    assert(cached_session.native_view.base_space == reference);
    expect_near(cached_session.native_view.pose.position.x, 0.0f);
    expect_near(cached_session.native_view.pose.position.y, 1.6f);
    expect_near(cached_session.native_view.pose.orientation.w, 1.0f);
    pimax_lighthouse_layer::g_alignments[reference].ready = true;
    emit_origin_change = true;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    assert(xrPollEvent(instance, &event) == XR_SUCCESS);
    assert(pimax_lighthouse_layer::lookup_session(session, cached_session, cached_dispatch));
    assert(!cached_session.native_view.valid && cached_session.alignment_valid_from == 100);
    assert(!pimax_lighthouse_layer::g_alignments.contains(reference));

    _putenv_s(pimax_lighthouse_layer::kOffsetEnvironment, "25");
    _putenv_s(pimax_lighthouse_layer::kUseBridgeEnvironment, "");
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    assert(xrLocateSpace(action, reference, 1, &location) == XR_SUCCESS);
    expect_near(location.pose.position.x, 1); expect_near(location.pose.position.y, 2.25f);
    expect_near(location.pose.position.z, 3);
    assert(location.pose.orientation.w == 1);
    assert(xrLocateSpace(action, reference, 2, &location) == XR_SUCCESS);
    expect_near(location.pose.position.y, 2.25f);  // Native output is offset once per call, never accumulated.
    assert(xrLocateSpace(reference, reference, 3, &location) == XR_SUCCESS);
    expect_near(location.pose.position.y, 2);  // Reference/view spaces are never changed.
    valid_location = false;
    assert(xrLocateSpace(action, reference, 4, &location) == XR_SUCCESS);
    expect_near(location.pose.position.y, 2);  // Invalid native positions remain untouched.
    valid_location = true;
    _putenv_s(pimax_lighthouse_layer::kOffsetEnvironment, "invalid");
    assert(xrLocateSpace(action, reference, 5, &location) == XR_SUCCESS);
    expect_near(location.pose.position.y, 2);
    _putenv_s(pimax_lighthouse_layer::kOffsetEnvironment, "");

    assert(xrDestroySpace(action) == XR_SUCCESS);
    assert(xrDestroySpace(view_reference) == XR_SUCCESS);
    assert(xrDestroySpace(reference) == XR_SUCCESS);
    assert(xrDestroySession(session) == XR_SUCCESS);
    assert(xrDestroyAction(pose_action) == XR_SUCCESS);

    const XrPath hands[] = {1, 2};
    pose_action_info.countSubactionPaths = 2;
    pose_action_info.subactionPaths = hands;
    assert(create_action(action_set, &pose_action_info, &pose_action) == XR_SUCCESS);
    pimax_lighthouse_layer::ActionRecord two_hand_action{};
    assert(pimax_lighthouse_layer::lookup_action(pose_action, instance, two_hand_action));
    assert(two_hand_action.hand_for(XR_NULL_PATH) == pimax_lighthouse_layer::HandRole::None);
    assert(two_hand_action.hand_for(hands[1]) == pimax_lighthouse_layer::HandRole::Right);
    two_hand_action.hand = two_hand_action.hand_for(hands[0]);
    pose_state.isActive = XR_FALSE;
    assert(pimax_lighthouse_layer::activate_bridge_pose_action(
        snapshot, two_hand_action, 20'001, pose_state));
    assert(pose_state.isActive == XR_TRUE);
    assert(xrDestroyAction(pose_action) == XR_SUCCESS);
    assert(xrDestroyActionSet(action_set) == XR_SUCCESS);
    assert(xrDestroyInstance(instance) == XR_SUCCESS);
    assert(locate_calls == 6);
    assert(locate_view_calls == 1);
    std::cout << "PASS negotiation, dispatch chaining, explicit action-space offset, passthrough and cleanup\n";
    return 0;
}
