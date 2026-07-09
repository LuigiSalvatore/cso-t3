// SPDX-License-Identifier: GPL-2.0
/*
 * clook.c - Escalonador de I/O C-LOOK (Circular LOOK) para blk-mq.
 *
 * Trabalho 3 - Construção de Sistemas Operacionais - PUCRS
 * Prof. Angelo Elias Dal Zotto
 *
 * Política:
 *   As requisições pendentes são atendidas em ordem crescente de setor,
 *   a partir da posição atual do cabeçote. Ao atingir o maior setor
 *   pendente, o cabeçote "salta" (sem atender nada no caminho de volta)
 *   para o menor setor pendente e recomeça a varredura crescente.
 *
 * Despacho:
 *   As requisições não são despachadas imediatamente ao chegar. Elas
 *   ficam retidas em uma fila interna até que:
 *     (a) o número de requisições enfileiradas atinja clook_queue_size, ou
 *     (b) um hrtimer de clook_timeout_ms expire desde a última inserção.
 *   Isso é o que dá granularidade ao algoritmo C-LOOK (sem isso, cada
 *   requisição seria despachada isoladamente e a ordenação não teria
 *   efeito).
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/blkdev.h>
#include <linux/blk-mq.h>

#include "elevator.h"

/* ------------------------------------------------------------------ */
/* Parâmetros configuráveis em tempo de carga (insmod clook.ko x=y)   */
/* ------------------------------------------------------------------ */

#define CLOOK_QUEUE_SIZE_DEFAULT   32   /* recomendado: 20 a 100 */
#define CLOOK_TIMEOUT_MS_DEFAULT   50   /* recomendado: 20 a 100 ms */

static unsigned int clook_queue_size = CLOOK_QUEUE_SIZE_DEFAULT;
module_param(clook_queue_size, uint, 0644);
MODULE_PARM_DESC(clook_queue_size,
	"Numero de requisicoes enfileiradas antes do despacho automatico (padrao: 32, recomendado 20-100)");

static unsigned int clook_timeout_ms = CLOOK_TIMEOUT_MS_DEFAULT;
module_param(clook_timeout_ms, uint, 0644);
MODULE_PARM_DESC(clook_timeout_ms,
	"Tempo maximo (ms) que uma requisicao pode esperar antes do despacho forcado (padrao: 50, recomendado 20-100)");

static bool clook_debug = false;
module_param(clook_debug, bool, 0644);
MODULE_PARM_DESC(clook_debug,
	"Habilita mensagens de depuracao no log do kernel (padrao: desabilitado)");

/* As mensagens de depuracao usam KERN_DEBUG (nivel 7, o mais baixo) para
 * reduzir a chance de aparecerem no console serial (terminal) alem do log
 * do kernel. Isso sozinho, porem, nao garante a supressao no console: o
 * limiar (console_loglevel) e uma configuracao separada do kernel. Para
 * garantir que nada apareca no terminal, inicialize o QEMU com o
 * parametro de boot "loglevel=4" (ja incluido nos scripts deste
 * repositorio) ou rode "dmesg -n 4" dentro do guest antes dos testes. Em
 * ambos os casos, as mensagens continuam disponiveis via "dmesg". */
