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
#include <utility>
#include <vector>

namespace autogd {

inline constexpr std::size_t ObservationObjectCount = 24;
inline constexpr std::size_t FeaturesPerObject = 12;
inline constexpr std::size_t GlobalFeatureCount = 16;
inline constexpr std::size_t ActionHistoryCount = 8;
inline constexpr std::size_t FeaturesPerAction = 4;
inline constexpr std::size_t ActionHistoryFeatureCount = ActionHistoryCount * FeaturesPerAction;

using State = std::array<float,
    GlobalFeatureCount + ActionHistoryFeatureCount +
    ObservationObjectCount * FeaturesPerObject>;

struct ActionMemory {
    float distance = 0.0f;
    float holdFrames = 0.0f;
    float pressed = 0.0f;
    float outcome = 0.0f;
};

struct PolicyDecision {
    int action = 0;                 // 0 = wait/release, 1 = jump/press
    float oldLogProbability = 0.0f;
    float value = 0.0f;
    float jumpProbability = 0.0f;
};

struct RolloutStep {
    State state{};
    int action = 0;
    float oldLogProbability = 0.0f;
    float value = 0.0f;
};

namespace ppo_detail {

template <class T>
void appendPod(geode::ByteVector& bytes, const T& value) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(T));
}

template <class T>
bool readPod(const geode::ByteVector& bytes, std::size_t& cursor, T& value) {
    if (cursor > bytes.size() || sizeof(T) > bytes.size() - cursor) return false;
    std::memcpy(&value, bytes.data() + cursor, sizeof(T));
    cursor += sizeof(T);
    return true;
}

inline bool readFiniteFloat(
    const geode::ByteVector& bytes,
    std::size_t& cursor,
    float& value
) {
    return readPod(bytes, cursor, value) && std::isfinite(value);
}

inline float randomSigned(std::uint64_t& seed) {
    seed ^= seed >> 12;
    seed ^= seed << 25;
    seed ^= seed >> 27;
    const auto value = seed * 0x2545F4914F6CDD1Dull;
    const auto mantissa = static_cast<std::uint32_t>(value >> 40);
    return (static_cast<float>(mantissa) / 8388607.5f) - 1.0f;
}

} // namespace ppo_detail

// Small fully-connected network used by the PPO actor and critic.
// The networks are intentionally independent, as in the GeoDashML PPO layout.
template <std::size_t OutputCount>
class PPOModel {
public:
    static constexpr std::size_t InputCount = State{}.size();
    static constexpr std::size_t HiddenCount = 64;
    static constexpr std::size_t W1Offset = 0;
    static constexpr std::size_t B1Offset = HiddenCount * InputCount;
    static constexpr std::size_t W2Offset = B1Offset + HiddenCount;
    static constexpr std::size_t B2Offset = W2Offset + OutputCount * HiddenCount;
    static constexpr std::size_t ParameterCount = B2Offset + OutputCount;

    struct ForwardResult {
        std::array<float, HiddenCount> hidden{};
        std::array<float, OutputCount> output{};
    };

