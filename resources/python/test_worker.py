from __future__ import annotations

import tempfile
from pathlib import Path

import numpy as np

import autogd_worker as worker


def main() -> None:
    # Keep the test fast while exercising the same original ActorCritic,
    # RolloutBuffer and PPO.update used by the game worker.
    worker.ROLLOUT_STEPS = 8

    with tempfile.TemporaryDirectory(prefix="autogd-ppo-smoke-") as directory:
        checkpoint = Path(directory) / "policy.pt"
        trainer = worker.Trainer(checkpoint)
        rng = np.random.default_rng(42)

        for _ in range(worker.ROLLOUT_STEPS):
            observation = rng.normal(0.0, 0.25, worker.OBS_DIM).astype(np.float32)
            trainer.action(observation, explore=True, record=True)
            trainer.finish_obstacle(survived=True)

        assert trainer.buffer.full, "test rollout did not fill"
        assert trainer.updates == 0, "worker updated before a full-batch boundary"

        # The next decision bootstraps the full rollout and calls the upstream
        # PPO.update implementation.
        observation = rng.normal(0.0, 0.25, worker.OBS_DIM).astype(np.float32)
        trainer.action(observation, explore=True, record=True)
        assert trainer.updates == 1, "original PPO.update was not called"
        trainer.flush()

        policy, metadata = worker.ActorCritic.load(checkpoint)
        assert policy.obs_dim == worker.OBS_DIM
        assert policy.n_actions == worker.N_ACTIONS
        assert tuple(policy.hidden) == worker.HIDDEN
        assert metadata["updates"] == 1
        assert metadata["decisions"] == worker.ROLLOUT_STEPS + 1
        assert metadata["successes"] == worker.ROLLOUT_STEPS
        assert metadata["buffer"]["pos"] == 1

        # A fresh worker must restore both the policy and the partial rollout.
        restored = worker.Trainer(checkpoint)
        assert restored.updates == 1
        assert restored.decisions == worker.ROLLOUT_STEPS + 1
        assert restored.buffer.pos == 1
        restored.flush()

    print("GeoDashML PPO worker smoke test passed: update + checkpoint resume")


if __name__ == "__main__":
    main()
