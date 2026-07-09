# C-LOOK I/O Scheduler (Linux blk-mq)

Módulo de kernel Linux que implementa a política de escalonamento de disco
**C-LOOK (Circular LOOK)** sobre a infraestrutura **blk-mq**, acompanhado de
uma aplicação de geração de carga para avaliação de desempenho.

Trabalho 3 da disciplina **Construção de Sistemas Operacionais** (Escola
Politécnica — PUCRS, Prof. Angelo Elias Dal Zotto), desenvolvido e testado
sobre uma distribuição Linux gerada com [Buildroot](https://buildroot.org/) e
emulada com [QEMU](https://www.qemu.org/) (`qemu_x86` / `qemu-system-i386`).

> Este repositório contém apenas o código (módulo, aplicação de teste e
> scripts de apoio). O relatório com os resultados experimentais e a
> discussão dos casos de teste é entregue separadamente.

## Estrutura do repositório

```
.
├── apps/
│   └── clook-teste.c        # Aplicação de geração de carga de E/S
├── modules/
│   └── clook/
│       ├── clook.c          # Escalonador C-LOOK
│       └── Makefile         # Build out-of-tree contra o kernel do Buildroot
├── custom-scripts/
│   └── pre-build-snippet.sh # Linhas a colar no seu pre-build.sh existente
├── scripts/
│   ├── setup-buildroot.sh   # Automatiza TODO o setup, do zero, ate o QEMU pronto
│   ├── run-report-cases.sh  # Roda os 7 casos de teste do relatorio dentro do guest
│   ├── create-disk.sh       # Cria o disco de testes (sdb.bin), standalone
│   └── run-qemu.sh          # Sobe o QEMU com o disco de testes anexado, standalone
└── README.md
```

## Como funciona o escalonador

O C-LOOK atende as requisições pendentes em ordem **crescente de setor** a
partir da posição atual do cabeçote. Ao não haver mais nenhuma requisição
pendente com setor maior ou igual à posição atual, o cabeçote "salta"
circularmente para o **menor setor pendente** e a varredura recomeça — sem
atender nada durante o salto (diferente do C-SCAN, que varre até o fim físico
do disco).

Diferente de escalonadores single-queue clássicos, o blk-mq entrega
requisições ao escalonador de forma assíncrona por meio de callbacks. A
implementação em `modules/clook/clook.c` segue o fluxo:

| Callback | Responsabilidade |
|---|---|
| `clook_init_sched` | Aloca e inicializa a estrutura interna (`struct clook_data`): fila (`list_head`), spinlock, posição do cabeçote e o `hrtimer` de timeout. |
| `clook_insert_requests` | Move requisições recebidas para a fila interna, atualiza a contagem e (re)inicia o timer de timeout. Se a fila atingir `clook_queue_size`, marca despacho forçado. |
| `clook_has_work` | Retorna `true` **apenas** quando a fila está cheia ou o timeout expirou — não a cada requisição individual, conforme exigido pelo enunciado. |
| `clook_dispatch_request` | Escolhe a próxima requisição segundo a política C-LOOK, remove da fila interna e atualiza a posição do cabeçote. |
| `clook_finish_request` | Sem efeito, apenas presente pois é exigida pela API. |
| `clook_exit_sched` | Cancela o timer e libera toda a memória alocada em `init_sched`. |

Um `hrtimer` é reiniciado a cada nova requisição inserida; se ele expirar
antes que a fila encha, o despacho é forçado mesmo com a fila parcialmente
preenchida (via `blk_mq_run_hw_queues`), evitando que requisições fiquem
indefinidamente esperando quando o tráfego de E/S é baixo.

Toda a fila interna e os campos compartilhados são protegidos por uma
`spinlock_t` com `spin_lock_irqsave`/`spin_unlock_irqrestore`, pois
`insert_requests`/`dispatch_request` podem ser chamadas concorrentemente e o
callback do `hrtimer` executa em contexto de interrupção.

### Parâmetros do módulo (configuráveis via `insmod`)

| Parâmetro | Descrição | Padrão | Faixa recomendada |
|---|---|---|---|
| `clook_queue_size` | Nº de requisições enfileiradas antes do despacho automático | 32 | 20–100 |
| `clook_timeout_ms` | Tempo máximo (ms) de espera desde a última inserção antes do despacho forçado | 50 | 20–100 ms |
| `clook_debug` | Habilita mensagens de depuração no log do kernel (`dmesg`) | desabilitado (0) | — |

Exemplo:

```sh
insmod /lib/modules/extra/clook.ko clook_queue_size=64 clook_timeout_ms=30 clook_debug=1
```

### Modo de depuração

Com `clook_debug=1`, o módulo registra no log do kernel (visível via `dmesg`):

- cada requisição recebida, na **ordem de chegada** (equivalente ao
  comportamento FCFS);
- cada requisição despachada, na **ordem C-LOOK**, incluindo o tipo
  (leitura/escrita) e o setor;
- quando ocorre o **salto circular** de volta ao menor setor pendente;
- ao esvaziar a fila (e ao remover o módulo), um **comparativo acumulado**
  entre o total de setores percorridos na ordem de chegada (FCFS) e o total
  efetivamente percorrido com a reordenação C-LOOK.

```sh
dmesg | grep clook
```

> **Nota sobre o terminal vs. o log do kernel:** o enunciado exige que as
> mensagens de depuração apareçam *apenas* no log do kernel, não no
> terminal. As mensagens usam nível `KERN_DEBUG`, mas isso sozinho não
> garante que elas fiquem fora do console serial (`ttyS0`), pois isso
> depende do `console_loglevel` do kernel. Os scripts deste repositório já
> inicializam o QEMU com `loglevel=4` na linha de append, o que suprime
> mensagens de nível `INFO`/`DEBUG` do console mantendo-as disponíveis via
> `dmesg`. Se estiver usando um comando de QEMU próprio, adicione
> `loglevel=4` ao `--append`, ou rode `dmesg -n 4` dentro do guest antes
> dos testes.

## Aplicação de teste (`apps/clook-teste.c`)

Gera uma carga de E/S concorrente para exercitar o escalonador, usando
acesso **raw** ao dispositivo de bloco (sem sistema de arquivos) com
`open()`/`pread()`/`pwrite()` comuns — o mesmo padrão do `sector-read.c`
do Laboratório 3.1. Antes de gerar carga, a aplicação limpa a cache de
página (`drop_caches`) e configura a fila do dispositivo (`nomerges=2`,
`max_sectors_kb` no tamanho do bloco usado, `read_ahead_kb=0`), para que
as requisições cheguem ao escalonador tal como emitidas pela aplicação,
sem agrupamento ou particionamento pelo bloco genérico e sem leitura
antecipada. A concorrência é obtida via `fork()`, o que permite manter
várias requisições pendentes simultaneamente mesmo com chamadas de E/S
bloqueantes em cada processo.

```sh
clook-teste -d /dev/sdb -b 4096 -s 1024 -n 10000 -w 30 -m 512 -M 4096 -p 8
```

| Opção | Significado | Padrão |
|---|---|---|
| `-d` | Dispositivo alvo | `/dev/sdb` |
| `-b` | Tamanho do bloco em bytes (potência de 2) | 4096 |
| `-s` | Tamanho do disco em blocos | 1024 |
| `-n` | Número total de operações de E/S (somadas entre os processos) | 10000 |
| `-w` | Percentual de escritas, 0–100 (restante é leitura) | 30 |
| `-m` | Tamanho mínimo de cada requisição em bytes (≤ `-b`) | = `-b` |
| `-M` | Tamanho máximo de cada requisição em bytes (≤ `-b`) | = `-b` |
| `-p` | Número de processos concorrentes (`fork`) | 4 |
| `-a` | Padrão de acesso: `random` ou `sequential` (ver abaixo) | `random` |
| `-T` | Desabilita a configuração automática de `nomerges`/`max_sectors_kb`/`read_ahead_kb` | — |

**Padrão de acesso (`-a`)** — implementa os dois primeiros casos de teste
exigidos no enunciado:

- `random`: cada operação sorteia um bloco uniformemente em
  `[0, disk_blocks)` — caso de teste **"Acesso aleatório puro"**.
- `sequential`: o disco é dividido em `-p` intervalos contíguos iguais
  (um por processo); cada processo avança um bloco por operação dentro
  do seu intervalo, voltando ao início ao chegar ao fim — caso de teste
  **"Acesso sequencial"**. Para reproduzir o caso exatamente como descrito
  no enunciado (um único fluxo de endereços crescentes, sem concorrência
  fragmentando o padrão), use `-p 1`:

  ```sh
  clook-teste -d /dev/sdb -b 4096 -s 1024 -n 10000 -w 30 -p 1 -a sequential
  ```

  Com `-p` maior que 1 em modo sequencial, a aplicação imprime um aviso
  explicando que o escalonador verá múltiplos fluxos crescentes
  intercalados (ainda útil para outros propósitos, mas não é o caso "1
  fluxo sequencial puro" do enunciado).

Antes de iniciar, a aplicação limpa a cache de página
(`/proc/sys/vm/drop_caches`) e, por padrão, ajusta `/sys/block/<dev>/queue/`
(`nomerges=2`, `max_sectors_kb=<tamanho do bloco em KB>`, `read_ahead_kb=0`)
para que a carga gerada reflita fielmente as requisições vistas pelo
escalonador.

## Como compilar e rodar

### Opção 1: script automatizado (`scripts/setup-buildroot.sh`)

Automatiza, a partir de um Buildroot novo, todos os passos dos Laboratórios
1.1 (Buildroot/QEMU), 1.2 (Rede), 1.3 (Aplicações) e 3.1 (Escalonamento de
E/S), já integrando o módulo `clook` e a `clook-teste` deste repositório.

```sh
./scripts/setup-buildroot.sh                 # roda todos os estagios, interativo
```

O script é dividido em estágios (`deps`, `download`, `defconfig`,
`custom_scripts`, `menuconfig_system`, `menuconfig_linux`, `build`, `disk`,
`finish`) e salva progresso em `<workdir>/.clook_setup_state`, podendo ser
interrompido e retomado a qualquer momento. Nos estágios que exigem alterar
o `menuconfig`, ele imprime um checklist do que marcar e então abre o menu
normalmente — ele só segue adiante quando você sai do menu salvando a
configuração. Outras opções úteis:

```sh
./scripts/setup-buildroot.sh --workdir ~/linuxdistro   # local do buildroot (padrao: ~/linuxdistro)
./scripts/setup-buildroot.sh --only build               # roda so um estagio
./scripts/setup-buildroot.sh --only menuconfig_system    # reabre so esse menuconfig depois
./scripts/setup-buildroot.sh --no-network                # pula os passos do Lab 1.2 (rede)
./scripts/setup-buildroot.sh --disk-size-mb 256           # disco de testes menor
./scripts/setup-buildroot.sh --reset                      # zera o progresso salvo (nao apaga arquivos)
./scripts/setup-buildroot.sh -y                            # nao pede confirmacao nos passos longos
./scripts/setup-buildroot.sh -h                             # ajuda completa
```

Ao final, ele deixa prontos `sdb.bin` (disco de testes) e `vai.sh` (launcher
do QEMU) na raiz do Buildroot — siga então o passo 7 abaixo.

### Opção 2: passo a passo manual

Pré-requisito: ambiente Buildroot já configurado para o alvo `qemu_x86`
(toolchain `i686-linux-gcc`), como nos Laboratórios 1.1–1.3 da disciplina.

1. **Copie os diretórios para o Buildroot**, mantendo a estrutura:

   ```sh
   cp -r modules/clook  <buildroot>/modules/clook
   cp    apps/clook-teste.c  <buildroot>/apps/clook-teste.c
   cp    scripts/run-report-cases.sh  <buildroot>/custom-scripts/run-report-cases.sh
   ```

2. **Ajuste `modules/clook/Makefile`** se a versão do kernel gerado pelo
   Buildroot (`output/build/linux-<versão>`) for diferente de `6.12.27`, ou
   se o Makefile "canônico" de outro módulo do grupo definir
   `ARCH`/`CROSS_COMPILE`/`KERNEL_DIR` de outra forma — nesse caso,
   reaproveite aquele Makefile e apenas copie a linha `ccflags-y`, que é
   específica deste módulo (inclui o header interno `elevator.h`).

3. **Registre o build no `pre-build.sh`**: copie o conteúdo de
   `custom-scripts/pre-build-snippet.sh` para o final do
   `custom-scripts/pre-build.sh` que seu grupo já usa desde o T1/T2.

4. **Recompile a distribuição** a partir da raiz do Buildroot:

   ```sh
   make
   ```

5. **Crie o disco de testes** (1 GB, fora do controle de versão):

   ```sh
   ./scripts/create-disk.sh sdb.bin
   ```

6. **Suba o QEMU** com o disco de testes anexado:

   ```sh
   ./scripts/run-qemu.sh sdb.bin
   ```

7. **Dentro do QEMU**, carregue o módulo, selecione o escalonador `clook`
   para o `/dev/sdb` e rode a aplicação de teste:

   ```sh
   insmod /lib/modules/extra/clook.ko clook_debug=1 clook_queue_size=64 clook_timeout_ms=50
   echo clook > /sys/block/sdb/queue/scheduler
   cat /sys/block/sdb/queue/scheduler        # confirma: ... [clook] ...

   # Caso "Acesso aleatorio puro"
   clook-teste -d /dev/sdb -b 4096 -s 1024 -n 20000 -w 30 -m 512 -M 4096 -p 8

   # Caso "Acesso sequencial" (endereços crescentes, um unico fluxo)
   clook-teste -d /dev/sdb -b 4096 -s 1024 -n 20000 -w 30 -m 512 -M 4096 -p 1 -a sequential

   dmesg | grep clook                        # ordem de chegada x ordem C-LOOK
   cat /sys/block/sdb/stat                   # estatísticas de E/S do bloco
   ```

8. Para remover o módulo (necessário voltar o escalonador do `sdb` para
   `none` primeiro, já que o Linux não permite remoção com disco em uso):

   ```sh
   echo none > /sys/block/sdb/queue/scheduler
   rmmod clook
   ```

## Referências

- [`block/mq-deadline.c`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/block/mq-deadline.c?h=v6.12.27) — escalonador de referência usado como base de comparação de estrutura/fluxo de callbacks.
- [`block/elevator.h`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/block/elevator.h?h=v6.12.27) — definição de `struct elevator_type` e `struct elevator_mq_ops`.
- [Documentação de `/sys/block/<dev>/stat`](https://www.kernel.org/doc/Documentation/block/stat.txt).

## Coletando os dados para o relatório

O relatório em si não é escopo deste repositório, mas gerar os números que
ele precisa é. O enunciado pede 5 casos de teste, sendo que os casos 3 e 4
comparam dois extremos cada — ou seja, **7 execuções** ao todo, cada uma
produzindo um par (setores em ordem de chegada = FCFS) x (setores em ordem
C-LOOK).

### Por que não basta rodar `clook-teste` 7 vezes seguidas

Os contadores acumulados (`fcfs_sectors`, `clook_sectors`) vivem dentro da
instância do escalonador, que só é criada/destruída quando você atribui ou
remove o `clook` de `/sys/block/sdb/queue/scheduler` (`init_sched`/
`exit_sched`). Se você rodar vários casos sem reatribuir o escalonador entre
eles, os números de um caso se somam aos do anterior. **Reinicie os
contadores entre casos** com:

```sh
echo none  > /sys/block/sdb/queue/scheduler
echo clook > /sys/block/sdb/queue/scheduler
```

Também vale saber que `clook_queue_size`, `clook_timeout_ms` e
`clook_debug` podem ser alterados **em tempo de execução**, sem precisar
recarregar o módulo, via `/sys/module/clook/parameters/<nome>` (todos
registrados com permissão `0644`).

### Script de coleta automática (`run-report-cases`)

Para não fazer isso manualmente 7 vezes, este repositório inclui
`scripts/run-report-cases.sh`, que já é copiado para o guest como
`run-report-cases` pelo `pre-build.sh` (tanto no fluxo manual quanto pelo
`setup-buildroot.sh`). Dentro do QEMU:

```sh
insmod /lib/modules/extra/clook.ko clook_debug=1
echo clook > /sys/block/sdb/queue/scheduler

run-report-cases /dev/sdb
```

O script executa, nessa ordem, reiniciando os contadores entre cada um:

| Caso | queue_size | timeout_ms | padrão | processos | escritas |
|---|---|---|---|---|---|
| 1 — Acesso aleatório puro, alta concorrência | 32 | 50 | random | 16 | 30% |
| 2 — Acesso sequencial | 32 | 50 | sequential | 1 | 30% |
| 3a — Fila pequena | 20 | 50 | random | 16 | 30% |
| 3b — Fila grande | 100 | 50 | random | 16 | 30% |
| 4a — Timeout curto | 32 | 20 | random | 16 | 30% |
| 4b — Timeout longo | 32 | 100 | random | 16 | 30% |
| 5 — Predominância de escritas | 32 | 50 | random | 16 | 80% |

Os valores de `queue_size`/`timeout_ms` nos casos 1, 2 e 5 são os padrões
recomendados (meio da faixa 20–100); nos casos 3 e 4, apenas o parâmetro em
teste varia, mantendo os demais iguais ao caso 1 — como o próprio enunciado
pede. Ajuste `NUM_OPS`, `PROCS`, `BLOCK_SIZE` ou `DISK_BLOCKS` via variáveis
de ambiente se quiser uma carga maior/menor:

```sh
NUM_OPS=50000 PROCS=32 run-report-cases /dev/sdb
```

Ao final, cada caso terá um log em `/root/resultados-t3/<caso>.log`
contendo as linhas de chegada, despacho, saltos circulares e o comparativo
final. Para ver o resumo de um caso:

```sh
cat /root/resultados-t3/1-aleatorio_alta_concorrencia.log
```

A linha que interessa para a tabela do relatório é a última
`removendo escalonador: ... setores FCFS=X, setores C-LOOK=Y, economia=Z`
de cada arquivo — ela reflete o total acumulado da execução inteira.

### Tirando os dados do guest para o host

Como o ambiente não tem uma pasta compartilhada nem (por padrão) um
servidor SSH configurado, a forma mais simples de levar os logs para fora
do QEMU e usá-los no relatório é gravar a transcrição inteira da sessão do
console serial num arquivo do host. Em vez de `./vai.sh` diretamente, rode:

```sh
script -c ./vai.sh sessao-t3.log
```

Isso grava tudo o que aparece no terminal (comandos digitados e saídas,
incluindo os `cat` dos logs) em `sessao-t3.log`, na raiz do Buildroot, no
**host** — é esse arquivo que fica mais fácil de recortar para colar no
relatório. Alternativas, caso prefira:

- Instalar o `dropbear` (SSH) na distribuição — veja o "Desafio" do
  Laboratório 1.2 — e usar `scp` para copiar `/root/resultados-t3/*.log`
  para o host.
- Rodar `cat /root/resultados-t3/*.log` no guest com o console já sendo
  capturado por `script`, e depois separar os trechos manualmente.



O enunciado exige um `.zip` com uma estrutura específica, incluindo o
`.config` do Buildroot (gerado só depois que você roda o `menuconfig`) e o
relatório (fora do escopo deste repositório). Depois de compilar tudo, monte
o pacote a partir da raiz do Buildroot:

```sh
BR_DIR=~/linuxdistro/buildroot-2025.02.11   # ajuste para o seu caminho
DEST=~/entrega-t3
mkdir -p "$DEST"/{apps,modules/clook,custom-scripts}

cp "$BR_DIR/apps/clook-teste.c"                 "$DEST/apps/"
cp "$BR_DIR/modules/clook/clook.c"              "$DEST/modules/clook/"
cp "$BR_DIR/modules/clook/Makefile"             "$DEST/modules/clook/"
cp "$BR_DIR/custom-scripts/pre-build.sh"        "$DEST/custom-scripts/"
cp "$BR_DIR/custom-scripts/network-config"      "$DEST/custom-scripts/"   # se estiver usando rede
cp "$BR_DIR/custom-scripts/qemu-ifup"           "$DEST/custom-scripts/"   # se estiver usando rede
cp "$BR_DIR/.config"                            "$DEST/"
# cp seu-relatorio.pdf "$DEST/Relatório.pdf"    # entregue separadamente pelo grupo

cd ~ && zip -r entrega-t3.zip entrega-t3
```

Resultando exatamente na estrutura pedida:

```
.
├── apps/clook-teste.c
├── custom-scripts/{network-config,pre-build.sh,qemu-ifup}
├── modules/clook/{Makefile,clook.c}
├── Relatório.pdf
└── .config
```
