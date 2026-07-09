#!/usr/bin/env bash
#
# setup-buildroot.sh
#
# Automatiza, do zero, todos os passos dos Laboratorios 1.1 (Buildroot e
# QEMU), 1.2 (Rede), 1.3 (Aplicacoes) e 3.1 (Escalonamento de E/S) da
# disciplina Construcao de Sistemas Operacionais, e integra o modulo
# clook + a aplicacao clook-teste deste repositorio.
#
# O script e dividido em ESTAGIOS. Estagios que exigem interacao manual
# (make menuconfig / make linux-menuconfig) IMPRIMEM um checklist do que
# alterar e entao abrem o menu ncurses normalmente -- o script so
# continua quando voce sair do menu salvando a configuracao. Ou seja, ele
# "pausa" exatamente nesses pontos, sem necessidade de mecanismo extra.
#
# O progresso e salvo em <workdir>/.clook_setup_state, entao o script
# pode ser interrompido (Ctrl+C) e executado novamente: ele retoma do
# estagio onde parou. Use --reset para recomecar do zero, ou --only
# ESTAGIO para (re)executar apenas um estagio especifico.
#
# Uso:
#   ./setup-buildroot.sh                       # roda tudo, interativo
#   ./setup-buildroot.sh --workdir ~/linuxdistro
#   ./setup-buildroot.sh --only build           # roda so o estagio "build"
#   ./setup-buildroot.sh --no-network           # pula os passos de rede (Lab 1.2)
#   ./setup-buildroot.sh --reset                # apaga o progresso salvo (nao apaga arquivos)
#   ./setup-buildroot.sh -y                     # nao pede confirmacao antes de passos longos
#   ./setup-buildroot.sh -h                     # ajuda
#
# Estagios (nesta ordem): deps, download, defconfig, custom_scripts,
#                          menuconfig_system, menuconfig_linux, build,
#                          disk, finish

set -Eeuo pipefail

# --------------------------------------------------------------------
# Configuracao padrao (sobrescrevivel por flags de linha de comando)
# --------------------------------------------------------------------
BR_VERSION="2025.02.11"
WORKDIR="${HOME}/linuxdistro"
DISK_SIZE_MB=1024
WITH_NETWORK=1
ASSUME_YES=0
ONLY_STAGE=""
RESET=0

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

STAGES=(deps download defconfig custom_scripts menuconfig_system menuconfig_linux build disk finish)

# --------------------------------------------------------------------
# Utilitarios de saida / confirmacao
# --------------------------------------------------------------------
c_bold="$(tput bold 2>/dev/null || true)"
c_green="$(tput setaf 2 2>/dev/null || true)"
c_yellow="$(tput setaf 3 2>/dev/null || true)"
c_reset="$(tput sgr0 2>/dev/null || true)"

log()   { printf "%s\n" "${c_bold}${c_green}==>${c_reset} $*"; }
warn()  { printf "%s\n" "${c_yellow}!! $*${c_reset}"; }
die()   { printf "%s\n" "ERRO: $*" >&2; exit 1; }

confirm() {
	local prompt="$1"
	[ "$ASSUME_YES" -eq 1 ] && return 0
	read -r -p "${prompt} [s/N] " reply
	case "$reply" in
		s|S|sim|y|Y) return 0 ;;
		*) return 1 ;;
	esac
}

pause_for_menuconfig() {
	local checklist="$1"
	echo
	warn "Antes de continuar, dentro do menu que vai abrir, ajuste:"
	echo "$checklist"
	echo
	read -r -p "Pressione Enter para abrir o menuconfig... "
}

# --------------------------------------------------------------------
# Controle de estado (retomada entre execucoes)
# --------------------------------------------------------------------
state_file() { echo "${WORKDIR}/.clook_setup_state"; }

is_done() {
	local stage="$1" f
	f="$(state_file)"
	[ -f "$f" ] && grep -qx "$stage" "$f"
}

mark_done() {
	local stage="$1" f
	f="$(state_file)"
	mkdir -p "$(dirname "$f")"
	grep -qx "$stage" "$f" 2>/dev/null || echo "$stage" >> "$f"
}

should_run() {
	local stage="$1"
	if [ -n "$ONLY_STAGE" ]; then
		[ "$ONLY_STAGE" = "$stage" ]
		return
	fi
	! is_done "$stage"
}

