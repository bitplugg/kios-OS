/*
 * runner.c — параллельный запуск/остановка сервисов по графу зависимостей.
 *
 * Идея: «семафор-счётчик» (максимум runner_max_jobs() одновременных
 * процессов) + очередь готовых узлов графа.
 *
 *   1) считаем входные степени затронутых узлов и кладём в очередь
 *      узлы со степенью 0 (готовы к запуску прямо сейчас);
 *   2) пока есть свободные «слоты» семафора — fork+exec стартовых
 *      скриптов (они идут параллельно);
 *   3) блокируемся в waitpid(-1): как только любой скрипт завершился —
 *      у его прямых преемников уменьшается входная степень, и те,
 *      что достигли нуля, тут же попадают в очередь;
 *   4) падение: повтор (retry) → фолбэк-команда → пометить FAILED и
 *      «отравить» всех, кто зависел от сервиса жёстко (need) — они
 *      будут пропущены; падение critical-сервиса прерывает загрузку.
 *
 * Лишние дочерние процессы (демоны, отвязавшиеся от своих стартовых
 * скриптов и перепривязанные к PID 1) перехватываются здесь же —
 * в лог пишется отладочное сообщение, статус игнорируется.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "depgraph.h"
#include "log.h"
#include "runner.h"
#include "service.h"
#include "shprog.h"

/* исходы завершения узла при распространении по графу */
#define FIN_OK    1  /* успешно (или пропущен) — преемники разблокируются */
#define FIN_FAIL  2  /* окончательная неудача — степень тоже потребляется */

struct runctx {
    depgraph_t        *g;
    service_t         *svcs;
    size_t             n;
    int                stop_order;
    int               *indeg;    /* текущая входная степень */
    int               *queue;    /* очередь готовых узлов */
    int                qh, qt, qcap;
    int               *tainted;  /* отравлен упавшей жёсткой зависимостью */
    int                running;  /* сейчас живых дочерних процессов */
    int                jobs;      /* предел семафора */
    int                failed;   /* окончательных падений */
    int                started;  /* успешных запусков/остановок */
    int                skipped;  /* пропущено */
    int                critical;  /* упал критический сервис */
    int                cancelled; /* запрошено завершение */
};

/* ------------------------------------------------------------------ */
/*                 семафор-счётчик: лимит параллельности               */
/* ------------------------------------------------------------------ */

int runner_max_jobs(void)
{
    static int cached = 0;
    const char *env;
    long n;

    if (cached > 0)
        return cached;

    /* явное управление: KIDINIT_JOBS=N (полезно и в тестах) */
    env = getenv("KIDINIT_JOBS");
    if (env && *env) {
        long v = strtol(env, NULL, 10);

        if (v >= 1 && v <= 256) {
            cached = (int)v;
            return cached;
        }
        klog_warn("KIDINIT_JOBS=\"%s\" вне диапазона 1..256, беру nproc", env);
    }

    n = sysconf(_SC_NPROCESSORS_ONLN);   /* сколько CPU — столько и слотов */
    if (n < 1)
        n = 1;
    if (n > 64)
        n = 64;
    cached = (int)n;
    klog_debug("лимит параллельного запуска: %d процесс(ов)", cached);
    return cached;
}

/* ------------------------------------------------------------------ */
/*                             утилиты                                 */
/* ------------------------------------------------------------------ */

/* узел «затронут» текущей операцией? */
static int affected(const struct runctx *c, int i)
{
    const service_t *s = &c->svcs[i];

    if (!s->selected)
        return 0;
    if (c->stop_order)
        return s->state == SVC_STARTED;      /* останавливаем только запущенное */
    return s->state == SVC_STOPPED;          /* запускаем только незапущенное */
}

/* положить узел в очередь готовых (с ростом буфера) */
static void push_ready(struct runctx *c, int i)
{
    if (c->qt == c->qcap) {
        int nc = c->qcap ? c->qcap * 2 : 16;
        int *nv = realloc(c->queue, (size_t)nc * sizeof(*nv));

        if (!nv) {
            klog_error("не хватило памяти под очередь готовых сервисов");
            return;
        }
        c->queue = nv;
        c->qcap = nc;
    }
    c->queue[c->qt++] = i;
}

