/*
 * kpm — Kid Package Manager для ОС kios (x86_64, glibc).
 * Минимальная реализация: list/info/install/remove/pack.
 * Формат пакета: tar.zst (tar + zstd).
 * Контент: control/pkg.json (главный метафайл),
 * control/.PKGINFO и control/debian/control (двойной стиль),
 * files/ (файловая система), scripts/postinst/postrm.
 *
 * Вызов: kpm install <файл.kpmpkg> [--root <корень>]
 *   kpm pack <каталог> <имя> <версия> — создать .kpmpkg
 *   kpm list — список установленных
 *   kpm info <пакет> — информация из db
 * Комментарии на русском. C99. Зависимости: только libc.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>

/* ---------- конфигурация ---------- */

#ifndef KPM_ROOT
#define KPM_ROOT "/"
#endif

#ifndef KPM_PKG_DIR
#define KPM_PKG_DIR "/var/lib/kpm"
#endif

#ifndef KPM_DB_DIR
#define KPM_DB_DIR KPM_PKG_DIR "/db"
#endif

#ifndef KPM_INSTALLED_DIR
#define KPM_INSTALLED_DIR KPM_PKG_DIR "/installed"
#endif

#define MAX_LINE 4096
#define MAX_TOKENS 64

/* ---------- проверка-dire ---------- */

static bool kpm_dir_exists(const char *p) {
    struct stat st = {0}; return (stat(p, &st) == 0 && S_ISDIR(st.st_mode));
}

/* mkdir -p для C */
static void kpm_mkdir_p(const char *path) {
    char tmp[MAX_LINE] = {{0}};
    size_t len = strlen(path);
    if (len == 0) return;
    if (path[len-1] == '/') { tmp[len-1] = '\0'; len--; }
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') {
            char buf[MAX_LINE] = {{0}};
            snprintf(buf, sizeof(buf), "%.*s", (int)i, path);
            mkdir(buf, 0755);
        }
    }
    mkdir(path, 0755);
}

/* ensure dirs */
static void kpm_ensure_dirs(void) {
    kpm_mkdir_p(KPM_DB_DIR);
    kpm_mkdir_p(KPM_INSTALLED_DIR);
}

/* ---------- JSON-парсер (минимальный: пары "ключ -> значение") ---------- */

typedef struct { char key[MAX_LINE]; char value[MAX_LINE]; } KpmKeyVal;

static int kpm_parse_json(const char *json, KpmKeyVal *out, int max) {
    int n = 0; const char *p = json;
    while (*p && n < max) {
        if (*p == '"') { p++;
            int i = 0; while (*p && *p != '"' && i < MAX_LINE-1) out[n].key[i++] = *p++;
            out[n].key[i] = '\0'; if (*p == '"') p++;
            while (*p && (*p == ':' || *p == ' ' || *p == '\t')) p++;
            i = 0; if (*p == '"') { p++; while (*p && *p != '"' && i < MAX_LINE-1) out[n].value[i++] = *p++; if (*p == '"') p++; }
            else { while (*p && *p != ',' && *p != '}' && i < MAX_LINE-1) out[n].value[i++] = *p++; }
            out[n].value[i] = '\0'; n++;
        } else { p++; }
    }
    return n;
}

/* ---------- чтение .PKGINFO ---------- */

static int kpm_read_pkginfo(const char *path, KpmKeyVal *out, int max) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    int n = 0; char line[MAX_LINE];
    while (fgets(line, sizeof(line), f) && n < max) {
        size_t l = strlen(line); while (l && (line[l-1]=='\n'||line[l-1]=='\r')) line[--l]='\0';
        if (l==0) continue; char *eq = strchr(line, '=');
        if (eq) { *eq='\0'; strncpy(out[n].key, line, MAX_LINE-1); out[n].key[MAX_LINE-1]='\0';
            strcpy(out[n].value, eq+1); n++; }
    }
    fclose(f); return n;
}

/* ---------- чтение pkg.json ---------- */

static int kpm_read_json_meta(const char *path, KpmKeyVal *out, int max) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc(sz+1); if (!buf) { fclose(f); return 0; }
    fread(buf, 1, sz, f); buf[sz]='\0'; fclose(f);
    int n = kpm_parse_json(buf, out, max); free(buf); return n;
}

/* ---------- tar+zstd утилиты ---------- */