# --------------------------------------------------------------------
# Parsing de argumentos
# --------------------------------------------------------------------
usage() { sed -n '2,33p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
	case "$1" in
		--workdir) WORKDIR="$2"; shift 2 ;;
		--version) BR_VERSION="$2"; shift 2 ;;
		--disk-size-mb) DISK_SIZE_MB="$2"; shift 2 ;;
		--no-network) WITH_NETWORK=0; shift ;;
		--only) ONLY_STAGE="$2"; shift 2 ;;
		--reset) RESET=1; shift ;;
		-y|--yes) ASSUME_YES=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*) die "Opcao desconhecida: $1 (use -h para ajuda)" ;;
	esac
done

BR_DIR="${WORKDIR}/buildroot-${BR_VERSION}"

if [ "$RESET" -eq 1 ]; then
	rm -f "$(state_file)"
	log "Estado de progresso removido (arquivos do buildroot NAO foram apagados)."
fi

mkdir -p "$WORKDIR"

# --------------------------------------------------------------------
# Estagio: deps - verifica pacotes necessarios no host
# --------------------------------------------------------------------
run_deps() {
	log "Verificando dependencias no host..."
	local missing=()
	for bin in wget tar make gcc g++ bison flex bc rsync unzip cpio python3 qemu-system-i386; do
		command -v "$bin" >/dev/null 2>&1 || missing+=("$bin")
	done

	if [ ${#missing[@]} -gt 0 ]; then
		warn "Comandos ausentes: ${missing[*]}"
		echo "Em distros Debian/Ubuntu, normalmente resolve com:"
		echo "  sudo apt update && sudo apt install -y build-essential libncurses-dev \\"
		echo "    bison flex libssl-dev bc rsync unzip wget cpio python3 qemu-system-x86"
		confirm "Continuar mesmo assim?" || die "Instale as dependencias e rode novamente."
	else
		log "Todas as dependencias basicas foram encontradas."
	fi
}

# --------------------------------------------------------------------
# Estagio: download - baixa e extrai o Buildroot (Lab 1.1)
# --------------------------------------------------------------------
run_download() {
	log "Preparando Buildroot ${BR_VERSION} em ${WORKDIR}"
	cd "$WORKDIR"

	local tarball="buildroot-${BR_VERSION}.tar.gz"
	if [ ! -f "$tarball" ]; then
		log "Baixando ${tarball}..."
		wget "https://buildroot.org/downloads/${tarball}"
	else
		log "Tarball ja presente, pulando download."
	fi

	if [ ! -d "$BR_DIR" ]; then
		log "Extraindo..."
		tar xf "$tarball"
	else
		log "Diretorio ${BR_DIR} ja existe, pulando extracao."
	fi
}

# --------------------------------------------------------------------
# Estagio: defconfig - aplica a config padrao do alvo qemu_x86
# --------------------------------------------------------------------
run_defconfig() {
	log "Aplicando qemu_x86_defconfig..."
	cd "$BR_DIR"
	make qemu_x86_defconfig
}

# --------------------------------------------------------------------
# Estagio: custom_scripts - cria custom-scripts/*, apps/, modules/clook
# (Labs 1.2, 1.3 e 3.1, mais o clook deste repositorio)
# --------------------------------------------------------------------
run_custom_scripts() {
	log "Criando custom-scripts/, apps/ e modules/ dentro do Buildroot..."
	cd "$BR_DIR"
	mkdir -p custom-scripts apps modules

	if [ "$WITH_NETWORK" -eq 1 ]; then
		cat > custom-scripts/qemu-ifup <<'EOF'
#!/bin/sh
set -x
switch=br0
if [ -n "$1" ];then
    ip tuntap add $1 mode tap user `whoami` # create tap network interface
    ip link set $1 up # bring interface tap up
    sleep 0.5s # wait for the interface come up.
    sysctl -w net.ipv4.ip_forward=1 # allow forwarding of IPv4
    route add -host 192.168.1.10 dev $1 # add route to the client
    exit 0
else
    echo "Error: no interface specified."
    exit 1
fi
EOF
		chmod +x custom-scripts/qemu-ifup

		cat > custom-scripts/network-config <<'EOF'
#!/bin/sh
#
# Configuring host communication.
#

case "$1" in
    start)
        printf "Configuring host communication."
        /sbin/ip addr add 192.168.1.10/24 dev eth0
        /sbin/ip link set dev eth0 up
        /sbin/ip route add [IP-DO-HOST] dev eth0
        /sbin/ip route add default via [IP-DO-HOST]
        [ $? = 0 ] && echo "OK" || echo "FAIL"
        ;;
    stop)
        printf "Shutdown host communication. "
        /sbin/ip route del default
        /sbin/ip link set eth0 down
        [ $? = 0 ] && echo "OK" || echo "FAIL"
        ;;
    restart|reload)
        "$0" stop
        "$0" start
        ;;
    *)
        echo "Usage: $0 {start|stop|restart}"
        exit 1
