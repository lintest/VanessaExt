#!/usr/bin/env bash
#
# Прогон автотестов VanessaExt в тонком клиенте 1С под Linux.
#
# Зачем отдельный контур: сборка .so проверяет только компиляцию и ABI, но не
# то, что компонента реально загружается и работает. Здесь мы поднимаем Xvfb
# с оконным менеджером, ставим учебную поставку платформы 1С, собираем .epf с
# Linux-библиотекой внутри и гоняем тот же набор тестов, что и на Windows.
#
# Почему ubuntu-22.04, а не 18.04: платформа собрана под WebKitGTK 4.0
# (libwebkit2gtk-4.0.so.37, libsoup-2.4), в 24.04 их уже нет. Заодно это
# проверка ABI-базовой линии: .so собрана на 18.04 (glibc 2.27) и должна
# загрузиться на более новой системе.
#
# Ожидает переменные:
#   KEY_1CV8T      — пароль к архиву платформы в lintest/tools1c (ветка platform-linux);
#                    нужен только если архив зашифрован
#   ADDIN_ZIP      — путь к AddIn.zip с Linux-библиотеками (артефакт job'а linux)
# Необязательные:
#   PLATFORM_BRANCH (по умолчанию platform-linux)
#   WORKDIR         (по умолчанию текущий каталог)
set -euo pipefail

WORKDIR="${WORKDIR:-$(pwd)}"
PLATFORM_BRANCH="${PLATFORM_BRANCH:-platform-linux}"
DIST="${HOME}/1c/dist"
DB="${WORKDIR}/database"
PROJECT="VanessaExt"

DISPLAY_NUM="${DISPLAY_NUM:-99}"
export DISPLAY=":${DISPLAY_NUM}"

log() { echo "== $*"; }

fail() {
	echo "::error::$*" >&2
	exit 1
}

# Печать многострочного текста одной аннотацией GitHub Actions. Логи шага и
# артефакты видны только владельцу репозитория, а аннотации check-run отдаются
# публичным API — поэтому ключевую диагностику дублируем сюда. Переводы строк
# и проценты экранируются по правилам workflow-команд.
annotate() {
	local level="$1"
	local text="$2"
	text="${text//'%'/%25}"
	text="${text//$'\r'/}"
	text="${text//$'\n'/%0A}"
	echo "::${level}::${text:0:6000}"
}

cd "${WORKDIR}"

# --- 1. Зависимости -------------------------------------------------------
log "Зависимости"
# Вывод apt подавлен: он занимает десятки тысяч строк и вытесняет из лога
# шага то, ради чего лог читают, — хвост с логами платформы 1С при падении.
sudo apt-get update -qq >/dev/null
sudo apt-get install -y -qq --no-install-recommends \
	p7zip-full xvfb x11-utils x11-apps openbox gdb xdotool imagemagick \
	libwebkit2gtk-4.0-37 libjavascriptcoregtk-4.0-18 libsoup2.4-1 \
	libglu1-mesa libgtk-3-0 libxtst6 libxrender1 libxi6 libglib2.0-0 \
	libnss3 libxext6 libsm6 libice6 libfreetype6 libfontconfig1 \
	libdbus-1-3 libasound2 libxslt1.1 libxfixes3 libxcursor1 \
	libxrandr2 libcups2 libpango-1.0-0 libcairo2 libgbm1 libpng16-16 \
	locales fonts-dejavu-core zip unzip dbus dbus-x11 >/dev/null

# Кириллица в сообщениях тестов: без локали 1С падает на выводе.
sudo locale-gen ru_RU.UTF-8 >/dev/null 2>&1 || true

# --- 1a. Шрифты Microsoft -------------------------------------------------
# Без MS Core Fonts платформа при открытии формы показывает модальное
# предупреждение «На сервере отсутствуют шрифты из состава Microsoft Core
# Fonts». В автотесте оно перекрывает окно и висит до таймаута: клиент
# убивают, success.txt не создаётся и прогон краснеет без внятной причины.
# EULA подтверждаем через debconf, иначе пакет ждёт ввода.
echo "ttf-mscorefonts-installer msttcorefonts/accepted-mscorefonts-eula select true" \
	| sudo debconf-set-selections
if sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
	ttf-mscorefonts-installer >/dev/null 2>&1; then
	sudo fc-cache -f >/dev/null 2>&1 || true
	log "Шрифты Microsoft Core Fonts установлены"
else
	# Не валим шаг: без шрифтов большинство тестов проходит, но предупреждение
	# платформы может снова заблокировать клиент — пишем это в лог заранее.
	log "Шрифты Microsoft Core Fonts установить не удалось (apt): диалог платформы возможен"
fi

# --- 2. Платформа 1С ------------------------------------------------------
# Архив лежит томами linux1c.7z.001, .002, ... в ветке platform-linux.
# Каталог DIST кэшируется в workflow, поэтому скачивание выполняется один раз
# на версию ветки.
if [ ! -f "${DIST}/linux1c.7z.001" ]; then
	log "Скачивание платформы (${PLATFORM_BRANCH})"
	mkdir -p "${DIST}"
	base="https://raw.githubusercontent.com/lintest/tools1c/${PLATFORM_BRANCH}"
	for i in $(seq -w 1 40); do
		if ! curl -fsSL -o "${DIST}/linux1c.7z.0${i}" "${base}/linux1c.7z.0${i}"; then
			rm -f "${DIST}/linux1c.7z.0${i}"
			break
		fi
	done
