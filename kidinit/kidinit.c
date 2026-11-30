/*
 * kidinit.c — точка входа init-системы kidinit (PID 1).
 *
 * Последовательность работы:
 *   1) umask, монтирование essential-файловых систем
 *      (devtmpfs, proc, sysfs, tmpfs на /run), подстановка /dev/console;
 *   2) разбор аргументов (kidinit [RUNLEVEL]), затем /proc/cmdline,
 *      затем /etc/conf.d/kidinit, затем значение по умолчанию (3);
 *   3) выбор runlevel'а: 0 — выключение, 1 — однопользовательский,
 *      2..4 — многопользовательский, 5 — +X11, 6 — перезагрузка;
 *   4) загрузка сервисов из /etc/init.d, выборка из /etc/runlevels/,
 *      построение графа зависимостей и ПАРАЛЛЕЛЬНЫЙ старт (runner.c);
 *   5) основной цикл: пережигание сирот (SIGCHLD) и ожидание сигналов;
 *   6) по сигналу — остановка сервисов в обратном порядке, sync()
 *      и reboot()/реальное выключение.
 *
 * Обрабатываемые сигналы (как в sysvinit):
 *   SIGTERM, SIGUSR1, SIGINT  — перезагрузка;
 *   SIGUSR2                   — выключение (halt);
 *   SIGCHLD                   — пережигание завершившихся процессов;
 *   SIGHUP                    — сообщение «неподдерживаемо», игнорируется.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "depgraph.h"
#include "log.h"
#include "runner.h"
#include "service.h"

/*
 * sync(2) не входит в POSIX (там есть только fsync), но это базовый
 * Linux-системный вызов — объявляем явно, чтобы не ловиться на
 * строгом -std=c99 -D_POSIX_C_SOURCE.
 */
extern void sync(void);

/* значение по умолчанию, если нигде не задано: многопользовательский */
#define DEFAULT_RUNLEVEL 3
/* файл с настройками самого kidinit */
#define KIDINIT_SETTINGS KIDINIT_CONF_DIR "/kidinit"

/* ------------------------------------------------------------------ */
/*                        глобальное состояние                         */
/* ------------------------------------------------------------------ */

/* флаг запроса завершения — им пользуется runner.c (см. runner.h) */
volatile sig_atomic_t kidinit_cancel_requested = 0;

/* последний сигнал завершения (0 — не было) */
static volatile sig_atomic_t g_signal = 0;

/* как завершать систему по умолчанию (задаётся, например, «poweroff») */
typedef enum { SHUT_REBOOT = 0, SHUT_HALT, SHUT_POWEROFF } shut_kind_t;
static shut_kind_t g_halt_kind = SHUT_HALT;

static void usage(void)
{
    puts("usage: kidinit [-q] [RUNLEVEL]");
    puts("  RUNLEVEL: 0 halt | 1 single | 2..4 multiuser | 5 X11 | 6 reboot");
    puts("            слова: halt, single, emergency, reboot, poweroff");
    puts("  источник runlevel: аргумент → /proc/cmdline →");
    puts("                     /etc/conf.d/kidinit → 3 (по умолчанию)");
    puts("  опции: -h/--help — эта справка");
}

/* ------------------------------------------------------------------ */
/*                     сигналы и их обработчики                        */
/* ------------------------------------------------------------------ */

/* запрос на завершение (перезагрузка/выключение) */
static void on_termination(int sig)
{
    g_signal = sig;
    kidinit_cancel_requested = 1;
}

/* SIGCHLD: пережигаем завершившихся (в основном — осиротевших демонов) */
static void on_chld(int sig)
{
    int saved = errno;

    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;
    errno = saved;
}

static void install_termination_handlers(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_termination;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                /* без SA_RESTART: waitpid прервётся */

    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);

    /* SIGHUP: перечитывание конфигурации пока не реализовано */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGHUP, &sa, NULL);
}

/* включить пережигание сирот (основной цикл) */
static void install_chld_reaper(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_chld;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
}

/*
 * Вернуть SIGCHLD в состояние по умолчанию — обязательно перед
 * runner_run(), иначе обработчик «съест» статусы его дочерних процессов.
 */
static void restore_chld_default(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
}

/* как завершать систему в ответ на сигнал */
static shut_kind_t kind_from_signal(int sig)
{
    if (sig == SIGUSR2)
        return SHUT_HALT;
    return SHUT_REBOOT;             /* TERM/USR1/INT — перезагрузка */
}

