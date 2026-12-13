#include "Acceleration.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <thread>
#include <type_traits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <onnxruntime_c_api.h>
#endif

namespace jamtaster::native {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::array names{"htdemucs_ft_0", "htdemucs_ft_1", "htdemucs_ft_2",
    "htdemucs_ft_3", "beat_this", "basic_pitch", "adtof_cnn", "jiang", "explore_this"};
constexpr size_t index(Network n) { return static_cast<size_t>(n); }

#ifdef _WIN32
// Only the v17 C ABI is used here. The C++ wrappers elsewhere bind to the
// separately shipped CPU DLL and must never own a Windows runtime handle.
struct Runtime {
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> library{nullptr, FreeLibrary};
    const OrtApi* api{};
    using Append = OrtStatus* (ORT_API_CALL*)(OrtSessionOptions*, int);
    Append append{};
    std::unique_ptr<OrtEnv, decltype(OrtApi::ReleaseEnv)> env{nullptr, nullptr};
    std::unique_ptr<OrtMemoryInfo, decltype(OrtApi::ReleaseMemoryInfo)> memory{nullptr, nullptr};
    int adapter = -1;
    std::string gpu, version;
    bool parallel = false;

    void check(OrtStatus* error) const {
        if (!error) return;
        std::unique_ptr<OrtStatus, decltype(api->ReleaseStatus)> guard(error, api->ReleaseStatus);
        throw std::runtime_error(api->GetErrorMessage(error));
    }

    explicit Runtime(int requested) {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            throw std::runtime_error("DXGI unavailable");
        DXGI_ADAPTER_DESC1 best{};
        for (UINT i = 0;; ++i) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> item;
            if (FAILED(factory->EnumAdapters1(i, &item))) break;
            DXGI_ADAPTER_DESC1 info{};
            if (FAILED(item->GetDesc1(&info)) || (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            if (requested >= 0 && requested != static_cast<int>(i)) continue;
            if (adapter < 0 || info.DedicatedVideoMemory > best.DedicatedVideoMemory) {
                best = info;
                adapter = static_cast<int>(i);
            }
        }
        if (adapter < 0) throw std::runtime_error("No matching hardware adapter");
        char description[512]{};
        if (WideCharToMultiByte(CP_UTF8, 0, best.Description, -1, description, sizeof description, nullptr, nullptr))
            gpu = description;
        MEMORYSTATUSEX ram{};
        ram.dwLength = sizeof ram;
        constexpr auto sixGiB = 6ULL << 30;
        parallel = best.DedicatedVideoMemory >= sixGiB && GlobalMemoryStatusEx(&ram)
            && ram.ullAvailPhys >= sixGiB;

        wchar_t directory[MAX_PATH]{};
        const auto count = GetSystemDirectoryW(directory, MAX_PATH);
        if (!count || count >= MAX_PATH) throw std::runtime_error("System directory unavailable");
        const auto path = std::filesystem::path(directory) / L"onnxruntime.dll";
        library.reset(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
        if (!library) throw std::runtime_error("Windows ONNX Runtime unavailable");
        const auto entry = reinterpret_cast<decltype(&OrtGetApiBase)>(
            GetProcAddress(library.get(), "OrtGetApiBase"));
        append = reinterpret_cast<Append>(
            GetProcAddress(library.get(), "OrtSessionOptionsAppendExecutionProvider_DML"));
        if (entry) api = entry()->GetApi(17);
        if (!api || !append)
            throw std::runtime_error("DirectML provider or ONNX Runtime API 17 unavailable");
        version = entry()->GetVersionString();
        OrtEnv* e{};
        check(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "JamTaster-DML", &e));
        env = {e, api->ReleaseEnv};
        check(api->DisableTelemetryEvents(e));
        OrtMemoryInfo* m{};
        check(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &m));
        memory = {m, api->ReleaseMemoryInfo};
    }
};

struct Session {
    Runtime& rt;
    Network net;
    std::unique_ptr<OrtSession, decltype(OrtApi::ReleaseSession)> handle;
    double loadSeconds = 0;
    Session(Runtime& runtime, Network n, const std::filesystem::path& file, int64_t frames)
        : rt(runtime), net(n), handle(nullptr, rt.api->ReleaseSession) {
        const auto start = Clock::now();
        const auto& api = *rt.api;
        OrtSessionOptions* o{};
        rt.check(api.CreateSessionOptions(&o));
        std::unique_ptr<OrtSessionOptions, decltype(api.ReleaseSessionOptions)> guard(o, api.ReleaseSessionOptions);
        rt.check(api.DisableMemPattern(o));
        rt.check(api.SetSessionExecutionMode(o, ORT_SEQUENTIAL));
        rt.check(api.SetSessionGraphOptimizationLevel(o, ORT_ENABLE_ALL));
        rt.check(api.SetInterOpNumThreads(o, 1));
        rt.check(api.SetIntraOpNumThreads(o, 2));
        if (n == Network::Beat) rt.check(api.AddFreeDimensionOverrideByName(o, "frames", 1500));
        if (n == Network::Pitch) rt.check(api.AddFreeDimensionOverrideByName(o, "unk__749", 8));
        if (n == Network::DrumFeatures && frames > 0)
            rt.check(api.AddFreeDimensionOverrideByName(o, "frames", frames));
        rt.check(rt.append(o, rt.adapter));
        OrtSession* s{};
        rt.check(api.CreateSession(rt.env.get(), file.c_str(), o, &s));
        handle.reset(s);
        if (n <= Network::Vocals) probe();
        loadSeconds = std::chrono::duration<double>(Clock::now() - start).count();
    }