/* завершение узла: потребляем рёбра и разблокируем преемников */
static void ctx_finish(struct runctx *c, int i, int outcome)
{
    const int *nbrs;
    int d, j;

    if (c->stop_order) {
        /* в стоп-порядке «дальние» — это прямые предшественники (pred) */
        nbrs = depgraph_pred_nbrs(c->g, i);
        d = depgraph_pred_deg(c->g, i);
    } else {
        nbrs = depgraph_succ_nbrs(c->g, i);
        d = depgraph_succ_deg(c->g, i);
    }

    /* падение «отравливает» всех, кто жёстко зависел от этого узла */
    if (outcome == FIN_FAIL && !c->stop_order) {
        for (j = 0; j < d; j++)
            if (depgraph_succ_hard(c->g, i, j))
                c->tainted[nbrs[j]] = 1;
    }

    for (j = 0; j < d; j++) {
        int v = nbrs[j];

        if (!affected(c, v))      /* уже завершён/выключен — степень не трогаем */
            continue;
        if (--c->indeg[v] != 0)
            continue;
        if (c->tainted[v]) {
            /* жёсткая зависимость упала: сервис не запускаем */
            if (c->svcs[v].state == SVC_STOPPED) {
                c->svcs[v].state = SVC_SKIPPED;
                c->skipped++;
                klog_warn("%s: пропущен (упала зависимость)", c->svcs[v].name);
            }
            ctx_finish(c, v, FIN_OK);   /* степень 0 — оповещаем дальше */
        } else {
            push_ready(c, v);
        }
    }
}

/* ------------------------------------------------------------------ */
/*                        запуск дочернего процесса                    */
/* ------------------------------------------------------------------ */

