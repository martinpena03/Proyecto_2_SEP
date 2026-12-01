#!/bin/sh
# =============================================================================
# make_boot.sh - Genera boot/BOOT.bin (FSBL + bitstream + sep_hero.elf) para el
# arranque autónomo de la Zybo (AC4) y, opcionalmente, lo graba en la flash QSPI.
#
# Sep Hero (IEE2463, Proyecto 2). Autores: grupo Sep Hero.
# Fuente: BIF de la AYU10 (theremin_system/Debug/system.bif) y manual §11.
#
# Uso (Git Bash):
#   sh sw/scripts/make_boot.sh           -> solo genera boot/BOOT.bin (app Release)
#   sh sw/scripts/make_boot.sh flash     -> además lo graba en la QSPI por JTAG
# Antes hay que compilar la app con sw/scripts/build_app.sh (release, o la que diga CFG).
# Variables opcionales (las mismas de build_app.sh):
#   WS, PLAT, APP: otro workspace de la GUI, por ejemplo
#     WS=/c/Users/.../workspace PLAT=AvanceP2 APP=Avance_P2 sh sw/scripts/make_boot.sh
#   CFG=Debug: imagen con la build debug (buzzer en mudo) en vez de la Release.
#   XILINX_VITIS: carpeta de Vitis 2020.1 si no está en C:\Xilinx ni en D:\Xilinx.
#
# Para grabar, el jumper JP5 debe estar en JTAG. Después: apagar, JP5 en QSPI y
# encender. El mismo BOOT.bin sirve para una microSD FAT32 (JP5 en SD).
# OJO: la imagen Release tiene el buzzer habilitado.
# =============================================================================
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# Vitis 2020.1 en C: o D: (según el PC); XILINX_VITIS lo fija a mano.
for v in "$XILINX_VITIS" /c/Xilinx/Vitis/2020.1 /d/Xilinx/Vitis/2020.1; do
  [ -n "$v" ] && [ -f "$v/bin/bootgen.bat" ] && { VITIS="$v"; break; }
done
[ -n "$VITIS" ] || { echo "no encuentro Vitis 2020.1 (definir XILINX_VITIS)"; exit 1; }
VITIS_W="$(cygpath -w "$VITIS")"
WS="${WS:-$ROOT/sw/workspace}"
PLAT="${PLAT:-sephero_platform}"
APP="${APP:-sep_hero}"
CFG="${CFG:-Release}"
FSBL="$WS/$PLAT/export/$PLAT/sw/$PLAT/boot/fsbl.elf"
BIT="$(ls "$WS"/$PLAT/hw/*.bit 2>/dev/null | head -1)"
ELF="$WS/$APP/cli_$CFG/sep_hero.elf"
for f in "$FSBL" "$BIT" "$ELF"; do [ -n "$f" ] && [ -f "$f" ] || { echo "falta ${f:-el .bit de $WS/$PLAT/hw}"; exit 1; }; done
echo "FSBL = $FSBL"
echo "BIT  = $BIT"
echo "ELF  = $ELF ($CFG)"

# Copias con nombres fijos junto al .bif, para que el BIF sea relativo y versionable.
mkdir -p "$ROOT/boot"
cp "$FSBL" "$ROOT/boot/zynq_fsbl.elf"
cp "$BIT"  "$ROOT/boot/design_1_wrapper.bit"
cp "$ELF"  "$ROOT/boot/sep_hero.elf"
cd "$ROOT/boot" || exit 1
cmd //c "$VITIS_W\\bin\\bootgen.bat -image sep_hero.bif -arch zynq -o BOOT.bin -w on" || exit 1
ls -la BOOT.bin
echo "BOOT_OK $ROOT/boot/BOOT.bin"

if [ "$1" = "flash" ]; then
  cmd //c "$VITIS_W\\bin\\program_flash.bat -f BOOT.bin -offset 0 -flash_type qspi-x4-single -fsbl zynq_fsbl.elf -verify" || exit 1
  echo "FLASH_OK"
fi
