# plasma-mobile 6.8.4 + Qt 6.12.1: жесты навигации не работают

Эффект KWin `mobiletaskswitcher` не загружается, поэтому нет жеста «свайп снизу» и переключателя задач
(`qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.isEffectLoaded mobiletaskswitcher` → false). Ошибка KWin:
`TaskList.qml:129:33: Type annotations on default parameters are not supported`.

Причина (проверено на телефоне маленькими файлами через `/usr/lib/qt6/bin/qml`): Qt 6.12 не принимает функцию,
у которой есть аннотации типов и значение по умолчанию со скобочным выражением, ссылающимся на другой параметр
(`function f(v: int, e = (v != 0)): void`). Без аннотаций та же функция принимается.

Исправление на телефоне (21.12.2026), разница в `plasma-mobile-6.8.4-taskswitcher-qt6.12.diff`:
`/usr/share/kwin/effects/mobiletaskswitcher/contents/ui/TaskList.qml` и `TaskSwitcherHelpers.qml` — у четырёх функций
со значениями по умолчанию убраны аннотации типов, тернарное значение по умолчанию `taskEasing` вычисляется в теле.
Оригиналы: `/root/TaskList.qml.orig`, `/root/TaskSwitcherHelpers.qml.orig`.

KWin держит в памяти неудачную попытку разбора: правка действует после перезапуска сеанса (или перезагрузки).
Обновление пакета plasma-mobile затрёт правку: после обновления проверить загрузку эффекта.
