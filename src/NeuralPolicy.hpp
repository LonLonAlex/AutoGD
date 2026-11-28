#pragma once

#include <Geode/loader/Mod.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace autogd {

using State = std::array<float, 4>;

struct Experience {
    State state{};
    float target = 0.0f;
};

class NeuralPolicy {
public:
    static constexpr std::size_t InputCount = 4;
    static constexpr std::size_t HiddenCount = 6;
    static constexpr std::size_t MemoryCapacity = 64;

    NeuralPolicy() {
        // Inputs: nearest obstacle distance, next obstacle gap, grounded state,
        // and normalized vertical velocity. This is currently a cube/spike model.
        m_w1[0] = {-4.5f, -0.15f, 0.0f, 0.0f};
        m_b1[0] = 2.0f;

        m_w1[1] = {0.0f, 0.0f, 4.0f, 0.0f};
        m_b1[1] = -2.0f;

        m_w1[2] = {0.0f, -2.2f, 1.0f, 0.0f};
        m_b1[2] = 0.7f;

        m_w1[3] = {0.0f, 0.0f, 0.0f, 1.0f};
        m_b1[3] = 0.0f;

        m_w1[4] = {-1.0f, 0.8f, 0.5f, 0.0f};
        m_b1[4] = 0.0f;

        m_w1[5] = {0.0f, 0.0f, 1.0f, -0.25f};
        m_b1[5] = 0.0f;

        m_w2 = {2.15f, 2.25f, 0.25f, 0.0f, 0.1f, 0.0f};
        m_b2 = -2.25f;
    }

    float predict(const State& state) const {
        const auto hidden = forwardHidden(state);
        float value = m_b2;
        for (std::size_t i = 0; i < HiddenCount; ++i) {
            value += m_w2[i] * hidden[i];
        }
        return sigmoid(value);
    }

