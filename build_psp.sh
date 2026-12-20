#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

export PSPDEV="${PSPDEV:-$HOME/pspdev}"
export PATH="$PSPDEV/bin:$PSPDEV/psp/bin:$PATH"

if [ ! -x "$PSPDEV/bin/psp-g++" ]; then
    echo "==> Descargando pspdev precompilado oficial..."
    mkdir -p "$PSPDEV"
    curl -fL -o /tmp/pspdev.tar.gz \
        "https://github.com/pspdev/pspdev/releases/latest/download/pspdev-ubuntu-latest-x86_64.tar.gz"
    echo "==> Extrayendo pspdev en $PSPDEV ..."
    tar -xzf /tmp/pspdev.tar.gz -C "$PSPDEV" --strip-components=1
    rm -f /tmp/pspdev.tar.gz
fi

echo "==> Toolchain: $(psp-g++ --version | head -n 1)"

mkdir -p build_psp
echo "==> Compilando src/urbz_game.cpp y src/platform_psp.cpp para PSP (MIPS Allegrex)..."

PSPSDK="$PSPDEV/psp/sdk"
CXXFLAGS="-std=c++17 -O2 -Wall -Wextra -G0 -fno-exceptions -fno-rtti -D_PSP_FW_VERSION=600 -I$PSPSDK/include"
LDFLAGS="-L$PSPSDK/lib -specs=$PSPSDK/lib/prxspecs -Wl,-q,-T$PSPSDK/lib/linkfile.prx -Wl,-zmax-page-size=128"
LIBS="$PSPSDK/lib/prxexports.o -lstdc++ -lm -lpspaudio -lpsppower -lpspdebug -lpspdisplay -lpspge -lpspctrl -lpsprtc"

psp-g++ $CXXFLAGS -c src/urbz_game.cpp -o build_psp/urbz_game.o
psp-g++ $CXXFLAGS -c src/platform_psp.cpp -o build_psp/platform_psp.o
psp-g++ $CXXFLAGS build_psp/urbz_game.o build_psp/platform_psp.o $LDFLAGS $LIBS -o build_psp/urbz_psp.elf

echo "==> Generando PRX, PARAM.SFO y EBOOT.PBP con ICON0.PNG y PIC1.PNG..."
psp-fixup-imports build_psp/urbz_psp.elf
psp-prxgen build_psp/urbz_psp.elf build_psp/urbz_psp.prx
mksfoex -d MEMSIZE=1 "Los Urbz: Sims en la Ciudad" build_psp/PARAM.SFO

ICON_ARG="NULL"
PIC1_ARG="NULL"
[ -f assets/psp_xmb/ICON0.PNG ] && ICON_ARG="assets/psp_xmb/ICON0.PNG"
[ -f assets/psp_xmb/PIC1.PNG ]  && PIC1_ARG="assets/psp_xmb/PIC1.PNG"

pack-pbp build_psp/EBOOT.PBP build_psp/PARAM.SFO "$ICON_ARG" NULL NULL "$PIC1_ARG" NULL build_psp/urbz_psp.prx NULL

echo "==> Empaquetando dist_psp/URBZ_PSP/ lista para Memory Stick (solo ~18 archivos: UPAK + rooms + audio)..."
rm -rf dist_psp/URBZ_PSP
mkdir -p dist_psp/URBZ_PSP/assets/psp_pack
cp build_psp/EBOOT.PBP dist_psp/URBZ_PSP/EBOOT.PBP
cp assets/psp_pack/urbz_core.upak dist_psp/URBZ_PSP/assets/psp_pack/urbz_core.upak
cp -r assets/psp_pack/rooms dist_psp/URBZ_PSP/assets/psp_pack/rooms
cp -r assets/psp_pack/audio dist_psp/URBZ_PSP/assets/psp_pack/audio

ls -lh dist_psp/URBZ_PSP/EBOOT.PBP
du -sh dist_psp/URBZ_PSP
echo "BUILD_PSP_OK"
