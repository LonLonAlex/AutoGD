# AutoGD Test branch — Geode settings and compact HUD

- Moved the AI on/off switch into the standard Geode mod settings.
- Removed the custom OptionsLayer settings popup; the in-game HUD now shows only AI state and level progress.
- Simplified the search screen to AI ON, LEVEL progress, and SEARCH progress, using the Geometry Dash big font.
- Kept the existing classic-level GDsolver search and playback path unchanged.

# AutoGD Test branch — Loading Level throughput

- Added adaptive DP parallelism for the classic-level solver: keep the original 8-thread setting on systems with 10 or fewer logical processors, and use up to 12 total solver threads on higher-core-count systems while leaving two logical processors available for Geometry Dash and the OS.
- Kept the DP state precision, input grid, cap ladder, frontier cap, level horizon, route verification, and repair logic unchanged.
- The loading bar continues to show actual DP tick progress; its percentage is not artificially accelerated.
- Added a log entry showing the selected DP thread count for performance comparisons.

# AutoGD1.0_release

- Reworked the loading screen to match the supplied black-and-white layout and Geometry Dash font.
- The upper bar is AI READINESS and represents Level Reached; the lower bar is LOADING LEVEL.
- Removed the official-level diagnostic action from the settings window.
- Preserved the original GDsolver flow for classic levels.


- Disabled platformer route search entirely; platformer levels now display “Platformer is being developed” at the top.
- Preserved the original GDsolver search and repair path for classic levels.
- Geode package version is 1.0.0; the in-game release label is AutoGD1.0_release.

# AutoGD 0.9.24 test

- Integrated GDsolver's native in-game search/repair loop: DP search, replay verification, fixup recording, re-anchoring, checkpoint flights and repeated tail searches.
- Kept AutoGD's own black Searching screen, timer and progress text. The screen is attached to the scene so it remains visible while GDsolver skips game-layer rendering.
- Excluded GDsolver's menu, play-menu, UI-layer and keyboard-UI hook files.
- Disabled GDsolver's HUD drawing and toast notifications; AutoGD remains the only search presentation.

# AutoGD 0.9.23 test

- Disabled the multi-attempt 125-state cap ladder for levels whose exported maximum X is 20,000 or more. These levels now use one search with the existing 2,000-state cap, so the progress bar does not jump back to zero between ladder attempts.
- Kept the 125-to-2,000 adaptive cap ladder for shorter levels such as Stereo Madness.
- Retained the 0.9.22 level horizon calculation and stalled-search watchdog.

# AutoGD 0.9.22 test

- Added the original GDsolver mod's safe full-level horizon calculation for in-process solves.
- Added a no-progress watchdog: after 180 seconds without a new solver tick, or 300 seconds without entering the DP search phase, AutoGD requests cancellation and reports the reason.
- The Solving screen now displays live tick progress, percentage, and active states.

# AutoGD 0.9.21 test

- Replaced the reduced level export with a port of the pinned GDsolver mod's object and trigger exporters.
- The worker writes the same object rows to both the in-memory level CSV and `objrects.txt`, which the live Trigger Shadow reads separately.
- Added the original sidecar tables for trigger chains, object groups, area movement/editing, stop/multi triggers, force blocks, rotation gameplay, level settings, and level flags.
- Passed the original Trigger Shadow options, shadow supply switches, area movement data, force ID data, rotation gameplay data, and shadow-step mode to the in-process core.
- Preserved both player input bits when reading the solver plan and while replaying it in Geometry Dash.
- Kept explicit UNAVAILABLE for mirror portal types 14/15; the pinned GDsolver core does not model them.
- Tower/platformer levels remain unsupported by the original GDsolver and are refused before search.

# AutoGD 0.9.20 test (historical)

- Добавлен экспорт списка групп объектов в `autogd-objgroups.txt` и параметров обычных Move (ID 901) в `autogd-triggers.txt`.
- GDsolver получает оба файла через `--objgroups` и `--triggers`, используя встроенную модель автономных и touch-triggered Move.
- Убрана безусловная блокировка всех объектов, имеющих группы: одна лишь принадлежность группе не означает, что объект движется.
- Визуальные триггеры Ghost Trail (32 / 33), Pulse (1006) и Alpha (1007) распознаются как не влияющие на коллизии.
- Move-To, Spawn-triggered Move, camera-locked Move и нестандартные player-step multipliers явно отклоняются; mirror portals (type 14 / ID 45 / 46) остаются неподдержанными.

- Возвращена остановка физики уровня на время GDsolver search: куб больше не продолжает движение в фоне и не умирает во время вычисления маршрута.
- Исправлен переход к воспроизведению: после resetLevel `m_started` явно устанавливается в `true`, потому что поиск запускается до первого пользовательского старта и сохранённое значение могло быть false.
- Сохранён update-путь GJBaseGameLayer, чтобы postUpdate продолжал опрашивать worker GDsolver.
- При автоматическом переходе пакетного сканирования freeze-request переносится на новый PlayLayer.

# AutoGD 0.9.18 test

- Промежуточный эксперимент с отключением только звуковых эффектов не останавливал физику уровня. Он заменён корректной паузой симуляции в 0.9.19.

# AutoGD 0.9.17 test

- Во время поиска физическая симуляция приостанавливается через `m_started = false`, при этом основной update-путь продолжает вызывать postUpdate.
- В 0.9.19 дополнительно исправлен запуск воспроизведения после resetLevel: `m_started` явно устанавливается в `true`.

