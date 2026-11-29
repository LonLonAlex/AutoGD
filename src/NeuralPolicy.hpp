#pragma once
#include <Geode/loader/Mod.hpp>
#include <Geode/utils/file.hpp>
#include "Genome.h"
#include "NeuralNetwork.h"
#include "Parameters.h"
#include "Population.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace autogd {
inline constexpr std::size_t ObservationObjectCount = 24;
inline constexpr std::size_t FeaturesPerObject = 12;
inline constexpr std::size_t GlobalFeatureCount = 16;
inline constexpr std::size_t ActionHistoryCount = 8;
inline constexpr std::size_t FeaturesPerAction = 4;
inline constexpr std::size_t ActionHistoryFeatureCount =
    ActionHistoryCount * FeaturesPerAction;
using State = std::array<float,
    GlobalFeatureCount + ActionHistoryFeatureCount +
    ObservationObjectCount * FeaturesPerObject>;

struct ActionMemory {
    float distance = 0.0f;
    float holdFrames = 0.0f;
    float pressed = 0.0f;
    float outcome = 0.0f;
};

class NeuroEvolutionPolicy {
public:
    NeuroEvolutionPolicy() = default;
    NeuroEvolutionPolicy(const NeuroEvolutionPolicy&) = delete;
    NeuroEvolutionPolicy& operator=(const NeuroEvolutionPolicy&) = delete;

    bool load() {
        if (m_loaded) return m_ready;
        m_loaded = true;
        try {
            const auto path = geode::Mod::get()->getPersistentDir() /
                "autogd-multineat-population-v1.state";
            try {
                m_population = std::make_unique<NEAT::Population>(path.string());
                log::info("AutoGD NEAT: restored generation {}, {} genomes",
                    m_population->GetGeneration(), m_population->NumGenomes());
            } catch (const std::exception& e) {
                log::info("AutoGD NEAT: no usable saved population yet ({})", e.what());
            }
            if (!m_population) createPopulation();
            loadStats();
            m_attempts = std::max<std::uint64_t>(m_attempts,
                m_population->m_NumEvaluations);
            m_population->m_NumEvaluations = static_cast<unsigned int>(
                std::min<std::uint64_t>(m_attempts,
                    std::numeric_limits<unsigned int>::max()));
            m_ready = true;
            return true;
        } catch (const std::exception& e) {
            m_failed = true;
            log::error("AutoGD NEAT initialization failed: {}", e.what());
            return false;
        } catch (...) {
            m_failed = true;
            log::error("AutoGD NEAT initialization failed");
            return false;
        }
    }

    bool beginAttempt(bool train = true) {
        if (!load() || m_attemptActive) return m_attemptActive;
        try {
            if (!selectGenome(train)) return false;
            auto& genome = m_population->AccessGenomeByID(m_currentGenomeId);
            genome.BuildPhenotype(m_network);
            m_network.Flush();
            m_inputBuffer.resize(State{}.size());
            m_activationSteps = std::clamp(
                static_cast<unsigned int>(genome.GetDepth()) + 1u, 2u, 16u);
            m_attemptProgress = 0.0f;
            m_attemptFrames = 0;
            m_attemptPassedObstacles = 0;
            m_lastProbability = 0.5f;
            m_attemptLearning = train;
            m_attemptActive = true;
            log::info("AutoGD NEAT: genome {} selected (generation {}, {})",
                m_currentGenomeId, m_population->GetGeneration(),
                train ? "training" : "inference");
            return true;
        } catch (const std::exception& e) {
            m_failed = true;
            log::error("AutoGD NEAT attempt start failed: {}", e.what());
            return false;
        }
    }

    void recordProgress(float percent) {
        if (!m_attemptActive || !std::isfinite(percent)) return;
        m_attemptProgress = std::max(m_attemptProgress,
            std::clamp(percent, 0.0f, 100.0f));
        if (m_attemptFrames < 100000000u) ++m_attemptFrames;
    }

