/*
 * depgraph.h — граф зависимостей сервисов.
 *
 * Рёбра строятся из метаданных:
 *   # need: X   → ребро X → сервис (X запускается раньше), жёсткое (hard):
 *                 при падении X сервис будет пропущен;
 *   # after: X  → то же ребро, но мягкое;
 *   # before: X → ребро сервис → X (сервис раньше X), мягкое;
 *   # provide:  → используется при разрешении имён (services_resolve()).
 *
 * Хранение: CSR (compressed sparse row): для каждого узла —
 * массивы соседей и смещения. Граф хранит оба направления
 * (succ — прямое, pred — обратное), что нужно для остановки в обратном
 * порядке (алгоритм Кана на обращённом графе).
 */

#ifndef KIDINIT_DEPGRAPH_H
#define KIDINIT_DEPGRAPH_H

#include <stddef.h>
#include "service.h"

/* направление обхода */
#define DG_FORWARD  0  /* порядок старта   (succ) */
#define DG_REVERSE  1  /* порядок остановки (pred) */

typedef struct {
    int   n;                /* число узлов (== g_nservices) */
    int   m;                /* число рёбер после дедупликации */
    int  *succ_off;         /* n+1: смещения списка прямых преемников */
    int  *succ;             /* m:   прямые преемники */
    unsigned char *succ_hard;/* m:  1 = жёсткое ребро (need) */
    int  *pred_off;         /* n+1: смещения списка предшественников */
    int  *pred;             /* m:   предшественники */
    int  *indeg;            /* n:   входная степень (прямой граф) */
    int  *outdeg;           /* n:   исходная степень (прямой граф) */
} depgraph_t;

/*
 * Построить граф по реестру сервисов.
 * Возвращает 0 при успехе, -1 при ошибке памяти/аргументов.
 */
int depgraph_build(depgraph_t *g, service_t *svcs, size_t n);

/*
 * Топологическая сортировка алгоритмом Кана (только выбранные сервисы).
 *
 *   direction — DG_FORWARD (порядок старта) или DG_REVERSE (порядок
 *               остановки);
 *   order_out — буфер не меньше числа сервисов, сюда пишутся индексы
 *               g_services в порядке выполнения.
 *
 * Возвращает число записанных узлов; если граф цикличен — оставшиеся
 * узлы дописываются в произвольном порядке, в лог пишется ошибка,
 * функция возвращает -1 (order_out при этом заполнен полностью).
 */
int depgraph_sort(const depgraph_t *g, const service_t *svcs,
                  int direction, int *order_out);

/*
 * Доступ к соседям.
 *
 * Старт-порядок:  распространение «сервис завершился» идёт по succ
 *                 (то, что нужно запустить после него);
 *                 начальный счётчик готовности — число pred.
 * Стоп-порядок:   наоборот, распространение идёт по pred
 *                 (сервис, который стартовал раньше, останавливается позже),
 *                 а начальный счётчик — число succ (глубина в графе).
 */

/* Число предшественников узла i (для старт-порядка). */
static inline int depgraph_pred_deg(const depgraph_t *g, int i)
{
    return g->pred_off[i + 1] - g->pred_off[i];
}

/* Прямые преемники узла i (для старт-порядка). */
static inline int depgraph_succ_deg(const depgraph_t *g, int i)
{
    return g->succ_off[i + 1] - g->succ_off[i];
}

/* Указатель на массив предшественников узла i. */
static inline const int *depgraph_pred_nbrs(const depgraph_t *g, int i)
{
    return &g->pred[g->pred_off[i]];
}

/* Указатель на массив прямых преемников узла i. */
static inline const int *depgraph_succ_nbrs(const depgraph_t *g, int i)
{
    return &g->succ[g->succ_off[i]];
}

/* Жёсткое ли ребро i→succ[i][pos] (need, а не after/before). */
static inline int depgraph_succ_hard(const depgraph_t *g, int i, int pos)
{
    return (int)g->succ_hard[g->succ_off[i] + pos];
}

void depgraph_free(depgraph_t *g);

#endif /* KIDINIT_DEPGRAPH_H */