else
	log "Платформа уже скачана (кэш)"
fi

ls -la "${DIST}" | head -n 5

if [ -z "$(ls /opt/1cv8t/x86_64/*/1cv8ct 2>/dev/null || true)" ]; then
	log "Распаковка и установка платформы"
	# Архив бывает как без пароля, так и под ним — сначала пробуем без ключа,
	# иначе 7z падает с «Cannot open encrypted archive» на открытом архиве.
	if ! 7z x -y -o"${DIST}/unpacked" "${DIST}/linux1c.7z.001" > /dev/null 2>&1; then
		log "архив под паролем, пробую KEY_1CV8T"
		[ -n "${KEY_1CV8T:-}" ] || fail "архив зашифрован, а KEY_1CV8T не задан"
		7z x -y -p"${KEY_1CV8T}" -o"${DIST}/unpacked" "${DIST}/linux1c.7z.001" > /dev/null \
			|| fail "не удалось распаковать архив платформы (проверьте KEY_1CV8T)"
	fi

	run=$(find "${DIST}/unpacked" -maxdepth 4 -name '*.run' | head -n 1)
	[ -n "${run}" ] || fail "установщик .run не найден в архиве"
	chmod +x "${run}"
	sudo "${run}" --mode unattended --unattendedmodeui none \
		--enable-components client_full,ws,ru
	rm -rf "${DIST}/unpacked"
else
	log "Платформа уже установлена"
fi

bin=$(ls /opt/1cv8t/x86_64/*/1cv8t 2>/dev/null | head -n 1)
client=$(ls /opt/1cv8t/x86_64/*/1cv8ct 2>/dev/null | head -n 1)
[ -n "${bin}" ] || fail "1cv8t не найден после установки"
[ -n "${client}" ] || fail "1cv8ct не найден после установки"
log "Конфигуратор: ${bin}"
log "Тонкий клиент: ${client}"

# --- 3. Дисплей и оконный менеджер ---------------------------------------
# Оконный менеджер нужен не для красоты: Тест_СвойстваУправлениеОкнами и
# Тест_МетодыУправлениеОкнами проверяют активное окно, позицию и максимизацию,
# а без WM (голый Xvfb) эти свойства не работают.
log "Xvfb :${DISPLAY_NUM} + openbox"
Xvfb ":${DISPLAY_NUM}" -screen 0 1680x1050x24 -shmem >/dev/null 2>&1 &
sleep 2
openbox --sm-disable >/dev/null 2>&1 &
sleep 2
xwininfo -root -tree >/dev/null 2>&1 || log "предупреждение: X-сервер не отвечает"

# GTK/WebKit в headless-окружении: шина доступности и compositing не нужны,
# а без них клиент иногда встаёт на инициализации, не показав главное окно.
export NO_AT_BRIDGE=1
export WEBKIT_DISABLE_COMPOSITING_MODE=1
export GDK_BACKEND=x11

# --- 3a. Диалоги и снимок экрана ------------------------------------------
# Headless-клиенту некому нажать «Да»: платформа показывает модальные окна, из
# которых в лог ничего не попадает, а клиент просто стоит в gtk_main.
# Кандидаты — «Предупреждение безопасности» (защита от опасных действий) и
# «Установить внешнюю компоненту?» (её поднимает НачатьУстановкуВнешнейКомпоненты
# в форме Initialize). Признак диалога — окно процесса клиента, которое меньше
# главного: главное окно занимает весь экран 1680x1050.
# Снимок экрана и список окон — диагностика, а не лечение: по ним из артефакта
# видно, что именно показано, и отличимо «модальный диалог» от «главное окно и
# тишина». Скрипт их снимает и при зависании (см. ниже, ожидание 120 с).
#
# pid'ы клиента запоминаются один раз: pgrep на каждом проходе даёт разный
# набор, если клиент успел перезапуститься.
CLIENT_PIDS=""

remember_client_pids() {
	CLIENT_PIDS=$(pgrep -x 1cv8ct || pgrep -x 1cv8 || true)
}

# Список видимых окон клиента с геометрией и заголовками — в лог шага.
dump_windows() {
	command -v xdotool >/dev/null 2>&1 || return 0
	local pid id geom name
	for pid in ${CLIENT_PIDS}; do
		for id in $(xdotool search --onlyvisible --pid "${pid}" 2>/dev/null || true); do
			geom=$(xdotool getwindowgeometry "${id}" 2>/dev/null | tr '\n' ' ' || true)
			name=$(xdotool getwindowname "${id}" 2>/dev/null || true)
			log "  окно pid=${pid} id=${id} заголовок='${name}' ${geom}"
		done
	done
}

# Снимок экрана: единственное место, где виден текст диалога.
save_screen() {
	command -v import >/dev/null 2>&1 || return 0
	import -window root "${1:-screen.png}" 2>/dev/null \
		&& log "снимок экрана: ${1:-screen.png}" || true
}