static bool kpm_make_tar_zst(const char *src_dir, const char *out_path) {
    char tar_path[MAX_LINE]; snprintf(tar_path, sizeof(tar_path), "%s.tar", out_path);
    char cmd[MAX_LINE]; snprintf(cmd, sizeof(cmd), "tar -cf \"%s\" -C \"%s\" .", tar_path, src_dir);
    if (system(cmd) != 0) return false;
    snprintf(cmd, sizeof(cmd), "zstd \"%s\" -o \"%s\"", tar_path, out_path);
    int r = system(cmd);
    if (r != 0) { unlink(tar_path); return false; }
    unlink(tar_path);
    return true;
}

static bool kpm_extract_tar_zst(const char *pkg_path, const char *dest_root) {
    char cmd[MAX_LINE]; snprintf(cmd, sizeof(cmd), "tar --zstd -x -C \"%s\" -f \"%s\"", dest_root, pkg_path);
    return system(cmd) == 0;
}

/* ---------- базы данных ---------- */

static void kpm_db_write(const char *name, const char *version, const char *size) {
    kpm_ensure_dirs();
    FILE *f = fopen(KPM_DB_DIR "/db", "a");
    if (!f) return; fprintf(f, "%s %s %s\n", name, version, size); fclose(f);
}

static void kpm_installed_manifest(const char *name, const char *version, const char *size) {
    kpm_ensure_dirs();
    char path[MAX_LINE];
    snprintf(path, sizeof(path), "%s/%s/manifest", KPM_INSTALLED_DIR, name);
    kpm_mkdir_p(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "name=%s\nversion=%s\nsize=%s\n", name, version, size);
    fclose(f);
}

/* ---------- команды ---------- */

static void cmd_list(void) {
    kpm_ensure_dirs();
    char path[MAX_LINE]; snprintf(path, sizeof(path), "%s/db", KPM_DB_DIR);
    if (!kpm_dir_exists(path)) { printf("Нет установленных пакетов.\n"); return; }
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[MAX_LINE]; printf("Установленные пакеты:\n");
    while (fgets(line, sizeof(line), f)) { char n[MAX_LINE]="", v[MAX_LINE]="", s[MAX_LINE]="";
        int nn = sscanf(line, "%s %s %s", n, v, s);
        if (nn >= 2) printf("  %s  %s  %s\n", n, v, (nn>=3?s:"-"));
    }
    fclose(f);
}

static void cmd_info(const char *pkg_name) {
    kpm_ensure_dirs();
    char path[MAX_LINE]; snprintf(path, sizeof(path), "%s/db", KPM_DB_DIR);
    if (!kpm_dir_exists(path)) { printf("Пакет не найден.\n"); return; }
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f)) {
        char n[MAX_LINE]="", v[MAX_LINE]="", s[MAX_LINE]="";
        int nn = sscanf(line, "%s %s %s", n, v, s);
        if (nn >= 1 && strcmp(n, pkg_name) == 0) {
            printf("Пакет: %s\nВерсия: %s\nРазмер: %s\n", n, (nn>=2?v:"?"), (nn>=3?s:"?"));
            printf("Метаданные: файлы control/ пакета.\n"); break;
        }
    }
    fclose(f);
}

/* --- install:extract .kpmpkg tar.zst в root --- */

