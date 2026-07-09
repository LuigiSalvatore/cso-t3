#!/bin/sh
# run-report-cases.sh
#
# Roda automaticamente, DENTRO DO GUEST QEMU, os 7 casos de teste que o
# relatorio do T3 exige (os 5 casos do enunciado, sendo os casos 3 e 4
# cada um com dois extremos), com os contadores do modulo corretamente
# reiniciados entre casos, e salva um log de depuracao isolado por caso
# em /root/resultados-t3/<caso>.log.
#
# Pre-requisitos (rode antes):
#   insmod /lib/modules/extra/clook.ko clook_debug=1
#   echo clook > /sys/block/sdb/queue/scheduler
#
# Uso:
#   run-report-cases [dispositivo]        # default: /dev/sdb
#
# Variaveis de ambiente opcionais (sobrescrevem os padroes abaixo):
#   BLOCK_SIZE, DISK_BLOCKS, NUM_OPS, PROCS, WRITE
#
# Ex.: DISK_BLOCKS=262144 NUM_OPS=50000 run-report-cases /dev/sdb

set -e

DEV="${1:-/dev/sdb}"
DEVNAME=$(basename "$DEV")
SCHED="/sys/block/$DEVNAME/queue/scheduler"
QSIZE_PARAM="/sys/module/clook/parameters/clook_queue_size"
TIMEOUT_PARAM="/sys/module/clook/parameters/clook_timeout_ms"
DEBUG_PARAM="/sys/module/clook/parameters/clook_debug"

OUTDIR="/root/resultados-t3"
mkdir -p "$OUTDIR"

# Ajuste DISK_BLOCKS se o seu sdb.bin nao tiver o tamanho padrao (1GB =
# 262144 blocos de 4096 bytes criado por scripts/create-disk.sh). O valor
# abaixo (4096 blocos = 16MB) e conservador e cabe em qualquer sdb.bin
# gerado pelos scripts deste repositorio.
BLOCK_SIZE="${BLOCK_SIZE:-4096}"
DISK_BLOCKS="${DISK_BLOCKS:-4096}"
NUM_OPS="${NUM_OPS:-20000}"
PROCS="${PROCS:-16}"
WRITE="${WRITE:-30}"

if [ ! -f "$QSIZE_PARAM" ]; then
	echo "erro: modulo clook nao esta carregado (insmod primeiro)" >&2
	exit 1
fi
if [ ! -f "$SCHED" ]; then
	echo "erro: $SCHED nao existe (dispositivo '$DEV' correto?)" >&2
	exit 1
fi

echo 1 > "$DEBUG_PARAM"

run_case() {
	name="$1"; qsize="$2"; timeout="$3"; pattern="$4"; procs="$5"; write="$6"

	echo "=== Caso: $name (queue_size=$qsize timeout_ms=$timeout pattern=$pattern procs=$procs write=${write}%) ==="

	echo "$qsize"   > "$QSIZE_PARAM"
	echo "$timeout" > "$TIMEOUT_PARAM"

	# Reatribui o escalonador para reiniciar a instancia (zera os
	# contadores acumulados de setores FCFS/C-LOOK deste dispositivo).
	echo none  > "$SCHED"
	echo clook > "$SCHED"

	# Limpa o buffer de log do kernel para isolar apenas este caso.
	dmesg -c > /dev/null

	clook-teste -d "$DEV" -b "$BLOCK_SIZE" -s "$DISK_BLOCKS" -n "$NUM_OPS" \
		-w "$write" -p "$procs" -a "$pattern"

	# Reatribuir de novo forca exit_sched, que imprime o comparativo
	# final acumulado de todo o caso.
	echo none  > "$SCHED"
	echo clook > "$SCHED"

	dmesg | grep clook > "$OUTDIR/$name.log"

	echo "--- resumo ($name) ---"
	grep -E "Comparativo acumulado|removendo escalonador" "$OUTDIR/$name.log" | tail -2
	echo
}

# Caso 1: acesso aleatorio puro, alta concorrencia.
run_case "1-aleatorio_alta_concorrencia" 32  50  random     "$PROCS" "$WRITE"

# Caso 2: acesso sequencial (fluxo unico e crescente: -p 1).
run_case "2-sequencial"                  32  50  sequential 1        "$WRITE"

# Caso 3: fila pequena vs. fila grande (extremos recomendados: 20 e 100).
run_case "3a-fila_pequena"               20  50  random     "$PROCS" "$WRITE"
run_case "3b-fila_grande"                100 50  random     "$PROCS" "$WRITE"

# Caso 4: timeout curto vs. longo (extremos recomendados: 20ms e 100ms).
run_case "4a-timeout_curto"              32  20  random     "$PROCS" "$WRITE"
run_case "4b-timeout_longo"              32  100 random     "$PROCS" "$WRITE"

# Caso 5: carga mista com predominancia de escritas.
run_case "5-predominancia_escritas"      32  50  random     "$PROCS" 80

echo "Todos os casos concluidos. Logs em $OUTDIR/:"
ls -la "$OUTDIR"
echo
echo "Para ver um caso especifico: cat $OUTDIR/<nome>.log"
