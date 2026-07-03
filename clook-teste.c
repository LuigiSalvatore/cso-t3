/*
 * clook-teste.c - Aplicacao de geracao de carga de E/S para testar o
 * escalonador de disco C-LOOK (Trabalho 3 - Construcao de Sistemas
 * Operacionais - PUCRS).
 *
 * A aplicacao realiza acessos "raw" (sem sistema de arquivos) a um
 * dispositivo de bloco (ex.: /dev/sdb), usando O_DIRECT para que as
 * requisicoes efetivamente cheguem ao escalonador de E/S em vez de
 * serem absorvidas pela cache de pagina. Multiplos processos sao
 * criados via fork() para gerar concorrencia suficiente e manter o
 * escalonador com trabalho pendente, permitindo observar a
 * reordenacao C-LOOK no log do kernel (dmesg), quando o modulo e
 * carregado com clook_debug=1.
 *
 * Uso:
 *   clook-teste -d /dev/sdb -b 4096 -s 1024 -n 10000 -w 30 \
 *               -m 512 -M 4096 -p 8
 *
 * Parametros (todos com valor padrao, ver -h):
 *   -d dispositivo        (default: /dev/sdb)
 *   -b tamanho do bloco em bytes, potencia de dois   (default: 4096)
 *   -s tamanho do disco em blocos                     (default: 1024)
 *   -n numero total de operacoes de E/S                (default: 10000)
 *   -w percentual de escritas, 0-100                   (default: 30)
 *   -m tamanho minimo de cada requisicao em bytes       (default: = -b)
 *   -M tamanho maximo de cada requisicao em bytes       (default: = -b)
 *   -p numero de processos concorrentes (fork)          (default: 4)
 *   -T desabilita a configuracao automatica da fila (nomerges/read_ahead)
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <linux/fs.h> /* BLKSSZGET */

struct config {
	char     device[256];
	uint64_t block_size;     /* bytes, potencia de dois */
	uint64_t disk_blocks;    /* tamanho do disco em blocos */
	uint64_t num_ops;        /* total de operacoes (somadas entre processos) */
	int      write_pct;      /* 0-100 */
	uint64_t min_size;       /* bytes */
	uint64_t max_size;       /* bytes */
	int      num_procs;
	bool     tune_queue;
};

static void usage(const char *prog)
{
	fprintf(stderr,
		"Uso: %s [opcoes]\n"
		"  -d dispositivo         (default: /dev/sdb)\n"
		"  -b tamanho do bloco em bytes, potencia de 2  (default: 4096)\n"
		"  -s tamanho do disco em blocos                 (default: 1024)\n"
		"  -n numero total de operacoes de E/S            (default: 10000)\n"
		"  -w percentual de escritas 0-100                (default: 30)\n"
		"  -m tamanho minimo por requisicao em bytes      (default: = -b)\n"
		"  -M tamanho maximo por requisicao em bytes      (default: = -b)\n"
		"  -p numero de processos concorrentes (fork)     (default: 4)\n"
		"  -T nao configura nomerges/read_ahead automaticamente\n"
		"  -h ajuda\n",
		prog);
}

static bool is_power_of_two(uint64_t v)
{
	return v > 0 && (v & (v - 1)) == 0;
}

/* Escreve uma string em um arquivo de /proc ou /sys (best-effort). */
static void write_sysfs(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return; /* nao critico: pode nao existir/ter permissao */
	if (write(fd, value, strlen(value)) < 0) {
		/* ignorado: apenas uma otimizacao de teste */
	}
	close(fd);
}

static void drop_caches(void)
{
	printf("Limpando cache de paginas (drop_caches)...\n");
	write_sysfs("/proc/sys/vm/drop_caches", "3");
}

/* Extrai o nome do dispositivo (ex.: "sdb") a partir do caminho
 * completo (ex.: "/dev/sdb") para montar os caminhos de /sys/block. */
static void device_basename(const char *device, char *out, size_t outlen)
{
	const char *slash = strrchr(device, '/');
	snprintf(out, outlen, "%s", slash ? slash + 1 : device);
}

