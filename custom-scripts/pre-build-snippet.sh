#!/bin/sh
# ---------------------------------------------------------------------------
# NAO substitua o seu custom-scripts/pre-build.sh por este arquivo.
# Copie apenas as linhas abaixo para o FINAL do pre-build.sh que voce ja
# usa desde o T1/T2 (ele ja deve exportar $BASE_DIR apontando para
# output/ dentro do diretorio do Buildroot).
#
# Segue exatamente o padrao usado nos Laboratorios 1.3 e 3.2:
#   - modulos:    "make -C $BASE_DIR/../modules/<nome>"
#   - aplicacoes: "$BASE_DIR/../output/host/bin/i686-linux-gcc ..."
# ---------------------------------------------------------------------------

# --- Modulo do escalonador C-LOOK ------------------------------------------
make -C "$BASE_DIR/../modules/clook"

mkdir -p "$BASE_DIR/target/lib/modules/extra"
cp "$BASE_DIR/../modules/clook/clook.ko" "$BASE_DIR/target/lib/modules/extra/"

# --- Aplicacao de teste ------------------------------------------------------
"$BASE_DIR/../output/host/bin/i686-linux-gcc" \
	"$BASE_DIR/../apps/clook-teste.c" -O2 -Wall -o "$BASE_DIR/target/usr/bin/clook-teste"

# --- Script de coleta de dados para o relatorio -----------------------------
cp "$BASE_DIR/../custom-scripts/run-report-cases.sh" "$BASE_DIR/target/usr/bin/run-report-cases"
chmod +x "$BASE_DIR/target/usr/bin/run-report-cases"
