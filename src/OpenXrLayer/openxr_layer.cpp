#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "bridge_snapshot.h"
#include "layer_control.h"
#include "pose_math.h"

namespace pimax_lighthouse_layer {

constexpr char kLayerName[] = "XR_APILAYER_PIMAX_lighthouse_bridge";
constexpr char kOffsetEnvironment[] = "PIMAX_LIGHTHOUSE_OPENXR_TEST_OFFSET_Y_CM";
constexpr char kUseBridgeEnvironment[] = "PIMAX_LIGHTHOUSE_OPENXR_USE_BRIDGE";
constexpr char kLogPathEnvironment[] = "PIMAX_LIGHTHOUSE_OPENXR_LOG_PATH";

enum class HandRole : uint32_t { None = 0, Left = 1, Right = 2 };

struct Dispatch {
    PFN_xrGetInstanceProcAddr get_instance_proc_addr{};
    PFN_xrDestroyInstance destroy_instance{};
    PFN_xrPollEvent poll_event{};
    PFN_xrCreateActionSet create_action_set{};
    PFN_xrDestroyActionSet destroy_action_set{};
    PFN_xrCreateAction create_action{};
    PFN_xrDestroyAction destroy_action{};
    PFN_xrCreateSession create_session{};
    PFN_xrDestroySession destroy_session{};
    PFN_xrCreateReferenceSpace create_reference_space{};
    PFN_xrCreateActionSpace create_action_space{};
    PFN_xrDestroySpace destroy_space{};
    PFN_xrLocateSpace locate_space{};
    PFN_xrLocateViews locate_views{};
    PFN_xrGetActionStatePose get_action_state_pose{};
    PFN_xrPathToString path_to_string{};
};

struct NativeViewSample {
    XrSpace base_space{XR_NULL_HANDLE};
    XrTime display_time{};
    XrPosef pose{{0, 0, 0, 1}, {0, 0, 0}};
    int64_t pc_qpc{};
    bool valid{};
};

struct SessionRecord {
    XrInstance instance{XR_NULL_HANDLE};
    NativeViewSample native_view{};
    XrTime alignment_valid_from{};
};

struct SpaceRecord {
    XrInstance instance{XR_NULL_HANDLE};
    XrSession session{XR_NULL_HANDLE};
    bool action_space{};
    HandRole hand{HandRole::None};
    XrReferenceSpaceType reference_type{XR_REFERENCE_SPACE_TYPE_MAX_ENUM};
    XrPosef offset{{0, 0, 0, 1}, {0, 0, 0}};
};

struct ActionRecord {
    XrInstance instance{XR_NULL_HANDLE};
    XrActionSet action_set{XR_NULL_HANDLE};
    XrActionType type{XR_ACTION_TYPE_BOOLEAN_INPUT};
    HandRole hand{HandRole::None};
    std::string name;
    std::string localized_name;
    XrPath left_path{XR_NULL_PATH};
    XrPath right_path{XR_NULL_PATH};
    uint32_t subaction_count{};