esac

exit $?
EOF
	fi

	# pre-build.sh combinado: rede (se habilitada) + modulo clook + app de teste
	{
		echo '#!/bin/sh'
		echo
		if [ "$WITH_NETWORK" -eq 1 ]; then
			cat <<'EOF'
# --- Rede (Laboratorio 1.2) -------------------------------------------------
HOST=`ip route show | head --lines 1 | awk '{print $9}'`
cat $BASE_DIR/../custom-scripts/network-config | sed 's/\[IP-DO-HOST\]/'"$HOST"'/g' > $BASE_DIR/../custom-scripts/S41network-config
cp $BASE_DIR/../custom-scripts/S41network-config $BASE_DIR/target/etc/init.d
chmod +x $BASE_DIR/target/etc/init.d/S41network-config

EOF
		fi
		cat <<'EOF'
# --- Modulo do escalonador C-LOOK (Trabalho 3) ------------------------------
make -C "$BASE_DIR/../modules/clook"
mkdir -p "$BASE_DIR/target/lib/modules/extra"
cp "$BASE_DIR/../modules/clook/clook.ko" "$BASE_DIR/target/lib/modules/extra/"

# --- Aplicacao de teste do C-LOOK -------------------------------------------
"$BASE_DIR/../output/host/bin/i686-linux-gcc" \
	"$BASE_DIR/../apps/clook-teste.c" -O2 -Wall -o "$BASE_DIR/target/usr/bin/clook-teste"

# --- Script de coleta de dados para o relatorio -----------------------------
cp "$BASE_DIR/../custom-scripts/run-report-cases.sh" "$BASE_DIR/target/usr/bin/run-report-cases"
chmod +x "$BASE_DIR/target/usr/bin/run-report-cases"
EOF
	} > custom-scripts/pre-build.sh
	chmod +x custom-scripts/pre-build.sh

	# Copia o modulo e a aplicacao deste repositorio para dentro do Buildroot.
	mkdir -p modules/clook
	cp "${REPO_ROOT}/modules/clook/clook.c"   modules/clook/clook.c
	cp "${REPO_ROOT}/modules/clook/Makefile"  modules/clook/Makefile
	cp "${REPO_ROOT}/apps/clook-teste.c"      apps/clook-teste.c
	cp "${REPO_ROOT}/scripts/run-report-cases.sh" custom-scripts/run-report-cases.sh
	chmod +x custom-scripts/run-report-cases.sh

	log "Arquivos copiados. Conteudo de custom-scripts/pre-build.sh:"
	echo "----------------------------------------------------------------"
	cat custom-scripts/pre-build.sh
	echo "----------------------------------------------------------------"
}

# --------------------------------------------------------------------
# Estagio: menuconfig_system (Lab 1.1 + 1.2)
# --------------------------------------------------------------------
run_menuconfig_system() {
	cd "$BR_DIR"
	local checklist
	checklist=$(cat <<EOF
    System configuration --->
        [*] Enable root login with password
        (root) Root password                         <- defina uma senha
        [*] Run a getty (login prompt) after boot --->
            (ttyS0) TTY port
        ()  Network interface to configure through DHCP   <- deixe VAZIO (apague)
        (custom-scripts/pre-build.sh) Custom scripts to run before commencing the build
EOF
)
	pause_for_menuconfig "$checklist"
	make menuconfig
	log "make menuconfig concluido."
}

# --------------------------------------------------------------------
# Estagio: menuconfig_linux (Lab 1.1 - driver e1000)
# --------------------------------------------------------------------
run_menuconfig_linux() {
	cd "$BR_DIR"
	local checklist
	checklist=$(cat <<EOF
    Device Drivers --->
        [*] Network device support --->
            [*] Ethernet driver support --->
                <*> Intel(R) PRO/1000 Gigabit Ethernet support   <- marque com '*' (embutido), NAO 'M'
EOF
)
	pause_for_menuconfig "$checklist"
	make linux-menuconfig
	log "make linux-menuconfig concluido."
}

