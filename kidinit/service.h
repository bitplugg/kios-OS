/*
 * service.h — реестр сервисов kidinit.
 *
 * Сервис — это исполняемый скрипт в стиле openrc-run:
 *
 *     #!/sbin/kidinit-run
 *     # title: Network
 *     # keyword: net
 *     # need: modules
 *     # provide: net
 *
 *     start() { ... }
 *     stop()  { ... }
 *
 * Метаданные читаются из заголовка (строки «# ключ: значение»),
 * а сами действия — функции start()/stop(), вызываемые через kidinit-run.
 */

#ifndef KIDINIT_SERVICE_H
#define KIDINIT_SERVICE_H

#include <stddef.h>
#include <sys/types.h>

/* --- настраиваемые пути целевой системы (переопределяются через -D) --- */
#ifndef KIDINIT_INITD_DIR
#define KIDINIT_INITD_DIR    "/etc/init.d"
#endif
#ifndef KIDINIT_RUNLEVEL_DIR
#define KIDINIT_RUNLEVEL_DIR "/etc/runlevels"
#endif
#ifndef KIDINIT_CONF_DIR
#define KIDINIT_CONF_DIR     "/etc/conf.d"
#endif

/* состояния сервиса */
typedef enum {
    SVC_UNUSED = 0, /* не выбран ни в одном активном runlevel */
    SVC_STOPPED,    /* загружен, ещё не запускался */
    SVC_RUNNING,     /* start-скрипт выполняется прямо сейчас */
    SVC_STARTED,     /* успешно завершил start */
    SVC_FAILED,      /* start завершился неудачей (после всех повторов) */
    SVC_SKIPPED,     /* пропущен: упала его жёсткая зависимость */
    SVC_STOPPED_OK   /* успешно остановлен */
} svc_state_t;

/* динамический список строк */
typedef struct {
    char **v;
    size_t n, cap;
} strlist_t;

/* один сервис */
typedef struct {
    int         id;         /* индекс в g_services (после сортировки) */
    char       *name;       /* имя = имя файла в /etc/init.d */
    char       *path;       /* полный путь к скрипту */
    char       *title;      /* # title: ...   (человекочитаемое имя) */
    strlist_t   keywords;   /* # keyword: ... (метки для разрешения имён) */
    strlist_t   needs;      /* # need: ...    (жёсткая зависимость) */
    strlist_t   provides;   /* # provide: ... (предоставляемые метки) */
    strlist_t   after;      /* # after: ...   (мягкий порядок) */
    strlist_t   before;     /* # before: ...  (мягкий порядок) */
    int         critical;   /* # critical: yes — падение валит загрузку */
    int         retry;      /* # retry: N     — число повторов после неудачи */
    char       *fallback;   /* # fallback: cmd — шелл-команда при падении */
    int         selected;   /* входит в активный набор runlevel'ов? */
    svc_state_t state;      /* текущее состояние (см. svc_state_t) */
    int         attempts;   /* сколько раз start уже запускался */
    pid_t       pid;        /* pid дочернего процесса, пока RUNNING */
    long        elapsed_ms; /* длительность последней попытки, мс */
} service_t;

/* глобальный реестр */
extern service_t *g_services;
extern size_t     g_nservices;

/* --- работа со строковыми списками --- */
void strlist_add(strlist_t *l, const char *s);
int  strlist_has(const strlist_t *l, const char *s);
void strlist_free(strlist_t *l);

/* --- API реестра --- */

/* Загрузить все сервисы из каталога dir (рекурсивно — нет, только файлы). */
int services_load(const char *dir);

/* Найти сервис по имени; NULL, если не найден. */
service_t *services_find(const char *name);

/*
 * Разрешить имя или метку в индекс сервиса: сначала точное имя,
 * затем сервис, предоставляющий такую метку через provide.
 * -1, если никто не подходит.
 */
int services_resolve(const char *name);

/* Пометить выбранными все сервисы, на которые указывают симлинки в dir. */
int services_select_dir(const char *runlevel_dir);

/*
 * Замыкание по need: если выбранный сервис нуждается в сервисе,
 * который существует, но не выбран — выбрать его (итеративно).
 */
void services_select_needs(void);

/* Алфавитная сортировка (детерминизм порядка разбора) + пересчёт id. */
void services_sort(void);

/* Имя состояния для логов. */
const char *svc_state_name(svc_state_t st);

/* Освободить всю память реестра. */
void services_free(void);

#endif /* KIDINIT_SERVICE_H */
