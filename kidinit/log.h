/*
 * log.h — простое логирование для kidinit.
 *
 * Формат строки:  [kidinit] HH:MM:SS УРОВЕНЬ: сообщение
 *   УРОВЕНЬ: INF (информация), WRN (предупреждение), ERR (ошибка), DBG (отладка)
 *
 * Сообщения пишутся в stderr (fd 2 = консоль PID 1) и, если возможно,
 * дополнительно в /run/kidinit.log (файл открывается «лениво» — до того,
 * как смонтирован /run, запись в файл просто пропускается).
 *
 * Всё реализовано как static inline-функции, поэтому заголовок можно
 * включать в несколько единиц компиляции без линковки и без предупреждений
 * о неиспользуемых функциях.
 */

#ifndef KIDINIT_LOG_H
#define KIDINIT_LOG_H

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* путь к лог-файлу целевой системы */
#define KIDINIT_LOG_FILE "/run/kidinit.log"

/* уровни логирования */
#define KLOG_INFO  0
#define KLOG_WARN  1
#define KLOG_ERROR 2
#define KLOG_DEBUG 3

#if defined(__GNUC__)
#  define KLOG_PRINTF(idx, first) __attribute__((format(printf, idx, first)))
#else
#  define KLOG_PRINTF(idx, first)
#endif

/* запись всего буфера, устойчивая к частичным write() и EINTR */
static inline void klog_write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t w = write(fd, buf, len);
        if (w < 0) {
            if (errno == EINTR)   /* прервано сигналом — повторяем */
                continue;
            return;               /* прочая ошибка — сдаёмся молча */
        }
        buf += (size_t)w;
        len -= (size_t)w;
    }
}

/*
 * Основная функция логирования.
 * level — один из KLOG_INFO/KLOG_WARN/KLOG_ERROR/KLOG_DEBUG,
 * fmt    — формат в стиле printf (проверяется компилятором).
 */
static KLOG_PRINTF(2, 3) inline void klog(int level, const char *fmt, ...)
{
    static const char *const tag[] = { "INF", "WRN", "ERR", "DBG" };
    char buf[1024];
    char stamp[32];
    struct timespec ts;
    struct tm tm;
    va_list ap;
    int n, m;

    if (level < 0 || level > 3)
        level = KLOG_INFO;

    /* метка времени (локальное время, ЧЧ:ММ:СС) */
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        ts.tv_sec = 0;
    if (localtime_r(&ts.tv_sec, &tm) == NULL)
        memset(&tm, 0, sizeof tm);
    if (strftime(stamp, sizeof stamp, "%H:%M:%S", &tm) == 0)
        memcpy(stamp, "00:00:00", 9);

    n = snprintf(buf, sizeof buf, "[kidinit] %s %s: ", stamp, tag[level]);
    if (n < 0)
        n = 0;
    if ((size_t)n >= sizeof buf)
        n = (int)sizeof buf - 1;

    va_start(ap, fmt);
    m = vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    n += m;
    if ((size_t)n >= (int)sizeof buf - 1)
        n = (int)sizeof buf - 2;
    buf[n++] = '\n';

    /* 1) всегда — в консоль (stderr) */
    klog_write_all(2, buf, (size_t)n);

    /*
     * 2) по возможности — в лог-файл.
     *    fd == -1 означает «ещё не открыто или не удалось открыть» —
     *    пробуем снова при каждом вызове (важно: /run монтируется
     *    уже во время работы kidinit, а не до первого лога).
     */
    {
        static int fd = -1;

        if (fd == -1)
            fd = open(KIDINIT_LOG_FILE, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
                      0600);
        if (fd >= 0)
            klog_write_all(fd, buf, (size_t)n);
    }
}

/* удобные макросы */
#define klog_info(...)  klog(KLOG_INFO,  __VA_ARGS__)
#define klog_warn(...)  klog(KLOG_WARN,  __VA_ARGS__)
#define klog_error(...) klog(KLOG_ERROR, __VA_ARGS__)
#define klog_debug(...) klog(KLOG_DEBUG, __VA_ARGS__)

#endif /* KIDINIT_LOG_H */