static void cmd_install(const char *pkg_path, const char *root) {
    /* 1. распаковываем tar.zst в root */
    if (!kpm_extract_tar_zst(pkg_path, root)) { fprintf(stderr, "kpm: cannot extract %s\n", pkg_path); return; }

    /* 2. читаем pkg.json из root/control/pkg.json */
    char jsonpath[MAX_LINE]; snprintf(jsonpath, sizeof(jsonpath), "%s/control/pkg.json", root);
    KpmKeyVal meta[MAX_TOKENS];
    int mc = kpm_read_json_meta(jsonpath, meta, MAX_TOKENS);
    if (mc == 0) { fprintf(stderr, "kpm: cannot read pkg.json from %s\n", jsonpath); return; }

    char pkg_name[MAX_LINE] = "", pkg_ver[MAX_LINE] = "";
    for (int i = 0; i < mc; i++) {
        if (strcmp(meta[i].key, "name") == 0) strcpy(pkg_name, meta[i].value);
        if (strcmp(meta[i].key, "version") == 0) strcpy(pkg_ver, meta[i].value);
    }
    if (pkg_name[0] == '\0') { fprintf(stderr, "kpm: pkg.json missing 'name'\n"); return; }

    /* 3. зависимости из .PKGINFO */
    char pkginfopath[MAX_LINE]; snprintf(pkginfopath, sizeof(pkginfopath), "%s/control/.PKGINFO", root);
    KpmKeyVal pinfo[MAX_TOKENS];
    int pc = kpm_read_pkginfo(pkginfopath, pinfo, MAX_TOKENS);
    char depends_str[MAX_LINE] = "";
    for (int i = 0; i < pc; i++) {
        if (strcmp(pinfo[i].key, "depends") == 0) { strcpy(depends_str, pinfo[i].value); break; }
    }
    if (depends_str[0] != '\0') {
        char *token = strtok(depends_str, ", \t\n");
        while (token) {
            char dbpath[MAX_LINE]; snprintf(dbpath, sizeof(dbpath), "%s/db", KPM_DB_DIR);
            if (kpm_dir_exists(dbpath)) {
                FILE *df = fopen(dbpath, "r"); char dbline[MAX_LINE]; bool found = false;
                while (fgets(dbline, sizeof(dbline), df)) {
                    char dbname[MAX_LINE]=""; int nn = sscanf(dbline, "%s", dbname);
                    if (nn == 1 && strcmp(dbname, token) == 0) { found = true; break; }
                }
                fclose(df);
                if (!found) { fprintf(stderr, "kpm: missing dep: %s (pkg: %s)\n", token, pkg_name); return; }
            } else { fprintf(stderr, "kpm: no db for deps\n"); return; }
            token = strtok(NULL, ", \t\n");
        }
    }

    /* 4. проверяем переустановку */
    kpm_ensure_dirs();
    char manifest_path[MAX_LINE];
    snprintf(manifest_path, sizeof(manifest_path), "%s/%s/manifest", KPM_INSTALLED_DIR, pkg_name);
    if (kpm_dir_exists(manifest_path)) {
        FILE *mf = fopen(manifest_path, "r"); char old_ver[MAX_LINE] = "";
        if (mf) { fgets(old_ver, sizeof(old_ver), mf); old_ver[strcspn(old_ver, "\n")]='\0'; fclose(mf); }
        if (strcmp(old_ver, pkg_ver) >= 0) {
            fprintf(stderr, "kpm: %s %s already installed (cur: %s)\n", pkg_name, pkg_ver, old_ver);
            return;
        }
    }

    /* 5. манифест + db + postinst */
    kpm_installed_manifest(pkg_name, pkg_ver, "unknown");
    char postinst[MAX_LINE]; snprintf(postinst, sizeof(postinst), "%s/scripts/postinst", root);
    if (access(postinst, F_OK) == 0) {
        char c[MAX_LINE]; snprintf(c, sizeof(c), "chroot \"%s\" sh -c \"%s\"", root, postinst);
        system(c);
    }
    kpm_db_write(pkg_name, pkg_ver, "unknown");

    printf("kpm: %s-%s installed successfully\n", pkg_name, pkg_ver);
}

/* ---------- remove ---------- */

static void cmd_remove(const char *name, const char *root) {
    kpm_ensure_dirs();
    char manifest_path[MAX_LINE];
    snprintf(manifest_path, sizeof(manifest_path), "%s/%s/manifest", KPM_INSTALLED_DIR, name);
    if (!kpm_dir_exists(manifest_path)) { fprintf(stderr, "kpm: %s not installed\n", name); return; }
    FILE *mf = fopen(manifest_path, "r"); char line[MAX_LINE];
    if (mf) { while (fgets(line, sizeof(line), mf)) { char *eq = strchr(line, '=');
        if (eq) { *eq='\0'; char *val = eq+1; char fp[MAX_LINE]; snprintf(fp, sizeof(fp), "%s%s", root, val); unlink(fp); } }
        fclose(mf);
    }
    unlink(manifest_path);
    /* удаляем из db */
    char dbpath[MAX_LINE]; snprintf(dbpath, sizeof(dbpath), "%s/db", KPM_DB_DIR);
    if (kpm_dir_exists(dbpath)) {
        char tmpdb[MAX_LINE]; snprintf(tmpdb, sizeof(tmpdb), "%s.tmp", dbpath);
        FILE *df = fopen(dbpath, "r"); FILE *dfw = fopen(tmpdb, "w");
        char dbline[MAX_LINE];
        if (df && dfw) { while (fgets(dbline, sizeof(dbline), df)) { char dbname[MAX_LINE]=""; int nn = sscanf(dbline, "%s", dbname);
            if (nn != 1 || strcmp(dbname, name) != 0) fputs(dbline, dfw); }
            fclose(df); fclose(dfw); remove(tmpdb);
        }
        if (df) fclose(df); if (dfw) fclose(dfw);
    }
    printf("kpm: %s removed\n", name);
}