/* ------------------------------------------------------------------ */
/*                  монтирование essential-файловых систем             */
/* ------------------------------------------------------------------ */

/* создать каталог со всеми родителями; 0 — ок */
static int mkdir_p(const char *path)
{
    char buf[PATH_MAX];
    size_t len, i;

    len = strlen(path);
    if (len == 0 || len >= sizeof buf)
        return -1;
    memcpy(buf, path, len + 1);

    for (i = 1; i < len; i++) {
        if (buf[i] != '/')
            continue;
        buf[i] = '\0';
        if (mkdir(buf, 0755) != 0 && errno != EEXIST)
            return -1;
        buf[i] = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/*
 * Попытка монтирования. Ошибка не фатальна: kidinit обязан продолжать
 * работу даже в урезанном окружении (иначе не доживём до аварийной
 * оболочки).
 */
static void try_mount(const char *src, const char *tgt, const char *type,
                      unsigned long flags, const char *opts, const char *what)
{
    if (mkdir_p(tgt) != 0)
        klog_warn("%s: не удалось создать %s: %s", what, tgt, strerror(errno));

    if (mount(src, tgt, type, flags, opts) == 0) {
        klog_info("%s: смонтировано %s (тип %s)", what, tgt, type);
    } else if (errno == EBUSY) {
        klog_debug("%s: %s уже смонтировано", what, tgt);
    } else {
        klog_warn("%s: монтирование %s (%s): %s — продолжаю",
                  what, tgt, type, strerror(errno));
    }
}

static void mount_essential(void)
{
    /* корень обычно смонтирован read-only ядром — пробуем пересмонтировать RW */
    if (mount(NULL, "/", NULL, MS_REMOUNT, NULL) == 0)
        klog_debug("корень пересмонтирован read-write");
    else
        klog_debug("пересмонтирование корня RW не удалось: %s", strerror(errno));

    try_mount("devtmpfs", "/dev", "devtmpfs",
              MS_NOSUID | MS_STRICTATIME, "mode=0755", "консоль");
    try_mount("proc",     "/proc", "proc",     MS_NOSUID | MS_NOEXEC | MS_NODEV,
              NULL, "процессы");
    try_mount("sysfs",    "/sys",  "sysfs",    MS_NOSUID | MS_NOEXEC | MS_NODEV,
              NULL, "ядро");
    /* /run нужен для лог-файла и временных файлов kidinit-run */
    try_mount("tmpfs",    "/run",  "tmpfs",    MS_NOSUID | MS_NODEV,
              "mode=0755", "рабочие файлы");
}

/* подставить /dev/console в stdin/stdout/stderr, если мы — реальный PID 1 */
static void setup_console(void)
{
    int fd;

    if (getpid() != 1) {
        /* тестовый запуск: не трогаем унаследованные потоки */
        if (fcntl(0, F_GETFD) >= 0)
            return;
    }

    fd = open("/dev/console", O_RDWR | O_NOCTTY);
    if (fd < 0) {
        klog_debug("открыть /dev/console: %s", strerror(errno));
        return;
    }
    (void)dup2(fd, 0);
    (void)dup2(fd, 1);
    (void)dup2(fd, 2);
    if (fd > 2)
        close(fd);
}

/* ------------------------------------------------------------------ */
/*                          выбор runlevel'а                          */
/* ------------------------------------------------------------------ */

/* разобрать строку runlevel'а; -1 — не разобрано */
static int parse_runlevel(const char *s)
{
    if (!s || !*s)
        return -1;
    if (strcmp(s, "0") == 0 || strcmp(s, "halt") == 0)
        return 0;
    if (strcmp(s, "1") == 0 || strcmp(s, "S") == 0 ||
        strcmp(s, "single") == 0 || strcmp(s, "emergency") == 0)
        return 1;
    if (strcmp(s, "2") == 0 || strcmp(s, "3") == 0 ||
        strcmp(s, "4") == 0 || strcmp(s, "5") == 0)
        return s[0] - '0';
    if (strcmp(s, "6") == 0 || strcmp(s, "reboot") == 0)
        return 6;
    if (strcmp(s, "poweroff") == 0) {
        g_halt_kind = SHUT_POWEROFF;
        return 0;
    }
    return -1;
}

/* RUNLEVEL= из /etc/conf.d/kidinit */
static int read_default_runlevel(void)
{
    FILE *f = fopen(KIDINIT_SETTINGS, "r");
    char line[256];
    int rl = -1;

    if (!f)
        return -1;
    while (fgets(line, sizeof line, f) != NULL) {
        char *p = line;
        char *eq;

        while (*p == ' ' || *p == '\t')
            p++;
        if (strncmp(p, "RUNLEVEL=", 9) != 0)
            continue;
        p += 9;
        while (*p == '"' || *p == '\'')
            p++;
        eq = p;
        while (*eq && *eq != '\n' && *eq != '"' && *eq != '\'' &&
               *eq != ' ' && *eq != '\t')
            eq++;
        *eq = '\0';
        rl = parse_runlevel(p);
        break;
    }
    fclose(f);
    return rl;
}

/* runlevel из командной строки ядра: «runlevel=N», «single», «S» */
static int read_kernel_cmdline(void)
{
    FILE *f = fopen("/proc/cmdline", "r");
    char line[2048];
    int rl = -1;

    if (!f)
        return -1;
    if (fgets(line, sizeof line, f) == NULL) {
        fclose(f);
        return -1;
    }
    fclose(f);

    {
        char *tok = NULL;
        char *save = NULL;

        for (tok = strtok_r(line, " \t\n", &save); tok;
             tok = strtok_r(NULL, " \t\n", &save)) {
            if (strncmp(tok, "runlevel=", 9) == 0) {
                rl = parse_runlevel(tok + 9);
                if (rl >= 0)
                    return rl;
            } else if (strcmp(tok, "single") == 0 || strcmp(tok, "S") == 0) {
                return 1;
            } else if (strcmp(tok, "emergency") == 0) {
                return 1;
            }
        }
    }
    return -1;
}

/* каталоги runlevel'ов, участвующие в данном режиме (в порядке старта) */
static int compose_runlevel_dirs(int rl, const char **dirs, int max)
{
    int n = 0;

    if (max < 4)
        return 0;
    switch (rl) {
    case 0:
    case 6:
        break;                      /* выключение/перезагрузка: старт не нужен */
    case 1:
        dirs[n++] = "sysinit";      /* single: только базовые сервисы */
        break;
    case 5:
        dirs[n++] = "sysinit";
        dirs[n++] = "boot";
        dirs[n++] = "default";
        dirs[n++] = "x11";
        break;
    default:                        /* 2, 3, 4 — многопользовательский */
        dirs[n++] = "sysinit";
        dirs[n++] = "boot";
        dirs[n++] = "default";
        break;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/*                  оболочка: single-user и аварийная                  */
/* ------------------------------------------------------------------ */

/*
 * Запустить /bin/sh на консоли и дождаться завершения.
 * argv[0] начинается с «-» — по соглашению это «логиновый» шелл.
 */
static int spawn_console_shell(void)
{
    pid_t pid;
    int st = -1;

    pid = fork();
    if (pid < 0) {
        klog_error("fork() оболочки: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        int fd = open("/dev/console", O_RDWR | O_NOCTTY);

        if (fd >= 0) {
            (void)dup2(fd, 0);
            (void)dup2(fd, 1);
            (void)dup2(fd, 2);
            if (fd > 2)
                close(fd);
        }
        execl("/bin/sh", "-sh", (char *)NULL);
        execl("/bin/sh", "sh", (char *)NULL);
        /* дошли сюда — /bin/sh отсутствует */
        _exit(127);
    }

    for (;;) {
        pid_t r = waitpid(pid, &st, 0);

        if (r == pid)
            break;
        if (r < 0) {
            if (errno != EINTR)
                break;
            /*
             * Пришёл сигнал завершения (SIGTERM и т.п.): убиваем оболочку
             * и дожидаемся её, иначе init зависнет в этом цикле.
             */
            if (g_signal != 0) {
                kill(pid, SIGTERM);
                kill(pid, SIGKILL);
            }
        }
    }
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    if (WIFSIGNALED(st))
        return 128 + WTERMSIG(st);
    return -1;
}

/* ------------------------------------------------------------------ */
/*                    завершение системы (0 / 6)                       */
/* ------------------------------------------------------------------ */

static void do_shutdown(shut_kind_t kind, depgraph_t *g)
{
    static const char *const what[] = {
        "перезагрузка", "выключение (halt)", "выключение (poweroff)"
    };

    klog_info("завершение системы: %s", what[kind]);

    /* 1) остановка сервисов в обратном порядке графа (параллельно) */
    if (g && g_nservices > 0) {
        restore_chld_default();
        (void)runner_run(g, g_services, g_nservices, "stop", 1);
    }

    /* 2) вежливая, затем принудительная уборка остальных процессов */
    if (getpid() == 1) {
        struct timespec ts = { 0, 200 * 1000 * 1000 };  /* 200 мс */

        kill(-1, SIGTERM);
        nanosleep(&ts, NULL);
        kill(-1, SIGKILL);
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
    }

    /* 3) сброс кэшей на диск и reboot(2) */
    sync();
    klog_info("sync() выполнен, вызываю reboot(2)");

    switch (kind) {
    case SHUT_HALT:
        reboot(RB_HALT_SYSTEM);
        break;
    case SHUT_POWEROFF:
#ifdef RB_POWER_OFF
        reboot(RB_POWER_OFF);
#else
        reboot(RB_HALT_SYSTEM);
#endif
        break;
    case SHUT_REBOOT:
    default:
        reboot(RB_AUTOBOOT);
        break;
    }

    /* сюда должны дойти только при отсутствии привилегий */
    klog_error("reboot(2) не удался: %s — останов", strerror(errno));
    for (;;)
        pause();
}

/* аварийная оболочка: упавший критический сервис */
static void emergency_shell(void)
{
    klog_error("=== АВАРИЙНАЯ ОБОЛОЧКА ===");
    klog_error("Загрузка прервана. Выполните команды вручную.");
    klog_error("Выход из оболочки (exit) → перезагрузка.");
    (void)spawn_console_shell();
}

/* ------------------------------------------------------------------ */
/*        PATH init: не доверяем окружению загрузчика                  */
/* ------------------------------------------------------------------ */

/*
 * Канонический путь kios: каталоги идут от пользовательских к системным,
 * /bin и /sbin — обязательно (там лежат mount, sh, kidinit-run).
 */
#define KIOS_PATH "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

/*
 * Проверяет, есть ли каталог в PATH как отдельный элемент
 * (иначе «/bin» совпал бы внутри «/usr/bin»).
 */
static int path_has_dir(const char *path, const char *dir)
{
    const char *p = path;
    size_t len = strlen(dir);

    if (!path)
        return 0;
    if (strncmp(p, dir, len) == 0 && (p[len] == ':' || p[len] == '\0'))
        return 1;
    while ((p = strchr(p, ':')) != NULL) {
        p++;
        if (strncmp(p, dir, len) == 0 && (p[len] == ':' || p[len] == '\0'))
            return 1;
    }
    return 0;
}

/*
 * Ставит рабочий PATH, если унаследованный неполон.
 *
 * Зачем: загрузчики ведут себя по-разному — mkinitcpio оставляет
 * нормальный PATH, а dracut перед switch_root восстанавливает исходный
 * ($OLDPATH), где часто нет /bin и /sbin. В результате сервисы падают
 * с «command not found», хотя бинарники в корне есть. Init обязан
 * задавать окружение сам, а не полагаться на предка.
 */
static void setup_path(void)
{
    const char *path = getenv("PATH");

    if (path_has_dir(path, "/bin") && path_has_dir(path, "/sbin"))
        return;                         /* PATH полон — не трогаем */

    if (setenv("PATH", KIOS_PATH, 1) != 0)
        klog_warn("не удалось задать PATH: %s", strerror(errno));
    else
        klog_debug("PATH исправлен: %s", KIOS_PATH);
}

/* ------------------------------------------------------------------ */
/*                               main                                  */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    depgraph_t graph;
    const char *dirs[4];
    int ndirs = 0;
    int rl = -1;
    int i;
    run_result_t res;
    int graph_ok = 0;

    memset(&graph, 0, sizeof graph);

    umask(0022);

    /*
     * init не должен доверять PATH предка: загрузчики ведут себя
     * по-разному — mkinitcpio оставляет рабочий PATH, а dracut перед
     * switch_root восстанавливает исходный, где нет /bin и /sbin,
     * и сервисы падают с «command not found». Проверяем и, если PATH
     * неполон, ставим канонический путь kios.
     */
    setup_path();

    /* справка не требует монтирования — показываем сразу */
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        }
    }

    mount_essential();
    setup_console();

    klog_info("kidinit запущен, PID=%d", (int)getpid());

    /* --- разбор аргументов (справка обработана выше) --- */
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1] != '\0') {
            klog_warn("неизвестная опция \"%s\", игнорирую", a);
            continue;
        }
        rl = parse_runlevel(a);
        if (rl < 0) {
            klog_error("неизвестный runlevel \"%s\"", a);
            usage();
            return 1;
        }
    }
    if (rl < 0)
        rl = read_kernel_cmdline();
    if (rl < 0)
        rl = read_default_runlevel();
    if (rl < 0)
        rl = DEFAULT_RUNLEVEL;

    install_termination_handlers();
    klog_info("runlevel: %d", rl);

    /* --- мгновенные режимы --- */
    if (rl == 0)
        do_shutdown(g_halt_kind, NULL);         /* не возвращается */
    if (rl == 6)
        do_shutdown(SHUT_REBOOT, NULL);         /* не возвращается */

    /* --- загрузка и выбор сервисов --- */
    if (services_load(KIDINIT_INITD_DIR) != 0)
        klog_warn("сервисы не загружены — продолжу без них");

    ndirs = compose_runlevel_dirs(rl, dirs, 4);
    for (i = 0; i < ndirs; i++) {
        char path[PATH_MAX];
        int n;

        snprintf(path, sizeof path, "%s/%s", KIDINIT_RUNLEVEL_DIR, dirs[i]);
        n = services_select_dir(path);
        if (n > 0)
            klog_info("runlevel %s: +%d сервис(ов)", dirs[i], n);
        else if (n < 0)
            klog_debug("нет каталога %s", path);
    }

    /* тянем по need всё, что есть, но не было в runlevel'ах */
    services_select_needs();

    /* --- граф зависимостей и план загрузки --- */
    if (g_nservices > 0 && depgraph_build(&graph, g_services, g_nservices) == 0) {
        int *order;

        graph_ok = 1;
        order = calloc(g_nservices, sizeof(int));
        if (order) {
            if (depgraph_sort(&graph, g_services, DG_FORWARD, order) < 0)
                klog_warn("порядок старта вынужденный (цикл в графе)");
            klog_info("план старта (%d):", (int)g_nservices);
            for (i = 0; i < (int)g_nservices; i++) {
                if (!g_services[order[i]].selected)
                    continue;
                klog_info("  %d. %s (%s)", i + 1,
                          g_services[order[i]].name,
                          g_services[order[i]].title
                              ? g_services[order[i]].title : "-");
            }
            free(order);
        }
    } else {
        klog_warn("граф зависимостей не построен — сервисы не будут запущены");
    }

    /* --- ПАРАЛЛЕЛЬНЫЙ старт --- */
    restore_chld_default();
    res = graph_ok
              ? runner_run(&graph, g_services, g_nservices, "start", 0)
              : RUN_OK;

    if (res == RUN_CANCELLED) {
        klog_warn("загрузка прервана сигналом %d", (int)g_signal);
        do_shutdown(kind_from_signal((int)g_signal), graph_ok ? &graph : NULL);
    }
    if (res == RUN_FAILED) {
        int crit = 0;

        for (i = 0; i < (int)g_nservices; i++)
            if (g_services[i].selected && g_services[i].critical &&
                g_services[i].state == SVC_FAILED)
                crit = 1;
        if (crit) {
            emergency_shell();                  /* после выхода — перезагрузка */
            do_shutdown(SHUT_REBOOT, graph_ok ? &graph : NULL);
        } else {
            klog_warn("часть сервисов упала, продолжаю загрузку");
        }
    }

    /* --- однопользовательский режим --- */
    if (rl == 1) {
        int st;

        klog_info("однопользовательский режим: запускаю оболочку");
        st = spawn_console_shell();
        klog_info("оболочка завершилась с кодом %d", st);
        do_shutdown(g_halt_kind, graph_ok ? &graph : NULL);
    }

    /* --- основной цикл: система работает --- */
    install_chld_reaper();
    klog_info("система работает (runlevel %d); жду сигналов", rl);

    while (g_signal == 0)
        pause();

    restore_chld_default();
    do_shutdown(kind_from_signal((int)g_signal), graph_ok ? &graph : NULL);

    /* недостижимо: do_shutdown() не возвращается */
    return 0;
}