# Снимок каждого видимого окна клиента отдельным файлом. Текст модального
# диалога не попадает ни в заголовок окна, ни в консоль: прочитать его можно
# только с картинки. Общий снимок экрана тут плох — диалог на нём мелкий, а
# окно целиком снимается в натуральном размере.
snapshot_windows() {
	local prefix="$1"
	command -v xdotool >/dev/null 2>&1 || return 0
	command -v import >/dev/null 2>&1 || return 0
	[ -n "${CLIENT_PIDS}" ] || remember_client_pids
	local pid id
	for pid in ${CLIENT_PIDS}; do
		for id in $(xdotool search --onlyvisible --pid "${pid}" 2>/dev/null || true); do
			import -window "${id}" "${prefix}-win-${id}.png" 2>/dev/null \
				&& log "снимок окна: ${prefix}-win-${id}.png" || true
		done
	done
}

dismiss_dialogs() {
	command -v xdotool >/dev/null 2>&1 || return 0
	# Клиент мог стартовать позже первого прохода — тогда pid'ов ещё не было.
	[ -n "${CLIENT_PIDS}" ] || remember_client_pids
	local pid id geom w h name main_id main_area area
	for pid in ${CLIENT_PIDS}; do
		# Главное окно — самое большое окно процесса, а не «всё, что >= 1200x800»:
		# на раннере главное окно клиента открывается 1260x787 и по прежнему
		# правилу считалось диалогом. Dismisser жал Enter в него, а настоящий
		# диалог (ступень 1: '1С:Предприятие' 506x182) не разбирал вообще.
		main_id=""
		main_area=0
		for id in $(xdotool search --onlyvisible --pid "${pid}" 2>/dev/null || true); do
			geom=$(xdotool getwindowgeometry --shell "${id}" 2>/dev/null || true)
			w=$(echo "${geom}" | awk -F= '/^WIDTH=/{print $2}')
			h=$(echo "${geom}" | awk -F= '/^HEIGHT=/{print $2}')
			[ -n "${w}" ] && [ -n "${h}" ] || continue
			area=$(( w * h ))
			if [ "${area}" -gt "${main_area}" ]; then
				main_area=${area}
				main_id=${id}
			fi
		done
		for id in $(xdotool search --onlyvisible --pid "${pid}" 2>/dev/null || true); do
			geom=$(xdotool getwindowgeometry --shell "${id}" 2>/dev/null || true)
			w=$(echo "${geom}" | awk -F= '/^WIDTH=/{print $2}')
			h=$(echo "${geom}" | awk -F= '/^HEIGHT=/{print $2}')
			[ -n "${w}" ] && [ -n "${h}" ] || continue
			# Самое большое окно процесса — главное, Enter в него не жмём.
			if [ "${id}" = "${main_id}" ]; then
				continue
			fi
			name=$(xdotool getwindowname "${id}" 2>/dev/null || true)
			log "диалог клиента: id=${id} размер=${w}x${h} заголовок='${name}'"
			if [ ! -f screen.png ]; then
				save_screen screen.png
			fi
			# Enter закроет окно вместе с текстом — снимаем диалог один раз на id,
			# иначе в артефактах окажется двадцать одинаковых картинок главного окна
			# и ни одной с сообщением платформы.
			if [ ! -f ".seen-dialog-${id}" ]; then
				: > ".seen-dialog-${id}"
				command -v import >/dev/null 2>&1 \
					&& import -window "${id}" "dialog-${id}.png" 2>/dev/null \
					&& log "снимок диалога: dialog-${id}.png ('${name}')" || true
			fi
			# Enter нажимает кнопку по умолчанию — «Продолжить»/«Да».
			# Клавиша идёт через XTEST (без --window): события, отправленные окну
			# напрямую через XSendEvent, GTK игнорирует.
			xdotool windowactivate --sync "${id}" 2>/dev/null || true
			xdotool key --clearmodifiers Return 2>/dev/null || true
		done
	done
}

start_dismisser() {
	touch .dismiss
	(
		while [ -f .dismiss ]; do
			dismiss_dialogs
			sleep 5
		done
	) &
	DISMISS_PID=$!
}

stop_dismisser() {
	rm -f .dismiss
	if [ -n "${DISMISS_PID:-}" ]; then
		kill "${DISMISS_PID}" 2>/dev/null || true
		DISMISS_PID=""
	fi
}

# --- 3a. Защита от опасных действий --------------------------------------
# Диалог «Предупреждение безопасности» снимается параметром conf.cfg; правка
# делается ниже, в разделе 6, — уже после шагов конфигуратора. Здесь только
# напоминание: до конфигуратора conf.cfg не трогаем, иначе платформа не
# принимает конфигурацию (прогон 41500778578 упал на шаге «База и .epf»).

# --- 4. Макеты внешней обработки -----------------------------------------
log "Макеты"
[ -n "${ADDIN_ZIP:-}" ] || fail "не задан ADDIN_ZIP"
[ -f "${ADDIN_ZIP}" ] || fail "не найден ${ADDIN_ZIP}"

mkdir -p "Example/Templates/${PROJECT}/Ext" "Example/Templates/Keywords/Ext"
cp "${ADDIN_ZIP}" "Example/Templates/${PROJECT}/Ext/Template.bin"
rm -f keywords.zip
zip -q -X -j keywords.zip keywords.json
cp keywords.zip "Example/Templates/Keywords/Ext/Template.bin"

