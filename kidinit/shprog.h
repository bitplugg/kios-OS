/*
 * shprog.h — общий текст POSIX-sh программы, исполняемой над сервисными
 * скриптами.
 *
 * Зачем нужно: сервисные скрипты в стиле openrc-run (см. README.md)
 * определяют функции start()/stop()/..., но сами по себе при простом
 * «sh скрипт start» не вызываются. Поэтому kidinit-run (и фолбэк в runner.c,
 * если интерпретатор /sbin/kidinit-run недоступен) запускают /bin/sh с
 * программой ниже:
 *
 *   $0 = "kidinit-run", $1 = путь к скрипту, $2.. = действие и аргументы.
 *
 * Программа подключает скрипт (.), выполняет его top-level код
 * (там обычно читается /etc/conf.d/<имя>) и вызывает функцию действия.
 *
 * Семантика при отсутствии функции:
 *   stop/status/cond* — предупреждение и успех (нечего останавливать);
 *   прочие действия   — ошибка 1.
 */

#ifndef KIDINIT_SHPROG_H
#define KIDINIT_SHPROG_H

static const char KIDINIT_RUN_SH[] =
    "SC=$1\n"
    "shift\n"
    "if [ -z \"$SC\" ] || [ -z \"$1\" ]; then\n"
    "  echo \"kidinit-run: usage: kidinit-run <script> <action>\" >&2\n"
    "  exit 2\n"
    "fi\n"
    ". \"$SC\"\n"
    "if type \"$1\" >/dev/null 2>&1; then\n"
    "  \"$@\"\n"
    "else\n"
    "  case \"$1\" in\n"
    "    stop|status|cond*)\n"
    "      echo \"kidinit-run: $1() отсутствует в $SC — пропуск\" >&2\n"
    "      exit 0 ;;\n"
    "    *)\n"
    "      echo \"kidinit-run: функция $1() не найдена в $SC\" >&2\n"
    "      exit 1 ;;\n"
    "  esac\n"
    "fi\n";

#endif /* KIDINIT_SHPROG_H */
