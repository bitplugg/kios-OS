/*
 * service.c — загрузка сервисов из /etc/init.d и разбор их метаданных.
 *
 * Поддерживаемые ключи заголовка (строки «# ключ: значение» в начале файла):
 *
 *   # title: Network        — человекочитаемое имя
 *   # keyword: net daemons   — метки (через пробел)
 *   # need: modules         — жёсткие зависимости (пары слов)
 *   # provide: net          — предоставляемые метки
 *   # after: mount-proc      — мягкий порядок «запускать после»
 *   # before: dhcp          — мягкий порядок «запускать до»
 *   # critical: yes          — падение сервиса прерывает загрузку
 *   # retry: 2               — число повторов после неудачи (по умолчанию 1)
 *   # fallback: /sbin/mount -a — команда (через sh -c) при окончательном падении
 *
 * Заголовком считается начало файла до первой непустой строки,
 * не начинающейся с '#'.
 */

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <strings.h>

#include "log.h"
#include "service.h"

service_t *g_services = NULL;
size_t     g_nservices = 0;
static size_t g_cap = 0;

/* ------------------------------------------------------------------ */
/*                     динамический список строк                      */
/* ------------------------------------------------------------------ */

int strlist_has(const strlist_t *l, const char *s)
{
    size_t i;

    if (!l || !s)
        return 0;
    for (i = 0; i < l->n; i++)
        if (strcmp(l->v[i], s) == 0)
            return 1;
    return 0;
}

void strlist_add(strlist_t *l, const char *s)
{
    char *copy;

    if (!l || !s || !*s)
        return;
    if (strlist_has(l, s))          /* дубликаты не нужны */
        return;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 4;
        char **nv = realloc(l->v, nc * sizeof(*nv));
        if (!nv) {
            klog_error("не хватило памяти под строку \"%s\"", s);
            return;
        }
        l->v = nv;
        l->cap = nc;
    }
    copy = strdup(s);
    if (!copy) {
        klog_error("не хватило памяти под строку \"%s\"", s);
        return;
    }
    l->v[l->n++] = copy;
}

void strlist_free(strlist_t *l)
{
    size_t i;

    if (!l)
        return;
    for (i = 0; i < l->n; i++)
        free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

/* ------------------------------------------------------------------ */
/*                          разбор заголовка                           */
/* ------------------------------------------------------------------ */

/* Обрезать пробелы/табуляцию в начале и конце строки (in place). */
static char *trim(char *s)
{
    char *e;

    while (*s == ' ' || *s == '\t')
        s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
        *--e = '\0';
    return s;
}

/* Разбить значение на слова и добавить их в список. */
static void add_tokens(strlist_t *l, char *val)
{
    char *tok = NULL;
    char *save = NULL;

    for (tok = strtok_r(val, " \t", &save); tok;
         tok = strtok_r(NULL, " \t", &save))
        strlist_add(l, tok);
}

/*
 * Разобрать одну строку заголовка. line — мутируемая копия без '\n'.
 * Начинается с '#'; строки вида «#!...» и «## ...» — просто комментарии.
 */
static void parse_header_line(service_t *s, char *line)
{
    char *p = line;
    char *key, *val, *e;

    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '#')                  /* не заголовок — игнорируем */
        return;
    p++;
    if (*p == '#' || *p == '!')     /* shebang или «##» — не метаданные */
        return;

    while (*p == ' ' || *p == '\t')
        p++;

    /* ищем двоеточие: «ключ: значение» */
    key = p;
    while (*p && *p != ':')
        p++;
    if (*p != ':')                  /* обычный комментарий */
        return;
    *p++ = '\0';
    e = key + strlen(key);
    while (e > key && (e[-1] == ' ' || e[-1] == '\t'))
        *--e = '\0';
    val = trim(p);

    if (strcmp(key, "title") == 0) {
        if (*val) {
            free(s->title);
            s->title = strdup(val);
        }
    } else if (strcmp(key, "keyword") == 0 || strcmp(key, "keywords") == 0) {
        add_tokens(&s->keywords, val);
    } else if (strcmp(key, "need") == 0 || strcmp(key, "requires") == 0) {
        add_tokens(&s->needs, val);
    } else if (strcmp(key, "provide") == 0 || strcmp(key, "provides") == 0) {
        add_tokens(&s->provides, val);
    } else if (strcmp(key, "after") == 0) {
        add_tokens(&s->after, val);
    } else if (strcmp(key, "before") == 0) {
        add_tokens(&s->before, val);
    } else if (strcmp(key, "critical") == 0) {
        /* «# critical:» без значения или yes/1/true — сервис критический */
        s->critical = (!*val || strcasecmp(val, "yes") == 0 ||
                       strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0);
    } else if (strcmp(key, "retry") == 0) {
        int n = atoi(val);
        s->retry = (n < 0) ? 0 : n;
    } else if (strcmp(key, "fallback") == 0) {
        if (*val) {
            free(s->fallback);
            s->fallback = strdup(val);
        }
    } else {
        klog_debug("%s: неизвестный ключ заголовка \"%s\"", s->name, key);
    }
}

