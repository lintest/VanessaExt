#!/usr/bin/env bash
#
# Сборка Linux-компоненты VanessaExt в контейнере Ubuntu 18.04.
#
# Зачем: версии символов glibc/libstdc++ в .so задаёт сборочное окружение, а не
# исходный код. Хостинговые образы CI (AppVeyor, ubuntu-20.04+) собирают на
# glibc 2.28+ и артефакт
# начинает требовать GLIBC_2.28/2.29 (statx, exp/log/pow), после чего компонента
# не загружается на Ubuntu 18.04 (glibc 2.27) и 20.04 (2.31).
#
# Скрипт рассчитан на запуск из корня репозитория, смонтированного в контейнер:
#
#   docker run --rm -v "$PWD:/src" -w /src ubuntu:18.04 bash scripts/ci-linux-build.sh
#
# Первый аргумент — что именно делать:
#   deps   — только зависимости (RE-flex, OpenCV, Boost) под обе разрядности;
#   32|64  — зависимости (если их нет в workspace) и компонента этой разрядности;
#   both   — обе разрядности подряд (по умолчанию, как локальная сборка).
#
# В CI разрядности собираются параллельно, на двух раннерах, поэтому скрипт
# вызывается как `ci-linux-build.sh 32` и `ci-linux-build.sh 64`, а зависимости
# в кэш кладёт отдельный job (`ci-linux-build.sh deps`).
#
# Номер сборки для version.h берётся из BUILD_VERSION (его выставляет job
# linux-build в .github/workflows/build.yml).
set -euo pipefail

WHAT="${1:-both}"
case "$WHAT" in
  deps|32|64|both) ;;
  *)
    echo "usage: $0 [deps|32|64|both]" >&2
    exit 2
    ;;
esac

export DEBIAN_FRONTEND=noninteractive

echo "== Окружение"
cat /etc/os-release | head -n2
gcc --version 2>/dev/null || true

echo "== Зависимости"
dpkg --add-architecture i386
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
  build-essential cmake git curl ca-certificates \
  gcc-7 g++-7 g++-7-multilib gcc-7-multilib \
  uuid-dev uuid-dev:i386 \
  libpcre3-dev:i386 \
  libx11-dev libx11-dev:i386 \
  libxtst-dev libxtst-dev:i386 \
  libxrandr-dev libxrandr-dev:i386 \
  libpng-dev libpng-dev:i386 \
  libssl-dev libssl-dev:i386 \
  zlib1g-dev elfutils

update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-7 100 \
  --slave /usr/bin/g++ g++ /usr/bin/g++-7
update-alternatives --set gcc "/usr/bin/gcc-7"
gcc --version

echo "== CMake"
# Системный CMake в Ubuntu 18.04 — 3.10, а CMakeLists.txt требует 3.13, и
# FindBoost из 3.10 не знает Boost новее 1.66: на 1.92 он предупреждает про
# неверные зависимости компонентов, а подавляет это только
# Boost_NO_WARN_NEW_VERSIONS из CMake 3.20. Бинарник Kitware собран на glibc 2.17,
# поэтому на 18.04 запускается. Установка обязательна — тихого отката на
# системный CMake нет, иначе конфигурирование упадёт на cmake_minimum_required.
CMAKE_VERSION=3.20.6
if [ ! -x /opt/cmake/bin/cmake ]; then
  curl -sSfL -o /tmp/cmake.tar.gz \
    "https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/cmake-${CMAKE_VERSION}-linux-x86_64.tar.gz"
  mkdir -p /opt/cmake
  tar xzf /tmp/cmake.tar.gz -C /opt/cmake --strip-components=1
  rm -f /tmp/cmake.tar.gz
fi
export PATH="/opt/cmake/bin:${PATH}"
cmake --version | head -n1

# Контейнер работает от root, а /src смонтирован от uid хоста: без этого git
# отказывается работать с репозиторием и падает с «dubious ownership».
git config --global --add safe.directory '*'

boost_build() {
  local address_model="$1"

  echo "== Boost ${address_model}-bit"
  (
    cd boost_1_92_0
    ./b2 cxxflags="-fPIC -std=c++17" link=static threading=multi \
      runtime-link=static release stage \
      --with-regex --with-filesystem \
      "address-model=${address_model}"
  )
}

compile() {
  local address_model="$1"
  local build_dir="$2"
  local target_32="$3"

  echo "== CMake ${address_model}-bit"
  rm -rf "$build_dir"
  mkdir -p "$build_dir"
  (
    cd "$build_dir"
    cmake -D CMAKE_BUILD_TYPE:STRING=RelWithDebInfo -D TARGET_PLATFORM_32:BOOL="${target_32}" ..
    cmake --build . --config RelWithDebInfo
  )
}

echo "== RE-flex"
# Источник — форк lintest/RE-flex, обновлённый до upstream 6.5.0: форк — наша
# копия, поэтому сборка не зависит от доступности Genivia и может нести свои
# патчи. RE-flex в индексе не хранится (.gitignore) — после checkout это пустая
# папка, поэтому проверяем именно наличие bin/reflex. Готовый бинарник
# приходит из кэша CI — тогда клон и сборка не нужны. В самом репозитории лежат
# только win32/win64 reflex.exe, под Linux собираем из исходников.
REFLEX_EXPECTED="6.5"
if [ ! -x RE-flex/bin/reflex ]; then
  rm -rf RE-flex
  git clone -q --branch=master --depth=1 \
    https://github.com/lintest/RE-flex.git RE-flex
  (
    cd RE-flex
    ./clean.sh
    ./build.sh
  )
