#!/bin/sh
# Cria a imagem de disco "cru" (sem sistema de arquivos) usada como /dev/sdb
# dentro do QEMU, conforme Laboratorio 3.1 (IO.html).
#
# Uso: ./create-disk.sh [caminho-de-saida] [tamanho-em-blocos-de-4096]
#
# Padrao: 262144 blocos de 4096 bytes = 1GB, salvo como sdb.bin no
# diretorio raiz do Buildroot (NAO deve ser versionado no git).

set -e

OUT="${1:-sdb.bin}"
COUNT="${2:-262144}"

dd if=/dev/zero of="$OUT" bs=4096 count="$COUNT"
echo "Disco criado em: $OUT ($(du -h "$OUT" | cut -f1))"