    void execute(std::initializer_list<FloatTensor> inputs, std::initializer_list<FloatTensor> outputs) {
        const auto& api = *rt.api;
        const char* in[] = {"mix", "magnitude"};
        const char* out[] = {"frequency", "time", nullptr};
        size_t outputCount = 2;
        switch (net) {
        case Network::Beat:
            in[0] = "input_spectrogram"; out[0] = "beat"; out[1] = "downbeat"; break;
        case Network::Explore:
            in[0] = "input_spectrogram"; out[0] = "tatum"; out[1] = "states"; break;
        case Network::Pitch:
            in[0] = "serving_default_input_2:0";
            out[0] = "StatefulPartitionedCall:2"; out[1] = "StatefulPartitionedCall:1";
            out[2] = "StatefulPartitionedCall:0"; outputCount = 3; break;
        case Network::Jiang:
            in[0] = "cqt"; out[0] = "probabilities"; outputCount = 1; break;
        case Network::DrumFeatures:
            in[0] = "log_filterbank"; out[0] = "/Reshape_output_0"; outputCount = 1; break;
        default: break;
        }
        if (inputs.size() != (net <= Network::Vocals ? 2u : 1u) || outputs.size() != outputCount)
            throw std::runtime_error("Unexpected tensor count");
        std::vector<std::unique_ptr<OrtValue, decltype(api.ReleaseValue)>> tensors;
        auto wrap = [&](const FloatTensor& t) {
            OrtValue* value{};
            rt.check(api.CreateTensorWithDataAsOrtValue(rt.memory.get(), t.values.data(),
                t.values.size_bytes(), t.shape.data(), t.shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &value));
            tensors.emplace_back(value, api.ReleaseValue);
            return value;
        };
        tensors.reserve(inputs.size() + outputs.size());
        const OrtValue* x[2]{};
        OrtValue* y[3]{};
        size_t i = 0;
        for (const auto& t : inputs) x[i++] = wrap(t);
        i = 0;
        for (const auto& t : outputs) y[i++] = wrap(t);
        rt.check(api.Run(handle.get(), nullptr, in, x, inputs.size(), out, outputs.size(), y));
        for (const auto& t : outputs) {
            for (float value : t.values) {
                if (!std::isfinite(value) || std::abs(value) > 1.0e5F)
                    throw std::runtime_error("Invalid DirectML output");
            }
        }
    }

    void probe() {
        std::vector<float> mix(687960), magnitude(2752512), frequency(11010048), time(2751840);
        for (auto* input : {&mix, &magnitude}) {
            for (uint32_t i = 0; i < input->size(); ++i)
                (*input)[i] = (float((i * 2654435761U) >> 16) - 32768.F) / 32768.F;
        }
        execute({{mix,{1,2,343980}}, {magnitude,{1,4,2048,336}}},
            {{frequency,{1,4,4,2048,336}}, {time,{1,4,2,343980}}});
        if (!Acceleration::validProbe(net, time))
            throw std::runtime_error("Demucs numerical verification failed");
    }
};
#endif
} // namespace

bool Acceleration::validProbe(Network n, std::span<const float> time)
{
    // RMS of each time-domain source for the deterministic probe, generated
    // with the bundled CPU runtime. Allow 2% for GPU reduction differences.
    static constexpr double expected[][4] = {
        {.06666325, .01973724, .22633661, .00841126},
        {.03925763, .01695675, .20594477, .00493578},
        {.04066533, .01557016, .21978794, .00452017},
        {.03648207, .01378799, .17507376, .00121470}
    };
    if (index(n) >= 4 || time.size() != 2751840) return false;
    for (size_t k = 0; k < 4; ++k) {
        double sum = 0;
        for (double x : time.subspan(k * 687960, 687960)) sum += x * x;
        const double ratio = std::sqrt(sum / 687960) / expected[index(n)][k];
        if (!std::isfinite(ratio) || std::abs(ratio - 1) > .02) return false;
    }
    return true;
}

struct Acceleration::Impl {
    std::string reason;
#ifdef _WIN32
    std::unique_ptr<Runtime> runtime;
#endif
    struct Slot {
        std::string error;
        double load = 0, seconds = 0;
        int calls = 0;
#ifdef _WIN32
        std::future<std::unique_ptr<Session>> pending;
        std::unique_ptr<Session> session;
#endif
    };
    std::array<Slot, names.size()> slots;
#ifdef _WIN32
    std::vector<std::packaged_task<std::unique_ptr<Session>()>> tasks;
    std::atomic_size_t next{};
    std::vector<std::jthread> workers;
#endif
};