    // Loads the neural weights and recent experience from Geode's per-mod
    // save data. The same model is shared across levels and game sessions.
    bool load() {
        const auto saved = geode::Mod::get()->getSavedValue<std::vector<float>>(
            "learning-data-v2",
            std::vector<float>{}
        );

        // Layout: version, pass count, death count, w1, b1, w2, b2,
        // memory count, then (4 input features + desired output) per sample.
        constexpr std::size_t FixedSize =
            1 + 1 + 1 + (HiddenCount * InputCount) + HiddenCount +
            HiddenCount + 1 + 1;

        if (saved.size() < FixedSize || saved[0] != 2.0f) {
            return false;
        }

        std::size_t cursor = 1;
        const float successes = saved[cursor++];
        const float failures = saved[cursor++];
        if (!std::isfinite(successes) || !std::isfinite(failures) ||
            successes < 0.0f || failures < 0.0f) {
            return false;
        }

        auto w1 = m_w1;
        auto b1 = m_b1;
        auto w2 = m_w2;
        float b2 = m_b2;

        const auto readFinite = [&saved, &cursor](float& value) {
            if (cursor >= saved.size() || !std::isfinite(saved[cursor])) {
                return false;
            }
            value = saved[cursor++];
            return true;
        };

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            for (std::size_t i = 0; i < InputCount; ++i) {
                if (!readFinite(w1[h][i])) return false;
            }
        }
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            if (!readFinite(b1[h])) return false;
        }
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            if (!readFinite(w2[h])) return false;
        }
        if (!readFinite(b2)) return false;

        if (cursor >= saved.size() || !std::isfinite(saved[cursor])) {
            return false;
        }
        const float memoryCountValue = saved[cursor++];
        if (memoryCountValue < 0.0f ||
            memoryCountValue > static_cast<float>(MemoryCapacity)) {
            return false;
        }
        const auto memoryCount = static_cast<std::size_t>(memoryCountValue);
        if (saved.size() != FixedSize + memoryCount * (InputCount + 1)) {
            return false;
        }

        std::array<Experience, MemoryCapacity> memory{};
        for (std::size_t sample = 0; sample < memoryCount; ++sample) {
            for (std::size_t feature = 0; feature < InputCount; ++feature) {
                if (!readFinite(memory[sample].state[feature])) return false;
            }
            if (!readFinite(memory[sample].target)) return false;
            memory[sample].target = std::clamp(memory[sample].target, 0.0f, 1.0f);
        }

        m_w1 = w1;
        m_b1 = b1;
        m_w2 = w2;
        m_b2 = b2;
        m_memory = memory;
        m_memorySize = memoryCount;
        m_memoryCursor = memoryCount % MemoryCapacity;
        m_successes = static_cast<std::uint32_t>(std::min(successes, 1000000000.0f));
        m_failures = static_cast<std::uint32_t>(std::min(failures, 1000000000.0f));
        return true;
    }

    // target = whether the same action should be repeated.
    // survived is separate for clear OK/FAIL statistics.
    void train(const State& state, float target, bool survived, float learningRate) {
        target = std::clamp(target, 0.0f, 1.0f);

        m_memory[m_memoryCursor] = Experience{state, target};
        m_memoryCursor = (m_memoryCursor + 1) % MemoryCapacity;
        m_memorySize = std::min(m_memorySize + 1, MemoryCapacity);

        if (survived) {
            ++m_successes;
        } else {
            ++m_failures;
        }

        const float lr = std::clamp(learningRate, 0.0001f, 0.05f);

        // Replay the most recent experiences after each new result. This lets
        // lessons from one level influence similar obstacles on another level.
        const std::size_t replayCount = std::min<std::size_t>(m_memorySize, 4);
        for (std::size_t i = 0; i < replayCount; ++i) {
            const std::size_t index =
                (m_memoryCursor + MemoryCapacity - 1 - i) % MemoryCapacity;
            const float replayRate = (i == 0) ? lr : lr * 0.35f;
            trainOne(m_memory[index].state, m_memory[index].target, replayRate);
        }

        save();
    }

    void save() const {
        std::vector<float> data;
        data.reserve(41 + m_memorySize * (InputCount + 1));

        data.push_back(2.0f);
        data.push_back(static_cast<float>(m_successes));
        data.push_back(static_cast<float>(m_failures));

        for (const auto& row : m_w1) {
            for (float value : row) data.push_back(value);
        }
        for (float value : m_b1) data.push_back(value);
        for (float value : m_w2) data.push_back(value);
        data.push_back(m_b2);

        data.push_back(static_cast<float>(m_memorySize));

        const std::size_t oldest =
            (m_memoryCursor + MemoryCapacity - m_memorySize) % MemoryCapacity;
        for (std::size_t i = 0; i < m_memorySize; ++i) {
            const auto& sample = m_memory[(oldest + i) % MemoryCapacity];
            for (float feature : sample.state) data.push_back(feature);
            data.push_back(sample.target);
        }

        geode::Mod::get()->setSavedValue("learning-data-v2", data);
    }

    std::uint32_t successCount() const { return m_successes; }
    std::uint32_t failureCount() const { return m_failures; }
    std::size_t sampleCount() const { return m_memorySize; }

private:
    std::array<std::array<float, InputCount>, HiddenCount> m_w1{};
    std::array<float, HiddenCount> m_b1{};
    std::array<float, HiddenCount> m_w2{};
    float m_b2 = 0.0f;

    std::array<Experience, MemoryCapacity> m_memory{};
    std::size_t m_memorySize = 0;
    std::size_t m_memoryCursor = 0;
    std::uint32_t m_successes = 0;
    std::uint32_t m_failures = 0;

    static float sigmoid(float value) {
        value = std::clamp(value, -16.0f, 16.0f);
        return 1.0f / (1.0f + std::exp(-value));
    }

    std::array<float, HiddenCount> forwardHidden(const State& state) const {
        std::array<float, HiddenCount> hidden{};
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            float value = m_b1[h];
            for (std::size_t i = 0; i < InputCount; ++i) {
                value += m_w1[h][i] * state[i];
            }
            hidden[h] = std::tanh(value);
        }
        return hidden;
    }

    void trainOne(const State& state, float target, float learningRate) {
        const float lr = std::clamp(learningRate, 0.0001f, 0.05f);
        const auto hidden = forwardHidden(state);
        const float output = predict(state);
        const float outputDelta = output - std::clamp(target, 0.0f, 1.0f);
        const auto oldOutputWeights = m_w2;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            m_w2[h] -= lr * outputDelta * hidden[h];
        }
        m_b2 -= lr * outputDelta;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            const float hiddenDelta =
                outputDelta * oldOutputWeights[h] * (1.0f - hidden[h] * hidden[h]);
            for (std::size_t i = 0; i < InputCount; ++i) {
                m_w1[h][i] -= lr * hiddenDelta * state[i];
            }
            m_b1[h] -= lr * hiddenDelta;
        }
    }
};

} // namespace autogd
