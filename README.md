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

## Aplicação de teste (`apps/clook-teste.c`)

Gera uma carga de E/S concorrente para exercitar o escalonador, usando
acesso **raw** ao dispositivo de bloco (sem sistema de arquivos) com
`O_DIRECT`, para que as requisições cheguem de fato ao escalonador em vez de
serem absorvidas pela cache de página. A concorrência é obtida via `fork()`,
o que permite manter várias requisições pendentes simultaneamente mesmo com
chamadas de E/S bloqueantes em cada processo.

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
| `-T` | Desabilita a configuração automática de `nomerges`/`read_ahead_kb` | — |

Antes de iniciar, a aplicação limpa a cache de página
(`/proc/sys/vm/drop_caches`) e, por padrão, ajusta `/sys/block/<dev>/queue/`
(`nomerges=2`, `read_ahead_kb=0`) para que a carga gerada reflita fielmente
as requisições vistas pelo escalonador.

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

   clook-teste -d /dev/sdb -b 4096 -s 1024 -n 20000 -w 30 -m 512 -M 4096 -p 8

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