static void tune_queue(const char *device)
{
	char name[64], path[256];

	device_basename(device, name, sizeof(name));

	printf("Configurando fila de E/S de /dev/%s (nomerges, read_ahead)...\n", name);

	/* Desabilita agrupamento (merges) de requisicoes pelo bloco generico. */
	snprintf(path, sizeof(path), "/sys/block/%s/queue/nomerges", name);
	write_sysfs(path, "2");

	/* Evita read-ahead, para que apenas o que foi pedido seja lido. */
	snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", name);
	write_sysfs(path, "0");
}

/* Retorna o alinhamento (em bytes) exigido para O_DIRECT no dispositivo.
 * Usa o tamanho logico de setor reportado pelo kernel; assume 512 caso
 * a consulta falhe. */
static uint64_t query_alignment(int fd)
{
	int ssz = 0;

	if (ioctl(fd, BLKSSZGET, &ssz) == 0 && ssz > 0)
		return (uint64_t)ssz;

	return 512;
}

static uint64_t round_up(uint64_t v, uint64_t align)
{
	if (align == 0)
		return v;
	return ((v + align - 1) / align) * align;
}

/* Executa 'ops' operacoes de E/S neste processo. Retorna 0 em sucesso,
 * ou o numero de erros encontrados. */
static int run_worker(const struct config *cfg, uint64_t ops, unsigned int seed)
{
	int fd;
	void *buf;
	uint64_t align;
	int errors = 0;

	fd = open(cfg->device, O_RDWR | O_DIRECT);
	if (fd < 0) {
		fprintf(stderr, "[pid %d] falha ao abrir %s: %s\n",
			getpid(), cfg->device, strerror(errno));
		return 1;
	}

	align = query_alignment(fd);

	if (posix_memalign(&buf, align > 4096 ? align : 4096, cfg->max_size) != 0) {
		fprintf(stderr, "[pid %d] falha ao alocar buffer alinhado\n", getpid());
		close(fd);
		return 1;
	}
	memset(buf, 0xA5, cfg->max_size);

	for (uint64_t i = 0; i < ops; i++) {
		uint64_t block_idx = ((uint64_t)rand_r(&seed) << 16 ^ rand_r(&seed))
				      % cfg->disk_blocks;
		off_t offset = (off_t)(block_idx * cfg->block_size);

		uint64_t span = (cfg->max_size > cfg->min_size)
				     ? (cfg->max_size - cfg->min_size) : 0;
		uint64_t size = cfg->min_size + (span ? (rand_r(&seed) % (span + 1)) : 0);
		size = round_up(size, align);
		if (size == 0)
			size = align;
		if (size > cfg->block_size)
			size = cfg->block_size;

		bool do_write = ((uint64_t)rand_r(&seed) % 100) < (uint64_t)cfg->write_pct;
		ssize_t ret;

		if (do_write)
			ret = pwrite(fd, buf, size, offset);
		else
			ret = pread(fd, buf, size, offset);

		if (ret < 0) {
			fprintf(stderr, "[pid %d] erro em %s no setor/bloco %llu: %s\n",
				getpid(), do_write ? "escrita" : "leitura",
				(unsigned long long)block_idx, strerror(errno));
			errors++;
		}
	}

	free(buf);
	close(fd);
	return errors;
}