/* Прочитать заголовок файла сервиса. 0 — ок, -1 — ошибка. */
static int service_parse(service_t *s)
{
    FILE *f = fopen(s->path, "r");
    char line[1024];

    if (!f) {
        klog_warn("%s: не удалось открыть %s: %s",
                  s->name, s->path, strerror(errno));
        return -1;
    }

    while (fgets(line, sizeof line, f) != NULL) {
        size_t len = strlen(line);

        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0)
            break;                  /* пустая строка — конец заголовка */
        if (line[0] == '#') {
            parse_header_line(s, line);
            continue;
        }
        break;                      /* конец заголовка */
    }

    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/*                            реестр                                   */
/* ------------------------------------------------------------------ */

static service_t *services_new(void)
{
    if (g_nservices == g_cap) {
        size_t nc = g_cap ? g_cap * 2 : 16;
        service_t *nv = realloc(g_services, nc * sizeof(*nv));
        if (!nv) {
            klog_error("не хватило памяти под сервис");
            return NULL;
        }
        g_services = nv;
        g_cap = nc;
    }
    memset(&g_services[g_nservices], 0, sizeof(service_t));
    return &g_services[g_nservices];
}

static void services_remove_last(void)
{
    service_t *s;

    if (g_nservices == 0)
        return;
    s = &g_services[g_nservices - 1];
    free(s->name);
    free(s->path);
    free(s->title);
    free(s->fallback);
    strlist_free(&s->keywords);
    strlist_free(&s->needs);
    strlist_free(&s->provides);
    strlist_free(&s->after);
    strlist_free(&s->before);
    g_nservices--;
}

static int cmp_by_name(const void *a, const void *b)
{
    const service_t *x = a;
    const service_t *y = b;

    return strcmp(x->name, y->name);
}

void services_sort(void)
{
    size_t i;

    if (g_nservices > 1)
        qsort(g_services, g_nservices, sizeof(*g_services), cmp_by_name);
    for (i = 0; i < g_nservices; i++)   /* id = позиция в отсортированном массиве */
        g_services[i].id = (int)i;
}

int services_load(const char *dir)
{
    DIR *d;
    struct dirent *de;
    size_t loaded = 0;

    d = opendir(dir);
    if (!d) {
        klog_warn("каталог сервисов %s недоступен: %s", dir, strerror(errno));
        return -1;
    }

    while ((de = readdir(d)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        service_t *s;
        int n;

        if (de->d_name[0] == '.')     /* «.», «..» и скрытые файлы пропускаем */
            continue;

        n = snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof path) {
            klog_warn("слишком длинный путь к сервису, пропущен: %s", de->d_name);
            continue;
        }
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;                 /* каталоги/битые ссылки не трогаем */

        s = services_new();
        if (!s)
            break;
        g_nservices++;                /* слот занят; при ошибке откатываем */
        s->name = strdup(de->d_name);
        s->path = strdup(path);
        s->title = NULL;
        s->retry = 1;                 /* по умолчанию один повтор */
        s->state = SVC_STOPPED;
        if (!s->name || !s->path) {
            klog_error("не хватило памяти под сервис %s", de->d_name);
            services_remove_last();
            continue;
        }
        if (service_parse(s) != 0) {
            services_remove_last();   /* нечитаемый файл — пропускаем */
            continue;
        }
        if (!s->title)               /* без title используем имя файла */
            s->title = strdup(de->d_name);
        loaded++;
    }

    closedir(d);
    services_sort();
    klog_debug("загружено сервисов из %s: %zu", dir, loaded);
    return 0;
}