    void initialize(
        std::uint64_t seed,
        const std::array<float, OutputCount>& outputBias
    ) {
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            for (std::size_t i = 0; i < InputCount; ++i) {
                m_parameters[W1Offset + h * InputCount + i] =
                    ppo_detail::randomSigned(seed) * 0.0125f;
            }
            m_parameters[B1Offset + h] = 0.0f;
        }
        for (std::size_t o = 0; o < OutputCount; ++o) {
            for (std::size_t h = 0; h < HiddenCount; ++h) {
                m_parameters[W2Offset + o * HiddenCount + h] =
                    ppo_detail::randomSigned(seed) * 0.01f;
            }
            m_parameters[B2Offset + o] = outputBias[o];
        }
    }

    ForwardResult evaluate(const State& state) const {
        ForwardResult result;
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            float sum = m_parameters[B1Offset + h];
            const auto row = W1Offset + h * InputCount;
            for (std::size_t i = 0; i < InputCount; ++i) {
                sum += m_parameters[row + i] * state[i];
            }
            result.hidden[h] = std::tanh(sum);
        }

        for (std::size_t o = 0; o < OutputCount; ++o) {
            float sum = m_parameters[B2Offset + o];
            const auto row = W2Offset + o * HiddenCount;
            for (std::size_t h = 0; h < HiddenCount; ++h) {
                sum += m_parameters[row + h] * result.hidden[h];
            }
            result.output[o] = sum;
        }
        return result;
    }

    void accumulateGradient(
        const State& state,
        const ForwardResult& forward,
        const std::array<float, OutputCount>& outputGradient,
        std::array<float, ParameterCount>& gradient
    ) const {
        std::array<float, HiddenCount> hiddenGradient{};

        for (std::size_t o = 0; o < OutputCount; ++o) {
            gradient[B2Offset + o] += outputGradient[o];
            const auto row = W2Offset + o * HiddenCount;
            for (std::size_t h = 0; h < HiddenCount; ++h) {
                gradient[row + h] += outputGradient[o] * forward.hidden[h];
                hiddenGradient[h] += outputGradient[o] * m_parameters[row + h];
            }
        }

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            const float delta = hiddenGradient[h] *
                (1.0f - forward.hidden[h] * forward.hidden[h]);
            gradient[B1Offset + h] += delta;
            const auto row = W1Offset + h * InputCount;
            for (std::size_t i = 0; i < InputCount; ++i) {
                gradient[row + i] += delta * state[i];
            }
        }
    }

    void applyGradient(
        const std::array<float, ParameterCount>& gradient,
        float scale,
        float learningRate
    ) {
        double normSquared = 0.0;
        for (float value : gradient) {
            const double scaled = static_cast<double>(value * scale);
            normSquared += scaled * scaled;
        }

        const float norm = static_cast<float>(std::sqrt(normSquared));
        const float clipScale = norm > 0.5f ? 0.5f / norm : 1.0f;

        ++m_adamStep;
        const float correction1 = 1.0f -
            std::pow(0.9f, static_cast<float>(m_adamStep));
        const float correction2 = 1.0f -
            std::pow(0.999f, static_cast<float>(m_adamStep));

        for (std::size_t i = 0; i < ParameterCount; ++i) {
            const float g = gradient[i] * scale * clipScale;
            m_firstMoment[i] = 0.9f * m_firstMoment[i] + 0.1f * g;
            m_secondMoment[i] = 0.999f * m_secondMoment[i] + 0.001f * g * g;

            const float first = m_firstMoment[i] / std::max(correction1, 1.0e-8f);
            const float second = m_secondMoment[i] / std::max(correction2, 1.0e-8f);
            m_parameters[i] -= learningRate * first /
                (std::sqrt(second) + 1.0e-8f);
        }
    }

    void saveTo(geode::ByteVector& bytes) const {
        for (float value : m_parameters) ppo_detail::appendPod(bytes, value);
        for (float value : m_firstMoment) ppo_detail::appendPod(bytes, value);
        for (float value : m_secondMoment) ppo_detail::appendPod(bytes, value);
        ppo_detail::appendPod(bytes, m_adamStep);
    }

    bool loadFrom(const geode::ByteVector& bytes, std::size_t& cursor) {
        for (auto& value : m_parameters) {
            if (!ppo_detail::readFiniteFloat(bytes, cursor, value)) return false;
        }
        for (auto& value : m_firstMoment) {
            if (!ppo_detail::readFiniteFloat(bytes, cursor, value)) return false;
        }
        for (auto& value : m_secondMoment) {
            if (!ppo_detail::readFiniteFloat(bytes, cursor, value)) return false;
        }
        return ppo_detail::readPod(bytes, cursor, m_adamStep);
    }

private:
    std::array<float, ParameterCount> m_parameters{};
    std::array<float, ParameterCount> m_firstMoment{};
    std::array<float, ParameterCount> m_secondMoment{};
    std::uint64_t m_adamStep = 0;
};

class PPOPolicy {
public:
    static constexpr std::size_t InputCount = State{}.size();
    static constexpr std::size_t HiddenCount = PPOModel<2>::HiddenCount;
    static constexpr float Gamma = 0.99f;
    static constexpr float GaeLambda = 0.95f;
    static constexpr float ClipRange = 0.20f;
    static constexpr float EntropyCoefficient = 0.01f;
    static constexpr float LearningRate = 0.0003f;
    static constexpr int TrainingEpochs = 4;