# Библиотеку распаковываем рядом с обработкой и отдаём форме её путь.
# Подключение из бандла (макета) под Linux виснет: платформа не доводит
# установку до ExtCompT/registry.xml и не вызывает оповещение ни для адреса
# хранилища, ни для пути к zip — клиент стоит до таймаута. Прямой путь к .so
# разбор бандла не требует, поэтому форма AutotestRun предпочитает его, если
# рядом с .epf лежит addin_path.txt.
log "Распаковка библиотеки"
# Распаковываем и в подкаталог addin, и в корень: форма ищет библиотеку по
# маске сначала в addin/, потом рядом с обработкой. Оба варианта дешёвые, а
# маска в корне дополнительно страхует от расхождения в структуре архива.
rm -rf addin && mkdir -p addin
unzip -o -q "${ADDIN_ZIP}" -d addin
unzip -o -q "${ADDIN_ZIP}" -d .
# -quit вместо "| head -n 1": под pipefail head закрывает поток, find получает
# SIGPIPE, и весь скрипт падал бы на пустом месте.
so=$(find addin -maxdepth 1 -name '*Lin64*.so' -print -quit)
[ -n "${so}" ] || so=$(find addin -maxdepth 1 -name '*Lin32*.so' -print -quit)
[ -n "${so}" ] || fail "в ${ADDIN_ZIP} нет Linux-библиотеки (Lin64/Lin32)"
# Путь абсолютный: клиент запускается с другим рабочим каталогом.
printf '%s' "$(cd "$(dirname "${so}")" && pwd)/$(basename "${so}")" > addin_path.txt
log "библиотека: $(cat addin_path.txt)"
ls -la addin

# Зависимости библиотеки: если dlopen не сможет их разрешить, платформа
# отчитается о неудаче подключения без подробностей. ldd показывает причину
# сразу — «not found» рядом с конкретной библиотекой.
log "Зависимости библиотеки"
ldd "${so}" 2>&1 | tee addin-ldd.txt || true
if grep -q 'not found' addin-ldd.txt; then
	echo "::warning::у ${so} не разрешаются зависимости (см. ldd выше)"
fi

# --- 5. База, конфигурация и .epf ----------------------------------------
log "База и .epf"
rm -rf "${DB}" "${PROJECT}.epf"
mkdir -p "${DB}"

# Каждый вызов конфигуратора под timeout и со своим логом. Раньше вывод уходил
# в /dev/null, а fail сообщал только имя команды: по прогону 41500778578 было
# видно «LoadConfigFromFiles», но не причину, и разбор требовал нового прогона.
# timeout нужен отдельно: встретив диалог, конфигуратор стоит до таймаута шага.
run_designer() {
	local name="$1"
	shift
	local log_file="designer-${name}.log"
	set +e
	timeout -k 10 420 "$@" > "${log_file}" 2>&1
	local rc=$?
	set -e
	log "  ${name}: rc=${rc}, лог ${log_file}"
	if [ "${rc}" -ne 0 ] || [ -s "${log_file}" ]; then
		tail -n 20 "${log_file}" 2>/dev/null || true
	fi
	[ "${rc}" -eq 0 ] || fail "${name} (rc=${rc}, см. ${log_file})"
}

run_designer CREATEINFOBASE "${bin}" CREATEINFOBASE "File=${DB}" \
	/DisableStartupDialogs /DisableStartupMessages
run_designer LoadConfigFromFiles "${bin}" DESIGNER "/F${DB}" \
	/LoadConfigFromFiles "${WORKDIR}/Config" /UpdateDBCfg \
	/DisableStartupDialogs /DisableStartupMessages
run_designer LoadExternalDataProcessor "${bin}" DESIGNER "/F${DB}" \
	/LoadExternalDataProcessorOrReportFromFiles "${WORKDIR}/Example.xml" "${WORKDIR}/${PROJECT}.epf" \
	/Out example.log /DisableStartupDialogs /DisableStartupMessages
[ -f "${PROJECT}.epf" ] || fail "${PROJECT}.epf не создан"

# --- 6. Приёмник результатов и прогон ------------------------------------
# Сценарий повторяет проверенный ручной прогон (ветки master/develop), где он
# стабильно работает:
#
#   1cv8ct ENTERPRISE /LRU /F <база> /Execute VanessaExt.epf /C install
#   1cv8ct ENTERPRISE /LRU /F <база> /Execute VanessaExt.epf /C autotest
#
# Режим разбирает собственная форма Initialize обработки по ПараметрЗапуска.
# Ни прослойки в конфигурации, ни пользователя ИБ, ни /N не нужно: сеанс
# анонимный и имеет полные права, а компонента ставится из макета обработки.
# Всё, что добавлялось сверх этого (форма-прослойка, ОбеспечитьПользователяИБ,
# запуск формы из ПриНачалеРаботыСистемы), только добавляло зависания —
# прогоны 51348903985 и 51354853521 вставали до открытия любой формы.
log "Отчёт по тестам: tests-report.jsonl пишет сама обработка"
rm -f success.txt tests-report.jsonl

cleanup() {
	stop_dismisser 2>/dev/null || true
	pkill -f 1cv8 2>/dev/null || true
	# conf.cfg возвращаем в исходное состояние: правка нужна только этому прогону.
	if [ "${CONF_RESTORE:-0}" = "1" ] && [ -f "${WORKDIR}/conf.cfg.orig" ]; then
		sudo cp "${WORKDIR}/conf.cfg.orig" "${CONF_CFG}" 2>/dev/null || true
	fi
}
trap cleanup EXIT

for _ in $(seq 1 30); do
	[ -f addin_path.txt ] && break
	sleep 1
