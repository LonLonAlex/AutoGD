# AutoGD 0.6.0

 * Added the original GeoDashML ActorCritic and PPO source files unchanged.
 * Connected AutoGD's existing gameplay observations and outcomes to the
   upstream ActorCritic, RolloutBuffer, GAE and PPO.update API.
 * Added Python worker startup, persistent upstream policy/Adam state and
   resumable rollout storage.
 * Preserved AutoGD's name, settings panel, object scanner and timing fallback.