else
  echo "RE-flex/bin/reflex уже собран — пропускаю"
fi
# Версия проверяется явно: другой RE-flex меняет токенизацию Gherkin, и тихое
# расхождение с ожидаемым тегом лучше поймать здесь, а не в автотестах.
if ! RE-flex/bin/reflex -V | head -n1 | grep -q "reflex $REFLEX_EXPECTED"; then
  echo "RE-flex: ожидался $REFLEX_EXPECTED, получено: $(RE-flex/bin/reflex -V | head -n1)" >&2
  exit 1
fi

echo "== OpenCV"
# Build.OpenCV.sh ожидает уже развёрнутый исходник (в старом пайплайне его
# клонировали отдельным шагом install).
# Установленные деревья приходят из кэша CI — тогда сборка пропускается.
# В режиме одной разрядности достаточно её установочного дерева: вторую
# разрядность собирает соседняя нога matrix.
if [ "$WHAT" = "32" ] || [ "$WHAT" = "64" ]; then
  opencv_missing=0
  [ -d "opencv-x${WHAT}" ] || opencv_missing=1
else
  opencv_missing=0
  [ -d opencv-x32 ] || opencv_missing=1
  [ -d opencv-x64 ] || opencv_missing=1
fi
if [ "$opencv_missing" = 1 ]; then
  if [ ! -d opencv-4.5.2 ]; then
    git clone -q --branch=4.5.2 --depth=1 https://github.com/opencv/opencv.git opencv-4.5.2
  fi
  # Build.OpenCV.sh собирает оба дерева сразу: дешевле один раз, чем по кускам.
  ./Build.OpenCV.sh
else
  echo "OpenCV уже собран — пропускаю"
fi

echo "== Boost"
# Каталог boost_1_92_0 может прийти из кэша CI частично: там лежат только
# заголовки (boost/) и собранные библиотеки (stage/lib), без bootstrap.sh и b2.
# Поэтому проверяем наличие самого скрипта загрузки, а не каталога: tar
# распакуется поверх и добавит недостающие файлы, не тронув stage/lib.
if [ ! -f boost_1_92_0/bootstrap.sh ]; then
  curl -sSfL -o boost_1_92_0.tar.gz \
    https://archives.boost.io/release/1.92.0/source/boost_1_92_0.tar.gz
  tar xzf boost_1_92_0.tar.gz
fi
# В tar-архиве boost нет готового b2 — его собирает bootstrap.sh.
if [ ! -x boost_1_92_0/b2 ]; then
  ( cd boost_1_92_0 && ./bootstrap.sh )
fi

# Job linux-deps: только зависимости, компонента не собирается.
if [ "$WHAT" = "deps" ]; then
  boost_build 32
  boost_build 64
  echo "== Готово (только зависимости)"
  ls -d opencv-x32 opencv-x64 boost_1_92_0/stage/lib RE-flex/bin 2>/dev/null || true
  exit 0
fi

echo "== version.h"
BUILD_VERSION="${BUILD_VERSION:-0.0.0}"
echo "сборка ${BUILD_VERSION}"
# Формат ровно как у manifest.ps1: значение БЕЗ кавычек и полный набор
# макросов. AddInNative::version() возвращает STRINGIZE(VERSION_FULL), то есть
# подставляет значение как есть; с кавычками в определении компонента отдавала
# бы "1.4.0.42" вместе с кавычками, а на Windows — 1.4.0.42. Набор макросов
# держим одинаковым с manifest.ps1, иначе version.h зависит от того, какой job
# собрал библиотеку.
#
# Версия может прийти с суффиксом ссылки (1.4.0.22-g4f5211c, см.
# scripts/ci-version.sh). Числа берём только из части до дефиса: VERSION_BUILD
# обязан остаться числом (его читает AddInNative.rc), а суффикс живёт только в
# VERSION_FULL. Ровно так же поступает manifest.ps1.
NUMERIC="${BUILD_VERSION%%-*}"
IFS='.' read -r V1 V2 V3 V4 <<< "${NUMERIC}"
cat > version.h <<EOF
#define VER_FILENAME VanessaExt
#define VERSION_FULL ${BUILD_VERSION}
#define VERSION_MAJOR     ${V1:-0}
#define VERSION_MINOR     ${V2:-0}
#define VERSION_REVISION  ${V3:-0}
#define VERSION_BUILD     ${V4:-0}
EOF
cat version.h

if [ "$WHAT" = "32" ] || [ "$WHAT" = "both" ]; then
  boost_build 32
  compile 32 build32 ON
fi
if [ "$WHAT" = "64" ] || [ "$WHAT" = "both" ]; then
  boost_build 64
  compile 64 build64 OFF
fi

echo "== Готово (${WHAT})"
# В режиме одной разрядности второго каталога нет — печатаем то, что собрано.
for dir in bin32 bin64; do
  if [ -d "$dir" ]; then
    ls -la "$dir"
  fi
done