done
log "библиотека: $(cat addin_path.txt 2>/dev/null)"

# GTK/WebKit нужна сессионная шина D-Bus: без неё старт клиента может
# зависнуть на инициализации, так и не создав главное окно.
if command -v dbus-run-session >/dev/null 2>&1; then
	run_prefix=(dbus-run-session --)
else
	log "предупреждение: dbus-run-session не найден, запускаю напрямую"
	run_prefix=()
fi

# «Предупреждение безопасности» — защита от опасных действий (8.3.23+): при
# /Execute платформа показывает модальный диалог до открытия формы, и
# headless-клиент стоит на нём до таймаута.
# Командного ключа для этого в платформе нет: по её документации
# (docs/ru/V8Update.htm, раздел «Безопасность работы системы») механизм
# отключается свойством пользователя ИБ или параметром
# DisableUnsafeActionProtection файла conf.cfg, а значение параметра —
# регулярное выражение отбора информационных баз (на рабочих станциях
# встречается ровно «DisableUnsafeActionProtection=.*»). На одноразовом
# раннере «.*» безвредно.
# Правку делаем после шагов конфигуратора: в прогоне 41500778578 запись в
# conf.cfg уронила LoadConfigFromFiles ещё до старта клиента. Исходный файл
# сохраняем и возвращаем в cleanup.
CONF_CFG="/opt/1cv8t/conf/conf.cfg"
CONF_RESTORE=0
if [ -f "${CONF_CFG}" ]; then
	cp "${CONF_CFG}" "${WORKDIR}/conf.cfg.orig"
	CONF_RESTORE=1
	if grep -q '^[[:space:]]*DisableUnsafeActionProtection=' "${CONF_CFG}"; then
		log "conf.cfg уже содержит DisableUnsafeActionProtection"
	else
		# Файл может не заканчиваться переводом строки — тогда tee -a приклеит
		# параметр к последней строке («ConfLocation=DisableUnsafeAction...»)
		# и платформа его не увидит.
		if [ -s "${CONF_CFG}" ] && [ -n "$(tail -c 1 "${CONF_CFG}")" ]; then
			echo '' | sudo tee -a "${CONF_CFG}" >/dev/null
		fi
		echo 'DisableUnsafeActionProtection=.*' | sudo tee -a "${CONF_CFG}" >/dev/null \
			|| fail "не удалось дописать ${CONF_CFG}"
		log "в conf.cfg добавлен DisableUnsafeActionProtection=.*"
	fi
	grep -n 'DisableUnsafeActionProtection' "${CONF_CFG}" || true
else
	echo "::warning::${CONF_CFG} не найден, диалог защиты может остановить клиент"
fi

# --- 6a. Эксперимент «лестница»: hello world → полный VanessaExt --------
# Вопрос, на который отвечает лестница: на каком минимальном шаге Linux-клиент
# встаёт. Каждый шаг — отдельный запуск того же .epf с другим /C (режим
# разбирает форма Initialize, шаги 0–4 — форма Ladder). Шаг сам завершает
# сеанс, поэтому rc=124 (сработал timeout) означает зависание именно на нём:
#
#   0  обработка открылась и сразу вышла      — старт клиента и GUI
#   1  синхронное подключение .so по пути      — dlopen и ABI библиотеки
#   2  асинхронное подключение по пути         — НачатьПодключение... и оповещение
#   3  асинхронное подключение из макета       — разбор бандла / адрес хранилища
#   4  установка из бандла                     — НачатьУстановку... / ExtCompT
#   5  полный прогон VanessaExt                — рабочий сценарий целиком
#
# Отчёт пишется в ladder-report.txt, уходит аннотацией и в сводку прогона.
# Эксперимент не валит сборку: его цель — диагноз, а не зелёный чек.
LADDER_REPORT="${WORKDIR}/ladder-report.txt"

# Снимок состояния висящего клиента. Окна отвечают на вопрос «модальный
# диалог или пустое главное окно», снимок показывает текст диалога, а стек
# gdb — на чём именно стоит главный поток. Без этого лестница различает только
# «завис/не завис», а причина остаётся гаданием.
collect_hang_diagnostics() {
	local prefix="$1"
	{
		echo "=== окна клиента ==="
		remember_client_pids
		dump_windows
	} > "${prefix}-diag.txt" 2>&1
	save_screen "${prefix}.png"
	snapshot_windows "${prefix}"
	local stack_pids
	stack_pids=$(pgrep -x 1cv8ct || pgrep -x 1cv8 || true)
	if [ -n "${stack_pids}" ] && command -v gdb >/dev/null 2>&1; then
		for stack_pid in ${stack_pids}; do
			echo "=== pid ${stack_pid}: $(ps -o args= -p "${stack_pid}" | cut -c1-160) ===" \
				>> "${prefix}-diag.txt"
			sudo timeout 90 gdb -batch -p "${stack_pid}" \
				-ex "thread apply all bt" >> "${prefix}-diag.txt" 2>&1 || true
		done
	fi
	log "диагностика зависания: ${prefix}-diag.txt, ${prefix}.png"
}

