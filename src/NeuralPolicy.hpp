#pragma once

#include <Geode/loader/Mod.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace autogd {

inline constexpr std::size_t ObservationObjectCount = 16;
inline constexpr std::size_t FeaturesPerObject = 12;
inline constexpr std::size_t GlobalFeatureCount = 16;

using State = std::array<float, GlobalFeatureCount + ObservationObjectCount * FeaturesPerObject>;

struct Experience {
    State state{};
    float target = 0.0f;
};

class NeuralPolicy {
public:
    static constexpr std::size_t InputCount = GlobalFeatureCount + ObservationObjectCount * FeaturesPerObject;
    static constexpr std::size_t HiddenCount = 32;

    NeuralPolicy() {
        // Small deterministic weights keep the initial policy cautious.
        std::uint64_t seed = 0x9E3779B97F4A7C15ull;
        for (auto& row : m_w1) {
            for (auto& weight : row) {
                weight = randomSigned(seed) * 0.025f;
            }
        }
        for (auto& weight : m_w2) {
            weight = randomSigned(seed) * 0.025f;
        }
        m_b2 = -0.35f;
    }

    bool load() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-brain-v4.bin"
        );
        if (!result) {
            return false;
        }

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint32_t inputCount = 0;
        std::uint32_t hiddenCount = 0;
        std::uint64_t successes = 0;
        std::uint64_t failures = 0;
        std::uint64_t experienceCount = 0;

        if (!readPod(bytes, cursor, magic) ||
            !readPod(bytes, cursor, version) ||
            !readPod(bytes, cursor, inputCount) ||
            !readPod(bytes, cursor, hiddenCount) ||
            !readPod(bytes, cursor, successes) ||
            !readPod(bytes, cursor, failures) ||
            !readPod(bytes, cursor, experienceCount)) {
            return false;
        }

        if (magic != FileMagic || version != FileVersion ||
            inputCount != InputCount || hiddenCount != HiddenCount) {
            return false;
        }

        constexpr std::size_t WeightCount =
            HiddenCount * InputCount + HiddenCount + HiddenCount + 1;
        const std::size_t bytesPerExperience = sizeof(float) * (InputCount + 1);
        if (experienceCount > (bytes.size() - cursor) / bytesPerExperience) {
            return false;
        }
        const std::size_t expectedBytes =
            cursor + WeightCount * sizeof(float) +
            static_cast<std::size_t>(experienceCount) * bytesPerExperience;
        if (expectedBytes != bytes.size()) {
            return false;
        }

        auto w1 = m_w1;
        auto b1 = m_b1;
        auto w2 = m_w2;
        float b2 = 0.0f;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            for (std::size_t i = 0; i < InputCount; ++i) {
                if (!readFiniteFloat(bytes, cursor, w1[h][i])) return false;
            }
        }
        for (auto& value : b1) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        for (auto& value : w2) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        if (!readFiniteFloat(bytes, cursor, b2)) return false;

        std::vector<Experience> experiences;
        experiences.reserve(static_cast<std::size_t>(experienceCount));
        for (std::uint64_t n = 0; n < experienceCount; ++n) {
            Experience item;
            for (auto& feature : item.state) {
                if (!readFiniteFloat(bytes, cursor, feature)) return false;
            }
            if (!readFiniteFloat(bytes, cursor, item.target)) return false;
            item.target = std::clamp(item.target, 0.0f, 1.0f);
            experiences.push_back(item);
        }

        m_w1 = w1;
        m_b1 = b1;
        m_w2 = w2;
        m_b2 = b2;
        m_experiences = std::move(experiences);
        m_successes = successes;
        m_failures = failures;
        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    float predict(const State& state) const {
        const auto hidden = forwardHidden(state);
        float output = m_b2;
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            output += m_w2[h] * hidden[h];
        }
        return sigmoid(output);
    }

    // Every labelled example is retained in the persistent archive.
    // The small replay batch is only a compute budget; it never discards data.
    void learn(const State& state, float target, float learningRate = 0.0045f) {
        target = std::clamp(target, 0.0f, 1.0f);
        m_experiences.push_back(Experience{state, target});

        const auto newest = m_experiences.size() - 1;
        const float lr = std::clamp(learningRate, 0.0001f, 0.02f);
        trainOne(m_experiences[newest], lr);

        const std::size_t replayCount = std::min<std::size_t>(12, m_experiences.size() - 1);
        for (std::size_t i = 0; i < replayCount; ++i) {
            const auto index = static_cast<std::size_t>(nextRandom() % m_experiences.size());
            if (index == newest) continue;
            trainOne(m_experiences[index], lr * 0.35f);
        }

        m_dirty = true;
        ++m_unsavedExamples;
    }

    void recordOutcome(bool survived) {
        if (survived) ++m_successes;
        else ++m_failures;
        m_dirty = true;
    }

    bool save() {
        if (!m_dirty) return true;

        geode::ByteVector bytes;
        constexpr std::size_t FixedFloats =
            HiddenCount * InputCount + HiddenCount + HiddenCount + 1;
        const std::size_t bytesPerExperience = sizeof(float) * (InputCount + 1);
        if (m_experiences.size() >
            (std::numeric_limits<std::size_t>::max() - 64 - FixedFloats * sizeof(float)) /
                bytesPerExperience) {
            return false;
        }

        bytes.reserve(
            64 + FixedFloats * sizeof(float) +
            m_experiences.size() * bytesPerExperience
        );

        appendPod(bytes, FileMagic);
        appendPod(bytes, FileVersion);
        appendPod(bytes, static_cast<std::uint32_t>(InputCount));
        appendPod(bytes, static_cast<std::uint32_t>(HiddenCount));
        appendPod(bytes, m_successes);
        appendPod(bytes, m_failures);
        appendPod(bytes, static_cast<std::uint64_t>(m_experiences.size()));

        for (const auto& row : m_w1) {
            for (float value : row) appendPod(bytes, value);
        }
        for (float value : m_b1) appendPod(bytes, value);
        for (float value : m_w2) appendPod(bytes, value);
        appendPod(bytes, m_b2);

        for (const auto& item : m_experiences) {
            for (float value : item.state) appendPod(bytes, value);
            appendPod(bytes, item.target);
        }

        auto writeResult = geode::utils::file::writeBinarySafe(
            geode::Mod::get()->getPersistentDir() / "autogd-brain-v3.bin",
            bytes
        );
        if (!writeResult) {
            return false;
        }

        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    std::uint64_t successCount() const { return m_successes; }
    std::uint64_t failureCount() const { return m_failures; }
    std::size_t sampleCount() const { return m_experiences.size(); }
    std::size_t unsavedCount() const { return m_unsavedExamples; }
    bool ready() const { return m_experiences.size() >= 16; }

private:
    static constexpr std::uint32_t FileMagic = 0x34444741; // AGD4
    static constexpr std::uint32_t FileVersion = 4;

    std::array<std::array<float, InputCount>, HiddenCount> m_w1{};
    std::array<float, HiddenCount> m_b1{};
    std::array<float, HiddenCount> m_w2{};
    float m_b2 = 0.0f;

    std::vector<Experience> m_experiences;
    std::uint64_t m_successes = 0;
    std::uint64_t m_failures = 0;
    std::uint64_t m_rng = 0xD1B54A32D192ED03ull;
    std::size_t m_unsavedExamples = 0;
    bool m_dirty = false;

    template <class T>
    static void appendPod(geode::ByteVector& bytes, const T& value) {
        const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
        bytes.insert(bytes.end(), begin, begin + sizeof(T));
    }

    template <class T>
    static bool readPod(
        const geode::ByteVector& bytes,
        std::size_t& cursor,
        T& value
    ) {
        if (cursor > bytes.size() || sizeof(T) > bytes.size() - cursor) {
            return false;
        }
        std::memcpy(&value, bytes.data() + cursor, sizeof(T));
        cursor += sizeof(T);
        return true;
    }

    static bool readFiniteFloat(
        const geode::ByteVector& bytes,
        std::size_t& cursor,
        float& value
    ) {
        return readPod(bytes, cursor, value) && std::isfinite(value);
    }

    static float randomSigned(std::uint64_t& seed) {
        seed ^= seed >> 12;
        seed ^= seed << 25;
        seed ^= seed >> 27;
        const auto value = seed * 0x2545F4914F6CDD1Dull;
        const auto mantissa = static_cast<std::uint32_t>(value >> 40);
        return (static_cast<float>(mantissa) / 8388607.5f) - 1.0f;
    }

    std::uint64_t nextRandom() {
        m_rng ^= m_rng >> 12;
        m_rng ^= m_rng << 25;
        m_rng ^= m_rng >> 27;
        return m_rng * 0x2545F4914F6CDD1Dull;
    }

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

    void trainOne(const Experience& item, float learningRate) {
        const auto hidden = forwardHidden(item.state);
        float outputRaw = m_b2;
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            outputRaw += m_w2[h] * hidden[h];
        }

        const float output = sigmoid(outputRaw);
        const float outputDelta = output - item.target;
        const auto oldOutputWeights = m_w2;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            m_w2[h] -= learningRate * outputDelta * hidden[h];
        }
        m_b2 -= learningRate * outputDelta;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            const float hiddenDelta =
                outputDelta * oldOutputWeights[h] *
                (1.0f - hidden[h] * hidden[h]);
            for (std::size_t i = 0; i < InputCount; ++i) {
                m_w1[h][i] -= learningRate * hiddenDelta * item.state[i];
            }
            m_b1[h] -= learningRate * hiddenDelta;
        }
    }
};

} // namespace autogd
