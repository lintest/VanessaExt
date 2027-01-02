## Самостоятельная сборка библиотеки

Порядок самостоятельной сборки библиотеки внешних компонент из исходников:
1. Для сборки необходимо установить Visual Studio Community 2019
2. Скачиваем и устанавливаем библиотеку [**boost**](http://www.boost.org/users/download/)
3. Чтобы работала сборка примера обработки EPF надо установить OneScript версии 1.0.20 или выше
4. Устанавливаем VirtualBox и разворачиваем в минимальной конфигурации Ubuntu 18.04 или CentOS 8
5. Устанавливаем на Linux необходимые пакеты (см. ниже) и дополнения гостевой ОС
6. Подключаем в VirtualBox общую папку с исходными текстами внешней компоненты
7. В среде Linux для компиляции библиотек запустить ./build.sh
8. В среде Window для завершения сборки запустить ./compile.bat

Сборка для Linux в CentOS 8:
```bash
yum -y group install "Development Tools"
yum -y install cmake glibc-devel.i686 glibc-devel libuuid-devel
yum -y install libstdc++-devel.i686 gtk2-devel.i686 glib2-devel.i686
yum -y install libstdc++-devel.x86_64 gtk2-devel.x86_64 glib2-devel.x86_64
yum -y install libXtst-devel.i686 libXtst-devel.x86_64
git clone https://github.com/lintest/VanessaExt.git
cd VanessaExt
./build.sh
```

Сборка для Linux в Ubuntu 18.04:
```bash
sudo dpkg --add-architecture i386
sudo apt update
sudo apt install -y build-essential cmake git
sudo apt install -y gcc-multilib g++-multilib
sudo apt install -y uuid-dev libx11-dev libxrandr-dev libpng-dev
sudo apt install -y libxtst-dev libxtst-dev:i386
git clone https://github.com/lintest/VanessaExt.git
cd VanessaExt
./build.sh
```

### RE-flex (парсер Gherkin)

RE-flex берётся из форка `lintest/RE-flex` (ветка `master`), который поднят до
upstream `6.5.0` (коммит `c06bb16`). Раньше форк стоял на `v3.0.1` — с тех пор
в upstream появились SIMD-матчер, обновлённые Unicode-таблицы и новые файлы
`lib/simd.cpp`, `unicode/letter_case.cpp`, `unicode/composer.cpp`.

* Linux — `scripts/ci-linux-build.sh` клонирует форк и собирает `bin/reflex`
  скриптом `./build.sh` внутри контейнера `ubuntu:18.04`;
* Windows — готовые `bin/win32/reflex.exe` и `bin/win64/reflex.exe` лежат в git
  самого репозитория, поэтому шаг «RE-flex» в `windows-deps` только клонирует
  ветку;
* исходники `lib/` и `unicode/` компилируются в составе цели `GherkinLexer`
  (см. `CMakeLists.txt`); состав файлов должен соответствовать
  `RE-flex/lib/Make`. Файлы под AVX2/AVX512BW не подключены: им нужны
  отдельные флаги компилятора.

Версия не просто ожидается, а проверяется: оба шага (Linux и Windows) сверяют
вывод `reflex -V` с `6.5`/`REFLEX_EXPECTED` и падают при расхождении — другой
RE-flex меняет токенизацию Gherkin, и такое расхождение лучше поймать сразу,
чем в автотестах.

При обновлении версии синхронно меняются: `REFLEX_EXPECTED` в
`scripts/ci-linux-build.sh`, версия в шаге «RE-flex» в
`.github/workflows/build.yml` и ключи кэша `reflex650` (Linux — 3 места,
Windows — 3 места). После обновления обязательно прогоняются тесты парсера:
новые Unicode-таблицы могут изменить токенизацию на граничных случаях.

## Сборка в CI

Основной контур — GitHub Actions, файл `.github/workflows/build.yml`:

* job **linux-deps** один раз собирает зависимости Linux (RE-flex, OpenCV,
  Boost под обе разрядности) в контейнере `ubuntu:18.04` и кладёт их в кэш —
  симметрично `windows-deps`;
* job **linux-build** — matrix по разрядностям: Lin32 и Lin64 собираются на
  двух раннерах одновременно (`scripts/ci-linux-build.sh 32` / `64`), каждая
  нога проверяет ABI-базовую линию своего `.so` и выгружает его артефактом;
* job **linux** ждёт обе ноги, прогоняет C++ юнит-тесты и собирает `AddIn.zip`
  с двумя библиотеками и их `.debug`;
* job **linux-test** (ubuntu-22.04) ставит учебную платформу 1С, поднимает
  Xvfb с оконным менеджером openbox, собирает `.epf` с Linux-библиотекой и
  прогоняет автотесты в тонком клиенте (скрипт `scripts/ci-linux-test.sh`);
* job **windows-deps** один раз собирает зависимость-зависимые библиотеки
  (boost, OpenCV, libgit2/libssh2, RE-flex) и кладёт их в кэш;
* job **windows-build** — matrix по разрядностям: Win32 и Win64 собираются на
  двух раннерах одновременно, каждая нога выгружает свою dll;
* job **windows-tests** — C++ юнит-тесты под Windows, чтобы не задерживать
  упаковку;
* job **windows** ждёт `linux` и `windows-build`, пакует `AddIn.zip` и
  `Debug.zip` скриптом `scripts/ci-pack-windows.ps1`, собирает `.epf`,
  прогоняет автотест в тонком клиенте и на `master` создаёт черновик релиза.

Linux и Windows собираются параллельно: у `windows-deps` и `windows-build`
нет `needs: linux`, Linux-библиотеки нужны только на упаковке `AddIn.zip`.
Разрядности внутри каждой платформы тоже собираются параллельно: `linux-build`
и `windows-build` — matrix из двух ног.

Зависимости между job'ами передаются через кэш GitHub Actions, поэтому промах
кэша — это не только медленно, но и повод упасть: CMake не найдёт Boost.
Кэш-ключ `lin-deps-ocv452-boost192-reflex650-*` общий у `linux-deps`,
`linux-build` и `linux`, кэш Windows (`win-deps-v3-*`) — у `windows-deps`,
`windows-build`, `windows-tests` и `windows`. Ключ меняется только вместе с
версиями зависимостей или скриптом сборки, поэтому при обычной правке кода
шаги сборки зависимостей пропускаются. В `linux` дополнительно стоит страховка
от вытеснения кэша: если `boost_1_92_0/stage/lib` после восстановления пуст,
зависимости дособираются тем же `scripts/ci-linux-build.sh deps` в контейнере
`ubuntu:18.04`, а не роняют прогон на конфигурировании.

В job **linux** также прогоняются C++ юнит-тесты через ctest
(`ProcessUtilsTest`, `RegExpTest`), в job **windows-tests** к ним добавляется
`IsolatedDesktopTest`. Тестовые шаги блокирующие: провал любого теста валит
прогон, как и провал автотестов в клиенте 1С. По-тестовая картина видна в
сводке прогона (таблица «тест / исход / длительность»), а JUnit XML
(`ctest-junit.xml`, `junit-1c-*.xml`) выгружается
артефактами — его понимают любые CI-просмотрщики. Отчёты строит
`scripts/ci-tests-report.py`.

Платформа для Linux-прогона берётся из ветки `platform-linux` репозитория
`lintest/tools1c`; каталог `~/1c/dist` кэшируется по SHA этой ветки. Образ
`ubuntu-22.04`, а не 24.04: платформа собрана под WebKitGTK 4.0
(`libwebkit2gtk-4.0`, `libsoup-2.4`). Заодно это проверка ABI-базовой линии —
`.so` собрана на 18.04 и должна загрузиться на более новой системе.

Часть автотестов платформозависима, поэтому в
`Example/Forms/Autotests/Ext/Form/Module.bsl` набор фильтруется функцией
`ЭтоЛинукс()`:

* `Тест_УправлениеПриложением`, `Тест_УвеличениеЭкрана`,
  `Тест_МетодыВизуаилзации` — построены на UIAutomation/WinAPI/Magnifier и
  объявлены в `WindowsControl.cpp` внутри `#ifdef _WINDOWS`;
* `Тест_ФункционалGit` и проверка компоненты `GitFor1C` — libgit2
  собирается только на Windows (`CMakeLists.txt`: `NOT UNIX AND WITH_LIBGIT2`);
* проверки «занятого файла» в `Тест_ОшибкиПарсингаGherkin` — в POSIX файл,
  открытый на запись, доступен на чтение, поэтому эти проверки только для
  Windows.

Оконный менеджер в Linux-прогоне обязателен: без WM не работают активное окно,
позиционирование и максимизация, которые проверяют
`Тест_СвойстваУправлениеОкнами` и `Тест_МетодыУправлениеОкнами`.

Версия сборки складывается из файла `VERSION` (база, сейчас `1.4.0`) и номера
сборки внутри версии: `1.4.0.<N>`, где `N` — число коммитов после того коммита,
который последним менял `VERSION`, плюс один. Считает её
`scripts/ci-version.sh`; `github.run_number` не используется: он не
сбрасывается при подъёме версии и дал бы `1.5.0.347` на первой же сборке
`1.5.0`. Отсюда два следствия: в job'ах, которые считают версию, checkout идёт
с `fetch-depth: 0` (на неполной истории скрипт падает с внятной ошибкой), а
перезапуск того же коммита даёт ту же версию — это та же сборка. Для job'а
windows нужен секрет репозитория `KEY_1CV8T` — пароль к архиву платформы
в `lintest/tools1c`.

Линейная версия (`1.4.0.22`) бывает только у сборки `master` и у сборки тега.
Любая другая ссылка — ветка, PR, локальная сборка — получает суффикс
`-g<короткий sha>` (как `git describe --long`): `1.4.0.22-g4f5211c`, а с
незакоммиченными правками — `1.4.0.22-g4f5211c-dirty`. Причина не в
красоте: номер сборки считается по коммитам, а не по ветке, поэтому ветка,
ушедшая вперёд, получает номер **больше** последнего релизного (`master`
`1.4.0.22`, ветка с двумя коммитами — `1.4.0.24`). Без суффикса такой
артефакт неотличим от будущего релиза — тот же вид имени, тот же
`manifest.xml`, та же строка в `Version` компоненты, — и собранную из ветки
библиотеку легко принять за выпущенную. Числовая часть при этом остаётся
общей: `1.4.0.22` на `master` и `1.4.0.22-g<sha>` на ветке — один и тот же
код, и по числам видно, что ветка не обгоняла `master`.

Автотест запускает внешнюю обработку `Example/Forms/AppVeyor`, а та по ходу
прогона пишет рядом с собой `tests-report.jsonl` — поток JSON-объектов, по
записи на старт и на результат каждого теста (`outcome=Running`, затем
`Passed`/`Failed`), плюс сообщения. Файл дописывается, поэтому отчёт уцелевает,
даже если клиента прибьют по таймауту или он упадёт посередине прогона.
По-тестовую картину даёт `scripts/ci-tests-report.py`: он сворачивает записи по
имени теста и строит JUnit XML и markdown-таблицу для `GITHUB_STEP_SUMMARY`.
Отдельного API для результатов тестов, как в AppVeyor, в GitHub Actions нет —
JUnit XML и сводка шага его заменяют, поэтому HTTP-приёмник
(`scripts/ci-results-stub.py`) и `app_port.txt` больше не нужны.

Единственный контур CI — GitHub Actions (`.github/workflows/build.yml`). Раньше
параллельно работал AppVeyor (`appveyor.yml`), он удалён: его шаги перенесены в
`build.yml`, а GUI-прогон в клиенте 1С на Windows выполняет job `windows`.
Если эта джоба начнёт флакать из-за отсутствия интерактивной сессии на
хостинговом раннере — правьте её шаги, а не возвращайте второй CI.

### Версия в артефактах, манифесте и теге

Одна и та же версия встречается в трёх записях, и путать их нельзя:

| Где | Пример | Запись |
| --- | --- | --- |
| `version.h` (`VERSION_FULL`), `AddInNative::version()`, имя и тег релиза | `1.4.0.21` | через точку |
| имена библиотек в `AddIn.zip` и пути в `manifest.xml` | `VanessaExtLin64_1-4-0-21.so` | суффикс `_1-4-0-21` ПЕРЕД расширением |
| `VERSION_MAJOR/MINOR/REVISION/BUILD` в `version.h` | `1 4 0 21` | четыре отдельных макроса |

На ветке суффикс ссылки несут первые две записи, а макросы — нет: числа
остаются числами, иначе не скомпилируется `AddInNative.rc`
(`VER_FILE_VERSION` — четыре числа ресурсной версии). То есть у ветки
`VERSION_FULL` = `1.4.0.22-g4f5211c`, файлы —
`VanessaExtLin64_1-4-0-22-g4f5211c.so`, а `VERSION_BUILD` = `22`.
Поэтому числовая часть отделяется от суффикса в двух местах, которые пишут
`version.h`: `manifest.ps1` (Windows) и `scripts/ci-linux-build.sh` (Linux).
Имя ветки в версию не попадает сознательно: слэши и кириллица не переживут
путь в `manifest.xml`, а sha точнее — он однозначно указывает на код.

Тег релиза пишется через точку, как все прежние (`1.3.9.181`): имя релиза и
`tag_name` берут одну и ту же строку `needs.linux.outputs.version`, поэтому тег,
имя черновика и `VERSION_FULL` в собранной библиотеке совпадают. Дефисы в тег
не попадают по построению: черновик создаётся только с `master`, а там версия
линейная (сборка тега тоже — `ci-version.sh` не добавляет суффикс, когда
`GITHUB_REF` начинается с `refs/tags/`). В именах файлов дефисы были и раньше —
их требует `manifest.xml`: платформа читает путь из
манифеста буквально, и если файл в архиве назван иначе (или суффикс стоит после
расширения — `VanessaExtLin32.so_1-3-9-25`), `ПодключитьВнешнююКомпоненту` молча
не находит библиотеку, а прогон заканчивается «0 тестов» без причины в логе.

Манифест собирается в двух местах: `manifest.ps1` (Windows, он же пишет
`version.h`) и heredoc в шаге «Упаковка Linux-артефакта» (на Linux
`manifest.ps1` не запускается). Linux-манифест попадает и в Windows-артефакт —
в `AddIn.zip` уезжает тот, что был в Linux-архиве, поэтому
`scripts/ci-pack-windows.ps1` распаковывает Linux-артефакт в отдельный каталог
(библиотеки копирует, манифест — нет) и сверяет пути из манифеста с содержимым
`AddIn.zip`, падая при расхождении.

Версия внутри библиотеки тоже проверяема: `version.h` пишется на каждой
платформе по-своему (`manifest.ps1` на Windows, `scripts/ci-linux-build.sh` на
Linux из `BUILD_VERSION`), но набор макросов у них одинаковый, поэтому
`AddInNative::version()` на обеих платформах возвращает одну строку — например,
`1.4.0.21`.

### Состав релиза

В черновик релиза (`windows` → шаг «Draft release») уезжают:

| Файл | Что внутри |
| --- | --- |
| `AddIn.zip` | четыре библиотеки + `manifest.xml` — то, что подключается как компонента |
| `Debug.zip` | символы: `.so.debug` с Linux, `.pdb` и `symbols-win<arch>.txt` с Windows |
| `Docs.zip` | `Docs/*.md`, кроме `BuildLibrary.md` (описание CI, не для пользователя) |
| `tests-summary.md` | таблица «тест / исход / длительность» из `ci-tests-report.py` |

`VanessaExt.epf` в релиз не публикуется: внешняя обработка собирается только
для прогона автотестов. `tests-report.jsonl`, `junit-*.xml`, `trace.log`, дампы
и сами `.dll`/`.so` в релиз тоже не идут: это диагностика, она живёт в
артефактах прогона с коротким сроком хранения.

### Контракт с vanessa-automation

Сборка [Pr-Mex/vanessa-automation](https://github.com/Pr-Mex/vanessa-automation)
забирает компоненту сама (`lib/packages.os`, список пакетов — `lib/packages.json`).
Отдельный файл контрольной суммы она **не читает**: при `upgrade` скрипт берёт
`/repos/lintest/VanessaExt/releases/latest`, находит в `assets` запись с
`name = "AddIn.zip"`, скачивает её и сам считает SHA256, складывая результат в
поле `hash`; `version` берётся из **имени релиза**. При `download` тот же хеш
сверяется с файлом по зафиксированному `url` — расхождение печатается как
«Хеш-сумма файла не совпадает с эталоном».

Что из этого следует для нас:

* имя ассета — ровно `AddIn.zip`, без версии в имени: по нему идёт поиск в
  `assets`;
* имя релиза и тег — одна строка `needs.linux.outputs.version` (`1.4.0.21`), и
  тег попадает в `url`, которым пользуется `download`;
* `AddIn.zip` собирается воспроизводимо (`New-ReproducibleZip` в
  `scripts/ci-pack-windows.ps1`: порядок записей по имени, одинаковая отметка
  времени `1980-01-01`). Иначе перезапуск того же коммита — а по схеме
  `scripts/ci-version.sh` он даёт тот же тег — заменял бы ассет другими байтами,
  и записанный у потребителя `hash` переставал бы совпадать при той же версии;
* SHA256 готового `AddIn.zip` печатается в сводку шага упаковки, чтобы
  закрепить значение в `packages.json` без скачивания файла.

Отдельно про видимость: `releases/latest` у GitHub **не отдаёт черновики и
prerelease**. Пока релиз публикуется как `prerelease: true`, `upgrade` в
vanessa-automation его не увидит и оставит прежние `hash`/`version`.

### Разбор падения клиента

Клиент 1С падает в нативном коде с `0xC0000005` (access violation). `Попытка` в
1С такой сбой не ловит: процесс умирает мгновенно, и в логе шага остаётся только
код возврата `-1073741819`. По шагам теста виновника не найти: `ВыполнитьТесты`
обходит `Соответствие` в хеш-порядке, поэтому «последний тест в отчёте» ничего
не значит. Отсюда два инструмента:

* маркеры в `trace.log` — `ЗаписатьМаркер` в формах `AppVeyor` и `Autotests`
  пишет строку перед каждым тестом и вокруг подозрительных вызовов (запуск
  процесса, получение списка окон). Есть маркер «тест начат: …» — значит
  следующий по порядку тест и есть виновник;
* `scripts/ci-crash-report.ps1` — включает `LocalDumps` Windows Error Reporting
  в ветке `HKCU` (администратор не нужен), после падения печатает faulting
  module и fault offset из журнала `Application` и снимает настройку в шаге
  `if: always()`.

Что нужно для разбора дампа — всё из одного и того же прогона:

| Артефакт | Что внутри | Сколько живёт |
| --- | --- | --- |
| `windows-crash` | `dumps/**` (`*.dmp`), `trace.log` | 14 дней |
| `windows-bin-32`, `windows-bin-64` | dll, `.pdb`, `symbols-win<arch>.txt` | 30 дней |
| `linux-bin-32`, `linux-bin-64` | `.so`, `.so.debug`, `symbols-lin<arch>.txt` | 30 дней |
| `Debug.zip` | `.so.debug` с Linux и `.pdb` + `symbols-win<arch>.txt` с Windows | как релиз |

Имя `.pdb`/`.so.debug` менять нельзя: оно записано в CodeView-записи dll и в
`.gnu_debuglink` соответственно, и отладчик ищет файл именно по этому имени.
Поэтому версия живёт не в имени символов, а рядом — в `symbols-*.txt`: там
версия, коммит, номер прогона и имена модуля с символами. Через месяц без этого
файла не сказать, к какому прогону относится `.pdb`.

Вердикт шага автотестов при этом ставится не по коду возврата клиента и не по
`success.txt`, а по машинному отчёту `tests-report.jsonl`:
`scripts/ci-tests-report.py --expect 33` (на Linux — 29, оконных тестов там нет).
Аварийный выход уже ПОСЛЕ прогона (в прогоне 120 — `0xC0000005` при 33
пройденных тестах) не делает результат тестов ложным, а недобор тестов так же
важен, как провал: значит набор не доехал до конца. `success.txt` и код возврата
остаются диагностикой — о них пишется аннотация-предупреждение.

### Локальная сборка .epf и автотесты

`scripts/build-epf-local.ps1` повторяет ту последовательность, которая раньше
выполнялась в AppVeyor (`appveyor.ps1` + шаги `build_script`/`after_build`):

```powershell
powershell -File scripts\build-epf-local.ps1
```

Что делает скрипт:

1. находит платформу (по умолчанию `8.3.27`, как в CI — база проекта создана
   ею; другие версии на ней падают на `LoadConfigFromFiles`), путь можно задать
   через `-Platform`;
2. готовит файловую базу `database/` (`CREATEINFOBASE` +
   `LoadConfigFromFiles Config /UpdateDBCfg`), как `%CD%/database` в CI;
3. берёт `AddIn.zip` и кладёт его в
   `Example/Templates/VanessaExt/Ext/Template.bin` — источник по приоритету:
   `-AddIn <путь>`, уже лежащий макет (если это настоящий zip с `manifest.xml`),
   артефакт `AddIn.zip` из свежего прогона `build.yml` (нужен `GITHUB_TOKEN`);
4. собирает `VanessaExt.epf` из `Example.xml`;
5. прогоняет `/C autotest`; отчёт `tests-report.jsonl` пишет сама обработка,
   сводку и JUnit собирает `scripts/ci-tests-report.py` (тот же, что в CI).

Без шага 3 макет остаётся пустышкой (122 байта), и обработка открывается с
`trace.log`: «библиотека рядом с обработкой: нет», «Подключение завершено:
Нет» — компонента не загружается. Это самая частая причина «локально не
работает, а в CI работало».

Ключи: `-SkipTests` (только собрать `.epf`), `-RebuildBase` (пересоздать базу),
`-Database`, `-Repo`, `-TestTimeoutSec`. Код возврата — 0, только если `.epf`
собран и `success.txt` записан.

### Совместимость артефакта с дистрибутивами (ABI-базовая линия)

Собранная библиотека должна загружаться на Ubuntu 18.04 (glibc 2.27,
GLIBCXX_3.4.25) и на Ubuntu 20.04 (glibc 2.31, GLIBCXX_3.4.28). Требования
к версиям символов задаёт не исходный код, а окружение компоновки:

* glibc/libm — версия glibc сборочной машины (`statx` требует 2.28, новый
  `exp/log/pow` — 2.29, `__libc_single_threaded` — 2.32);
* libstdc++ — версия рантайма, найденного при линковке. Например,
  `std::condition_variable::wait()` на машине с libstdc++ из GCC 12
  помечается как `GLIBCXX_3.4.30`, и компонента перестаёт загружаться
  на 18.04/20.04 — 1С показывает диалог установки компоненты при каждом
  запуске, потому что `ПодключитьВнешнююКомпоненту` падает на `dlopen`.

Поэтому релизные Linux-сборки делаются в окружении с нужной базовой линией
(Ubuntu 18.04 + gcc-7, см. выше), а результат проверяется скриптом:

```bash
python3 tools/check_abi_baseline.py --glibc 2.27 --glibcxx 3.4.25 \
    bin64/VanessaExtLin64.so bin32/VanessaExtLin32.so
```

Проверка встроена в CI (job Linux). При необходимости пороги можно
ужесточить или ослабить, например для сборки под более старый дистрибутив:
`--glibc 2.17 --glibcxx 3.4.19`.

Для сборки и запуска C++ юнит-тестов:
```bash
cmake -S . -B build \
  -DWITH_GHERKIN=OFF -DWITH_OPENCV=OFF -DWITH_BOOST=ON \
  -DWITH_LIBGIT2=OFF -DVANESSAEXT_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-junit junit.xml --output-on-failure
```
`WITH_BOOST=ON` нужен для `RegExpTest`: он собирает `src/RegExpEngine.cpp`
с `USE_BOOST`. `ProcessUtilsTest` собирает только `src/ProcessUtils.cpp` и
не требует X11/OpenCV/libgit2. `IsolatedDesktopTest` объявлен только под
WIN32 и запускает `notepad.exe` на изолированном рабочем столе — на Linux
его в наборе нет. Без Boost можно собрать только `ProcessUtilsTest`:
`cmake --build build --target ProcessUtilsTest`. Артефакты тестов пишутся
в `build/tests`, а не в исходное дерево. Для сборки всей библиотеки
используйте `./build.sh` или обычный `cmake --build build` с
установленными зависимостями.

Сводку по тестам и JUnit-отчёт для CI можно построить вручную:
```bash
python3 scripts/ci-tests-report.py --format junit --input junit.xml \
  --summary tests-summary.md --title "C++ юнит-тесты"
python3 scripts/ci-tests-report.py --format jsonl --input tests-report.jsonl \
  --junit junit-1c.xml --summary tests-summary.md --title "Автотесты 1С"
# tests-report.jsonl пишет сама обработка Example/Forms/AppVeyor;
# --format appveyor оставлен синонимом для старых командных строк
```

Сборка библотеки [**boost**](https://www.boost.org/doc/libs/1_72_0/more/getting_started/windows.html#prepare-to-use-a-boost-library-binary) для Windows
```Batchfile
b2.exe toolset=msvc link=static threading=multi runtime-link=static release stage
```

Сборка библотеки [**boost**] для Linux
```Batchfile
./b2 cxxflags=-fPIC link=static threading=multi runtime-link=static release stage
```

Установка на VirtualBox дополнений гостевой ОС для Linux:
```bash
mkdir -p /media/cdrom
mount -r /dev/cdrom /media/cdrom
cd /media/cdrom
./VBoxLinuxAdditions.run
sudo usermod -a -G vboxsf "$USER"
reboot
```

Установка современного компилятора С++ на CentOS 7.7
```bash
sudo yum install -y centos-release-scl
sudo yum install -y devtoolset-9-gcc*
scl enable devtoolset-9 bash
```

Установка на VirtualBox дополнений гостевой ОС для CentOS:
```bash
yum group install -y "Development Tools"
yum install -y kernel-devel
mkdir -p /media/cdrom
mount -r /dev/cdrom /media/cdrom
cd /media/cdrom
./VBoxLinuxAdditions.run
reboot
```

Чтобы работала сборка демонстрационной внешней обработки под Linux:
+ Установить [onescript](https://oscript.io/);
+ Добавить в PATH путь к актуальной версии платформы 1с.
  Например, так:
  ```bash
  sudo ln -s /opt/1cv8/x86_64/8.3.18.891/1cv8 /usr/local/bin/1cv8
  ```
  
Для отладки компоненты под Linux:
+ Закомментировать строку _strip -s bin/libVanessaExt*.so_ в файле **build.sh**
+ В файле **CMakeLists.txt** заменить строку:

    _SET(CMAKE_BUILD_TYPE Release CACHE STRING "Build configurations" FORCE)_

  на:
  
    _SET(CMAKE_BUILD_TYPE **Debug** CACHE STRING "Build configurations" FORCE)_
+ При необходимости удалить установленную ранее библиотеку в папке **~/.1cv8/1C/1cv8/ExtCompT/**

Если в момент присоединения к процессу 1с возникает ошибка доступа,
можно выполнить следующую [инструкцию](https://askubuntu.com/questions/41629/after-upgrade-gdb-wont-attach-to-process).

## Автотесты компоненты без платформы 1С (OneScript)

Часть автотестов компоненты не требует ни платформы 1С, ни GUI: ей достаточно
нативной внешней компоненты. Такой набор гоняется через
[OneScript](https://oscript.io/) — независимую реализацию виртуальной машины
языка 1С.

Запуск из корня репозитория (пути к `keywords.json` и картинкам отсчитываются
от текущего каталога):

```bash
oscript tests/oscript/runner.os --библиотека=bin64/VanessaExtLin64.so
```

Если `--библиотека` не указан, раннер сам ищет собранную библиотеку в
`bin64`/`bin32` (`*Lin64.so` на Linux, `*Win64.dll` на Windows).

Что делает раннер:
1. подключает собранную библиотеку как нативную внешнюю компоненту;
2. загружает существующие модули `Example/Forms/xUnitBDD` и
   `Example/Forms/Autotests`, вырезав директивы `&НаКлиенте` и `&НаСервере` —
   OneScript их не поддерживает;
3. играет роль владельца тестов (те же методы, что у формы `AppVeyor`:
   `Добавить`, `ДобавитьШаг`, `ЗаписатьПроблему`, `ПрерватьТест`);
4. завершается с ненулевым кодом, если хотя бы один тест упал.

Чтобы модули тестов оставались загружаемыми в обе среды, платформенные вызовы
в них спрятаны в `Вычислить` (`СистемнаяИнформация`, `ТипПлатформы`,
`ЧтениеZipФайла`, `Картинка`, `COMОбъект`), а `ЭтоЛинукс()` и `ЭтоКартинка()`
не используют платформенных объектов. При правке тестов это нужно сохранять.

Что заведомо не проверяется в этом контуре: UIAutomation, виртуальные рабочие
столы, увеличение экрана, визуализация, звук и прочий Windows-only функционал —
он остаётся за GUI-прогоном в клиенте 1С (job `windows` в `build.yml`).

***

При разработке использовались библиотеки:
- [cpp-c11-make-screenshot by Roman Shuvalov](https://github.com/Butataki/cpp-x11-make-screenshot)
- [Clip Library by David Capello](https://github.com/dacap/clip)
- [Boost C++ Libraries](https://www.boost.org/)
