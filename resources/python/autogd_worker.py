from __future__ import annotations

"""AutoGD IPC adapter around the original GeoDashML PPO implementation."""

import argparse
import importlib.util
import os
import struct
import sys
import types
from pathlib import Path

import numpy as np
import torch

# Geode packages files listed under resources.files into one resource
# directory (without preserving their source subdirectories). In a source
# checkout the files remain under gdrl/. Load both layouts as the same
# qualified package so the upstream ppo.py relative import stays untouched.
_RESOURCE_DIR = Path(__file__).resolve().parent


def _load_upstream_module(module_name: str, filename: str):
    package = sys.modules.get("gdrl")
    if package is None:
        package = types.ModuleType("gdrl")
        package.__path__ = [str(_RESOURCE_DIR)]
        sys.modules["gdrl"] = package

    module_path = _RESOURCE_DIR / filename
    if not module_path.is_file():
        module_path = _RESOURCE_DIR / "gdrl" / filename
    if not module_path.is_file():
        raise FileNotFoundError(f"missing vendored GeoDashML source: {module_path}")

    spec = importlib.util.spec_from_file_location(module_name, module_path)
    if spec is None or spec.loader is None:
        raise ImportError(f"cannot load GeoDashML module {module_name} from {module_path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[module_name] = module
    spec.loader.exec_module(module)
    setattr(package, module_name.rsplit(".", 1)[-1], module)
    return module


# Original GeoDashML files, loaded from the flattened installed mod resources.
_policy_module = _load_upstream_module("gdrl.policy", "policy.py")
_ppo_module = _load_upstream_module("gdrl.ppo", "ppo.py")
ActorCritic = _policy_module.ActorCritic
PPO = _ppo_module.PPO
RolloutBuffer = _ppo_module.RolloutBuffer

OBS_DIM = 336
N_ACTIONS = 2
HIDDEN = (256, 256)
ROLLOUT_STEPS = 64
ACTION_FLOOR = 0.03
GAMMA = 0.99
GAE_LAMBDA = 0.95
LEARNING_RATE = 3e-4
CLIP_RANGE = 0.2
ENTROPY_COEF = 0.001
VALUE_COEF = 0.5
MAX_GRAD_NORM = 0.5
PASS_REWARD = 1.0
DEATH_PENALTY = 15.0

# C++ uses the same packed little-endian response layout.
RESPONSE = struct.Struct("<BifffQQQQB")
MSG_ACT, MSG_FINISH, MSG_SAVE, MSG_SHUTDOWN, MSG_FORCE = 1, 2, 3, 4, 5
RESP_READY, RESP_ACT, RESP_FINISH, RESP_SAVE, RESP_SHUTDOWN, RESP_FORCE = (
    0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5
)


def read_exact(stream, count: int) -> bytes:
    data = bytearray()
    while len(data) < count:
        part = stream.read(count - len(data))
        if not part:
            raise EOFError("AutoGD closed the worker pipe")
        data.extend(part)
    return bytes(data)


def reply(stream, kind: int, *, action=0, logp=0.0, value=0.0,
          probability=0.5, decisions=0, updates=0, successes=0,
          failures=0, status=0) -> None:
    stream.write(RESPONSE.pack(
        kind, int(action), float(logp), float(value), float(probability),
        int(decisions), int(updates), int(successes), int(failures), int(status)
    ))
    stream.flush()


class Trainer:
    def __init__(self, path: Path):
        torch.set_num_threads(1)
        torch.manual_seed(0)
        self.rng = np.random.default_rng(0)
        self.path = path
        path.parent.mkdir(parents=True, exist_ok=True)

        meta = {}
        if path.is_file():
            self.policy, meta = ActorCritic.load(path)
            if (self.policy.obs_dim != OBS_DIM or
                self.policy.n_actions != N_ACTIONS or
                tuple(self.policy.hidden) != HIDDEN):
                raise ValueError("saved GeoDashML PPO checkpoint has incompatible dimensions")
        else:
            self.policy = ActorCritic(OBS_DIM, N_ACTIONS, HIDDEN)

        # Original GeoDashML PPO class and Adam optimizer, not a local clone.
        self.ppo = PPO(
            self.policy,
            learning_rate=LEARNING_RATE,
            n_epochs=4,
            minibatch_size=ROLLOUT_STEPS,
            clip_range=CLIP_RANGE,
            entropy_coef=ENTROPY_COEF,
            value_coef=VALUE_COEF,
            max_grad_norm=MAX_GRAD_NORM,
        )
        if "optimizer" in meta:
            self.ppo.optimizer.load_state_dict(meta["optimizer"])

        self.buffer = RolloutBuffer(ROLLOUT_STEPS, OBS_DIM)
        saved = meta.get("buffer")
        if isinstance(saved, dict):
            for name in (
                "obs", "actions", "logprobs", "rewards", "dones",
                "values", "floors", "advantages", "returns"
            ):
                if name in saved:
                    getattr(self.buffer, name)[:] = np.asarray(saved[name])
            self.buffer.pos = max(0, min(int(saved.get("pos", 0)), ROLLOUT_STEPS))

        self.decisions = int(meta.get("decisions", 0))
        self.updates = int(meta.get("updates", 0))
        self.successes = int(meta.get("successes", 0))
        self.failures = int(meta.get("failures", 0))
        if "rng_state" in meta:
            self.rng.bit_generator.state = meta["rng_state"]
        self.active = []
        self.outcomes_since_save = 0

    def counters(self):
        return dict(
            decisions=self.decisions, updates=self.updates,
            successes=self.successes, failures=self.failures
        )

    def value_of(self, obs):
        x = torch.from_numpy(np.ascontiguousarray(obs, dtype=np.float32)).unsqueeze(0)
        with torch.inference_mode():
            _, value = self.policy(x)
        return float(value[0])

    def action(self, obs, explore, record):
        if record and self.buffer.full:
            self.update_buffer(self.value_of(obs))

        x = torch.from_numpy(np.ascontiguousarray(obs, dtype=np.float32)).unsqueeze(0)
        with torch.inference_mode():
            logits, _ = self.policy(x)
            logp_all = self.policy.log_probs(
                logits[0], floor=ACTION_FLOOR if explore else 0.0
            )
            probabilities = torch.exp(logp_all).cpu().numpy()

        # Call the original ActorCritic.act for action/logprob/value.
        action, logp, value = self.policy.act(
            obs,
            self.rng if explore else None,
            floor=ACTION_FLOOR if explore else 0.0
        )
        self.decisions += 1
        if record:
            self.active.append((
                np.asarray(obs, dtype=np.float32).copy(),
                int(action), float(logp), float(value),
                ACTION_FLOOR if explore else 0.0
            ))
        return int(action), float(logp), float(value), float(probabilities[1])

    def forced_jump(self, obs, record):
        if record and self.buffer.full:
            self.update_buffer(self.value_of(obs))
        x = torch.from_numpy(np.ascontiguousarray(obs, dtype=np.float32)).unsqueeze(0)
        with torch.inference_mode():
            logits, value = self.policy(x)
            logp = self.policy.log_probs(logits[0], floor=ACTION_FLOOR)
            lp = float(logp[1])
            probability = float(torch.exp(logp[1]))
            v = float(value[0])
        self.decisions += 1
        if record:
            self.active.append((
                np.asarray(obs, dtype=np.float32).copy(), 1, lp, v, ACTION_FLOOR
            ))
        return lp, v, probability

    def update_buffer(self, last_value):
        if not self.buffer.full:
            return
        self.buffer.compute(last_value, GAMMA, GAE_LAMBDA)
        self.ppo.update(self.buffer, self.rng)
        self.buffer.reset()
        self.updates += 1
        self.save_checkpoint()

    def append(self, sample, reward, done):
        obs, action, logp, value, floor = sample
        self.buffer.add(obs, action, logp, reward, done, value, floor)

    def finish_obstacle(self, survived):
        if survived:
            self.successes += 1
        else:
            self.failures += 1

        samples, self.active = self.active, []
        for i, sample in enumerate(samples):
            last = i + 1 == len(samples)

            # Reward the terminal decision for clearing this obstacle. Earlier
            # wait actions receive no automatic positive reward: otherwise
            # adding more "wait" samples increases return and PPO learns to
            # wait for the timing fallback instead of learning its own timing.
            reward = PASS_REWARD if last and survived else 0.0
            done = last and not survived
            if done:
                reward -= DEATH_PENALTY

            self.append(sample, reward, done)
            if self.buffer.full and not last:
                self.update_buffer(samples[i + 1][3])
            elif self.buffer.full and last and done:
                self.update_buffer(0.0)

        if not survived and not samples and self.buffer.pos:
            # There was no PPO decision near this death. End the episode so
            # GAE cannot leak into the next attempt, but do not attach the
            # death penalty to the previous obstacle's successful action.
            self.buffer.dones[self.buffer.pos - 1] = 1.0
            if self.buffer.full:
                self.update_buffer(0.0)

        self.outcomes_since_save += 1
        # Persist every 16 passed obstacles, but always persist a death.
        if not survived or self.outcomes_since_save >= 16:
            self.save_checkpoint()
            self.outcomes_since_save = 0

    def save_checkpoint(self):
        b = self.buffer
        state = {
            "obs": b.obs, "actions": b.actions, "logprobs": b.logprobs,
            "rewards": b.rewards, "dones": b.dones, "values": b.values,
            "floors": b.floors, "advantages": b.advantages,
            "returns": b.returns, "pos": b.pos
        }
        tmp = self.path.with_suffix(self.path.suffix + ".tmp")
        self.policy.save(
            tmp,
            optimizer=self.ppo.optimizer.state_dict(),
            buffer=state,
            decisions=self.decisions,
            updates=self.updates,
            successes=self.successes,
            failures=self.failures,
            rng_state=self.rng.bit_generator.state
        )
        os.replace(tmp, self.path)

    def flush(self):
        # A manual reset truncates the current attempt: end the final stored
        # transition without applying a death penalty or linking the next run
        # to this one in GAE.
        samples, self.active = self.active, []
        for index, sample in enumerate(samples):
            last = index + 1 == len(samples)
            self.append(sample, ALIVE_REWARD, last)
            if self.buffer.full and not last:
                self.update_buffer(samples[index + 1][3])
            elif self.buffer.full and last:
                self.update_buffer(0.0)
        self.save_checkpoint()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--checkpoint", type=Path, required=True)
    args = parser.parse_args()
    trainer = Trainer(args.checkpoint)
    reply(sys.stdout.buffer, RESP_READY, **trainer.counters())

    while True:
        command = read_exact(sys.stdin.buffer, 1)[0]
        if command in (MSG_ACT, MSG_FORCE):
            flags = read_exact(sys.stdin.buffer, 1)[0]
            raw = read_exact(sys.stdin.buffer, OBS_DIM * 4)
            obs = np.frombuffer(raw, dtype="<f4").astype(np.float32, copy=True)
            record = bool(flags & 1)
            if command == MSG_ACT:
                a, lp, v, p = trainer.action(obs, record, record)
                kind = RESP_ACT
            else:
                lp, v, p = trainer.forced_jump(obs, record)
                a, kind = 1, RESP_FORCE
            reply(sys.stdout.buffer, kind, action=a, logp=lp, value=v,
                  probability=p, **trainer.counters())
        elif command == MSG_FINISH:
            survived = bool(read_exact(sys.stdin.buffer, 1)[0])
            trainer.finish_obstacle(survived)
            reply(sys.stdout.buffer, RESP_FINISH, **trainer.counters())
        elif command == MSG_SAVE:
            trainer.flush()
            reply(sys.stdout.buffer, RESP_SAVE, **trainer.counters())
        elif command == MSG_SHUTDOWN:
            trainer.flush()
            reply(sys.stdout.buffer, RESP_SHUTDOWN, **trainer.counters())
            return 0
        else:
            raise ValueError(f"unknown AutoGD command {command}")


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"GeoDashML worker failed: {exc!r}", file=sys.stderr, flush=True)
        raise