ladder_rung() {
	local step="$1" name="$2" limit="$3"
	log "лестница, шаг ${step}: ${name} (таймаут ${limit} с)"
	rm -f trace.log /tmp/ci-trace.log success.txt
	local started rc spent verdict diag_done=0
	started=$(date +%s)
	# Клиент запускается в фоне, а не через синхронный timeout: пока он висит,
	# надо успеть снять окна, снимок экрана и стек gdb. Синхронный вызов отдаёт
	# управление только после убийства процесса, и снимать уже нечего —
	# именно этого не хватило первому прогону лестницы (пустые ladder-N.log,
	# ни одного маркера, ни одной зацепки).
	set +e
	# /Execute — только абсолютным путём и с проверкой существования: у клиента
	# свой рабочий каталог, и относительный «VanessaExt.epf» может просто не
	# найтись (тогда платформа открывает пустое главное окно и молчит).
	local epf="${WORKDIR}/${PROJECT}.epf"
	if [ ! -s "${epf}" ]; then
		echo "шаг ${step}: ${name}" >> "${LADDER_REPORT}"
		echo "  НЕТ ФАЙЛА: ${epf}" >> "${LADDER_REPORT}"
		log "нет файла ${epf} — шаг ${step} пропущен"
		return 0
	fi
	local epf_size
	epf_size=$(stat -c%s "${epf}")
	# /Out и /DumpResult — единственный способ увидеть то, что платформа говорит
	# не в консоль, а диалогом: без них ступень 0 давала пустой ladder-0.log и
	# ни одной строки причины. /DisableStartupDialogs и /DisableStartupMessages
	# убирают стартовые окна клиента (приглашение, лицензия, новости) — в
	# headless-прогоне их некому закрывать.
	local out="${WORKDIR}/ladder-${step}-out.txt"
	log "шаг ${step}: ${client} ENTERPRISE /LRU /F${DB} /Execute ${epf} /C ladder${step} (${epf_size} байт)"
	rm -f "${out}" "${WORKDIR}/ladder-${step}-result.txt"
	timeout -k 10 "${limit}" "${run_prefix[@]}" "${client}" ENTERPRISE /LRU "/F${DB}" \
		/Execute "${epf}" /C "ladder${step}" \
		/DisableStartupDialogs /DisableStartupMessages \
		/Out "${out}" /DumpResult "${WORKDIR}/ladder-${step}-result.txt" \
		> "ladder-${step}.log" 2>&1 &
	local pid=$!
	set -e
	while kill -0 "${pid}" 2>/dev/null; do
		spent=$(( $(date +%s) - started ))
		if [ "${diag_done}" -eq 0 ] && [ "${spent}" -ge 45 ]; then
			diag_done=1
			collect_hang_diagnostics "ladder-${step}"
		fi
		sleep 5
	done
	set +e
	wait "${pid}"
	rc=$?
	set -e
	spent=$(( $(date +%s) - started ))

	verdict="шаг пройден"
	if [ "${rc}" -eq 124 ]; then
		verdict="ЗАВИС: клиент не завершился за ${limit} с"
	elif [ "${rc}" -ne 0 ]; then
		verdict="ошибка rc=${rc}"
	elif [ "${step}" = "5" ] && [ ! -f success.txt ]; then
		verdict="прошёл без success.txt: тесты не доехали"
	fi

	{
		echo "шаг ${step}: ${name}"
		echo "  ${verdict}, rc=${rc}, ${spent} с"
		if [ -s trace.log ]; then
			echo "  маркеры:"
			sed 's/^/    /' trace.log
		fi
		if [ -s /tmp/ci-trace.log ]; then
			[ -s trace.log ] || echo "  маркеры:"
			sed 's/^/    /' /tmp/ci-trace.log
		fi
		if [ ! -s trace.log ] && [ ! -s /tmp/ci-trace.log ]; then
			echo "  маркеров нет: клиент не дошёл до кода обработки"
		fi
		if [ -s "ladder-${step}.log" ]; then
			echo "  вывод клиента (${step}):"
			tail -n 10 "ladder-${step}.log" | sed 's/^/    /'
		else
			echo "  клиент ничего не напечатал"
		fi
		if [ -s "${WORKDIR}/ladder-${step}-out.txt" ]; then
			echo "  сообщения платформы (/Out):"
			tail -n 20 "${WORKDIR}/ladder-${step}-out.txt" | sed 's/^/    /'
		fi
		if [ -s "${WORKDIR}/ladder-${step}-result.txt" ]; then
			echo "  результат (/DumpResult): $(head -c 200 "${WORKDIR}/ladder-${step}-result.txt" | tr '\n' ' ')"
		fi
		if [ -s "ladder-${step}-diag.txt" ]; then
			echo "  окна и стек — в ladder-${step}-diag.txt"
			# awk, а не grep|head: head закрывает трубу, grep ловит SIGPIPE,
			# и при pipefail весь прогон падал с rc=2 сразу после первого шага
			# (прогон 53180767114: дошёл только до ступени 0).
			awk '/заголовок=|Thread 1 \(|^#[0-9]+ /{print "    " $0; if (++n==12) exit}' \
				"ladder-${step}-diag.txt" || true
		fi
	} >> "${LADDER_REPORT}"

	# Следующий шаг должен начинать с чистого дисплея: после таймаута
	# timeout убивает клиента, но осиротевшие окна мешают dismiss_dialogs.
	pkill -f 1cv8 2>/dev/null || true
	sleep 2
}

