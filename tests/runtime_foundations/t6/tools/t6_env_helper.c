/* t6 independent verification helper: observe a child-process environment
 * variable without the empty-value ambiguity of the runtime's own helper.
 * Mode: env-len NAME -> "VALUE <utf8-byte-length>\n" or "MISSING\n".
 * Also supports "exit CODE" for executable-resolution probes.
 * Pure C11 + OS environment API; no dependency on the runtime under test. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#include <io.h>
#include <fcntl.h>
static char* wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* out;
    if (n <= 0) return NULL;
    out = (char*)malloc((size_t)n);
    if (out == NULL) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
    return out;
}
#endif

int main(int argc, char** argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc < 2) return 2;
    if (strcmp(argv[1], "exit") == 0) {
        if (argc < 3) return 2;
        return atoi(argv[2]);
    }
    if (strcmp(argv[1], "env-len") == 0) {
        if (argc < 3) return 2;
#if defined(_WIN32)
        {
            int wn = MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, NULL, 0);
            wchar_t* name;
            DWORD n;
            wchar_t* buf;
            char* utf8;
            if (wn <= 0) return 3;
            name = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
            if (name == NULL) return 3;
            if (MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, name, wn) != wn) {
                free(name);
                return 3;
            }
            SetLastError(0);
            n = GetEnvironmentVariableW(name, NULL, 0);
            if (n == 0) {
                DWORD e = GetLastError();
                free(name);
                if (e == ERROR_ENVVAR_NOT_FOUND) {
                    printf("MISSING\n");
                } else {
                    printf("VALUE 0\n");
                }
                return 0;
            }
            buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
            if (buf == NULL) { free(name); return 3; }
            SetLastError(0);
            {
                DWORD rc = GetEnvironmentVariableW(name, buf, n);
                DWORD e = GetLastError();
                if (rc == 0) {
                    free(buf);
                    free(name);
                    if (e == ERROR_ENVVAR_NOT_FOUND) {
                        printf("MISSING\n");
                        return 0;
                    }
                    if (e == ERROR_SUCCESS) {
                        printf("VALUE 0\n");
                        return 0;
                    }
                    return 3;
                }
            }
            free(name);
            utf8 = wide_to_utf8(buf);
            free(buf);
            if (utf8 == NULL) return 3;
            printf("VALUE %lu\n", (unsigned long)strlen(utf8));
            free(utf8);
            return 0;
        }
#else
        {
            const char* v = getenv(argv[2]);
            if (v == NULL) {
                printf("MISSING\n");
            } else {
                printf("VALUE %lu\n", (unsigned long)strlen(v));
            }
            return 0;
        }
#endif
    }
    return 2;
}
