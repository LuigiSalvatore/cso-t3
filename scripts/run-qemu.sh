#!/bin/sh
# Lanca o QEMU com a imagem gerada pelo Buildroot e o disco de testes sdb.bin
# anexado, conforme Laboratorios 1.1 e 3.1. Execute a partir da RAIZ do
# diretorio do Buildroot (onde ficam output/ e sdb.bin).
#
# Uso: ./run-qemu.sh [caminho-para-sdb.bin]

set -e

SDB="${1:-sdb.bin}"

if [ ! -f "$SDB" ]; then
	echo "Disco de testes '$SDB' nao encontrado. Rode scripts/create-disk.sh primeiro." >&2
	exit 1
fi

qemu-system-i386 \
	--kernel output/images/bzImage \
	--hda output/images/rootfs.ext2 \
	--hdb "$SDB" \
	--nographic \
	--append "console=ttyS0 root=/dev/sda loglevel=4"
