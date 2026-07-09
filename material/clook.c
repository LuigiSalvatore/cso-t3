#include <linux/module.h>
...
#include "elevator.h"

struct clook_data {
    ...
};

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

    /* Inicializar a estrutura cd aqui */

    eq->elevator_data = cd;
    blk_queue_flag_set(QUEUE_FLAG_SQ_SCHED, q);
    q->nr_requests = 128;
    q->elevator = eq;

    return 0;
}

static void clook_exit_sched(struct elevator_queue *e)
{
    struct clook_data *cd = e->elevator_data;

    /* Liberar todos os recursos aqui */
}

static bool clook_has_work(struct blk_mq_hw_ctx *hctx)
{
    /* Retornar true somente quando está despachando as requisições devido ao buffer cheio ou timer */
    return false;
}

static void clook_insert_requests(struct blk_mq_hw_ctx *hctx, struct list_head *list, blk_insert_t flags)
{
    struct clook_data *cd = hctx->queue->elevator->elevator_data;

    /* Exemplo de trava do spinlock */
    unsigned long irqflags;
    spin_lock_irqsave(&cd->lock, irqflags);

    /* Iterar na lista list, mover para uma estrutura interna de cd e remover de list S*/

    /* Exemplo de destrava do spinlock */
    spin_unlock_irqrestore(&cd->lock, irqflags);
}

static struct request *clook_dispatch_request(struct blk_mq_hw_ctx *hctx)
{
    struct clook_data *cd = hctx->queue->elevator->elevator_data;
    struct request *rq = NULL;

    /* Escolhe o melhor request da estrutura interna de cd para despachar conforme C-LOOK*/
    /* Retorna nulo se não houver requisições */

    return rq;
}

static void clook_finish_request(struct request *rq)
{
    /* Essa função não faz nada */
    return;
}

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
    return elv_register(&clook);
}

static void __exit clook_exit(void)
{
    elv_unregister(&clook);
}

module_init(clook_init);
module_exit(clook_exit);

MODULE_AUTHOR("TODO");
MODULE_DESCRIPTION("C-LOOK (Circular LOOK) I/O scheduler");
MODULE_LICENSE("GPL");