/* ---------- pack ---------- */

static void cmd_pack(const char *src_dir, const char *pkg_name, const char *pkg_ver) {
    char pkg_fn[MAX_LINE]; snprintf(pkg_fn, sizeof(pkg_fn), "%s-%s.kpmpkg", pkg_name, pkg_ver);
    char ctrl_dir[MAX_LINE]; snprintf(ctrl_dir, sizeof(ctrl_dir), "%s/control", src_dir);
    kpm_mkdir_p(ctrl_dir);
    /* pkg.json */
    char jsonpath[MAX_LINE]; snprintf(jsonpath, sizeof(jsonpath), "%s/pkg.json", ctrl_dir);
    FILE *jf = fopen(jsonpath, "w");
    if (jf) { fprintf(jf, "{\n  \"name\": \"%s\",\n  \"version\": \"%s\",\n  \"arch\": \"x86_64\",\n  \"description\": \"KPM: %s\",\n  \"license\": \"GPL-3.0\",\n  \"depends\": []\n}\n", pkg_name, pkg_ver, pkg_name); fclose(jf); }
    /* .PKGINFO */
    char pkginfopath[MAX_LINE]; snprintf(pkginfopath, sizeof(pkginfopath), "%s/.PKGINFO", ctrl_dir);
    FILE *pf = fopen(pkginfopath, "w");
    if (pf) { fprintf(pf, "pkgname=%s\npkgver=%s\npkgdesc=\"%s\"\narch=x86_64\nlicense=GPL\ndepends=\n", pkg_name, pkg_ver, pkg_name); fclose(pf); }
    /* debian/control */
    char deb_dir[MAX_LINE]; snprintf(deb_dir, sizeof(deb_dir), "%s/debian", ctrl_dir);
    kpm_mkdir_p(deb_dir);
    char debcontrol_path[MAX_LINE]; snprintf(debcontrol_path, sizeof(debcontrol_path), "%s/control", deb_dir);
    FILE *df = fopen(debcontrol_path, "w");
    if (df) { fprintf(df, "Package: %s\nVersion: %s\nArchitecture: x86_64\nDescription: %s\n", pkg_name, pkg_ver, pkg_name); fclose(df); }
    /* tar.zst */
    if (!kpm_make_tar_zst(src_dir, pkg_fn)) { fprintf(stderr, "kpm: package creation failed\n"); return; }
    printf("kpm: package created: %s/%s\n", ".", pkg_fn);
}

/* ---------- main ---------- */

int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr, "Использование:\n  kpm list\n  kpm info <пакет>\n  kpm install <файл.kpmpkg> [--root <корень>]\n  kpm remove <имя>\n  kpm verify <имя>\n  kpm pack <каталог> <имя> <версия>\n");
        return 1;
    }
    const char *root = KPM_ROOT;
    if (strcmp(argv[1], "list") == 0) { cmd_list(); }
    else if (strcmp(argv[1], "info") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: kpm info <package>\n"); return 1; }
        cmd_info(argv[2]);
    }
    else if (strcmp(argv[1], "install") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: kpm install <package>\n"); return 1; }
        /* optional --root */
        const char *install_root = (argc >= 4 && strcmp(argv[3], "--root") == 0) ? argv[4] : root;
        cmd_install(argv[2], install_root);
    }
    else if (strcmp(argv[1], "remove") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: kpm remove <name>\n"); return 1; }
        cmd_remove(argv[2], root);
    }
    else if (strcmp(argv[1], "verify") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: kpm verify <name>\n"); return 1; }
        printf("kpm: verify <name> — пока не реализовано\n");
    }
    else if (strcmp(argv[1], "pack") == 0) {
        if (argc < 5) { fprintf(stderr, "Usage: kpm pack <src_dir> <name> <ver>\n"); return 1; }
        cmd_pack(argv[2], argv[3], argv[4]);
    }
    else { fprintf(stderr, "Unknown: %s\n", argv[1]); return 1; }
    return 0;
}