    float predict(const State& state, bool train = true) {
        if (!m_attemptActive && !beginAttempt(train)) return 0.5f;
        try {
            if (m_inputBuffer.size() != state.size()) {
                m_inputBuffer.resize(state.size());
            }
            for (std::size_t i = 0; i < state.size(); ++i) {
                float value = state[i];
                if (!std::isfinite(value)) value = 0.0f;
                m_inputBuffer[i] = static_cast<double>(
                    std::clamp(value, -1.0f, 1.0f));
            }
            m_network.InputExact(m_inputBuffer);
            m_network.ActivateSteps(m_activationSteps);
            const auto output = m_network.Output();
            if (output.empty() || !std::isfinite(output.front()))
                return m_lastProbability;
            ++m_decisions;
            m_lastProbability = static_cast<float>(
                std::clamp(output.front(), 0.0, 1.0));
            return m_lastProbability;
        } catch (const std::exception& e) {
            log::error("AutoGD NEAT inference failed: {}", e.what());
            return m_lastProbability;
        }
    }

    void recordObstacle(bool survived) {
        if (m_attemptActive && survived) {
            ++m_attemptPassedObstacles;
            ++m_totalPassedObstacles;
        }
    }

    void rememberAction(float distance, int holdFrames,
                        bool pressed, bool survived) {
        auto& action = m_history[m_historyHead];
        action.distance = std::clamp(distance / 1800.0f, 0.0f, 1.5f);
        action.holdFrames = std::clamp(
            static_cast<float>(holdFrames) / 30.0f, 0.0f, 1.0f);
        action.pressed = pressed ? 1.0f : 0.0f;
        action.outcome = survived ? 1.0f : -1.0f;
        m_historyHead = (m_historyHead + 1) % ActionHistoryCount;
        m_historyCount = std::min<std::size_t>(
            m_historyCount + 1, ActionHistoryCount);
    }

    std::array<float, ActionHistoryFeatureCount> historyFeatures() const {
        std::array<float, ActionHistoryFeatureCount> result{};
        const auto first = m_historyCount == ActionHistoryCount ? m_historyHead : 0;
        for (std::size_t i = 0; i < m_historyCount; ++i) {
            const auto& action = m_history[(first + i) % ActionHistoryCount];
            const auto base = i * FeaturesPerAction;
            result[base + 0] = action.distance;
            result[base + 1] = action.holdFrames;
            result[base + 2] = action.pressed;
            result[base + 3] = action.outcome;
        }
        return result;
    }

    bool endAttempt(float percent, bool completedLevel) {
        if (!m_attemptActive || !m_population) return false;
        recordProgress(percent);
        if (!m_attemptLearning) {
            m_attemptActive = false;
            m_currentGenomeId = -1;
            return true;
        }
        try {
            const double fitness =
                static_cast<double>(m_attemptProgress) * 100.0 +
                static_cast<double>(m_attemptPassedObstacles) * 0.05 +
                static_cast<double>(std::min(m_attemptFrames, 36000u)) * 0.0001 +
                (completedLevel ? 100000.0 : 0.0);
            auto& genome = m_population->AccessGenomeByID(m_currentGenomeId);
            genome.SetFitness(fitness);
            genome.SetEvaluated();
            ++m_population->m_NumEvaluations;
            ++m_attempts;
            if (completedLevel) ++m_successes;
            else ++m_failures;
            m_attemptActive = false;
            m_currentGenomeId = -1;

            if (allGenomesEvaluated()) {
                m_population->Epoch();
                log::info("AutoGD NEAT: bred generation {}, best fitness {:.2f}",
                    m_population->GetGeneration(), m_population->GetBestFitnessEver());
            }
            const bool saved = save();
            log::info("AutoGD NEAT: trial {} ended at {:.2f}%, fitness {:.2f}; "
                "generation {}, save {}",
                m_attempts, m_attemptProgress, fitness,
                m_population->GetGeneration(), saved ? "OK" : "FAILED");
            return saved;
        } catch (const std::exception& e) {
            m_failed = true;
            log::error("AutoGD NEAT fitness/evolution failed: {}", e.what());
            return false;
        }
    }

    bool save() {
        if (!m_population) return false;
        try {
            const auto state = m_population->Serialize();
            geode::ByteVector bytes;
            bytes.reserve(state.size());
            for (const unsigned char ch : state) bytes.push_back(ch);
            const auto path = geode::Mod::get()->getPersistentDir() /
                "autogd-multineat-population-v1.state";
            if (geode::utils::file::writeBinarySafe(path, bytes).isErr())
                return false;
            return saveStats();
        } catch (const std::exception& e) {
            log::error("AutoGD NEAT save failed: {}", e.what());
            return false;
        }
    }

