/*
 * Zero threads, zero locks, zero mutable globals -- enforced rather than
 * asserted in prose.
 *
 * "No file-scope mutable globals" is this library's first design constraint,
 * and it has been broken twice: a pluggable allocator's function-pointer table,
 * and a once-guard in the SIGPIPE helper. Both were removed. This test is what
 * keeps the next one from arriving unnoticed.
 *
 * It reads the compiled objects rather than the source, so a macro, an #ifdef,
 * or a declaration that never becomes storage cannot fool it. A symbol counts
 * as mutable only if it lands in .data or .bss. It does not count in .rodata or
 * .data.rel.ro -- the latter is writable only until the loader relocates it,
 * which is how the transport vtables stay const.
 *
 * The other two thirds of the rule are read from the same symbol table: an
 * undefined symbol is something this object calls, so a reference to
 * pthread_mutex_lock / uv_thread_create / __atomic_* is a thread or a lock
 * entering the library. Those have no storage to inspect, which is why the
 * globals check alone could not see them. A raw futex syscall or inline asm
 * would evade this; every ordinary threading API would not.
 *
 * objdump does the reading. Parsing its text is boring and works everywhere a
 * C compiler does; parsing ELF byte offsets in here would not.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Names an object may not reference: the threading, locking and atomic entry
 * points an implementation would use if it quietly stopped being
 * single-threaded. Prefixes, not exact names, so whole families are covered
 * (pthread_mutex_init/lock/unlock, uv_rwlock_rdlock, ...). */
static int is_forbidden_reference(const char* name) {
    static const char* const forbidden[] = {
        "pthread_", "thrd_",   "mtx_",     "cnd_",
        "uv_thread_", "uv_mutex_", "uv_rwlock_", "uv_sem_", "uv_cond_",
        "uv_once",    "uv_key_", "__atomic_", "__sync_",
    };
    for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
        size_t len = strlen(forbidden[i]);
        if (strncmp(name, forbidden[i], len) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Run objdump -t on one object and report any symbol sitting in a mutable
 * section. Returns the number of violations found. */
static int violations_in(const char* object_path, const char* label, int* saw_symbols) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "objdump -t '%s' 2>/dev/null", object_path);

    FILE* pipe = popen(cmd, "r");
    if (!pipe) {
        printf("FAIL: cannot run objdump on %s\n", object_path);
        return -1;
    }

    int violations = 0;
    char line[1024];
    while (fgets(line, sizeof(line), pipe)) {
        char section[64];
        unsigned long long size = 0;
        char name[256];
        char flags[32];

        /* Undefined symbols print as "<addr> *UND* <value> <name>" -- no
         * section column -- so the six-field parse below would reject them.
         * They matter anyway: undefined means this object calls it, which is
         * where a thread or a lock shows up (it has no storage to inspect). */
        if (strstr(line, "*UND*")) {
            char* last_space = strrchr(line, ' ');
            if (last_space &&
                sscanf(last_space + 1, "%255s", name) == 1 &&
                is_forbidden_reference(name)) {
                printf("FAIL: %s references %s\n", label, name);
                violations++;
            }
            continue;
        }

        /* Format: "<addr> <flags> <section> <size> <name>".
         * Only defined, local-or-global object symbols matter; l (local) is
         * fine -- a static is still file-scope. */
        /* "<addr> <flags> <kind> <section> <size> <name>" -- the kind column
         * is O (object) or F (func); skipping it is what makes this read the
         * section rather than treating it as the size. */
        int fields = sscanf(line, "%*s %31s %*s %63s %llx %255s",
                            flags, section, &size, name);
        if (fields != 4) continue;

        /* Compiler-injected instrumentation counters are not library state:
         * a --coverage build puts __gcov* (GCC) or __llvm_prf_* / __profd_*
         * / __profc_* / __covrec_* (Clang) in .bss for every function. The
         * invariant is about what the library itself keeps, so a coverage
         * build must not turn this check red. */
        if (strncmp(name, "__gcov", 6) == 0 ||
            strncmp(name, "__llvm_prf", 10) == 0 ||
            strncmp(name, "__profd_", 8) == 0 ||
            strncmp(name, "__profc_", 8) == 0 ||
            strncmp(name, "__covrec_", 9) == 0) {
            continue;
        }

        /* .data.rel.ro is read-only after relocation, so it is deliberately
         * absent: a const vtable belongs there. */
        (*saw_symbols)++;
        int mutable = (strcmp(section, ".data") == 0) ||
                      (strcmp(section, ".bss") == 0);
        if (mutable && size > 0) {
            printf("FAIL: %s: %s (%llu bytes) is in %s\n", label, name, size, section);
            violations++;
        }
    }
    pclose(pipe);
    return violations;
}

int main(int argc, char** argv) {
    printf("=== Zero mutable globals ===\n");

    if (argc < 2) {
        printf("FAIL: no object files given; the check proved nothing\n");
        return 1;
    }

    /* CMake hands $<TARGET_OBJECTS:uvrpc> over as one semicolon-joined
     * string, so each argument may carry several paths. */
    int violations = 0;
    int objects = 0;
    int unreadable = 0;
    for (int i = 1; i < argc; i++) {
        char* list = strdup(argv[i]);
        for (char* path = strtok(list, ";"); path; path = strtok(NULL, ";")) {
            int saw = 0;
            int v = violations_in(path, path, &saw);
            if (v < 0) return 1;
            if (saw == 0) {
                /* objdump on a missing file says nothing and exits 0, so an
                 * unreadable object would otherwise pass silently -- a check
                 * that cannot fail is worse than no check. */
                printf("FAIL: %s produced no symbol table\n", path);
                unreadable++;
            }
            violations += v;
            objects++;
        }
        free(list);
    }

    if (unreadable > 0) return 1;

    if (violations == 0) {
        printf("[PASS] %d translation units, no file-scope mutable state, "
               "no thread or lock references\n", objects);
        return 0;
    }
    printf("%d violation(s). Threads, locks and file-scope mutable globals are\n"
           "the three things this library does not have.\n", violations);
    return 1;
}
