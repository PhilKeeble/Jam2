#include "OnnxModel.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace jamtaster::native {
namespace {

std::size_t elementCount(const std::vector<std::int64_t>& shape)
{
    std::size_t result = 1;
    for (const auto dimension : shape) {
        if (dimension <= 0) throw std::runtime_error("runtime tensor shape is not concrete");
        const auto value = static_cast<std::size_t>(dimension);
        if (value > (std::numeric_limits<std::size_t>::max)() / result) {
            throw std::length_error("tensor shape is too large");
        }
        result *= value;
    }
    return result;
}

} // namespace

OnnxModel::OnnxModel(const std::filesystem::path& path, int threads)
    : environment_(ORT_LOGGING_LEVEL_WARNING, "jamtaster-native")
{
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("ONNX model is missing: " + path.string());
    }
    options_.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    options_.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    options_.SetInterOpNumThreads(1);
    if (threads > 0) options_.SetIntraOpNumThreads(threads);
    session_ = std::make_unique<Ort::Session>(environment_, path.c_str(), options_);
    inputs_ = describe(*session_, true);
    outputs_ = describe(*session_, false);
    if (inputs_.size() != 1) {
        throw std::runtime_error("native lab currently requires a one-input ONNX graph");
    }
}

const std::vector<TensorDescription>& OnnxModel::inputs() const noexcept
{
    return inputs_;
}

const std::vector<TensorDescription>& OnnxModel::outputs() const noexcept
{
    return outputs_;
}

std::vector<TensorResult> OnnxModel::run(
    const std::vector<float>& values,
    const std::vector<std::int64_t>& shape)
{
    if (elementCount(shape) != values.size()) {
        throw std::runtime_error("ONNX input shape does not match its values");
    }
    std::vector<float> mutableValues(values);
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    auto tensor = Ort::Value::CreateTensor<float>(
        memory, mutableValues.data(), mutableValues.size(), shape.data(), shape.size());
    const char* inputNames[] = {inputs_.front().name.c_str()};
    std::vector<const char*> outputNames;
    outputNames.reserve(outputs_.size());
    for (const auto& output : outputs_) outputNames.push_back(output.name.c_str());
    auto valuesOut = session_->Run(
        Ort::RunOptions{nullptr}, inputNames, &tensor, 1,
        outputNames.data(), outputNames.size());
    std::vector<TensorResult> result;
    result.reserve(valuesOut.size());
    for (std::size_t index = 0; index < valuesOut.size(); ++index) {
        const auto info = valuesOut[index].GetTensorTypeAndShapeInfo();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
            throw std::runtime_error("ONNX output is not float32: " + outputs_[index].name);
        }
        TensorResult output;
        output.name = outputs_[index].name;
        output.shape = info.GetShape();
        const std::size_t count = elementCount(output.shape);
        const float* data = valuesOut[index].GetTensorData<float>();
        output.values.assign(data, data + count);
        result.push_back(std::move(output));
    }
    return result;
}

std::string OnnxModel::runtimeVersion()
{
    return OrtGetApiBase()->GetVersionString();
}

std::vector<TensorDescription> OnnxModel::describe(Ort::Session& session, bool input)
{
    Ort::AllocatorWithDefaultOptions allocator;
    const std::size_t count = input ? session.GetInputCount() : session.GetOutputCount();
    std::vector<TensorDescription> result;
    result.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        auto name = input
            ? session.GetInputNameAllocated(index, allocator)
            : session.GetOutputNameAllocated(index, allocator);
        const auto type = input
            ? session.GetInputTypeInfo(index)
            : session.GetOutputTypeInfo(index);
        const auto tensor = type.GetTensorTypeAndShapeInfo();
        result.push_back(TensorDescription{
            name.get(), tensor.GetShape(), tensor.GetElementType()});
    }
    return result;
}

AnalysisModel::AnalysisModel(const std::filesystem::path& path, int threads,
    Acceleration* acceleration, Network network)
    : path_(path), threads_(threads), acceleration_(acceleration), network_(network)
{
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("ONNX model is missing: " + path.string());
    if (!accelerated()) cpu();
}

bool AnalysisModel::accelerated() const
{
    return acceleration_ && acceleration_->available(network_);
}

OnnxModel& AnalysisModel::cpu()
{
    if (!cpu_) {
        cpu_ = std::make_unique<OnnxModel>(path_, threads_);
        if (network_ == Network::Beat && cpu_->outputs().size() != 2)
            throw std::runtime_error("Beat This graph must expose beat and downbeat outputs");
    }
    return *cpu_;
}

std::vector<TensorResult> AnalysisModel::run(std::vector<float>& values,
    const std::vector<std::int64_t>& shape)
{
    if (elementCount(shape) != values.size()) throw std::runtime_error("Incorrect input size");
    if (!accelerated()) return cpu().run(values, shape);
    auto tensor = [](const char* name, std::vector<int64_t> dimensions) {
        return TensorResult{name, dimensions, std::vector<float>(elementCount(dimensions))};
    };
    auto view = [](TensorResult& r) { return FloatTensor{r.values, r.shape}; };
    const FloatTensor input{values, shape};
    std::vector<TensorResult> result;
    switch (network_) {
    case Network::Explore:
        result.push_back(tensor("tatum", {1,1500}));
        result.push_back(tensor("states", {1,1500,280}));
        if (acceleration_->run(network_, {input}, {view(result[0]), view(result[1])})) return result;
        break;
    case Network::Beat:
        // A shorter final window must retain its original attention context.
        if (shape.at(1) != 1500) {
            acceleration_->fallback(network_, "Short beat window");
            break;
        }
        result.push_back(tensor("beat", {1,1500}));
        result.push_back(tensor("downbeat", {1,1500}));
        if (acceleration_->run(network_, {input}, {view(result[0]), view(result[1])})) return result;
        break;
    case Network::Jiang:
        result.push_back(tensor("probabilities", {1000,100}));
        if (acceleration_->run(network_, {input}, {view(result[0])})) return result;
        break;
    case Network::Pitch:
        result.push_back(tensor("StatefulPartitionedCall:2", {8,172,88}));
        result.push_back(tensor("StatefulPartitionedCall:1", {8,172,88}));
        result.push_back(tensor("StatefulPartitionedCall:0", {8,172,264}));
        if (acceleration_->run(network_, {input}, {view(result[0]), view(result[1]), view(result[2])}))
            return result;
        // Let the caller retry this batch one window at a time.
        return {};
    case Network::DrumFeatures: {
        auto features = tensor("/Reshape_output_0", {1,shape.at(1),640});
        if (acceleration_->run(network_, {input}, {view(features)})) {
            try {
                OnnxModel recurrent(path_.parent_path() / "adtof_rnn.onnx",
                    threads_ > 0 ? std::min(threads_, 4) : 4);
                auto probabilities = recurrent.run(features.values, features.shape);
                if (probabilities.size() == 1 && probabilities[0].values.size() == size_t(shape.at(1)) * 5 &&
                    std::all_of(probabilities[0].values.begin(), probabilities[0].values.end(),
                        [](float x) { return x >= 0 && x <= 1; })) return probabilities;
                throw std::runtime_error("Invalid drum probabilities");
            } catch (const std::exception& e) { acceleration_->fallback(network_, e.what()); }
        }
        break;
    }
    default: throw std::logic_error("Unexpected analysis network");
    }
    return cpu().run(values, shape);
}

} // namespace jamtaster::native
