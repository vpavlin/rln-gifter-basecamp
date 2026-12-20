#!/usr/bin/env bash
# Render the view offscreen against a live logosctl session (GIFTER_CTL, default test/recv).
# Usage: render.sh "step1;;step2;;..."  (QML expressions evaluated on the root item, 2.5 s apart)
set -euo pipefail
QB=${QB:-/nix/store/dkfr32yi7p8cdxsnll05q1kax19fl7ay-qtbase-6.9.2}
QDECL=${QDECL:-/nix/store/agvpq5n8vcqwnkmn8bp8rlczy3fdxm6n-qtdeclarative-6.9.2}
DSQML=${DSQML:-$HOME/research/logos-design-system/src/qml}
HERE="$(cd "$(dirname "$0")" && pwd)"; cd "$HERE"
if [ ! -x harness ] || [ harness.cpp -nt harness ]; then
  "$QB/libexec/moc" harness.cpp -o harness.moc
  g++ -std=c++17 -fPIC harness.cpp -o harness -I"$QB/include" -I"$QB/include/QtCore" -I"$QB/include/QtGui" \
    -I"$QDECL/include" -I"$QDECL/include/QtQml" -I"$QDECL/include/QtQuick" \
    -L"$QB/lib" -L"$QDECL/lib" -lQt6Core -lQt6Gui -lQt6Qml -lQt6Quick -lQt6Test
fi
mkdir -p shots; rm -f shots/*.png
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_QUICK_CONTROLS_STYLE=Basic
export QML2_IMPORT_PATH="$QDECL/lib/qt-6/qml:$DSQML" QML_IMPORT_PATH="$QDECL/lib/qt-6/qml:$DSQML"
export LD_LIBRARY_PATH="$QB/lib:$QDECL/lib" CTL="${MOCK:+$HERE/mockctl.sh}"; CTL="${CTL:-$HERE/ctlshim.sh}"
./harness "$HERE/../qml/Main.qml" "$HERE/shots" "$1"
