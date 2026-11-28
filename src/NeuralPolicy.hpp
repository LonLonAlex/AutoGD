#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace autogd {

// A small, original feed-forward policy network: 4 inputs -> 6 hidden neurons -> 1 output.
// Its initial weights provide a conservative starting policy. Training is online and
// currently uses the outcome of the last selected obstacle as a binary target.
using State = std::array<float, 4>;

class NeuralPolicy {
public:
    static constexpr std::size_t InputCount = 4;
    static constexpr std::size_t HiddenCount = 6;

    NeuralPolicy() {
        // Feature 0: distance to the nearest hazard, normalized by Detection distance.
        // Feature 1: distance to the next hazard after the nearest one.
        // Feature 2: grounded flag.
        // Feature 3: vertical velocity, normalized to approximately [-1, 1].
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

    void train(const State& state, float target, float learningRate) {
        const float lr = std::clamp(learningRate, 0.0001f, 0.1f);
        const auto hidden = forwardHidden(state);
        const float output = predict(state);

        // Binary-cross-entropy with sigmoid output: dL/dz = output - target.
        const float outputDelta = output - std::clamp(target, 0.0f, 1.0f);
        const auto oldOutputWeights = m_w2;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            m_w2[h] -= lr * outputDelta * hidden[h];
        }
        m_b2 -= lr * outputDelta;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            const float hiddenDelta = outputDelta * oldOutputWeights[h] * (1.0f - hidden[h] * hidden[h]);
            for (std::size_t i = 0; i < InputCount; ++i) {
                m_w1[h][i] -= lr * hiddenDelta * state[i];
            }
            m_b1[h] -= lr * hiddenDelta;
        }
    }

private:
    std::array<std::array<float, InputCount>, HiddenCount> m_w1{};
    std::array<float, HiddenCount> m_b1{};
    std::array<float, HiddenCount> m_w2{};
    float m_b2 = 0.0f;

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
};

} // namespace autogd