# AutoGD 0.9.16 test

- Исправлено зависание массового теста в SWITCHING: отложенный переход больше не зависит от Cocos CCSequence/CCCallFunc.
- Следующий уровень запускается из postUpdate через 250 мс после фиксации результата текущего уровня.
- Добавлены отдельные логи постановки и фактического выполнения перехода.

# AutoGD 0.9.15 test

- Добавлено различение состояний WAIT_PLAYER, WAIT_OBJECTS, SWITCHING и RECOVERING, чтобы IDLE больше не скрывал, почему новый уровень не запускает решатель.
- Если активный PlayLayer уже отметил запуск поиска, но общий GDsolver неожиданно вернулся в IDLE, AutoGD повторяет запуск максимум два раза.
- Добавлен одноразовый лог ожидания и диагностический лог восстановления.

# AutoGD 0.9.14 test

- Исправлена гонка перехода между уровнями: прежний PlayLayer больше не может отменить поиск GDsolver следующего уровня из своего onQuit.
- Переход отслеживается по точному указателю исходящего PlayLayer, а не по общему флагу, который мог преждевременно сброситься новым PlayLayer.
- Добавлены диагностические логи фактического запуска worker GDsolver и состояния solver при отказе старта.

# AutoGD 0.9.14 test

- Исправлено завершение массового теста после первого уровня: onQuit старого PlayLayer при автоматической замене сцены больше не трактуется как ручной выход.
- Диагностика продолжает следующий уровень после результата предыдущего; ручной выход по-прежнему корректно останавливает прогон.

# AutoGD 0.9.14 test

- Три официальных демона (Clubstep, Theory of Everything 2, Deadlocked) полностью удалены из списка массовой диагностики.
- Тестер проверяет 24 оставшихся официальных уровня: 19 основных, The Challenge и четыре уровня Башни.

# AutoGD 0.9.11 test

- Добавлен пакетный диагностический прогон всех 27 официальных уровней Geometry Dash: 22 основных, The Challenge и четыре уровня Башни.
- Тестер автоматически переключает уровни, запускает обычный экспорт геометрии, поиск маршрута и live-воспроизведение.
- Результаты с ID уровня, категорией ошибки, процентом и деталями сохраняются в autogd-official-level-scan.csv.
- Тест проходит в Practice Mode и ограничен 120 секундами на уровень.

# AutoGD 0.9.10

* Ignore Geometry Dash's internal anti-cheat spike in replay-death diagnostics. The original destroyPlayer call is still forwarded unchanged.
* Fix false FAILED-at-0.0% reports caused by the engine's liveness-check object (ID 8, type 2, at the spawn position).

# AutoGD 0.9.9

* Clear held and queued jump input before and after route playback resets.
* Block manual keyboard/controller button events while the autopilot is injecting its own deterministic input plan.
* Replace the generic live-playback failure with diagnostics: death percent/tick, player position/vertical velocity, consumed/next input edge, and the reported collision object.


* Match the original GDsolver base search settings: 8 worker threads, cap 2000, ship quantization 0.25/1, groupfire, and a 125-state cap ladder.
* The cap ladder begins with a smaller frontier and widens only when necessary instead of running an unbounded one-thread search.
* Show live GDsolver tick and active-state counts on the preparation screen, in addition to elapsed time.


* Show a fullscreen black preparation screen while the level is exported and GDsolver searches.
* Display the current stage and real elapsed search time instead of leaving only a small “SEARCHING” HUD label.
* Automatically remove the screen as soon as a complete route is ready, immediately before restarting the level for live playback.
* Remove the screen and return to the normal HUD if the mode, level data, or route is unavailable.

# AutoGD 0.9.6

* Pass the required `--shadowstep=all` option to GDsolver.
* Fix the immediate solver refusal (exit code 2) caused by invoking the current core without its shadow-step engine enabled.
* Keep the existing level-object validation and route verification unchanged.

# AutoGD 0.9.6

* Ignore visual enter-effect modifiers before the generic unsupported-trigger check.
* Specifically handle ID 27 (SmallToBigEnterEffect, object type 20), the exact cause reported by the user.
* Also ignore the other visual enter-effect variants (IDs 22-28 and 55-59); log the number skipped.
* Keep rejecting unknown modifiers that may affect gameplay.

* Add an explicit early skip for modifier ID 29 / object type 20 and log when it is encountered.
* Show the loaded AutoGD version in the HUD and popup to identify the actual binary.
* Prefix unsupported-trigger diagnostics with the build version.

# AutoGD 0.9.6

 * Ignore legacy and current color-only triggers (including ID 29 BG color) during route export.
 * Continue rejecting unknown gameplay modifiers and triggers.
 
* Removed the fixed-length truncation of unsupported-object reasons in the HUD and popup.
 * Wrapped long reasons across multiple lines so the complete trigger/object ID is visible.
 * Reduced status label scale and repositioned the popup status block to fit multi-line details.

* Expanded static level export for one-way platforms, slopes, common portals, speed portals, pads and orbs.
 * Ignored decorative objects and coins that do not affect route reachability.
 * Continued to reject moving/grouped objects and mechanics that need extra trigger or teleport state.
 * Added the concrete unsupported object/trigger reason to the HUD and status popup instead of only showing UNAVAILABLE.
 * Kept one autopilot path and the existing in-game settings.