#define clook_dbg(fmt, ...)                                    \
	do {                                                    \
		if (clook_debug)                                 \
			printk(KERN_DEBUG "clook: " fmt, ##__VA_ARGS__); \
	} while (0)

/* ------------------------------------------------------------------ */
/* Estrutura de dados privada do escalonador                          */
/* ------------------------------------------------------------------ */

struct clook_data {
	struct list_head	queue;		/* requisicoes pendentes */
	spinlock_t		lock;		/* protege queue e os campos abaixo */
	unsigned int		nr_queued;	/* quantidade de itens em queue */

	sector_t		head_pos;	/* posicao atual do cabecote */
	bool			head_valid;	/* false ate a 1a requisicao despachada */

	bool			force_dispatch;	/* fila cheia OU timeout expirado */

	struct hrtimer		timer;
	struct request_queue	*q;		/* usado pelo callback do timer */

	/* Estatisticas para o modo de depuracao / comparacao FCFS x C-LOOK */
	bool			have_last_fcfs;
	sector_t		last_fcfs_pos;
	unsigned long long	fcfs_sectors;	/* setores percorridos na ordem de chegada */

	bool			have_last_clook;
	sector_t		last_clook_pos;
	unsigned long long	clook_sectors;	/* setores percorridos na ordem C-LOOK */

	unsigned long		nr_dispatched;
};

/* ------------------------------------------------------------------ */
/* Timer: forca o despacho quando a fila esta parada ha muito tempo   */
/* ------------------------------------------------------------------ */

static enum hrtimer_restart clook_timer_fn(struct hrtimer *timer)
{
	struct clook_data *cd = container_of(timer, struct clook_data, timer);
	unsigned long flags;
	bool woke = false;

	spin_lock_irqsave(&cd->lock, flags);
	if (!list_empty(&cd->queue) && !cd->force_dispatch) {
		cd->force_dispatch = true;
		woke = true;
		clook_dbg("timeout de %ums atingido com %u requisicao(oes) pendente(s); despacho forcado\n",
			   clook_timeout_ms, cd->nr_queued);
	}
	spin_unlock_irqrestore(&cd->lock, flags);

	/* blk_mq_run_hw_queues() e seguro em contexto de interrupcao quando
	 * chamado com async=true (apenas agenda o trabalho, nao dorme). */
	if (woke && cd->q)
		blk_mq_run_hw_queues(cd->q, true);

	return HRTIMER_NORESTART;
}

/* ------------------------------------------------------------------ */
/* init_sched / exit_sched                                            */
/* ------------------------------------------------------------------ */

static int clook_init_sched(struct request_queue *q, struct elevator_type *e)
{
	struct elevator_queue *eq;
	struct clook_data *cd;

	eq = elevator_alloc(q, e);
	if (!eq)
		return -ENOMEM;

	cd = kzalloc_node(sizeof(*cd), GFP_KERNEL, q->node);
	if (!cd) {
		kobject_put(&eq->kobj);
		return -ENOMEM;
	}

	INIT_LIST_HEAD(&cd->queue);
	spin_lock_init(&cd->lock);
	cd->nr_queued     = 0;
	cd->head_pos      = 0;
	cd->head_valid    = false;
	cd->force_dispatch = false;
	cd->q             = q;

	cd->have_last_fcfs  = false;
	cd->fcfs_sectors    = 0;
	cd->have_last_clook = false;
	cd->clook_sectors   = 0;
	cd->nr_dispatched   = 0;

	hrtimer_init(&cd->timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	cd->timer.function = clook_timer_fn;

	eq->elevator_data = cd;
	blk_queue_flag_set(QUEUE_FLAG_SQ_SCHED, q);
	q->nr_requests = 128;
	q->elevator = eq;

	clook_dbg("escalonador inicializado (fila=%u, timeout=%ums)\n",
		   clook_queue_size, clook_timeout_ms);

	return 0;
}

static void clook_exit_sched(struct elevator_queue *e)
{
	struct clook_data *cd = e->elevator_data;

	/* Nao deve haver disco usando o escalonador neste ponto (o bloco
	 * generico so chama exit_sched apos garantir isso), mas cancelamos
	 * o timer defensivamente para nao disparar apos a liberacao. */
	hrtimer_cancel(&cd->timer);

	WARN_ON_ONCE(!list_empty(&cd->queue));

	clook_dbg("removendo escalonador: total despachado=%lu, setores FCFS=%llu, setores C-LOOK=%llu, economia=%lld\n",
		   cd->nr_dispatched, cd->fcfs_sectors, cd->clook_sectors,
		   (long long)cd->fcfs_sectors - (long long)cd->clook_sectors);

	kfree(cd);
}

/* ------------------------------------------------------------------ */
/* has_work                                                            */
/* ------------------------------------------------------------------ */

static bool clook_has_work(struct blk_mq_hw_ctx *hctx)
{
	struct clook_data *cd = hctx->queue->elevator->elevator_data;
	unsigned long flags;
	bool work;

	spin_lock_irqsave(&cd->lock, flags);
	work = cd->force_dispatch && !list_empty(&cd->queue);
	spin_unlock_irqrestore(&cd->lock, flags);

	return work;
}

/* ------------------------------------------------------------------ */
/* insert_requests                                                     */
/* ------------------------------------------------------------------ */

static void clook_insert_requests(struct blk_mq_hw_ctx *hctx,
				   struct list_head *list, blk_insert_t flags)
{
	struct clook_data *cd = hctx->queue->elevator->elevator_data;
	unsigned long irqflags;
	struct request *rq;

	spin_lock_irqsave(&cd->lock, irqflags);

	while (!list_empty(list)) {
		rq = list_first_entry(list, struct request, queuelist);
		list_del_init(&rq->queuelist);
		list_add_tail(&rq->queuelist, &cd->queue);
		cd->nr_queued++;

		{
			sector_t pos = blk_rq_pos(rq);

			if (cd->have_last_fcfs) {
				cd->fcfs_sectors += (pos > cd->last_fcfs_pos)
					? (pos - cd->last_fcfs_pos)
					: (cd->last_fcfs_pos - pos);
			} else {
				cd->have_last_fcfs = true;
			}
			cd->last_fcfs_pos = pos;

			clook_dbg("chegada: setor=%llu tam=%u %s (fila=%u/%u)\n",
				   (unsigned long long)pos, blk_rq_sectors(rq),
				   rq_data_dir(rq) == WRITE ? "escrita" : "leitura",
				   cd->nr_queued, clook_queue_size);
		}
	}

	if (cd->nr_queued >= clook_queue_size) {
		if (!cd->force_dispatch)
			clook_dbg("fila atingiu %u requisicoes; despacho forcado\n", cd->nr_queued);
		cd->force_dispatch = true;
	} else {
		/* Reinicia o temporizador a cada chegada: o despacho por
		 * timeout deve ocorrer apos clook_timeout_ms desde a
		 * *ultima* requisicao inserida. */
		hrtimer_start(&cd->timer, ms_to_ktime(clook_timeout_ms), HRTIMER_MODE_REL);
	}

	spin_unlock_irqrestore(&cd->lock, irqflags);
}

/* ------------------------------------------------------------------ */
/* dispatch_request: coracao da politica C-LOOK                       */
/* ------------------------------------------------------------------ */

static struct request *clook_dispatch_request(struct blk_mq_hw_ctx *hctx)
{
	struct clook_data *cd = hctx->queue->elevator->elevator_data;
	struct request *entry, *rq = NULL;
	struct request *next_ahead = NULL, *smallest = NULL;
	sector_t next_ahead_pos = 0, smallest_pos = 0;
	unsigned long irqflags;
	bool wrapped;

	spin_lock_irqsave(&cd->lock, irqflags);

	if (list_empty(&cd->queue)) {
		cd->force_dispatch = false;
		spin_unlock_irqrestore(&cd->lock, irqflags);
		return NULL;
	}

	/* Varredura C-LOOK: escolhe o menor setor >= head_pos. Se nao
	 * houver nenhum (cabecote esta no fim ou apos o ultimo setor
	 * pendente), salta circularmente para o menor setor pendente. */
	list_for_each_entry(entry, &cd->queue, queuelist) {
		sector_t pos = blk_rq_pos(entry);

		if (cd->head_valid && pos >= cd->head_pos) {
			if (!next_ahead || pos < next_ahead_pos) {
				next_ahead = entry;
				next_ahead_pos = pos;
			}
		}
		if (!smallest || pos < smallest_pos) {
			smallest = entry;
			smallest_pos = pos;
		}
	}

	wrapped = !next_ahead;
	rq = next_ahead ? next_ahead : smallest;

	list_del_init(&rq->queuelist);
	cd->nr_queued--;

	cd->head_pos   = blk_rq_pos(rq);
	cd->head_valid = true;

	if (cd->have_last_clook) {
		cd->clook_sectors += (cd->head_pos > cd->last_clook_pos)
			? (cd->head_pos - cd->last_clook_pos)
			: (cd->last_clook_pos - cd->head_pos);
	} else {
		cd->have_last_clook = true;
	}
	cd->last_clook_pos = cd->head_pos;
	cd->nr_dispatched++;

	if (wrapped && cd->nr_dispatched > 1)
		clook_dbg("salto circular: cabecote volta ao menor setor pendente (%llu)\n",
			   (unsigned long long)cd->head_pos);

	clook_dbg("despacho #%lu: setor=%llu tam=%u %s\n",
		   cd->nr_dispatched, (unsigned long long)cd->head_pos,
		   blk_rq_sectors(rq), rq_data_dir(rq) == WRITE ? "escrita" : "leitura");

	if (list_empty(&cd->queue)) {
		cd->force_dispatch = false;
		clook_dbg("fila esvaziada. Comparativo acumulado -> FCFS=%llu setores, C-LOOK=%llu setores, economia=%lld setores\n",
			   cd->fcfs_sectors, cd->clook_sectors,
			   (long long)cd->fcfs_sectors - (long long)cd->clook_sectors);
	}

	spin_unlock_irqrestore(&cd->lock, irqflags);

	return rq;
}

/* ------------------------------------------------------------------ */
/* finish_request: exigida pela API, mas sem trabalho a fazer aqui    */
/* ------------------------------------------------------------------ */

static void clook_finish_request(struct request *rq)
{
	/* Essa funcao nao faz nada. */
	return;
}

/* ------------------------------------------------------------------ */
/* Registro do escalonador                                             */
/* ------------------------------------------------------------------ */

static struct elevator_type clook = {
	.ops = {
		.init_sched        = clook_init_sched,
		.exit_sched        = clook_exit_sched,
		.insert_requests   = clook_insert_requests,
		.dispatch_request  = clook_dispatch_request,
		.has_work          = clook_has_work,
		.finish_request    = clook_finish_request,
	},
	.elevator_name  = "clook",
	.elevator_owner = THIS_MODULE,
};

static int __init clook_init(void)
{
	if (clook_queue_size < 1)
		clook_queue_size = 1;

	pr_info("clook: modulo carregado (fila=%u, timeout=%ums, debug=%s)\n",
		clook_queue_size, clook_timeout_ms, clook_debug ? "on" : "off");

	return elv_register(&clook);
}

static void __exit clook_exit(void)
{
	elv_unregister(&clook);
	pr_info("clook: modulo removido\n");
}

module_init(clook_init);
module_exit(clook_exit);

MODULE_AUTHOR("TODO: preencher com os nomes do grupo");
MODULE_DESCRIPTION("C-LOOK (Circular LOOK) I/O scheduler");
MODULE_LICENSE("GPL");