    bool runtimeReady() const { return m_ready; }
    bool runtimeFailed() const { return m_failed; }
    std::uint64_t updateCount() const {
        return m_population ? m_population->GetGeneration() : 0;
    }
    std::uint64_t sampleCount() const { return m_decisions; }
    std::uint64_t attemptCount() const { return m_attempts; }
    std::uint64_t successCount() const { return m_successes; }
    std::uint64_t failureCount() const { return m_failures; }
    std::uint64_t passedObstacleCount() const { return m_totalPassedObstacles; }

private:
    static constexpr unsigned int PopulationSize = 24;
#pragma pack(push, 1)
    struct PersistedStats {
        std::uint32_t magic = 0x314E4741;
        std::uint32_t version = 1;
        std::uint64_t decisions = 0;
        std::uint64_t attempts = 0;
        std::uint64_t successes = 0;
        std::uint64_t failures = 0;
        std::uint64_t passedObstacles = 0;
    };
#pragma pack(pop)

    std::unique_ptr<NEAT::Population> m_population;
    NEAT::NeuralNetwork m_network;
    std::vector<double> m_inputBuffer;
    int m_currentGenomeId = -1;
    unsigned int m_activationSteps = 2;
    bool m_loaded = false;
    bool m_ready = false;
    bool m_failed = false;
    bool m_attemptActive = false;
    bool m_attemptLearning = true;
    float m_attemptProgress = 0.0f;
    float m_lastProbability = 0.5f;
    unsigned int m_attemptFrames = 0;
    std::uint64_t m_attemptPassedObstacles = 0;
    std::uint64_t m_decisions = 0;
    std::uint64_t m_attempts = 0;
    std::uint64_t m_successes = 0;
    std::uint64_t m_failures = 0;
    std::uint64_t m_totalPassedObstacles = 0;
    std::array<ActionMemory, ActionHistoryCount> m_history{};
    std::size_t m_historyCount = 0;
    std::size_t m_historyHead = 0;

    void createPopulation() {
        NEAT::Parameters p;
        p.ConfigureLegacyV2();
        p.PopulationSize = PopulationSize;
        p.Speciation = true;
        p.DynamicCompatibility = true;
        p.MinSpecies = 2;
        p.MaxSpecies = 8;
        p.SurvivalRate = 0.25;
        p.CrossoverRate = 0.70;
        p.MultipointCrossoverRate = 0.55;
        p.OverallMutationRate = 0.90;
        p.RouletteWheelSelection = false;
        p.TruncationSelection = false;
        p.TournamentSelection = true;
        p.TournamentSize = 3;
        p.EliteFraction = 0.08;
        p.DontUseBiasNeuron = true;
        p.AllowLoops = false;
        p.RecurrentProb = 0.0;
        p.InnovationsForever = true;
        p.RequireEvaluatedGenomes = true;
        p.RejectNonFiniteFitness = true;
        p.MutateAddNeuronProb = 0.03;
        p.MutateAddLinkProb = 0.15;
        p.MutateRemLinkProb = 0.0;
        p.MutateWeightsProb = 0.90;
        p.MutateWeightsSevereProb = 0.05;
        p.WeightMutationRate = 0.75;
        p.WeightReplacementRate = 0.08;
        p.WeightMutationMaxPower = 0.45;
        p.WeightReplacementMaxPower = 1.5;
        p.MaxWeight = 8.0;
        p.MinWeight = -8.0;
        p.MaxLinks = 4096;
        p.MaxNeurons = 512;
        p.MutateNeuronActivationTypeProb = 0.0;
        p.ActivationFunction_SignedSigmoid_Prob = 0.0;
        p.ActivationFunction_UnsignedSigmoid_Prob = 1.0;
        p.ActivationFunction_Tanh_Prob = 0.0;
        p.ActivationFunction_TanhCubic_Prob = 0.0;
        p.ActivationFunction_SignedStep_Prob = 0.0;
        p.ActivationFunction_UnsignedStep_Prob = 0.0;
        p.ActivationFunction_SignedGauss_Prob = 0.0;
        p.ActivationFunction_UnsignedGauss_Prob = 0.0;
        p.ActivationFunction_Abs_Prob = 0.0;
        p.ActivationFunction_SignedSine_Prob = 0.0;
        p.ActivationFunction_UnsignedSine_Prob = 0.0;
        p.ActivationFunction_Linear_Prob = 0.0;
        p.ActivationFunction_Relu_Prob = 0.0;
        p.ActivationFunction_Softplus_Prob = 0.0;

        NEAT::GenomeInitStruct init;
        init.NumInputs = static_cast<int>(State{}.size());
        init.NumHidden = 0;
        init.NumOutputs = 1;
        init.FS_NEAT = false;
        init.SeedType = NEAT::PERCEPTRON;
        init.HiddenActType = NEAT::UNSIGNED_SIGMOID;
        init.OutputActType = NEAT::UNSIGNED_SIGMOID;
        NEAT::Genome seed(p, init);
        const auto seedValue = static_cast<int>(
            std::chrono::high_resolution_clock::now()
                .time_since_epoch().count() & 0x7fffffff);
        m_population = std::make_unique<NEAT::Population>(
            seed, p, true, 1.0, seedValue);
    }