    PPOPolicy() {
        // Begin cautiously: wait has a higher initial probability than jump.
        m_actor.initialize(
            0xA0761D6478BD642Full,
            std::array<float, 2>{0.0f, -1.10f}
        );
        m_critic.initialize(
            0xE7037ED1A0B428DBull,
            std::array<float, 1>{0.0f}
        );
    }

    bool load() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-ppo-v1.bin"
        );
        if (!result) return false;

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint32_t inputCount = 0;
        std::uint32_t hiddenCount = 0;
        std::uint32_t historyCount = 0;
        std::uint32_t historyHead = 0;

        if (!ppo_detail::readPod(bytes, cursor, magic) ||
            !ppo_detail::readPod(bytes, cursor, version) ||
            !ppo_detail::readPod(bytes, cursor, inputCount) ||
            !ppo_detail::readPod(bytes, cursor, hiddenCount) ||
            !ppo_detail::readPod(bytes, cursor, m_successes) ||
            !ppo_detail::readPod(bytes, cursor, m_failures) ||
            !ppo_detail::readPod(bytes, cursor, m_decisions) ||
            !ppo_detail::readPod(bytes, cursor, m_updates) ||
            !ppo_detail::readPod(bytes, cursor, historyCount) ||
            !ppo_detail::readPod(bytes, cursor, historyHead) ||
            !ppo_detail::readPod(bytes, cursor, m_rng)) {
            return false;
        }

        if (magic != FileMagic || version != FileVersion ||
            inputCount != InputCount || hiddenCount != HiddenCount ||
            historyCount > ActionHistoryCount || historyHead >= ActionHistoryCount) {
            return false;
        }

        if (!m_actor.loadFrom(bytes, cursor) ||
            !m_critic.loadFrom(bytes, cursor)) {
            return false;
        }

        auto history = m_actionHistory;
        for (auto& action : history) {
            if (!ppo_detail::readFiniteFloat(bytes, cursor, action.distance) ||
                !ppo_detail::readFiniteFloat(bytes, cursor, action.holdFrames) ||
                !ppo_detail::readFiniteFloat(bytes, cursor, action.pressed) ||
                !ppo_detail::readFiniteFloat(bytes, cursor, action.outcome)) {
                return false;
            }
        }
        if (cursor != bytes.size()) return false;

        m_actionHistory = history;
        m_historyCount = historyCount;
        m_historyHead = historyHead;
        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    PolicyDecision chooseAction(const State& state, bool explore) {
        const auto actor = m_actor.evaluate(state);
        const auto probabilities = softmax(actor.output);
        const auto critic = m_critic.evaluate(state);

        int action = 0;
        if (explore) {
            action = randomUnit() < probabilities[1] ? 1 : 0;
        } else {
            action = probabilities[1] >= probabilities[0] ? 1 : 0;
        }

        return {
            action,
            std::log(std::max(probabilities[static_cast<std::size_t>(action)], 1.0e-8f)),
            critic.output[0],
            probabilities[1]
        };
    }

    float jumpProbability(const State& state) const {
        return softmax(m_actor.evaluate(state).output)[1];
    }

    // One rollout is the ordered sequence of policy decisions for one
    // obstacle. The terminal reward is propagated through the sequence by GAE.
    void trainRollout(const std::vector<RolloutStep>& rollout, bool survived) {
        if (rollout.empty()) return;

        struct TrainingItem {
            State state{};
            int action = 0;
            float oldLogProbability = 0.0f;
            float oldValue = 0.0f;
            float reward = 0.0f;
            float advantage = 0.0f;
            float targetValue = 0.0f;
        };

        std::vector<TrainingItem> batch;
        batch.reserve(rollout.size());
        for (std::size_t i = 0; i < rollout.size(); ++i) {
            TrainingItem item;
            item.state = rollout[i].state;
            item.action = std::clamp(rollout[i].action, 0, 1);
            item.oldLogProbability = rollout[i].oldLogProbability;
            item.oldValue = rollout[i].value;
            // Small decision cost encourages timely actions instead of waiting forever.
            item.reward = -0.0015f;
            if (i + 1 == rollout.size()) {
                item.reward += survived ? 1.0f : -1.0f;
            }
            batch.push_back(std::move(item));
        }

        float nextValue = 0.0f;
        float gae = 0.0f;
        for (std::size_t reverse = batch.size(); reverse > 0; --reverse) {
            auto& item = batch[reverse - 1];
            const float continuation = reverse == batch.size() ? 0.0f : 1.0f;
            const float delta = item.reward +
                Gamma * continuation * nextValue - item.oldValue;
            gae = delta + Gamma * GaeLambda * continuation * gae;
            item.advantage = gae;
            item.targetValue = gae + item.oldValue;
            nextValue = item.oldValue;
        }

        if (batch.size() > 1) {
            float mean = 0.0f;
            for (const auto& item : batch) mean += item.advantage;
            mean /= static_cast<float>(batch.size());

            float variance = 0.0f;
            for (const auto& item : batch) {
                const float difference = item.advantage - mean;
                variance += difference * difference;
            }
            variance /= static_cast<float>(batch.size());
            const float standardDeviation = std::sqrt(variance);
            if (standardDeviation > 1.0e-6f) {
                for (auto& item : batch) {
                    item.advantage =
                        (item.advantage - mean) / (standardDeviation + 1.0e-8f);
                }
            }
        }

        for (int epoch = 0; epoch < TrainingEpochs; ++epoch) {
            std::array<float, PPOModel<2>::ParameterCount> actorGradient{};
            std::array<float, PPOModel<1>::ParameterCount> criticGradient{};

            for (const auto& item : batch) {
                const auto actor = m_actor.evaluate(item.state);
                const auto probabilities = softmax(actor.output);
                const auto actionIndex = static_cast<std::size_t>(item.action);
                const float newLogProbability =
                    std::log(std::max(probabilities[actionIndex], 1.0e-8f));
                const float ratio = std::exp(std::clamp(
                    newLogProbability - item.oldLogProbability,
                    -10.0f,
                    10.0f
                ));

                float lossGradientByLogProbability = -ratio * item.advantage;
                const bool clippedPositive =
                    item.advantage > 0.0f && ratio > 1.0f + ClipRange;
                const bool clippedNegative =
                    item.advantage < 0.0f && ratio < 1.0f - ClipRange;
                if (clippedPositive || clippedNegative) {
                    lossGradientByLogProbability = 0.0f;
                }

                float entropy = 0.0f;
                for (float probability : probabilities) {
                    const float safeProbability = std::max(probability, 1.0e-8f);
                    entropy -= safeProbability * std::log(safeProbability);
                }

                std::array<float, 2> actorOutputGradient{};
                for (std::size_t action = 0; action < 2; ++action) {
                    const float probability = probabilities[action];
                    const float logProbability =
                        std::log(std::max(probability, 1.0e-8f));
                    const float selected = action == actionIndex ? 1.0f : 0.0f;
                    actorOutputGradient[action] =
                        lossGradientByLogProbability * (selected - probability) +
                        EntropyCoefficient * probability * (logProbability + entropy);
                }
                m_actor.accumulateGradient(
                    item.state, actor, actorOutputGradient, actorGradient
                );

                const auto critic = m_critic.evaluate(item.state);
                const std::array<float, 1> criticOutputGradient = {
                    critic.output[0] - item.targetValue
                };
                m_critic.accumulateGradient(
                    item.state, critic, criticOutputGradient, criticGradient
                );
            }

            const float gradientScale = 1.0f / static_cast<float>(batch.size());
            m_actor.applyGradient(actorGradient, gradientScale, LearningRate);
            m_critic.applyGradient(criticGradient, gradientScale, LearningRate);
        }

        m_decisions += static_cast<std::uint64_t>(rollout.size());
        ++m_updates;
        m_dirty = true;
        ++m_unsavedExamples;
    }

    std::array<float, ActionHistoryFeatureCount> historyFeatures() const {
        std::array<float, ActionHistoryFeatureCount> features{};
        const std::size_t first = m_historyCount == ActionHistoryCount
            ? m_historyHead
            : 0;
        for (std::size_t slot = 0; slot < m_historyCount; ++slot) {
            const auto& action =
                m_actionHistory[(first + slot) % ActionHistoryCount];
            const auto base = slot * FeaturesPerAction;
            features[base + 0] = action.distance;
            features[base + 1] = action.holdFrames;
            features[base + 2] = action.pressed;
            features[base + 3] = action.outcome;
        }
        return features;
    }

    void rememberAction(float distance, int holdFrames, bool pressed, bool survived) {
        auto& action = m_actionHistory[m_historyHead];
        action.distance = std::clamp(distance / 1800.0f, 0.0f, 1.5f);
        action.holdFrames = std::clamp(
            static_cast<float>(holdFrames) / 30.0f, 0.0f, 1.0f
        );
        action.pressed = pressed ? 1.0f : 0.0f;
        action.outcome = survived ? 1.0f : -1.0f;
        m_historyHead = (m_historyHead + 1) % ActionHistoryCount;
        m_historyCount = std::min<std::size_t>(
            m_historyCount + 1, ActionHistoryCount
        );
        m_dirty = true;
        ++m_unsavedExamples;
    }

    void recordOutcome(bool survived) {
        if (survived) ++m_successes;
        else ++m_failures;
        m_dirty = true;
        ++m_unsavedExamples;
    }

    bool save() {
        if (!m_dirty) return true;

        geode::ByteVector bytes;
        bytes.reserve(64 + 3 * (
            PPOModel<2>::ParameterCount + PPOModel<1>::ParameterCount
        ) * sizeof(float));

        ppo_detail::appendPod(bytes, FileMagic);
        ppo_detail::appendPod(bytes, FileVersion);
        ppo_detail::appendPod(bytes, static_cast<std::uint32_t>(InputCount));
        ppo_detail::appendPod(bytes, static_cast<std::uint32_t>(HiddenCount));
        ppo_detail::appendPod(bytes, m_successes);
        ppo_detail::appendPod(bytes, m_failures);
        ppo_detail::appendPod(bytes, m_decisions);
        ppo_detail::appendPod(bytes, m_updates);
        ppo_detail::appendPod(bytes, static_cast<std::uint32_t>(m_historyCount));
        ppo_detail::appendPod(bytes, static_cast<std::uint32_t>(m_historyHead));
        ppo_detail::appendPod(bytes, m_rng);

        m_actor.saveTo(bytes);
        m_critic.saveTo(bytes);

        for (const auto& action : m_actionHistory) {
            ppo_detail::appendPod(bytes, action.distance);
            ppo_detail::appendPod(bytes, action.holdFrames);
            ppo_detail::appendPod(bytes, action.pressed);
            ppo_detail::appendPod(bytes, action.outcome);
        }

        auto result = geode::utils::file::writeBinarySafe(
            geode::Mod::get()->getPersistentDir() / "autogd-ppo-v1.bin",
            bytes
        );
        if (!result) return false;

        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    std::uint64_t successCount() const { return m_successes; }
    std::uint64_t failureCount() const { return m_failures; }
    std::size_t sampleCount() const { return static_cast<std::size_t>(m_decisions); }
    std::size_t unsavedCount() const { return m_unsavedExamples; }
    bool ready() const { return m_updates > 0; }
    std::uint64_t updateCount() const { return m_updates; }

private:
    static constexpr std::uint32_t FileMagic = 0x31504741; // AGP1
    static constexpr std::uint32_t FileVersion = 1;

    PPOModel<2> m_actor;
    PPOModel<1> m_critic;
    std::array<ActionMemory, ActionHistoryCount> m_actionHistory{};
    std::size_t m_historyCount = 0;
    std::size_t m_historyHead = 0;
    std::uint64_t m_successes = 0;
    std::uint64_t m_failures = 0;
    std::uint64_t m_decisions = 0;
    std::uint64_t m_updates = 0;
    std::uint64_t m_rng = 0xD1B54A32D192ED03ull;
    std::size_t m_unsavedExamples = 0;
    bool m_dirty = false;

    std::uint64_t nextRandom() {
        m_rng ^= m_rng >> 12;
        m_rng ^= m_rng << 25;
        m_rng ^= m_rng >> 27;
        return m_rng * 0x2545F4914F6CDD1Dull;
    }

    float randomUnit() {
        return static_cast<float>(
            static_cast<double>(nextRandom() >> 11) /
            9007199254740992.0
        );
    }

    static std::array<float, 2> softmax(const std::array<float, 2>& logits) {
        const float maximum = std::max(logits[0], logits[1]);
        const float first = std::exp(std::clamp(logits[0] - maximum, -30.0f, 0.0f));
        const float second = std::exp(std::clamp(logits[1] - maximum, -30.0f, 0.0f));
        const float total = std::max(first + second, 1.0e-8f);
        return {first / total, second / total};
    }
};

} // namespace autogd