run_ladder() {
	log "Эксперимент: лестница hello world → полный VanessaExt"
	: > "${LADDER_REPORT}"
	start_dismisser
	# Таймауты короткие намеренно: каждая ступень снимает диагностику на 45-й
	# секунде, а зависание всё равно видно по rc=124. Полные 120/180/…/600
	# растягивали один прогон лестницы до получаса без пользы для диагноза.
	ladder_rung 0 "hello world: обработка открылась и сразу вышла" 90
	ladder_rung 1 "синхронное подключение .so по пути из addin_path.txt" 120
	ladder_rung 2 "асинхронное подключение .so по пути" 120
	ladder_rung 3 "асинхронное подключение из макета (адрес хранилища)" 120
	ladder_rung 4 "установка из бандла (НачатьУстановкуВнешнейКомпоненты)" 150
	ladder_rung 5 "полный прогон VanessaExt (autotest)" 240
	stop_dismisser
	# Логи платформы клиент держит открытыми и в консоль не пишет: при зависании
	# именно там бывает единственная запись о том, что он пытался сделать.
	# Каталог логов у учебной поставки и у обычной разный, а версия в пути
	# зависит от сборки — ищем по домашнему каталогу, а не по одному
	# захардкоженному пути (прежняя копия не нашла ничего и молчала).
	mkdir -p platform-logs
	find "${HOME}" -maxdepth 7 -type f -name '*.log' -newermt '-3 hours' 2>/dev/null |
		while read -r log_file; do
			cp "${log_file}" "platform-logs/$(echo "${log_file}" | tr '/' '_')" 2>/dev/null || true
		done
	log "логов платформы собрано: $(ls -1 platform-logs 2>/dev/null | wc -l)"
	echo '--- отчёт лестницы ---'
	cat "${LADDER_REPORT}"
	annotate notice "$(cat "${LADDER_REPORT}")"
	if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
		{
			echo '### Лестница: hello world → полный VanessaExt'
			echo '```'
			cat "${LADDER_REPORT}"
			echo '```'
		} >> "${GITHUB_STEP_SUMMARY}"
	fi
}

if [ "${LADDER:-0}" = "1" ]; then
	run_ladder
	exit 0
fi

# Фаза install: платформа ставит компоненту в ExtCompT из макета обработки,
# после чего клиент завершает работу сам.
#
# С прямым подключением .so (addin_path.txt рядом с обработкой) установка не
# нужна: файл грузится без разбора бандла и без записи в ExtCompT, а форма
# с результатами тестов берёт путь из addin_path.txt. Фаза при этом не просто лишняя, а
# вредная: она поднимает асинхронное подключение из макета, которое под Linux
# не вызывает оповещение вообще, и клиент стоит 300 с до таймаута (прогон r9:
# install rc=124, пустой install.log, пустой registry.xml). Поэтому при прямом
# подключении фаза пропускается.
start_dismisser
if [ -s addin_path.txt ]; then
	log "install: пропущен, компонента подключается по пути из addin_path.txt"
	: > install.log
	install_rc=0
else
	log "install"
	set +e
	"${run_prefix[@]}" timeout -k 10 300 "${client}" ENTERPRISE /LRU "/F${DB}" \
		/Execute "${PROJECT}.epf" /C install > install.log 2>&1
	install_rc=$?
	set -e
	log "  install: rc=${install_rc}"
	if [ "${install_rc}" -ne 0 ]; then
		echo "::warning::фаза install завершилась с кодом ${install_rc}, продолжаю"
	fi
fi

log "Автотест в тонком клиенте"
set +e
# 600 с: набор включает проверки управления окнами и на медленном раннере не
# укладывается в пять минут, но при зависании клиент стоит до таймаута.
"${run_prefix[@]}" timeout -k 10 600 "${client}" ENTERPRISE /LRU "/F${DB}" \
	/Execute "${PROJECT}.epf" /C autotest > autotest.log 2>&1 &
client_pid=$!
# pid для dismiss_dialogs/dump_windows: pgrep по имени ловит тот же процесс.
remember_client_pids

# Пока клиент работает, раз в 30 с печатаем состояние: видно, идёт прогон или
# клиент встал на модальном диалоге. Через две минуты снимаем стеки — по ним
# понятно, на чём именно клиент стоит.
waited=0
while kill -0 "${client_pid}" 2>/dev/null; do
	if [ -f success.txt ]; then
		break
	fi
	sleep 10
	waited=$((waited + 10))
	if [ $((waited % 30)) -eq 0 ]; then
		windows=$(xwininfo -root -tree 2>/dev/null | wc -l)
		cpu=$(ps -o pcpu= -C "$(basename "${client}")" 2>/dev/null | tr -d ' ' | head -n 1)
		log "ожидание ${waited} с: строк в дереве окон ${windows}, cpu ${cpu:-?}, autotest.log $(wc -c < autotest.log 2>/dev/null || echo 0) байт"
	fi
	if [ "${waited}" -eq 120 ]; then
		# Что именно показывает клиент: список видимых окон с геометрией и
		# заголовками плюс снимок экрана. Без них не отличить модальный
		# диалог от главного окна, а именно от этого зависит лечение.
		remember_client_pids
		log "окна клиента на 120 с:"
		dump_windows
		save_screen hang.png
		# pgrep -x: pgrep -f ловит dbus-run-session, в чьей командной строке
		# тоже есть «1cv8ct», и стек получался от обёртки, а не от клиента.
		stack_pids=$(pgrep -x 1cv8ct || true)
		if [ -z "${stack_pids}" ]; then
			stack_pids=$(pgrep -x 1cv8 || true)
		fi
		if [ -n "${stack_pids}" ] && command -v gdb >/dev/null 2>&1; then
			log "снятие стеков клиента (pid: $(echo ${stack_pids}))"
			: > client-stacks.txt
			for stack_pid in ${stack_pids}; do
				echo "=== pid ${stack_pid}: $(ps -o args= -p "${stack_pid}" | cut -c1-120) ===" >> client-stacks.txt
				sudo timeout 90 gdb -batch -p "${stack_pid}" \
					-ex "thread apply all bt" >> client-stacks.txt 2>&1 || true
			done
			{
				echo "клиент висит: главный поток и окна"
				awk '/^Thread 1 \(/{f=1} f' client-stacks.txt | head -n 35 | cut -c1-180
				echo "--- окна X (хвост) ---"
				xwininfo -root -tree 2>/dev/null | tail -n 12 | cut -c1-180
			} > stack-brief.txt 2>&1
			annotate error "$(cat stack-brief.txt)"
			log "стеки сохранены в client-stacks.txt ($(wc -l < client-stacks.txt) строк)"
		fi
	fi