    bool selectGenome(bool train) {
        if (!m_population || m_population->NumGenomes() == 0) return false;
        if (train) {
            for (unsigned int i = 0; i < m_population->NumGenomes(); ++i) {
                auto& genome = m_population->AccessGenomeByIndex(static_cast<int>(i));
                if (!genome.IsEvaluated()) {
                    m_currentGenomeId = genome.GetID();
                    return true;
                }
            }
            if (allGenomesEvaluated()) {
                m_population->Epoch();
                return selectGenome(true);
            }
            return false;
        }
        NEAT::Genome* best = nullptr;
        for (unsigned int i = 0; i < m_population->NumGenomes(); ++i) {
            auto& genome = m_population->AccessGenomeByIndex(static_cast<int>(i));
            if (genome.IsEvaluated() &&
                (!best || genome.GetFitness() > best->GetFitness())) best = &genome;
        }
        if (!best) best = &m_population->AccessGenomeByIndex(0);
        m_currentGenomeId = best->GetID();
        return true;
    }

    bool allGenomesEvaluated() const {
        if (!m_population || m_population->NumGenomes() == 0) return false;
        for (const auto& species : m_population->m_Species)
            for (const auto& genome : species.m_Individuals)
                if (!genome.IsEvaluated()) return false;
        return true;
    }

    void loadStats() {
        const auto path = geode::Mod::get()->getPersistentDir() /
            "autogd-multineat-stats-v1.bin";
        auto result = geode::utils::file::readBinary(path);
        if (!result) return;
        const auto& bytes = result.unwrap();
        if (bytes.size() != sizeof(PersistedStats)) return;
        PersistedStats stats{};
        std::memcpy(&stats, bytes.data(), sizeof(stats));
        if (stats.magic != 0x314E4741 || stats.version != 1) return;
        m_decisions = stats.decisions;
        m_attempts = stats.attempts;
        m_successes = stats.successes;
        m_failures = stats.failures;
        m_totalPassedObstacles = stats.passedObstacles;
    }

    bool saveStats() const {
        PersistedStats stats{};
        stats.decisions = m_decisions;
        stats.attempts = m_attempts;
        stats.successes = m_successes;
        stats.failures = m_failures;
        stats.passedObstacles = m_totalPassedObstacles;
        geode::ByteVector bytes(sizeof(PersistedStats));
        std::memcpy(bytes.data(), &stats, sizeof(stats));
        const auto path = geode::Mod::get()->getPersistentDir() /
            "autogd-multineat-stats-v1.bin";
        return geode::utils::file::writeBinarySafe(path, bytes).isOk();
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

        // Batch disk writes during gameplay; reset/quit still flushes the
        // latest entries immediately.
        if (++m_pendingChanges >= 8) (void)save();
    }

    bool save() {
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
        const bool saved = result.isOk();
        if (saved) m_pendingChanges = 0;
        return saved;
    }

    std::size_t patternCount() const { return m_entries.size(); }

private:
    static constexpr std::uint32_t FileMagic = 0x32544741; // AGT2
    static constexpr std::uint32_t FileVersion = 2;

    std::vector<TimingEntry> m_entries;
    std::size_t m_pendingChanges = 0;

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