    HandRole hand_for(XrPath path) const {
        if (path == XR_NULL_PATH) return hand;
        if (path == left_path) return HandRole::Left;
        if (path == right_path) return HandRole::Right;
        return HandRole::None;
    }
};

struct AlignmentRecord {
    int64_t stream_epoch{};
    int64_t first_view_qpc{};
    int64_t last_view_qpc{};
    int64_t last_lighthouse_nanos{};
    RigidPose first_native{};
    RigidPose first_lighthouse{};
    RigidPose base_from_lighthouse{};
    bool ready{};
};

std::mutex g_mutex;
std::mutex g_log_mutex;
std::unordered_map<XrInstance, Dispatch> g_instances;
std::unordered_map<XrActionSet, XrInstance> g_action_sets;
std::unordered_map<XrAction, ActionRecord> g_actions;
std::unordered_map<XrSession, SessionRecord> g_sessions;
std::unordered_map<XrSpace, SpaceRecord> g_spaces;
std::unordered_map<XrSpace, AlignmentRecord> g_alignments;
BridgeSnapshotReader g_snapshot_reader;
LayerControlReader g_control_reader;
std::atomic<uint32_t> g_offset_applications{};
std::atomic<uint32_t> g_bridge_applications{};
std::atomic<uint32_t> g_action_locate_calls{};
std::atomic<uint32_t> g_bridge_failure_mask{};
std::atomic<uint32_t> g_native_view_samples{};
std::atomic<uint32_t> g_pose_activations{};

template <typename T>
bool load(PFN_xrGetInstanceProcAddr get, XrInstance instance, const char* name, T& out) {
    PFN_xrVoidFunction function{};
    if (XR_FAILED(get(instance, name, &function)) || !function) return false;
    out = reinterpret_cast<T>(function);
    return true;
}

bool lookup_instance(XrInstance instance, Dispatch& dispatch) {
    std::lock_guard lock(g_mutex);
    auto found = g_instances.find(instance);
    if (found == g_instances.end()) return false;
    dispatch = found->second;
    return true;
}

bool lookup_session(XrSession session, SessionRecord& record, Dispatch& dispatch) {
    std::lock_guard lock(g_mutex);
    auto session_found = g_sessions.find(session);
    if (session_found == g_sessions.end()) return false;
    auto instance_found = g_instances.find(session_found->second.instance);
    if (instance_found == g_instances.end()) return false;
    record = session_found->second;
    dispatch = instance_found->second;
    return true;
}

bool lookup_action_set(XrActionSet action_set, XrInstance& instance, Dispatch& dispatch) {
    std::lock_guard lock(g_mutex);
    const auto set_found = g_action_sets.find(action_set);
    if (set_found == g_action_sets.end()) return false;
    const auto instance_found = g_instances.find(set_found->second);
    if (instance_found == g_instances.end()) return false;
    instance = set_found->second;
    dispatch = instance_found->second;
    return true;
}

bool lookup_action(XrAction action, XrInstance instance, ActionRecord& record) {
    std::lock_guard lock(g_mutex);
    const auto found = g_actions.find(action);
    if (found == g_actions.end() || found->second.instance != instance) return false;
    record = found->second;
    return true;
}

bool lookup_space(XrSpace space, SpaceRecord& record, Dispatch& dispatch) {
    std::lock_guard lock(g_mutex);
    auto space_found = g_spaces.find(space);
    if (space_found == g_spaces.end()) return false;
    auto instance_found = g_instances.find(space_found->second.instance);
    if (instance_found == g_instances.end()) return false;
    record = space_found->second;
    dispatch = instance_found->second;
    return true;
}

bool midpoint_view_pose(const XrView* views, uint32_t count, XrPosef& output) {
    if (!views || count == 0) return false;
    double position[3]{};
    double orientation[4]{};  // x, y, z, w
    const double reference[4] = {
        views[0].pose.orientation.x, views[0].pose.orientation.y,
        views[0].pose.orientation.z, views[0].pose.orientation.w};
    for (uint32_t index = 0; index < count; ++index) {
        const XrPosef& pose = views[index].pose;
        const double values[] = {
            pose.position.x, pose.position.y, pose.position.z,
            pose.orientation.x, pose.orientation.y,
            pose.orientation.z, pose.orientation.w};
        for (double value : values) {
            if (!std::isfinite(value)) return false;
        }
        position[0] += pose.position.x;
        position[1] += pose.position.y;
        position[2] += pose.position.z;
        double quaternion[4] = {
            pose.orientation.x, pose.orientation.y,
            pose.orientation.z, pose.orientation.w};
        const double dot = quaternion[0] * reference[0] + quaternion[1] * reference[1] +
            quaternion[2] * reference[2] + quaternion[3] * reference[3];
        const double sign = dot < 0.0 ? -1.0 : 1.0;
        for (int component = 0; component < 4; ++component) {
            orientation[component] += sign * quaternion[component];
        }
    }
    double norm{};
    for (double value : orientation) norm += value * value;
    if (!std::isfinite(norm) || norm < 0.000001) return false;
    norm = std::sqrt(norm);
    const double divisor = static_cast<double>(count);
    output.position = {
        static_cast<float>(position[0] / divisor),
        static_cast<float>(position[1] / divisor),
        static_cast<float>(position[2] / divisor)};
    output.orientation = {
        static_cast<float>(orientation[0] / norm),
        static_cast<float>(orientation[1] / norm),
        static_cast<float>(orientation[2] / norm),
        static_cast<float>(orientation[3] / norm)};
    return true;
}

bool static_reference_space(const SpaceRecord& record) {
    return !record.action_space &&
        (record.reference_type == XR_REFERENCE_SPACE_TYPE_LOCAL ||
         record.reference_type == XR_REFERENCE_SPACE_TYPE_STAGE ||
         record.reference_type == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
}

bool update_alignment(AlignmentRecord& alignment, const BridgeSnapshot& snapshot,
        const NativeViewSample& view, XrSpace base, XrTime locate_time,
        XrTime valid_from, int64_t now_qpc) {
    if (alignment.stream_epoch != snapshot.stream_epoch) {
        alignment = {};
        alignment.stream_epoch = snapshot.stream_epoch;
    }
    if (!pose_is_fresh(snapshot, snapshot.headset, now_qpc) || locate_time < valid_from)
        return false;
    if (alignment.ready) return true;

    // Display poses are predicted. Use a short stationary window instead of
    // treating the application display time as an Android acquisition time.
    constexpr XrDuration max_display_skew = 30'000'000;  // 30 ms
    const int64_t window = snapshot.qpc_frequency / 8;
    const int64_t max_pair_skew = snapshot.qpc_frequency / 10;
    if (!view.valid || view.base_space != base || view.display_time <= 0 ||
            view.display_time < valid_from || locate_time <= 0 ||
            std::abs(locate_time - view.display_time) > max_display_skew ||
            view.pc_qpc <= 0 || view.pc_qpc > now_qpc || now_qpc - view.pc_qpc > max_pair_skew ||
            std::abs(view.pc_qpc - snapshot.headset.pc_qpc) > max_pair_skew)
        return false;
    if (view.pc_qpc <= alignment.last_view_qpc ||
            snapshot.headset.android_monotonic_nanos <= alignment.last_lighthouse_nanos)
        return false;

    auto native = rigid_pose(view.pose);
    auto lighthouse = bridge_pose(snapshot.headset);
    if (!normalize_pose(native) || !normalize_pose(lighthouse)) return false;
    z_up_to_y_up(lighthouse);
    if (alignment.first_view_qpc == 0 || view.pc_qpc - alignment.last_view_qpc > max_pair_skew ||
            !stayed_still(alignment.first_native, native) ||
            !stayed_still(alignment.first_lighthouse, lighthouse)) {
        alignment.first_view_qpc = view.pc_qpc;
        alignment.first_native = native;
        alignment.first_lighthouse = lighthouse;
    }
    alignment.last_view_qpc = view.pc_qpc;
    alignment.last_lighthouse_nanos = snapshot.headset.android_monotonic_nanos;
    if (view.pc_qpc - alignment.first_view_qpc < window) return false;

    alignment.base_from_lighthouse = compose(native, inverse(lighthouse));
    alignment.ready = true;
    return true;
}

bool get_alignment(XrSession session, XrSpace base, XrTime time,
        const BridgeSnapshot& snapshot, int64_t now_qpc, RigidPose& transform) {
    std::lock_guard lock(g_mutex);
    const auto owner = g_sessions.find(session);
    const auto space = g_spaces.find(base);
    if (owner == g_sessions.end() || space == g_spaces.end() ||
            space->second.session != session || !static_reference_space(space->second)) return false;
    auto& alignment = g_alignments[base];
    if (!update_alignment(alignment, snapshot, owner->second.native_view, base, time,
            owner->second.alignment_valid_from, now_qpc)) return false;
    transform = alignment.base_from_lighthouse;
    return true;
}

void store_native_view_sample(
        XrSession session, XrSpace base_space, XrTime display_time, const XrPosef& pose,
        int64_t pc_qpc) {
    std::lock_guard lock(g_mutex);
    const auto found = g_sessions.find(session);
    if (found == g_sessions.end()) return;
    found->second.native_view = {base_space, display_time, pose, pc_qpc, true};
}

double configured_offset_metres() {
    char* text{};
    size_t length{};
    if (_dupenv_s(&text, &length, kOffsetEnvironment) != 0) {
        std::free(text);
        return 0.0;
    }
    if (text && *text) {
        char* end{};
        const double centimetres = std::strtod(text, &end);
        const bool valid = end != text && !*end && std::isfinite(centimetres) &&
            std::abs(centimetres) <= 100.0;
        std::free(text);
        return valid ? centimetres / 100.0 : 0.0;
    }
    std::free(text);

    LayerControlBlock control{};
    LARGE_INTEGER now{};
    if (!QueryPerformanceCounter(&now) || !g_control_reader.try_read(control) ||
            !valid_control(control, now.QuadPart, ControlMode::Offset) ||
            std::abs(control.offset_y_centimetres) > 100) {
        return 0.0;
    }
    return static_cast<double>(control.offset_y_centimetres) / 100.0;
}

bool bridge_environment_override(bool& enabled) {
    char value[8]{};
    size_t required{};
    if (getenv_s(&required, value, sizeof(value), kUseBridgeEnvironment) != 0 ||
            required <= 1 || value[0] == '\0') {
        return false;
    }
    enabled = required == 2 && value[0] == '1';
    return true;
}

bool bridge_enabled() {
    bool environment_enabled{};
    if (bridge_environment_override(environment_enabled)) return environment_enabled;
    LayerControlBlock control{};
    LARGE_INTEGER now{};
    return QueryPerformanceCounter(&now) && g_control_reader.try_read(control) &&
        valid_control(control, now.QuadPart, ControlMode::Bridge);
}

void log_event(const std::string& message) {
    char* path{};
    size_t length{};
    if (_dupenv_s(&path, &length, kLogPathEnvironment) != 0 || !path || !*path) {
        std::free(path);
        return;
    }
    std::lock_guard lock(g_log_mutex);
    HANDLE file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::free(path);
    if (file == INVALID_HANDLE_VALUE) return;
    const std::string line = message + "\r\n";
    DWORD written{};
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}

void log_bridge_failure_once(uint32_t bit, const std::string& message) {
    if ((g_bridge_failure_mask.fetch_or(bit) & bit) == 0) log_event(message);
}

const char* hand_name(HandRole hand) {
    if (hand == HandRole::Left) return "left";
    if (hand == HandRole::Right) return "right";
    return "unknown";
}

std::string path_text(const Dispatch& dispatch, XrInstance instance, XrPath path) {
    if (path == XR_NULL_PATH) return "<null>";
    uint32_t count{};
    if (XR_FAILED(dispatch.path_to_string(instance, path, 0, &count, nullptr)) || count == 0 || count > 256) {
        return "<unresolved>";
    }
    std::vector<char> text(count);
    if (XR_FAILED(dispatch.path_to_string(instance, path, count, &count, text.data()))) {
        return "<unresolved>";
    }
    return text.data();
}

HandRole resolve_hand(const Dispatch& dispatch, XrInstance instance, XrPath path) {
    const std::string resolved = path_text(dispatch, instance, path);
    if (resolved == "/user/hand/left") return HandRole::Left;
    if (resolved == "/user/hand/right") return HandRole::Right;
    return HandRole::None;
}

HandRole infer_hand_from_action_name(std::string_view name) {
    if (name.starts_with("left-controller-")) return HandRole::Left;
    if (name.starts_with("right-controller-")) return HandRole::Right;
    return HandRole::None;
}

void clear_native_velocity(XrSpaceLocation& location) {
    auto* next = static_cast<XrBaseOutStructure*>(location.next);
    while (next) {
        if (next->type == XR_TYPE_SPACE_VELOCITY) {
            auto* velocity = reinterpret_cast<XrSpaceVelocity*>(next);
            velocity->velocityFlags = 0;
            velocity->linearVelocity = {};
            velocity->angularVelocity = {};
        }
        next = next->next;
    }
}

bool apply_bridge_snapshot(
        const BridgeSnapshot& snapshot, const SpaceRecord& record,
        int64_t now_qpc, const RigidPose& base_from_lighthouse, XrSpaceLocation& location) {
    const BridgePoseRecord* controller = record.hand == HandRole::Left
        ? &snapshot.left : record.hand == HandRole::Right ? &snapshot.right : nullptr;
    if (!controller || !pose_is_fresh(snapshot, snapshot.headset, now_qpc) ||
            !pose_is_fresh(snapshot, *controller, now_qpc)) {
        return false;
    }
    auto pose = bridge_pose(*controller);
    auto offset = rigid_pose(record.offset);
    if (!normalize_pose(pose) || !normalize_pose(offset)) return false;
    z_up_to_y_up(pose);
    if (!apply_room_profile(snapshot.room, pose)) return false;
    auto aligned = compose(compose(base_from_lighthouse, pose), offset);
    if (!normalize_pose(aligned)) return false;
    location.pose = xr_pose(aligned);
    clear_native_velocity(location);
    location.locationFlags |= XR_SPACE_LOCATION_POSITION_VALID_BIT |
        XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
        XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
        XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    return true;
}

const BridgePoseRecord* controller_pose_for_hand(
        const BridgeSnapshot& snapshot, HandRole hand) {
    if (hand == HandRole::Left) return &snapshot.left;
    if (hand == HandRole::Right) return &snapshot.right;
    return nullptr;
}

bool activate_bridge_pose_action(
        const BridgeSnapshot& snapshot, const ActionRecord& action,
        int64_t now_qpc, XrActionStatePose& state) {
    const BridgePoseRecord* controller = controller_pose_for_hand(snapshot, action.hand);
    if (action.type != XR_ACTION_TYPE_POSE_INPUT || !controller ||
            !pose_is_fresh(snapshot, snapshot.headset, now_qpc) ||
            !pose_is_fresh(snapshot, *controller, now_qpc)) {
        return false;
    }
    state.isActive = XR_TRUE;
    return true;
}

void clear_instance_locked(XrInstance instance) {
    for (auto it = g_spaces.begin(); it != g_spaces.end();) {
        if (it->second.instance == instance) {
            g_alignments.erase(it->first);
            it = g_spaces.erase(it);
        }
        else ++it;
    }
    for (auto it = g_sessions.begin(); it != g_sessions.end();) {
        if (it->second.instance == instance) it = g_sessions.erase(it);
        else ++it;
    }
    for (auto it = g_actions.begin(); it != g_actions.end();) {
        if (it->second.instance == instance) it = g_actions.erase(it);
        else ++it;
    }
    for (auto it = g_action_sets.begin(); it != g_action_sets.end();) {
        if (it->second == instance) it = g_action_sets.erase(it);
        else ++it;
    }
    g_instances.erase(instance);
}

#ifdef PIMAX_LAYER_TESTING
void reset_for_tests() {
    std::lock_guard lock(g_mutex);
    g_spaces.clear();
    g_alignments.clear();
    g_sessions.clear();
    g_actions.clear();
    g_action_sets.clear();
    g_instances.clear();
    g_offset_applications = 0;
    g_bridge_applications = 0;
    g_action_locate_calls = 0;
    g_bridge_failure_mask = 0;
    g_native_view_samples = 0;
    g_pose_activations = 0;
}
#endif

}  // namespace pimax_lighthouse_layer

extern "C" {

__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(
        XrInstance instance, const char* name, PFN_xrVoidFunction* function);

__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrCreateApiLayerInstance(
        const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layer_info,
        XrInstance* instance);

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyInstance(XrInstance instance) {
    using namespace pimax_lighthouse_layer;
    Dispatch dispatch;
    if (!lookup_instance(instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.destroy_instance(instance);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(g_mutex);
        clear_instance_locked(instance);
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrPollEvent(XrInstance instance, XrEventDataBuffer* event_data) {
    using namespace pimax_lighthouse_layer;
    Dispatch dispatch;
    if (!lookup_instance(instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.poll_event(instance, event_data);
    if (result == XR_SUCCESS && event_data &&
            event_data->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
        const auto& change = *reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(event_data);
        std::lock_guard lock(g_mutex);
        const auto session = g_sessions.find(change.session);
        if (session != g_sessions.end() && session->second.instance == instance) {
            session->second.native_view.valid = false;
            session->second.alignment_valid_from =
                (std::max)(session->second.alignment_valid_from, change.changeTime);
            for (const auto& [space, record] : g_spaces) {
                if (record.session == change.session) g_alignments.erase(space);
            }
        }
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateActionSet(
        XrInstance instance, const XrActionSetCreateInfo* create_info, XrActionSet* action_set) {
    using namespace pimax_lighthouse_layer;
    Dispatch dispatch;
    if (!lookup_instance(instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.create_action_set(instance, create_info, action_set);
    if (XR_SUCCEEDED(result) && action_set && *action_set) {
        std::lock_guard lock(g_mutex);
        g_action_sets[*action_set] = instance;
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyActionSet(XrActionSet action_set) {
    using namespace pimax_lighthouse_layer;
    XrInstance instance;
    Dispatch dispatch;
    if (!lookup_action_set(action_set, instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.destroy_action_set(action_set);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(g_mutex);
        for (auto it = g_actions.begin(); it != g_actions.end();) {
            if (it->second.action_set == action_set) it = g_actions.erase(it);
            else ++it;
        }
        g_action_sets.erase(action_set);
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateAction(
        XrActionSet action_set, const XrActionCreateInfo* create_info, XrAction* action) {
    using namespace pimax_lighthouse_layer;
    XrInstance instance;
    Dispatch dispatch;
    if (!lookup_action_set(action_set, instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.create_action(action_set, create_info, action);
    ActionRecord record{};
    record.instance = instance;
    record.action_set = action_set;
    if (XR_SUCCEEDED(result) && action && *action) {
        if (create_info) {
            record.type = create_info->actionType;
            record.name = create_info->actionName;
            record.localized_name = create_info->localizedActionName;
            record.subaction_count = create_info->countSubactionPaths;
            for (uint32_t index = 0; create_info->subactionPaths && index < record.subaction_count; ++index) {
                const XrPath path = create_info->subactionPaths[index];
                const HandRole role = resolve_hand(dispatch, instance, path);
                if (role == HandRole::Left) record.left_path = path;
                if (role == HandRole::Right) record.right_path = path;
                if (record.subaction_count == 1) record.hand = role;
            }
            if (record.subaction_count == 0 && record.type == XR_ACTION_TYPE_POSE_INPUT)
                record.hand = infer_hand_from_action_name(record.name);
        }
        std::lock_guard lock(g_mutex);
        g_actions[*action] = record;
    }
    if (XR_SUCCEEDED(result) && action && *action && create_info) {
        std::string subactions;
        for (uint32_t index = 0;
                create_info->subactionPaths && index < create_info->countSubactionPaths; ++index) {
            if (index) subactions += ",";
            subactions += path_text(dispatch, instance, create_info->subactionPaths[index]);
        }
        if (subactions.empty()) subactions = "<none>";
        log_event("action name=" + std::string(create_info->actionName) +
            " localized=" + create_info->localizedActionName +
            " type=" + std::to_string(static_cast<int>(create_info->actionType)) +
            " subactions=" + subactions + " hand=" + hand_name(record.hand));
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyAction(XrAction action) {
    using namespace pimax_lighthouse_layer;
    Dispatch dispatch;
    {
        std::lock_guard lock(g_mutex);
        const auto action_found = g_actions.find(action);
        if (action_found == g_actions.end()) return XR_ERROR_HANDLE_INVALID;
        const auto instance_found = g_instances.find(action_found->second.instance);
        if (instance_found == g_instances.end()) return XR_ERROR_HANDLE_INVALID;
        dispatch = instance_found->second;
    }
    const XrResult result = dispatch.destroy_action(action);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(g_mutex);
        g_actions.erase(action);
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateSession(
        XrInstance instance, const XrSessionCreateInfo* create_info, XrSession* session) {
    using namespace pimax_lighthouse_layer;
    Dispatch dispatch;
    if (!lookup_instance(instance, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.create_session(instance, create_info, session);
    if (XR_SUCCEEDED(result) && session && *session) {
        std::lock_guard lock(g_mutex);
        g_sessions[*session] = {instance, {}};
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroySession(XrSession session) {
    using namespace pimax_lighthouse_layer;
    SessionRecord session_record;
    Dispatch dispatch;
    if (!lookup_session(session, session_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.destroy_session(session);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(g_mutex);
        for (auto it = g_spaces.begin(); it != g_spaces.end();) {
            if (it->second.session == session) {
                g_alignments.erase(it->first);
                it = g_spaces.erase(it);
            }
            else ++it;
        }
        g_sessions.erase(session);
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateReferenceSpace(
        XrSession session, const XrReferenceSpaceCreateInfo* create_info, XrSpace* space) {
    using namespace pimax_lighthouse_layer;
    SessionRecord session_record;
    Dispatch dispatch;
    if (!lookup_session(session, session_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.create_reference_space(session, create_info, space);
    if (XR_SUCCEEDED(result) && space && *space) {
        std::lock_guard lock(g_mutex);
        g_spaces[*space] = {session_record.instance, session, false, HandRole::None,
            create_info ? create_info->referenceSpaceType : XR_REFERENCE_SPACE_TYPE_MAX_ENUM,
            create_info ? create_info->poseInReferenceSpace : XrPosef{{0, 0, 0, 1}, {0, 0, 0}}};
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateActionSpace(
        XrSession session, const XrActionSpaceCreateInfo* create_info, XrSpace* space) {
    using namespace pimax_lighthouse_layer;
    SessionRecord session_record;
    Dispatch dispatch;
    if (!lookup_session(session, session_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.create_action_space(session, create_info, space);
    if (XR_SUCCEEDED(result) && space && *space) {
        ActionRecord action_record{};
        const bool have_action = create_info && lookup_action(
            create_info->action, session_record.instance, action_record);
        const HandRole hand = have_action && action_record.type == XR_ACTION_TYPE_POSE_INPUT
            ? action_record.hand_for(create_info->subactionPath) : HandRole::None;
        {
            std::lock_guard lock(g_mutex);
            g_spaces[*space] = {session_record.instance, session, true, hand,
                XR_REFERENCE_SPACE_TYPE_MAX_ENUM,
                create_info ? create_info->poseInActionSpace : XrPosef{{0, 0, 0, 1}, {0, 0, 0}}};
        }
        g_control_reader.record_action_space(static_cast<uint32_t>(hand));
        log_event(std::string("action-space hand=") + hand_name(hand) +
            " subaction=" + (create_info
                ? path_text(dispatch, session_record.instance, create_info->subactionPath)
                : "<missing>") +
            " action=" + (have_action ? action_record.name : "<unknown>"));
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroySpace(XrSpace space) {
    using namespace pimax_lighthouse_layer;
    SpaceRecord record;
    Dispatch dispatch;
    if (!lookup_space(space, record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.destroy_space(space);
    if (XR_SUCCEEDED(result)) {
        std::lock_guard lock(g_mutex);
        g_spaces.erase(space);
        g_alignments.erase(space);
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrLocateSpace(
        XrSpace space, XrSpace base_space, XrTime time, XrSpaceLocation* location) {
    using namespace pimax_lighthouse_layer;
    SpaceRecord record;
    Dispatch dispatch;
    if (!lookup_space(space, record, dispatch)) {
        SpaceRecord base_record;
        if (!lookup_space(base_space, base_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
        record = {base_record.instance, base_record.session, false, HandRole::None,
            XR_REFERENCE_SPACE_TYPE_MAX_ENUM};
    }
    const XrResult result = dispatch.locate_space(space, base_space, time, location);
    if (XR_SUCCEEDED(result) && location && !record.action_space &&
            record.reference_type == XR_REFERENCE_SPACE_TYPE_VIEW &&
            (location->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
            (location->locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (location->locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) &&
            (location->locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT)) {
        LARGE_INTEGER now{};
        auto view = rigid_pose(location->pose);
        auto offset = rigid_pose(record.offset);
        if (normalize_pose(view) && normalize_pose(offset) && QueryPerformanceCounter(&now)) {
            store_native_view_sample(record.session, base_space, time,
                xr_pose(compose(view, inverse(offset))), now.QuadPart);
            if (++g_native_view_samples == 1) {
                log_event("captured native headset pose from application VIEW reference space");
            }
        }
    }
    if (XR_SUCCEEDED(result) && record.action_space && location) {
        const uint32_t locate_call = ++g_action_locate_calls;
        bool bridge_applied = false;
        const bool bridge_requested = bridge_enabled() && record.hand != HandRole::None;
        if (bridge_requested) {
            BridgeSnapshot snapshot{};
            LARGE_INTEGER now{};
            RigidPose alignment{};
            if (!g_snapshot_reader.try_read(snapshot)) {
                log_bridge_failure_once(1U << 3, "bridge waiting: desktop snapshot unavailable");
            }
            else if (!QueryPerformanceCounter(&now)) {
                log_bridge_failure_once(1U << 1, "bridge waiting: performance counter unavailable");
            }
            else if (!get_alignment(record.session, base_space, time, snapshot, now.QuadPart, alignment)) {
                log_bridge_failure_once(1U << 2,
                    "bridge waiting: hold the headset still to align Lighthouse to the application base space");
            }
            else {
                bridge_applied = apply_bridge_snapshot(
                    snapshot, record, now.QuadPart, alignment, *location);
                if (!bridge_applied) {
                    log_bridge_failure_once(1U << 4,
                        "bridge waiting: Lighthouse headset/controller pose is stale or invalid");
                }
                else if (++g_bridge_applications == 1) {
                    g_control_reader.record_bridge_application();
                    log_event(std::string("first Lighthouse pose applied hand=") + hand_name(record.hand));
                }
            }
        }
        if (!bridge_applied && (location->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            const double offset = configured_offset_metres();
            if (locate_call <= 12) {
                log_event(std::string("locate action-space hand=") + hand_name(record.hand) +
                    " flags=" + std::to_string(location->locationFlags) +
                    " offset_m=" + std::to_string(offset));
            }
            if (offset != 0.0 && std::isfinite(location->pose.position.y)) {
                location->pose.position.y += static_cast<float>(offset);
                if (++g_offset_applications == 1) {
                    g_control_reader.record_offset_application();
                    log_event("first native controller offset applied");
                }
            }
        }
        else if (locate_call <= 12) {
            log_event(std::string("locate action-space hand=") + hand_name(record.hand) +
                " flags=" + std::to_string(location->locationFlags) +
                " bridge_applied=" + (bridge_applied ? "true" : "false"));
        }
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrLocateViews(
        XrSession session, const XrViewLocateInfo* view_locate_info,
        XrViewState* view_state, uint32_t view_capacity_input,
        uint32_t* view_count_output, XrView* views) {
    using namespace pimax_lighthouse_layer;
    SessionRecord session_record;
    Dispatch dispatch;
    if (!lookup_session(session, session_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.locate_views(
        session, view_locate_info, view_state, view_capacity_input, view_count_output, views);
    const uint32_t count = view_count_output ? *view_count_output : 0;
    if (XR_SUCCEEDED(result) && view_locate_info && view_state && views && count > 0 &&
            view_capacity_input >= count &&
            (view_state->viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) &&
            (view_state->viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) &&
            (view_state->viewStateFlags & XR_VIEW_STATE_POSITION_TRACKED_BIT) &&
            (view_state->viewStateFlags & XR_VIEW_STATE_ORIENTATION_TRACKED_BIT)) {
        XrPosef midpoint{};
        LARGE_INTEGER now{};
        if (midpoint_view_pose(views, count, midpoint) && QueryPerformanceCounter(&now)) {
            store_native_view_sample(session, view_locate_info->space,
                view_locate_info->displayTime, midpoint, now.QuadPart);
            if (++g_native_view_samples == 1) {
                log_event("captured native headset pose from xrLocateViews");
            }
        }
    }
    return result;
}

XRAPI_ATTR XrResult XRAPI_CALL xrGetActionStatePose(
        XrSession session, const XrActionStateGetInfo* get_info,
        XrActionStatePose* state) {
    using namespace pimax_lighthouse_layer;
    SessionRecord session_record;
    Dispatch dispatch;
    if (!lookup_session(session, session_record, dispatch)) return XR_ERROR_HANDLE_INVALID;
    const XrResult result = dispatch.get_action_state_pose(session, get_info, state);
    if (XR_SUCCEEDED(result) && get_info && state && bridge_enabled()) {
        ActionRecord action{};
        BridgeSnapshot snapshot{};
        LARGE_INTEGER now{};
        if (!lookup_action(get_info->action, session_record.instance, action)) return result;
        action.hand = action.hand_for(get_info->subactionPath);
        if (g_snapshot_reader.try_read(snapshot) && QueryPerformanceCounter(&now) &&
                activate_bridge_pose_action(snapshot, action, now.QuadPart, *state) &&
                ++g_pose_activations == 1) {
            log_event(std::string("first Lighthouse pose action activated hand=") + hand_name(action.hand));
        }
    }
    return result;
}

__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(
        XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
    using namespace pimax_lighthouse_layer;
    if (!name || !function) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
#define PIMAX_INTERCEPT(command) \
    if (std::string_view(name) == #command) { \
        *function = reinterpret_cast<PFN_xrVoidFunction>(command); \
        return XR_SUCCESS; \
    }
    PIMAX_INTERCEPT(xrGetInstanceProcAddr)
    PIMAX_INTERCEPT(xrCreateApiLayerInstance)
    PIMAX_INTERCEPT(xrDestroyInstance)
    PIMAX_INTERCEPT(xrPollEvent)
    PIMAX_INTERCEPT(xrCreateActionSet)
    PIMAX_INTERCEPT(xrDestroyActionSet)
    PIMAX_INTERCEPT(xrCreateAction)
    PIMAX_INTERCEPT(xrDestroyAction)
    PIMAX_INTERCEPT(xrCreateSession)
    PIMAX_INTERCEPT(xrDestroySession)
    PIMAX_INTERCEPT(xrCreateReferenceSpace)
    PIMAX_INTERCEPT(xrCreateActionSpace)
    PIMAX_INTERCEPT(xrDestroySpace)
    PIMAX_INTERCEPT(xrLocateSpace)
    PIMAX_INTERCEPT(xrLocateViews)
    PIMAX_INTERCEPT(xrGetActionStatePose)
#undef PIMAX_INTERCEPT
    Dispatch dispatch;
    if (!instance || !lookup_instance(instance, dispatch)) {
        return XR_ERROR_HANDLE_INVALID;
    }
    return dispatch.get_instance_proc_addr(instance, name, function);
}

__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrCreateApiLayerInstance(
        const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layer_info,
        XrInstance* instance) {
    using namespace pimax_lighthouse_layer;
    if (!info || !layer_info || !instance ||
            layer_info->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO ||
            !layer_info->nextInfo ||
            layer_info->nextInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
            !layer_info->nextInfo->nextCreateApiLayerInstance ||
            !layer_info->nextInfo->nextGetInstanceProcAddr) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    const XrApiLayerNextInfo* next = layer_info->nextInfo;
    XrApiLayerCreateInfo forwarded = *layer_info;
    forwarded.nextInfo = next->next;
    const XrResult result = next->nextCreateApiLayerInstance(info, &forwarded, instance);
    if (XR_FAILED(result)) return result;

    Dispatch dispatch{};
    dispatch.get_instance_proc_addr = next->nextGetInstanceProcAddr;
#define PIMAX_LOAD(command, member) \
    if (!load(dispatch.get_instance_proc_addr, *instance, #command, dispatch.member)) { \
        PFN_xrDestroyInstance cleanup{}; \
        if (load(dispatch.get_instance_proc_addr, *instance, "xrDestroyInstance", cleanup)) cleanup(*instance); \
        *instance = XR_NULL_HANDLE; \
        return XR_ERROR_INITIALIZATION_FAILED; \
    }
    PIMAX_LOAD(xrDestroyInstance, destroy_instance)
    PIMAX_LOAD(xrPollEvent, poll_event)
    PIMAX_LOAD(xrCreateActionSet, create_action_set)
    PIMAX_LOAD(xrDestroyActionSet, destroy_action_set)
    PIMAX_LOAD(xrCreateAction, create_action)
    PIMAX_LOAD(xrDestroyAction, destroy_action)
    PIMAX_LOAD(xrCreateSession, create_session)
    PIMAX_LOAD(xrDestroySession, destroy_session)
    PIMAX_LOAD(xrCreateReferenceSpace, create_reference_space)
    PIMAX_LOAD(xrCreateActionSpace, create_action_space)
    PIMAX_LOAD(xrDestroySpace, destroy_space)
    PIMAX_LOAD(xrLocateSpace, locate_space)
    PIMAX_LOAD(xrLocateViews, locate_views)
    PIMAX_LOAD(xrGetActionStatePose, get_action_state_pose)
    PIMAX_LOAD(xrPathToString, path_to_string)
#undef PIMAX_LOAD
    std::lock_guard lock(g_mutex);
    g_instances[*instance] = dispatch;
    g_control_reader.record_layer_loaded();
    log_event("OpenXR layer instance created");
    return XR_SUCCESS;
}

__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(
        const XrNegotiateLoaderInfo* loader_info, const char* layer_name,
        XrNegotiateApiLayerRequest* request) {
    using namespace pimax_lighthouse_layer;
    if (!loader_info || !layer_name || !request || std::strcmp(layer_name, kLayerName) != 0 ||
            loader_info->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
            request->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
            loader_info->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
            loader_info->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    request->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    request->layerApiVersion = XR_MAKE_VERSION(1, 0, 0);
    request->getInstanceProcAddr = xrGetInstanceProcAddr;
    request->createApiLayerInstance = xrCreateApiLayerInstance;
    return XR_SUCCESS;
}

}  // extern "C"