static pid_t spawn_service(const service_t *s, const char *action)
{
    pid_t pid = fork();

    if (pid < 0) {
        klog_error("%s: fork(): %s", s->name, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        /* дочерний процесс: сюда попадают перепривязанные демоны,
         * поэтому работаем аккуратно и завершаемся кодом 127 при ошибке */
        (void)chdir("/");
        /* 1) прямой запуск скрипта: shebang «#!/sbin/kidinit-run»
         *    даст argv = [kidinit-run, скрипт, действие] */
        execl(s->path, s->path, action, (char *)NULL);
        /* 2) фолбэк: интерпретатор отсутствует / нет права на исполнение —
         *    та же шелл-программа, что выполняет kidinit-run */
        execl("/bin/sh", "sh", "-c", KIDINIT_RUN_SH, "kidinit-run",
              s->path, action, (char *)NULL);
        klog_error("%s: не удалось выполнить %s (%s)",
                   s->name, s->path, strerror(errno));
        _exit(127);
    }
    return pid;
}

/* выполнить фолбэк-команду упавшего сервиса (# fallback: ...) */
static void run_fallback(service_t *s)
{
    pid_t pid;
    int st;

    if (!s->fallback || !*s->fallback)
        return;

    klog_warn("%s: фолбэк-команда: %s", s->name, s->fallback);
    pid = fork();
    if (pid < 0)
        return;
    if (pid == 0) {
        (void)chdir("/");
        execl("/bin/sh", "sh", "-c", s->fallback, (char *)NULL);
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
}

/* ------------------------------------------------------------------ */
/*                           главный цикл                              */
/* ------------------------------------------------------------------ */

/* найти сервис по pid (среди ожидающих завершения); -1 если нет */
static int find_by_pid(const struct runctx *c, pid_t pid)
{
    size_t i;

    if (pid <= 0)
        return -1;
    for (i = 0; i < c->n; i++)
        if (c->svcs[i].pid == pid)
            return (int)i;
    return -1;
}

/* прерывание: завершить все уже запущенные стартовые скрипты */
static void cancel_running(struct runctx *c)
{
    size_t i;

    for (i = 0; i < c->n; i++) {
        if (c->svcs[i].state != SVC_RUNNING || c->svcs[i].pid <= 0)
            continue;
        klog_warn("%s: прерван сигналом завершения", c->svcs[i].name);
        /* сначала вежливо, затем гарантированно — иначе можно зависнуть */
        kill(c->svcs[i].pid, SIGTERM);
        kill(c->svcs[i].pid, SIGKILL);
        /* сервис «почти запущен» — на остановке попробуем прибраться */
        c->svcs[i].state = SVC_STARTED;
    }
    while (c->running > 0) {
        pid_t pid = waitpid(-1, NULL, 0);
        int idx;

        if (pid < 0)
            break;
        idx = find_by_pid(c, pid);
        if (idx >= 0) {
            c->svcs[idx].pid = 0;
            c->running--;
        }
    }
}

run_result_t runner_run(depgraph_t *g, service_t *svcs, size_t n,
                        const char *action, int stop_order)
{
    struct runctx c;
    struct timespec *t0 = NULL;
    size_t i;
    run_result_t result = RUN_OK;

    if (!g || !svcs || !action || n == 0)
        return RUN_OK;

    memset(&c, 0, sizeof c);
    c.g = g;
    c.svcs = svcs;
    c.n = n;
    c.stop_order = stop_order;
    c.jobs = runner_max_jobs();

    c.indeg = calloc(n, sizeof(int));
    c.tainted = calloc(n, sizeof(int));
    t0 = calloc(n, sizeof(*t0));
    if (!c.indeg || !c.tainted || !t0) {
        klog_error("не хватило памяти под runner");
        result = RUN_FAILED;
        goto out;
    }

    /* --- начальные входные степени и очередь готовых --- */
    for (i = 0; i < n; i++) {
        const int *nbrs;
        int d, j;

        if (!affected(&c, (int)i))
            continue;
        if (stop_order) {
            /* стоп-порядок: вес = число прямых преемников */
            nbrs = depgraph_succ_nbrs(g, (int)i);
            d = depgraph_succ_deg(g, (int)i);
        } else {
            /* старт-порядок: вес = число предшественников */
            nbrs = depgraph_pred_nbrs(g, (int)i);
            d = depgraph_pred_deg(g, (int)i);
        }
        for (j = 0; j < d; j++)
            if (affected(&c, nbrs[j]))
                c.indeg[i]++;
        if (c.indeg[i] == 0)
            push_ready(&c, (int)i);
    }

    klog_info("%s сервисов (%s), параллельность=%d",
              stop_order ? "остановка" : "запуск",
              action, c.jobs);

    /* --- событийный цикл --- */
    for (;;) {
        /* 1) выдаём работу, пока есть свободные слоты семафора */
        while (c.running < c.jobs && c.qh < c.qt) {
            int idx = c.queue[c.qh++];
            service_t *s = &svcs[idx];
            pid_t pid;

            if (s->state == SVC_SKIPPED) {
                /* уже пропущен ранее — лишь пропустить дальше по графу */
                ctx_finish(&c, idx, FIN_OK);
                continue;
            }
            if (!affected(&c, idx))
                continue;                     /* состояние изменилось */

            /* критический сбой: новые сервисы не запускаем,
             * остаток очереди помечаем пропущенным */
            if (c.critical && !stop_order) {
                if (s->state == SVC_STOPPED) {
                    s->state = SVC_SKIPPED;
                    c.skipped++;
                }
                ctx_finish(&c, idx, FIN_OK);
                continue;
            }

            clock_gettime(CLOCK_MONOTONIC, &t0[idx]);
            klog_info("%s: %s (%s), действие=%s",
                      stop_order ? "остановка" : "запуск",
                      s->name, s->title ? s->title : s->name, action);

            pid = spawn_service(s, action);
            if (pid < 0) {                    /* fork() не удался */
                if (stop_order) {
                    klog_warn("%s: не удалось запустить остановку (%s)",
                              s->name, strerror(errno));
                    s->state = SVC_STOPPED_OK;
                    ctx_finish(&c, idx, FIN_OK);
                } else {
                    s->attempts++;
                    if (s->attempts <= s->retry) {
                        klog_warn("%s: повтор попытки %d/%d",
                                  s->name, s->attempts, s->retry + 1);
                        push_ready(&c, idx);
                    } else {
                        s->state = SVC_FAILED;
                        c.failed++;
                        klog_error("%s: не удалось запустить (%s)",
                                   s->name, strerror(errno));
                        if (s->critical)
                            c.critical = 1;
                        ctx_finish(&c, idx, FIN_FAIL);
                    }
                }
                continue;
            }
            s->state = SVC_RUNNING;
            s->pid = pid;
            c.running++;
        }

        /* 2) после выдачи работы либо очередь пуста, либо заняты все слоты;
         *    если ждать нечего — значит, всё обработано */
        if (c.running == 0)
            break;

        /* 3) блокируемся до завершения любого дочернего процесса */
        {
            int st;
            pid_t pid = waitpid(-1, &st, 0);
            int idx;
            service_t *s;
            long ms;
            struct timespec now;
            int ok;

            if (pid < 0) {
                if (errno == EINTR) {
                    if (kidinit_cancel_requested && !stop_order) {
                        c.cancelled = 1;
                        c.critical = 1;   /* новые сервисы больше не запускаем */
                        cancel_running(&c);
                        continue;
                    }
                    continue;                 /* посторонний сигнал — ждём дальше */
                }
                if (errno == ECHILD) {
                    klog_warn("нет дочерних процессов — выходим");
                    break;
                }
                klog_error("waitpid(): %s", strerror(errno));
                break;
            }

            idx = find_by_pid(&c, pid);
            if (idx < 0) {
                /* осиротевший демон (перепривязан к init) — просто гасим */
                klog_debug("перехвачен осиротевший процесс %d", (int)pid);
                continue;
            }

            c.running--;
            s = &svcs[idx];
            s->pid = 0;
            clock_gettime(CLOCK_MONOTONIC, &now);
            ms = (long)((now.tv_sec - t0[idx].tv_sec) * 1000 +
                        (now.tv_nsec - t0[idx].tv_nsec) / 1000000);
            s->elapsed_ms = ms;

            ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;

            if (ok) {
                c.started++;
                s->state = stop_order ? SVC_STOPPED_OK : SVC_STARTED;
                klog_info("%s: %s за %ld мс", s->name,
                          stop_order ? "остановлен" : "запущен", ms);
                ctx_finish(&c, idx, FIN_OK);
                continue;
            }

            /* --- неудача --- */
            if (stop_order) {
                /* остановка не удалась: сообщаем, но не валим весь граф */
                c.failed++;
                s->state = SVC_FAILED;
                if (WIFEXITED(st))
                    klog_warn("%s: остановка не удалась (код %d), продолжаю",
                              s->name, WEXITSTATUS(st));
                else if (WIFSIGNALED(st))
                    klog_warn("%s: остановка убита сигналом %d, продолжаю",
                              s->name, WTERMSIG(st));
                ctx_finish(&c, idx, FIN_OK);
                continue;
            }

            s->attempts++;
            if (WIFEXITED(st))
                klog_error("%s: start завершился с кодом %d (попытка %d/%d)",
                           s->name, WEXITSTATUS(st), s->attempts, s->retry + 1);
            else if (WIFSIGNALED(st))
                klog_error("%s: start убит сигналом %d (попытка %d/%d)",
                           s->name, WTERMSIG(st), s->attempts, s->retry + 1);

            if (s->attempts <= s->retry) {
                /* фолбэк №1: повторная попытка */
                s->state = SVC_STOPPED;
                klog_warn("%s: повтор через очередь, попытка %d/%d",
                          s->name, s->attempts + 1, s->retry + 1);
                push_ready(&c, idx);
                continue;
            }

            /* фолбэк №2: команда из # fallback: */
            run_fallback(s);

            s->state = SVC_FAILED;
            c.failed++;
            klog_error("%s: окончательно упал", s->name);
            if (s->critical) {
                c.critical = 1;
                klog_error("%s: критический сервис — загрузка прерывается",
                           s->name);
            }
            ctx_finish(&c, idx, FIN_FAIL);
        }
    }

out:
    if (c.cancelled) {
        klog_warn("параллельный запуск прерван (%d остановлено, %d упало)",
                  c.started, c.failed);
        result = RUN_CANCELLED;
    } else if (c.failed > 0) {
        klog_warn("итог: удачно=%d, упало=%d, пропущено=%d",
                  c.started, c.failed, c.skipped);
        result = RUN_FAILED;
    } else {
        klog_info("итог: удачно=%d, пропущено=%d", c.started, c.skipped);
        result = RUN_OK;
    }

    free(c.indeg);
    free(c.queue);
    free(c.tainted);
    free(t0);
    return result;
}
