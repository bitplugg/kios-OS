/*
 * depgraph.c — построение графа зависимостей и топологическая сортировка.
 *
 * Рёбра собираются в массив, сортируются, дедуплицируются (если одна связь
 * указана и в need, и в after — ребро остаётся жёстким), после чего
 * преобразуются в CSR-представление (succ и pred).
 *
 * Сортировка — классический алгоритм Кана: из графа на каждом шаге
 * «убираются» узлы с нулевой входной степенью, пока не останется узлов.
 * Оставшиеся узлы образуют цикл (ошибка конфигурации) — о нём сообщаем,
 * но порядок всё равно дополняем, чтобы не зависнуть.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "depgraph.h"
#include "log.h"
#include "service.h"

/* промежуточное ребро (from → to) */
typedef struct {
    int from, to;
    unsigned char hard;
} edge_t;

static int cmp_edge(const void *a, const void *b)
{
    const edge_t *x = a;
    const edge_t *y = b;

    if (x->from != y->from)
        return x->from - y->from;
    if (x->to != y->to)
        return x->to - y->to;
    return 0;
}

/* добавить ребро в динамический массив */
static int edges_add(edge_t **arr, size_t *n, size_t *cap,
                     int from, int to, int hard)
{
    if (from == to)                  /* петля бессмысленна */
        return 0;
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 32;
        edge_t *nv = realloc(*arr, nc * sizeof(*nv));
        if (!nv)
            return -1;
        *arr = nv;
        *cap = nc;
    }
    (*arr)[*n].from = from;
    (*arr)[*n].to = to;
    (*arr)[*n].hard = (unsigned char)(hard ? 1 : 0);
    (*n)++;
    return 0;
}

int depgraph_build(depgraph_t *g, service_t *svcs, size_t n)
{
    edge_t *edges = NULL;
    size_t ne = 0, cap = 0, i;
    size_t m = 0;                     /* число рёбер после дедупликации */
    int *deg = NULL;

    if (!g || !svcs)
        return -1;
    memset(g, 0, sizeof(*g));
    g->n = (int)n;

    /* --- собираем рёбра --- */
    for (i = 0; i < n; i++) {
        service_t *s = &svcs[i];
        size_t j;

        /* need: зависимость должна стартовать раньше сервиса */
        for (j = 0; j < s->needs.n; j++) {
            int t = services_resolve(s->needs.v[j]);
            if (t >= 0)
                (void)edges_add(&edges, &ne, &cap, t, (int)i, 1);
        }
        /* after: то же направление, но мягкое */
        for (j = 0; j < s->after.n; j++) {
            int t = services_resolve(s->after.v[j]);
            if (t >= 0)
                (void)edges_add(&edges, &ne, &cap, t, (int)i, 0);
        }
        /* before: сервис стартует раньше указанного */
        for (j = 0; j < s->before.n; j++) {
            int t = services_resolve(s->before.v[j]);
            if (t >= 0)
                (void)edges_add(&edges, &ne, &cap, (int)i, t, 0);
        }
    }

    /* --- сортировка и дедупликация --- */
    if (ne > 1)
        qsort(edges, ne, sizeof(*edges), cmp_edge);

    g->succ_off = calloc(n + 1, sizeof(int));
    g->pred_off = calloc(n + 1, sizeof(int));
    g->indeg = calloc(n, sizeof(int));
    g->outdeg = calloc(n, sizeof(int));
    deg = calloc(n, sizeof(int));
    if (!g->succ_off || !g->pred_off || !g->indeg || !g->outdeg || !deg)
        goto oom;

    /* временные массивы рёбер (уже отсортированы и без дублей) */
    {
        edge_t *uniq = NULL;
        size_t ui = 0;
        int *cur = NULL;

        if (ne > 0) {
            uniq = malloc(ne * sizeof(*uniq));
            if (!uniq)
                goto oom;
            for (i = 0; i < ne; i++) {
                if (ui > 0 && uniq[ui - 1].from == edges[i].from &&
                    uniq[ui - 1].to == edges[i].to) {
                    uniq[ui - 1].hard =
                        (unsigned char)(uniq[ui - 1].hard | edges[i].hard);
                    continue;
                }
                uniq[ui++] = edges[i];
            }
        }
        m = ui;

        g->succ = malloc((m ? m : 1) * sizeof(int));
        g->pred = malloc((m ? m : 1) * sizeof(int));
        g->succ_hard = malloc((m ? m : 1) * sizeof(unsigned char));
        cur = calloc(n, sizeof(int));
        if (!g->succ || !g->pred || !g->succ_hard || !cur) {
            free(uniq);
            free(cur);
            goto oom;
        }

        /* --- CSR для succ: подсчёт, смещения, заполнение --- */
        for (i = 0; i < m; i++)
            deg[uniq[i].from]++;
        for (i = 0; i < n; i++) {
            g->succ_off[i + 1] = g->succ_off[i] + deg[i];
            cur[i] = g->succ_off[i];
        }
        for (i = 0; i < m; i++) {
            int f = uniq[i].from;
            int p = cur[f]++;

            g->succ[p] = uniq[i].to;
            g->succ_hard[p] = uniq[i].hard;
        }

        /* --- CSR для pred: сортируем по «to» --- */
        for (i = 0; i < n; i++)
            deg[i] = 0;
        for (i = 0; i < m; i++)
            deg[uniq[i].to]++;
        for (i = 0; i < n; i++) {
            g->pred_off[i + 1] = g->pred_off[i] + deg[i];
            cur[i] = g->pred_off[i];
        }
        for (i = 0; i < m; i++) {
            int t = uniq[i].to;
            int p = cur[t]++;

            g->pred[p] = uniq[i].from;
        }

        g->m = (int)m;
        free(cur);
        free(uniq);
    }

    /* входные/исходные степени */
    for (i = 0; i < n; i++) {
        g->outdeg[i] = g->succ_off[i + 1] - g->succ_off[i];
        g->indeg[i] = g->pred_off[i + 1] - g->pred_off[i];
    }

    free(edges);
    free(deg);
    klog_debug("граф зависимостей: узлов=%d рёбер=%d", g->n, g->m);
    return 0;

oom:
    klog_error("не хватило памяти под граф зависимостей");
    free(edges);
    free(deg);
    depgraph_free(g);
    return -1;
}

