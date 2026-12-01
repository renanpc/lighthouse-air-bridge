#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr char kLayerName[] = "XR_APILAYER_PIMAX_lighthouse_bridge";

template <typename Function>
Function load_function(HMODULE module, const char* name) {
    return reinterpret_cast<Function>(GetProcAddress(module, name));
}

int fail(const std::string& message) {
    std::cerr << "FAIL: " << message << '\n';
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        return fail("usage: openxr_loader_smoke.exe <openxr_loader.dll> [explicit-layer-directory]");
    }

    const std::filesystem::path loader_path = std::filesystem::absolute(argv[1]);
    if (!std::filesystem::is_regular_file(loader_path)) return fail("loader DLL does not exist");
    const bool explicit_mode = argc == 3;
    if (explicit_mode) {
        const std::filesystem::path layer_directory = std::filesystem::absolute(argv[2]);
        if (!std::filesystem::is_directory(layer_directory)) return fail("layer directory does not exist");
        if (_putenv_s("XR_API_LAYER_PATH", layer_directory.string().c_str()) != 0) {
            return fail("could not set XR_API_LAYER_PATH");
        }
    } else if (_putenv_s("XR_API_LAYER_PATH", "") != 0) {
        return fail("could not clear XR_API_LAYER_PATH for implicit discovery");
    }
    if (_putenv_s("PIMAX_LIGHTHOUSE_OPENXR_TEST_OFFSET_Y_CM", "") != 0) {
        return fail("could not clear the diagnostic offset");
    }

    HMODULE loader = LoadLibraryW(loader_path.c_str());
    if (!loader) return fail("could not load the OpenXR loader DLL");

    const auto enumerate = load_function<PFN_xrEnumerateApiLayerProperties>(
        loader, "xrEnumerateApiLayerProperties");
    const auto create_instance = load_function<PFN_xrCreateInstance>(loader, "xrCreateInstance");
    const auto get_instance_proc_addr = load_function<PFN_xrGetInstanceProcAddr>(
        loader, "xrGetInstanceProcAddr");
    if (!enumerate || !create_instance || !get_instance_proc_addr) {
        FreeLibrary(loader);
        return fail("loader is missing required core exports");
    }

    uint32_t layer_count{};
    XrResult result = enumerate(0, &layer_count, nullptr);
    if (XR_FAILED(result)) {
        FreeLibrary(loader);
        return fail("xrEnumerateApiLayerProperties(count) failed: " + std::to_string(result));
    }
    std::vector<XrApiLayerProperties> layers(layer_count, {XR_TYPE_API_LAYER_PROPERTIES});
    result = enumerate(layer_count, &layer_count, layers.data());
    if (XR_FAILED(result)) {
        FreeLibrary(loader);
        return fail("xrEnumerateApiLayerProperties(data) failed: " + std::to_string(result));
    }
    const bool found = std::any_of(layers.begin(), layers.end(), [](const auto& layer) {
        return std::strcmp(layer.layerName, kLayerName) == 0;
    });
    if (!found) {
        FreeLibrary(loader);
        return fail(explicit_mode
            ? "explicit layer was not discovered through XR_API_LAYER_PATH"
            : "implicit layer was not discovered through the standard registry path");
    }

    XrInstanceCreateInfo create_info{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(create_info.applicationInfo.applicationName, "Pimax Lighthouse Layer Smoke");
    create_info.applicationInfo.applicationVersion = 1;
    strcpy_s(create_info.applicationInfo.engineName, "none");
    create_info.applicationInfo.engineVersion = 1;
    create_info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    const char* enabled_layers[] = {kLayerName};
    create_info.enabledApiLayerCount = explicit_mode ? 1U : 0U;
    create_info.enabledApiLayerNames = explicit_mode ? enabled_layers : nullptr;

    XrInstance instance{XR_NULL_HANDLE};
    result = create_instance(&create_info, &instance);
    if (XR_FAILED(result) || instance == XR_NULL_HANDLE) {
        FreeLibrary(loader);
        return fail("xrCreateInstance with explicit layer failed: " + std::to_string(result));
    }

    HMODULE layer_module = GetModuleHandleW(L"PimaxLighthouseOpenXRLayer.dll");
    if (!layer_module) {
        FreeLibrary(loader);
        return fail("layer instance was created but its DLL is not loaded");
    }
    wchar_t loaded_path[MAX_PATH]{};
    const DWORD loaded_length = GetModuleFileNameW(layer_module, loaded_path, MAX_PATH);
    if (loaded_length == 0 || loaded_length == MAX_PATH) {
        FreeLibrary(loader);
        return fail("could not resolve the loaded layer DLL path");
    }
    if (explicit_mode) {
        const auto expected = std::filesystem::weakly_canonical(
            std::filesystem::absolute(argv[2]) / L"PimaxLighthouseOpenXRLayer.dll");
        const auto actual = std::filesystem::weakly_canonical(loaded_path);
        if (!std::filesystem::equivalent(expected, actual)) {
            FreeLibrary(loader);
            return fail("layer DLL was loaded from the wrong directory: " + actual.string());
        }
    }

    PFN_xrVoidFunction raw_destroy{};
    result = get_instance_proc_addr(instance, "xrDestroyInstance", &raw_destroy);
    if (XR_FAILED(result) || !raw_destroy) {
        FreeLibrary(loader);
        return fail("could not resolve xrDestroyInstance through the layer chain");
    }
    const auto destroy_instance = reinterpret_cast<PFN_xrDestroyInstance>(raw_destroy);
    result = destroy_instance(instance);
    if (XR_FAILED(result)) {
        FreeLibrary(loader);
        return fail("xrDestroyInstance through the layer chain failed: " + std::to_string(result));
    }

    FreeLibrary(loader);
    std::cout << "PASS " << (explicit_mode ? "explicit" : "implicit")
        << " layer discovery, negotiation, instance chaining and clean teardown\n";
    return 0;
}