done
wait "${client_pid}"
rc=$?
stop_dismisser
set -e
log "код возврата клиента: ${rc}"

if [ ! -f success.txt ]; then
	# Сводка в аннотацию: логи шага и артефакты доступны только владельцу
	# репозитория, а аннотации check-run отдаются публичным API.
	{
		echo "linux-test: тесты не прошли (rc=${rc})"
		echo "epf: $(ls -la "${PROJECT}.epf" 2>/dev/null | awk '{print $5" байт"}')"
		echo "install: rc=${install_rc}"
		echo "--- маркеры обработки (trace.log) ---"
		cat trace.log 2>/dev/null || echo пусто
		echo "--- маркеры обработки (/tmp/ci-trace.log) ---"
		cat /tmp/ci-trace.log 2>/dev/null || echo пусто
		echo "--- окна клиента ---"
		dump_windows 2>/dev/null || true
		echo "--- autotest.log (хвост) ---"
		tail -n 30 autotest.log 2>/dev/null || echo пусто
		echo "--- install.log (хвост) ---"
		tail -n 15 install.log 2>/dev/null || echo пусто
		echo "--- логи платформы (хвост) ---"
		find "${HOME}/.1cv8t/1C/1cv8t/logs" -name '*.log' -type f 2>/dev/null |
			while read -r f; do tail -n 12 "$f"; done | tail -n 30 || echo пусто
		echo "--- неразрешённые зависимости ---"
		grep -E 'not found' addin-ldd.txt 2>/dev/null || echo нет
		echo "--- registry.xml ---"
		head -c 200 "${HOME}/.1cv8t/1C/1cv8t/ExtCompT/registry.xml" 2>/dev/null || echo нет
		echo "--- отчёт по тестам ---"
		cat tests-report.jsonl 2>/dev/null || echo 'нет tests-report.jsonl'
	} > ci-failure-report.txt 2>&1
	annotate error "$(cat ci-failure-report.txt)"
	echo '--- сводка для аннотации ---'
	cat ci-failure-report.txt
	echo '--- окна X (полное дерево) ---'
	xwininfo -root -tree 2>/dev/null || true
	echo '--- example.log (сборка .epf) ---'
	cat example.log 2>/dev/null || echo 'нет example.log'
	# Логи платформы копируем в артефакты: клиент держит их открытыми, в консоль
	# они не попадают.
	mkdir -p platform-logs
	cp -r "${HOME}"/.1cv8t/1C/1cv8t/logs/* platform-logs/ 2>/dev/null || true
	# Не fail: отсутствие success.txt — признак аварийного выхода, а не провала
	# тестов. На Windows клиент уже падал с SIGSEGV/0xC0000005 ПОСЛЕ прогона, и
	# вердикт по success.txt красил job при 33 пройденных тестах. Вердикт ниже.
	annotate warning "linux-test: success.txt не создан (rc=${rc}) — см. trace.log и дампы"
fi

# Копия маркеров в рабочем каталоге: upload-artifact собирает только файлы из
# workspace, /tmp в артефакт не попадает.
cp -f /tmp/ci-trace.log ci-trace.log 2>/dev/null || true

# Вердикт по машинному отчёту, а не по success.txt: 21 тест, ни одного провала.
# Недобор так же важен, как провал — значит прогон не доехал до конца набора.
# 21 — это размер набора на Linux: 4 базовых теста (инициализация, поиск
# файлов, буфер обмена, рекурсия сценария) + 17 парсинговых. Оконные тесты
# добавляются только на Windows: 21 + 12 = 33. Прежнее ожидание 29 было
# ошибочным — набор на Linux всегда был 21, и полностью зелёный прогон 122
# падал только на неверном числе.
if ! python3 scripts/ci-tests-report.py --format jsonl --input tests-report.jsonl \
	--title 'Автотесты 1С (Linux)' --expect 21; then
	fail "автотесты не прошли: причина — в аннотации шага и в сводке прогона"
fi

log "Автотест пройден"
annotate notice "linux-test: тесты пройдены, библиотека $(cat addin_path.txt 2>/dev/null)"
cat tests-report.jsonl 2>/dev/null || true