int depgraph_sort(const depgraph_t *g, const service_t *svcs,
                  int direction, int *order_out)
{
    int *indeg = NULL;
    int *queue = NULL;
    int qh = 0, qt = 0;
    int placed = 0;
    int total = 0;
    int i;

    if (!g || !svcs || !order_out)
        return -1;

    indeg = calloc((size_t)g->n, sizeof(int));
    queue = malloc((size_t)g->n * sizeof(int));
    if (!indeg || !queue) {
        klog_error("не хватило памяти под сортировку графа");
        free(indeg);
        free(queue);
        return -1;
    }

    for (i = 0; i < g->n; i++)
        if (svcs[i].selected) {
            total++;
            /* в стоп-порядке начальный «вес» — число прямых преемников */
            if (direction == DG_REVERSE) {
                int j, d = depgraph_succ_deg(g, i);

                for (j = 0; j < d; j++) {
                    int nb = depgraph_succ_nbrs(g, i)[j];

                    if (svcs[nb].selected)
                        indeg[i]++;
                }
            } else {
                int j, d = depgraph_pred_deg(g, i);

                for (j = 0; j < d; j++) {
                    int nb = depgraph_pred_nbrs(g, i)[j];

                    if (svcs[nb].selected)
                        indeg[i]++;
                }
            }
            if (indeg[i] == 0)
                queue[qt++] = i;
        }

    while (qh < qt) {
        int u = queue[qh++];
        const int *nbrs = (direction == DG_REVERSE)
                              ? depgraph_pred_nbrs(g, u)
                              : depgraph_succ_nbrs(g, u);
        int d = (direction == DG_REVERSE)
                    ? depgraph_pred_deg(g, u)
                    : depgraph_succ_deg(g, u);
        int j;

        order_out[placed++] = u;
        for (j = 0; j < d; j++) {
            int v = nbrs[j];

            if (!svcs[v].selected)
                continue;
            if (--indeg[v] == 0)
                queue[qt++] = v;
        }
    }

    if (placed != total) {
        /* цикл в зависимостях — сообщаем и дописываем остаток */
        klog_error("цикл в графе зависимостей: отсортировано %d из %d",
                   placed, total);
        for (i = 0; i < g->n && placed < total; i++) {
            int seen = 0;
            int j;

            if (!svcs[i].selected)
                continue;
            for (j = 0; j < placed; j++)
                if (order_out[j] == i) {
                    seen = 1;
                    break;
                }
            if (!seen) {
                klog_error("  ...узел графа: %s", svcs[i].name);
                order_out[placed++] = i;
            }
        }
        free(indeg);
        free(queue);
        return -1;
    }

    free(indeg);
    free(queue);
    return placed;
}

void depgraph_free(depgraph_t *g)
{
    if (!g)
        return;
    free(g->succ_off);
    free(g->pred_off);
    free(g->succ);
    free(g->succ_hard);
    free(g->pred);
    free(g->indeg);
    free(g->outdeg);
    memset(g, 0, sizeof(*g));
}