# --------------------------------------------------------------------
# Estagio: build - compila tudo (pode demorar bastante)
# --------------------------------------------------------------------
run_build() {
	cd "$BR_DIR"
	warn "O proximo passo (make) pode levar de alguns minutos a mais de uma hora,"
	warn "dependendo da maquina. Ele tambem ira compilar o modulo clook e a"
	warn "aplicacao clook-teste, via custom-scripts/pre-build.sh."
	if ! confirm "Iniciar 'make' agora?"; then
		log "Build adiado. Rode novamente com: $0 --workdir '$WORKDIR' --only build"
		exit 0
	fi
	make
	log "Build concluido. Imagens em ${BR_DIR}/output/images/"
}

# --------------------------------------------------------------------
# Estagio: disk - cria o disco de testes raw (Lab 3.1)
# --------------------------------------------------------------------
run_disk() {
	cd "$BR_DIR"
	local blocks=$(( DISK_SIZE_MB * 1024 * 1024 / 4096 ))
	if [ -f sdb.bin ]; then
		warn "sdb.bin ja existe em ${BR_DIR}, pulando (apague manualmente para recriar)."
	else
		log "Criando sdb.bin (~${DISK_SIZE_MB}MB, blocos de 4096 bytes, ${blocks} blocos)..."
		dd if=/dev/zero of=sdb.bin bs=4096 count="$blocks" status=progress
	fi

	# Script de lancamento do QEMU, salvo na raiz do buildroot (equivalente ao
	# "vai.sh" sugerido no Laboratorio 1.2).
	if [ "$WITH_NETWORK" -eq 1 ]; then
		cat > vai.sh <<'EOF'
#!/bin/sh
# Sobe o QEMU com rede (tap, requer sudo) e o disco de testes sdb.bin.
set -e
exec sudo qemu-system-i386 \
	--device e1000,netdev=eth0,mac=aa:bb:cc:dd:ee:ff \
	--netdev tap,id=eth0,script=custom-scripts/qemu-ifup \
	--kernel output/images/bzImage \
	--hda output/images/rootfs.ext2 \
	--hdb sdb.bin \
	--nographic \
	--append "console=ttyS0 root=/dev/sda loglevel=4"
EOF
	else
		cat > vai.sh <<'EOF'
#!/bin/sh
# Sobe o QEMU sem rede, apenas com o disco de testes sdb.bin.
set -e
exec qemu-system-i386 \
	--kernel output/images/bzImage \
	--hda output/images/rootfs.ext2 \
	--hdb sdb.bin \
	--nographic \
	--append "console=ttyS0 root=/dev/sda loglevel=4"
EOF
	fi
	chmod +x vai.sh
	log "Script de execucao criado em ${BR_DIR}/vai.sh"
}

# --------------------------------------------------------------------
# Estagio: finish - resumo final
# --------------------------------------------------------------------
run_finish() {
	cat <<EOF

${c_bold}${c_green}Tudo pronto!${c_reset}

Diretorio do Buildroot: ${BR_DIR}

Para emular:
  cd "${BR_DIR}"
  ./vai.sh

Dentro do QEMU:
  insmod /lib/modules/extra/clook.ko clook_debug=1 clook_queue_size=64 clook_timeout_ms=50
  echo clook > /sys/block/sdb/queue/scheduler
  clook-teste -d /dev/sdb -b 4096 -s 1024 -n 20000 -w 30 -m 512 -M 4096 -p 8
  dmesg | grep clook

Para recompilar so o modulo/app depois de editar o codigo (sem refazer tudo):
  cd "${BR_DIR}" && make

Para rodar so um estagio especifico depois (ex.: reabrir o menuconfig):
  $0 --workdir "${WORKDIR}" --only menuconfig_system
EOF
}

# --------------------------------------------------------------------
# Execucao principal
# --------------------------------------------------------------------
for stage in "${STAGES[@]}"; do
	if should_run "$stage"; then
		log "Estagio: ${stage}"
		"run_${stage}"
		mark_done "$stage"
	elif [ -n "$ONLY_STAGE" ]; then
		: # --only foi usado para rodar so um estagio; nao precisa avisar sobre os demais
	else
		log "Estagio '${stage}' ja concluido anteriormente, pulando (use --reset para refazer)."
	fi
done
