# AutoGD 0.5.0

 * Replaced per-frame binary labels with PPO actor-critic reinforcement learning.
 * Added GAE, clipped policy updates, entropy regularization and Adam optimizer.
 * Added persistent PPO weights and optimizer state in a separate brain file.
 * Kept PPO active on memorized obstacles, added live update counters and
   save-after-attempt behavior.
 * Kept AutoGD's original identity, settings panel, level observation and
   per-pattern timing fallback.