Acceleration::Acceleration(const std::filesystem::path& root, Workload job,
    std::int64_t frames, InferenceOptions options) : impl_(std::make_unique<Impl>())
{
    if (!options.directML) { impl_->reason = "CPU requested"; return; }
#ifdef _WIN32
    try {
        auto& state = *impl_;
        state.runtime = std::make_unique<Runtime>(options.adapter);
        for (size_t i = 0; i < names.size(); ++i) {
            const Network n = static_cast<Network>(i);
            if (job == Workload::Explore && n != Network::Explore) continue;
            if (job == Workload::Tempo && n != Network::Beat && n != Network::Explore) continue;
            if (job == Workload::Chords && n != Network::Jiang) continue;
            if (job == Workload::Separation && n > Network::Vocals) continue;
            if (job == Workload::AnalysisWithStems && n <= Network::Vocals) continue;
            auto load = [rt = state.runtime.get(), n, file = root / (std::string(names[i]) + ".onnx"), frames] {
                return std::make_unique<Session>(*rt, n, file, frames);
            };
            // The duration hint here is in 100 Hz drum frames. Let the
            // exact 50 Hz input size decide whether a short song needs a
            // beat session. Avoid speculative compilation in the meantime.
            const bool shortBeat = n == Network::Beat && frames < 3000;
            if (!state.runtime->parallel || job == Workload::Tempo || n == Network::Explore ||
                job == Workload::Chords || shortBeat) {
                state.slots[i].pending = std::async(std::launch::deferred, load);
            } else {
                state.tasks.emplace_back(load);
                state.slots[i].pending = state.tasks.back().get_future();
            }
        }
        if (!state.tasks.empty()) {
            for (int i = 0; i < 2; ++i) {
                state.workers.emplace_back([&state](std::stop_token stop) {
                    while (!stop.stop_requested()) {
                        const size_t task = state.next++;
                        if (task >= state.tasks.size()) break;
                        state.tasks[task](); // packaged_task forwards load errors to the owning thread
                    }
                });
            }
        }
    } catch (const std::exception& e) {
        impl_ = std::make_unique<Impl>();
        impl_->reason = e.what();
    }
#else
    (void)root; (void)job; (void)frames;
    impl_->reason = "DirectML requires Windows";
#endif
}

Acceleration::~Acceleration() = default;

bool Acceleration::available(Network n)
{
#ifdef _WIN32
    auto& slot = impl_->slots.at(index(n));
    if (!slot.error.empty()) return false;
    if (slot.pending.valid()) {
        try {
            slot.session = slot.pending.get();
            slot.load = slot.session->loadSeconds;
        } catch (const std::exception& e) { fallback(n, e.what()); }
    }
    return slot.session != nullptr;
#else
    (void)n;
    return false;
#endif
}

bool Acceleration::run(Network n, std::initializer_list<FloatTensor> inputs,
    std::initializer_list<FloatTensor> outputs)
{
#ifdef _WIN32
    if (!available(n)) return false;
    auto& slot = impl_->slots.at(index(n));
    try {
        const auto start = Clock::now();
        slot.session->execute(inputs, outputs);
        slot.seconds += std::chrono::duration<double>(Clock::now() - start).count();
        ++slot.calls;
        return true;
    } catch (const std::exception& e) { fallback(n, e.what()); }
#else
    (void)n; (void)inputs; (void)outputs;
#endif
    return false;
}

void Acceleration::release(Network n)
{
#ifdef _WIN32
    impl_->slots.at(index(n)).session.reset();
#else
    (void)n;
#endif
}

void Acceleration::fallback(Network n, const std::string& reason)
{
    impl_->slots.at(index(n)).error = reason;
    release(n);
}

const char* Acceleration::device(Network n) const
{
    const auto& s = impl_->slots.at(index(n));
    return s.calls && s.error.empty() ? "directml" : "cpu";
}

const char* Acceleration::device() const
{
    for (const auto& slot : impl_->slots)
        if (slot.calls) return "directml";
    return "cpu";
}

Json Acceleration::diagnostics() const
{
    Json result = Json::object();
    result["device"] = device();
    if (!impl_->reason.empty()) result["reason"] = impl_->reason;
#ifdef _WIN32
    if (impl_->runtime) {
        result["adapter"] = impl_->runtime->adapter;
        result["gpu"] = impl_->runtime->gpu;
        result["runtime"] = impl_->runtime->version;
        result["loader_threads"] = static_cast<int>(impl_->workers.size());
    }
#endif
    for (size_t i = 0; i < names.size(); ++i) {
        const auto& s = impl_->slots[i];
        if (!s.calls && s.error.empty() && !s.load) continue;
        auto& entry = result["models"][names[i]];
        entry["device"] = device(static_cast<Network>(i));
        entry["directml_calls"] = s.calls;
        entry["load_and_probe_seconds"] = s.load;
        entry["directml_seconds"] = s.seconds;
        if (!s.error.empty()) entry["fallback"] = s.error;
    }
    return result;
}
} // namespace jamtaster::native