namespace autogd {

struct TimingEntry {
    std::uint64_t signature = 0;
    std::uint32_t failures = 0;
    bool solved = false;
    float solvedDistance = -1.0f;
    std::uint8_t solvedHoldFrames = 1;
};

struct ActionSuggestion {
    float distance = 68.0f;
    int holdFrames = 1;
    bool useNeuralNudge = true;
    bool exploring = false;
};

// A per-obstacle timing search. When the same pattern kills the player,
// the next run deliberately tries a different jump distance. The calibration
// file is independent from the neural model archive and is saved immediately.
class TimingOptimizer {
public:
    bool load() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-timing-v2.bin"
        );
        if (!result) return false;

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint64_t count = 0;

        if (!readPod(bytes, cursor, magic) ||
            !readPod(bytes, cursor, version) ||
            !readPod(bytes, cursor, count) ||
            magic != FileMagic || version != FileVersion) {
            return false;
        }

        constexpr std::size_t EntryBytes =
            sizeof(std::uint64_t) + sizeof(std::uint32_t) +
            sizeof(std::uint8_t) + sizeof(float) + sizeof(std::uint8_t);
        if (count > (bytes.size() - cursor) / EntryBytes ||
            cursor + static_cast<std::size_t>(count) * EntryBytes != bytes.size()) {
            return false;
        }