service_t *services_find(const char *name)
{
    size_t i;

    if (!name)
        return NULL;
    for (i = 0; i < g_nservices; i++)
        if (strcmp(g_services[i].name, name) == 0)
            return &g_services[i];
    return NULL;
}

int services_resolve(const char *name)
{
    size_t i;

    if (!name || !*name)
        return -1;

    /* 1) точное имя сервиса */
    for (i = 0; i < g_nservices; i++)
        if (strcmp(g_services[i].name, name) == 0)
            return (int)i;

    /* 2) метка, предоставляемая через # provide: */
    for (i = 0; i < g_nservices; i++)
        if (strlist_has(&g_services[i].provides, name)) {
            klog_debug("метка \"%s\" разрешена в сервис \"%s\"",
                       name, g_services[i].name);
            return (int)i;
        }

    return -1;
}

int services_select_dir(const char *runlevel_dir)
{
    DIR *d;
    struct dirent *de;
    int n = 0;

    d = opendir(runlevel_dir);
    if (!d)
        return -1;                   /* отсутствие runlevel'а — не ошибка */

    while ((de = readdir(d)) != NULL) {
        service_t *s;

        if (de->d_name[0] == '.')
            continue;
        s = services_find(de->d_name);
        if (!s) {
            klog_warn("%s/%s: неизвестный сервис (нет в %s)",
                      runlevel_dir, de->d_name, KIDINIT_INITD_DIR);
            continue;
        }
        if (!s->selected) {
            s->selected = 1;
            n++;
        }
    }
    closedir(d);
    return n;
}

void services_select_needs(void)
{
    int changed = 1;
    int first = 1;
    int guard = 0;

    /* фиксированная точка: тянем по need транзитивно, пока список растёт */
    while (changed && guard++ < 64) {
        size_t i;

        changed = 0;
        for (i = 0; i < g_nservices; i++) {
            size_t k;

            if (!g_services[i].selected)
                continue;
            for (k = 0; k < g_services[i].needs.n; k++) {
                const char *dep = g_services[i].needs.v[k];
                int t = services_resolve(dep);

                if (t >= 0) {
                    if (!g_services[t].selected) {
                        g_services[t].selected = 1;
                        changed = 1;
                        klog_info("втянут по need: %s (нужен %s)",
                                  g_services[t].name, dep);
                    }
                } else if (first) {
                    /* предупреждаем только на первом проходе, чтобы не плодить дубли */
                    klog_warn("%s: зависимость \"%s\" не найдена",
                              g_services[i].name, dep);
                }
            }
        }
        first = 0;
    }
    if (guard >= 64)
        klog_error("замыкание need не сошлось (слишком много итераций)");
}

const char *svc_state_name(svc_state_t st)
{
    switch (st) {
    case SVC_UNUSED:    return "unused";
    case SVC_STOPPED:   return "stopped";
    case SVC_RUNNING:   return "running";
    case SVC_STARTED:   return "started";
    case SVC_FAILED:    return "failed";
    case SVC_SKIPPED:   return "skipped";
    case SVC_STOPPED_OK:return "stopped";
    }
    return "?";
}

void services_free(void)
{
    while (g_nservices > 0)
        services_remove_last();
    free(g_services);
    g_services = NULL;
    g_cap = 0;
}
