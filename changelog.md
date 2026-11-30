# AutoGD 0.9.18 test

- Удалена пауза игрового уровня через `m_started = false`, из-за которой после resetLevel куб мог оставаться в стартовом состоянии.
- Во время поиска временно устанавливается только громкость SFX в 0 через FMODAudioEngine; музыка и игровой цикл продолжают работать.
- Сохраняется и восстанавливается исходная громкость эффектов после успеха, ошибки, отключения автопилота, завершения теста и выхода из уровня.
- Исходящий PlayLayer при автоматическом переходе не восстанавливает громкость поверх поиска, уже запущенного на новом уровне.

- Во время поиска GDsolver приостанавливается физическая симуляция текущего игрового уровня через штатный флаг m_started.
- postUpdate продолжает выполняться, поэтому фоновый поток решателя и отображение прогресса не останавливаются.
- После получения маршрута исходное состояние симуляции восстанавливается перед resetLevel и воспроизведением.
- Восстановление также предусмотрено при ошибке поиска, отключении автопилота, завершении массового теста и выходе из уровня.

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