        std::vector<TimingEntry> loaded;
        loaded.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            TimingEntry entry;
            std::uint8_t solved = 0;
            if (!readPod(bytes, cursor, entry.signature) ||
                !readPod(bytes, cursor, entry.failures) ||
                !readPod(bytes, cursor, solved) ||
                !readPod(bytes, cursor, entry.solvedDistance) ||
                !readPod(bytes, cursor, entry.solvedHoldFrames)) {
                return false;
            }
            if (solved > 1 || !std::isfinite(entry.solvedDistance) ||
                entry.solvedHoldFrames == 0 || entry.solvedHoldFrames > 30) return false;
            entry.solved = solved != 0;
            loaded.push_back(entry);
        }

        m_entries = std::move(loaded);
        return true;
    }

    ActionSuggestion suggestedAction(
        std::uint64_t signature,
        float fallback,
        bool robotMode = false
    ) const {
        const auto* entry = find(signature);
        if (!entry) return {fallback, 1, true, false};
        if (entry->solved) {
            // A proven schedule is replayed exactly. The neural net must not
            // perturb a known-good timing on the next attempt.
            return {
                entry->solvedDistance,
                static_cast<int>(entry->solvedHoldFrames),
                false,
                false
            };
        }

        // Once a section has killed the player, deterministic schedule search
        // has priority over the neural score so the next attempt cannot be
        // nudged back toward the same failed action.
        if (robotMode) {
            static constexpr std::array<ActionSuggestion, 24> RobotTrials = {{
                {68.0f, 1}, {84.0f, 1}, {52.0f, 1}, {100.0f, 1},
                {36.0f, 1}, {116.0f, 1}, {132.0f, 1}, {148.0f, 1},
                {68.0f, 2}, {84.0f, 2}, {52.0f, 2}, {100.0f, 2},
                {36.0f, 2}, {116.0f, 2}, {132.0f, 2}, {148.0f, 2},
                {68.0f, 3}, {84.0f, 3}, {52.0f, 3}, {100.0f, 3},
                {36.0f, 3}, {116.0f, 3}, {132.0f, 3}, {148.0f, 3}
            }};
            if (entry->failures < RobotTrials.size()) {
                auto trial = RobotTrials[entry->failures];
                trial.useNeuralNudge = false;
                trial.exploring = true;
                return trial;
            }
            const auto extra = entry->failures - static_cast<std::uint32_t>(RobotTrials.size());
            return {
                40.0f + static_cast<float>(extra % 16) * 16.0f,
                1 + static_cast<int>((extra / 16) % 8),
                false,
                true
            };
        }

        static constexpr std::array<float, 16> CubeTrials = {
            68.0f, 84.0f, 52.0f, 100.0f,
            36.0f, 116.0f, 24.0f, 132.0f,
            148.0f, 164.0f, 180.0f, 196.0f,
            212.0f, 228.0f, 244.0f, 260.0f
        };
        if (entry->failures < CubeTrials.size()) {
            return {CubeTrials[entry->failures], 1, false, true};
        }
        const auto extra = entry->failures - static_cast<std::uint32_t>(CubeTrials.size());
        return {
            24.0f + static_cast<float>(extra % 24) * 8.0f,
            1,
            false,
            true
        };
    }

    float suggestedDistance(std::uint64_t signature, float fallback) const {
        return suggestedAction(signature, fallback).distance;
    }

    int suggestedHoldFrames(std::uint64_t signature, float fallback) const {
        return suggestedAction(signature, fallback).holdFrames;
    }

    void record(
        std::uint64_t signature,
        bool survived,
        float actualJumpDistance,
        int actualHoldFrames
    ) {
        auto* entry = find(signature);
        if (!entry) {
            m_entries.push_back(TimingEntry{signature});
            entry = &m_entries.back();
        }

        if (survived) {
            entry->solved = true;
            // -1 means the obstacle was passed without jumping.
            entry->solvedDistance = actualJumpDistance;
            entry->solvedHoldFrames = static_cast<std::uint8_t>(
                std::clamp(actualHoldFrames, 1, 30)
            );
        } else {
            // A previously learned timing can fail in another section with
            // different context. Re-open the search instead of treating a
            // past success as permanently correct.
            entry->solved = false;
            entry->solvedDistance = -1.0f;
            if (entry->failures < std::numeric_limits<std::uint32_t>::max()) {
                ++entry->failures;
            }
        }

        // The caller can continue operating if storage is unavailable;
        // the next level update or quit will retry the persistent save.
        (void)save();
    }

    bool save() const {
        geode::ByteVector bytes;
        constexpr std::size_t EntryBytes =
            sizeof(std::uint64_t) + sizeof(std::uint32_t) +
            sizeof(std::uint8_t) + sizeof(float) + sizeof(std::uint8_t);
        bytes.reserve(16 + m_entries.size() * EntryBytes);

        appendPod(bytes, FileMagic);
        appendPod(bytes, FileVersion);
        appendPod(bytes, static_cast<std::uint64_t>(m_entries.size()));

        for (const auto& entry : m_entries) {
            appendPod(bytes, entry.signature);
            appendPod(bytes, entry.failures);
            appendPod(bytes, static_cast<std::uint8_t>(entry.solved ? 1 : 0));
            appendPod(bytes, entry.solvedDistance);
            appendPod(bytes, entry.solvedHoldFrames);
        }

        auto result = geode::utils::file::writeBinarySafe(
            geode::Mod::get()->getPersistentDir() / "autogd-timing-v2.bin",
            bytes
        );
        return result.isOk();
    }

    std::size_t patternCount() const { return m_entries.size(); }

private:
    static constexpr std::uint32_t FileMagic = 0x32544741; // AGT2
    static constexpr std::uint32_t FileVersion = 2;

    std::vector<TimingEntry> m_entries;

    const TimingEntry* find(std::uint64_t signature) const {
        auto it = std::find_if(
            m_entries.begin(),
            m_entries.end(),
            [signature](const TimingEntry& entry) {
                return entry.signature == signature;
            }
        );
        return it == m_entries.end() ? nullptr : &*it;
    }

    TimingEntry* find(std::uint64_t signature) {
        auto it = std::find_if(
            m_entries.begin(),
            m_entries.end(),
            [signature](const TimingEntry& entry) {
                return entry.signature == signature;
            }
        );
        return it == m_entries.end() ? nullptr : &*it;
    }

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
};

} // namespace autogd