int main(int argc, char **argv)
{
	struct config cfg = {
		.device      = "/dev/sdb",
		.block_size  = 4096,
		.disk_blocks = 1024,
		.num_ops     = 10000,
		.write_pct   = 30,
		.min_size    = 0,   /* resolvido abaixo, default = block_size */
		.max_size    = 0,   /* resolvido abaixo, default = block_size */
		.num_procs   = 4,
		.tune_queue  = true,
	};
	int opt;
	struct timespec t_start, t_end;

	while ((opt = getopt(argc, argv, "d:b:s:n:w:m:M:p:Th")) != -1) {
		switch (opt) {
		case 'd': snprintf(cfg.device, sizeof(cfg.device), "%s", optarg); break;
		case 'b': cfg.block_size  = strtoull(optarg, NULL, 10); break;
		case 's': cfg.disk_blocks = strtoull(optarg, NULL, 10); break;
		case 'n': cfg.num_ops     = strtoull(optarg, NULL, 10); break;
		case 'w': cfg.write_pct   = atoi(optarg); break;
		case 'm': cfg.min_size    = strtoull(optarg, NULL, 10); break;
		case 'M': cfg.max_size    = strtoull(optarg, NULL, 10); break;
		case 'p': cfg.num_procs   = atoi(optarg); break;
		case 'T': cfg.tune_queue  = false; break;
		case 'h':
		default:
			usage(argv[0]);
			return (opt == 'h') ? 0 : 1;
		}
	}

	if (cfg.min_size == 0)
		cfg.min_size = cfg.block_size;
	if (cfg.max_size == 0)
		cfg.max_size = cfg.block_size;

	if (!is_power_of_two(cfg.block_size)) {
		fprintf(stderr, "erro: tamanho de bloco (-b) deve ser potencia de 2\n");
		return 1;
	}
	if (cfg.disk_blocks == 0 || cfg.num_ops == 0 || cfg.num_procs < 1) {
		fprintf(stderr, "erro: -s, -n e -p devem ser maiores que zero\n");
		return 1;
	}
	if (cfg.write_pct < 0 || cfg.write_pct > 100) {
		fprintf(stderr, "erro: -w deve estar entre 0 e 100\n");
		return 1;
	}
	if (cfg.min_size > cfg.max_size || cfg.max_size > cfg.block_size) {
		fprintf(stderr, "erro: min_size <= max_size <= block_size\n");
		return 1;
	}

	printf("=== clook-teste ===\n"
	       "dispositivo=%s block_size=%llu disk_blocks=%llu num_ops=%llu\n"
	       "write_pct=%d min_size=%llu max_size=%llu num_procs=%d\n",
	       cfg.device,
	       (unsigned long long)cfg.block_size, (unsigned long long)cfg.disk_blocks,
	       (unsigned long long)cfg.num_ops, cfg.write_pct,
	       (unsigned long long)cfg.min_size, (unsigned long long)cfg.max_size,
	       cfg.num_procs);

	drop_caches();
	if (cfg.tune_queue)
		tune_queue(cfg.device);

	clock_gettime(CLOCK_MONOTONIC, &t_start);

	pid_t *pids = calloc(cfg.num_procs, sizeof(pid_t));
	if (!pids) {
		fprintf(stderr, "erro: sem memoria\n");
		return 1;
	}

	uint64_t base_ops = cfg.num_ops / cfg.num_procs;
	uint64_t remainder = cfg.num_ops % cfg.num_procs;

	for (int i = 0; i < cfg.num_procs; i++) {
		uint64_t ops = base_ops + (((uint64_t)i < remainder) ? 1 : 0);
		pid_t pid = fork();

		if (pid < 0) {
			fprintf(stderr, "erro: fork falhou: %s\n", strerror(errno));
			return 1;
		}
		if (pid == 0) {
			unsigned int seed = (unsigned int)(time(NULL) ^ getpid() ^ (i * 2654435761u));
			int rc = run_worker(&cfg, ops, seed);
			_exit(rc);
		}
		pids[i] = pid;
	}

	int total_errors = 0;
	for (int i = 0; i < cfg.num_procs; i++) {
		int status = 0;
		waitpid(pids[i], &status, 0);
		if (WIFEXITED(status))
			total_errors += WEXITSTATUS(status);
		else
			total_errors++;
	}
	free(pids);

	clock_gettime(CLOCK_MONOTONIC, &t_end);
	double elapsed = (t_end.tv_sec - t_start.tv_sec) +
			  (t_end.tv_nsec - t_start.tv_nsec) / 1e9;

	printf("Concluido: %llu operacoes em %d processos, %d erro(s), %.3fs\n",
	       (unsigned long long)cfg.num_ops, cfg.num_procs, total_errors, elapsed);
	printf("Para ver a ordem de chegada (FCFS) x ordem C-LOOK, verifique: dmesg | grep clook\n");

	return total_errors ? 1 : 0;
}
