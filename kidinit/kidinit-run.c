/*
 * kidinit-run — интерпретатор сервисных скриптов в стиле openrc-run.
 *
 * Ядро Linux, встретив в сервисе строку «#!/sbin/kidinit-run», вызывает
 * этот файл так:
 *
 *     kidinit-run /etc/init.d/<имя> <действие> [аргументы...]
 *
 * Типичные действия: start, stop, restart, status.
 *
 * Что делает kidinit-run:
 *   1) проверяет, что скрипт читаем и что действие — безопасный
 *      идентификатор;
 *   2) передаёт управление /bin/sh с программой из shprog.h:
 *      шелл подключает скрипт (.), тем самым читая его top-level код
 *      (обычно там подключается /etc/conf.d/<имя>), и вызывает функцию
 *      действия — start() / stop() / ...;
 *   3) если функции нет: для stop/status/cond* — предупреждение и успех,
 *      для прочих действий — ошибка 1.
 *
 * Примечание: парсинг метаданных заголовка (title/need/provide/...)
 * выполняет сам kidinit (модуль service.c); kidinit-run он не нужен.
 *
 * Режим --metadata выводит сырой заголовок скрипта — удобно для
 * отладки и для внешних инструментов.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shprog.h"

#define SHELL_PATH "/bin/sh"

/* действие должно быть идентификатором: [A-Za-z_][A-Za-z0-9_]* */
static int valid_action(const char *a)
{
    size_t i;

    if (!a || !*a)
        return 0;
    if (!((a[0] >= 'A' && a[0] <= 'Z') || (a[0] >= 'a' && a[0] <= 'z') ||
          a[0] == '_'))
        return 0;
    for (i = 1; a[i]; i++) {
        char c = a[i];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return 1;
}

/* вывести заголовок скрипта как есть (режим --metadata) */
static int dump_metadata(const char *script)
{
    FILE *f = fopen(script, "r");
    char line[1024];

    if (!f) {
        fprintf(stderr, "kidinit-run: %s: %s\n", script, strerror(errno));
        return 1;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        if (line[0] == '#')
            fputs(line, stdout);
        else if (line[0] == '\n' || line[0] == '\r')
            continue;              /* пустые строки внутри заголовка — ок */
        else
            break;                 /* конец заголовка */
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *script;
    const char *action;

    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 ||
                      strcmp(argv[1], "--help") == 0)) {
        puts("usage: kidinit-run [--metadata] <script> <action> [args...]");
        puts("       kidinit-run <script> --metadata");
        return 0;
    }

    if (argc >= 3 && (strcmp(argv[1], "--metadata") == 0 ||
                      strcmp(argv[1], "-m") == 0))
        return dump_metadata(argv[2]);

    if (argc < 3) {
        fprintf(stderr,
                "kidinit-run: usage: kidinit-run <script> <action> [args...]\n");
        return 2;
    }

    script = argv[1];
    action = argv[2];

    if (!valid_action(action)) {
        fprintf(stderr, "kidinit-run: недопустимое действие \"%s\"\n", action);
        return 2;
    }
    if (access(script, R_OK) != 0) {
        fprintf(stderr, "kidinit-run: %s: %s\n", script, strerror(errno));
        return 4;
    }

    /*
     * Запускаем /bin/sh с программой из shprog.h.
     * $0 = "kidinit-run", $1 = скрипт, $2.. = действие и его аргументы.
     * Ошибки самого вызова возвращает как есть.
     */
    execl(SHELL_PATH, "sh", "-c", KIDINIT_RUN_SH, "kidinit-run",
          script, action, (char *)NULL);

    fprintf(stderr, "kidinit-run: не удалось запустить %s: %s\n",
            SHELL_PATH, strerror(errno));
    return 127;
}
