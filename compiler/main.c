#include "vex_check.h"
#include "vex_emit_c.h"
#include "vex_lex.h"
#include "vex_parse.h"

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct VexStrVec {
    string *items;
    bytes   count;
    bytes   cap;
} VexStrVec;

static fn VexStrVec_push(VexCompilerArena *arena, VexStrVec *vec, string item)
{
    if ((*vec).count == (*vec).cap) {
        bytes next = (*vec).cap > 0u ? (*vec).cap * 2u : 16u;
        (*vec).items = (string*) VexCompilerArena_grow(
            arena, (*vec).items,
            (*vec).cap * sizeof(string),
            next * sizeof(string));
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static bool VexStrVec_contains(readonly VexStrVec *vec, string item)
{
    for (bytes i = 0u; i < (*vec).count; i++) {
        if (strcmp((*vec).items[i], item) == 0) {
            return true;
        }
    }
    return false;
}

static char *VexCli_readFile(VexCompilerArena *arena, string path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return nullptr;
    }

    (discard) fseek(f, 0, SEEK_END);
    i64 sz = ftell(f);
    (discard) fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        fclose(f);
        return nullptr;
    }

    char *buf = (char*) VexCompilerArena_alloc(arena, (bytes) sz + 1u);
    if (!buf) {
        fclose(f);
        return nullptr;
    }

    bytes n = fread(buf, 1u, (bytes) sz, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static bool VexCli_isBuiltinSkip(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Chars");
}

static bool VexCli_fileExists(string path)
{
    return access(path, R_OK) == 0;
}

static bool VexCli_needsRebuild(string srcPath, string hdrPath, string objPath)
{
    struct stat srcSt;
    struct stat hdrSt;
    struct stat objSt;
    if (stat(objPath, &objSt) != 0) {
        return true;
    }
    if (stat(srcPath, &srcSt) != 0) {
        return true;
    }
    if (srcSt.st_mtime > objSt.st_mtime) {
        return true;
    }
    if (hdrPath && stat(hdrPath, &hdrSt) == 0 && hdrSt.st_mtime > objSt.st_mtime) {
        return true;
    }
    return false;
}

static bool VexCli_endsWith(string s, string suffix)
{
    bytes sl = strlen(s);
    bytes su = strlen(suffix);
    if (sl < su) {
        return false;
    }
    return strcmp(s + (sl - su), suffix) == 0;
}

static string VexCli_dupStr(VexCompilerArena *arena, string s)
{
    bytes len = strlen(s);
    char *copy = (char*) VexCompilerArena_alloc(arena, len + 1u);
    memcpy(copy, s, len + 1u);
    return copy;
}

static i32 VexCli_exec(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

static fn VexCli_mkdirRecursive(string dir)
{
    char tmp[1024];
    bytes len = strlen(dir);
    if (len == 0u || len >= sizeof(tmp)) {
        return;
    }
    memcpy(tmp, dir, len + 1u);
    for (bytes i = 1u; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            (discard) mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    (discard) mkdir(tmp, 0755);
}

static bool VexCli_resolveImportPath(VexCompilerArena *arena, string fromFile,
                                     readonly VexStrVec *stdlibDirs, VexImport imp, string *outPath)
{
    char cand[1024];

    string slash = strrchr(fromFile, '/');
    if (slash) {
        bytes dirLen = (bytes) (slash - fromFile);
        snprintf(cand, sizeof(cand), "%.*s/%.*s.vex",
                 (i32) dirLen, fromFile,
                 (i32) imp.className.len, imp.className.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    } else {
        snprintf(cand, sizeof(cand), "%.*s.vex", (i32) imp.className.len, imp.className.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    }

    char relPath[512];
    bytes pos = 0u;
    for (bytes i = 0u; i < imp.path.len && pos + 6u < sizeof(relPath); i++) {
        relPath[pos] = imp.path.data[i] == '.' ? '/' : imp.path.data[i];
        pos = pos + 1u;
    }
    memcpy(relPath + pos, ".vex", 5u);

    if (VexCli_fileExists(relPath)) {
        *outPath = VexCli_dupStr(arena, relPath);
        return true;
    }

    for (bytes s = 0u; s < (*stdlibDirs).count; s++) {
        string stdlibDir = (*stdlibDirs).items[s];
        snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        if (imp.path.len > 4u && memcmp(imp.path.data, "vex.", 4u) == 0) {
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
        }
        if (imp.path.len > 5u && memcmp(imp.path.data, "core.", 5u) == 0) {
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 5);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
        }
    }

    return false;
}

static fn VexCli_printUsage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "  vexc lex   <file.vex>\n"
            "  vexc parse <file.vex>\n"
            "  vexc check [-L <pkg_root> ...] <file1.vex> [file2.vex ...]\n"
            "  vexc emit  [-o <out_dir>] [-L <pkg_root> ...] [--debug] <file1.vex> ...\n"
            "  vexc build [-o <bin|lib.a>] [--lib] [--emit-dir <dir>] [--obj-dir <dir>]\n"
            "             [-I <dir> ...] [-L <pkg_root> ...] [--cc-file <file.c|.m> ...]\n"
            "             [-l <lib> ...] [-framework <Name> ...] [--debug] [--sanitize] <file1.vex> ...\n"
            "  vexc run   [same build flags] <Main.vex> ...\n");
}

static bool VexCli_compileObj(VexCompilerArena *arena, string srcPath, string hdrPath, string objPath,
                              string runtimeDir, string genDir,
                              readonly VexStrVec *incDirs, bool isDebug, bool isSanitize)
{
    if (!VexCli_needsRebuild(srcPath, hdrPath, objPath)) {
        return true;
    }

    VexStrVec args;
    memset(&args, 0, sizeof(VexStrVec));
    VexStrVec_push(arena, &args, "cc");
    VexStrVec_push(arena, &args, VexCli_endsWith(srcPath, ".m") ? "-std=gnu23" : "-std=c23");
    VexStrVec_push(arena, &args, isDebug ? "-O0" : "-O2");
    if (isDebug) {
        VexStrVec_push(arena, &args, "-g");
        VexStrVec_push(arena, &args, "-DVEX_DEBUG");
    }
    if (isSanitize) {
        VexStrVec_push(arena, &args, "-fsanitize=address,undefined");
        VexStrVec_push(arena, &args, "-fno-omit-frame-pointer");
    }
    VexStrVec_push(arena, &args, "-Wall");
    VexStrVec_push(arena, &args, "-Wextra");
    VexStrVec_push(arena, &args, "-Wno-parentheses-equality");
    VexStrVec_push(arena, &args, "-Wno-unused-value");
    VexStrVec_push(arena, &args, "-I");
    VexStrVec_push(arena, &args, runtimeDir);
    VexStrVec_push(arena, &args, "-I");
    VexStrVec_push(arena, &args, genDir);
    for (bytes i = 0u; i < (*incDirs).count; i++) {
        VexStrVec_push(arena, &args, "-I");
        VexStrVec_push(arena, &args, (*incDirs).items[i]);
    }
    VexStrVec_push(arena, &args, "-c");
    VexStrVec_push(arena, &args, srcPath);
    VexStrVec_push(arena, &args, "-o");
    VexStrVec_push(arena, &args, objPath);
    VexStrVec_push(arena, &args, nullptr);

    i32 rc = VexCli_exec((char *const *) args.items);
    if (rc != 0) {
        fprintf(stderr, "vexc: C23 compile failed for '%s' (exit %d)\n", srcPath, rc);
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        VexCli_printUsage();
        return 1;
    }

    VexCompilerArena arena;
    if (!VexCompilerArena_init(&arena, VEXC_ARENA_CAP)) {
        fprintf(stderr, "vexc: failed to initialize compiler arena\n");
        return 1;
    }

    string cmd = argv[1];

    if (strcmp(cmd, "lex") == 0) {
        char *src = VexCli_readFile(&arena, argv[2]);
        if (!src) {
            fprintf(stderr, "vexc: cannot open '%s'\n", argv[2]);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexTokenList toks;
        bool ok = vex_lex_all(&arena, src, argv[2], &toks);
        for (bytes i = 0u; i < toks.count; i++) {
            printf("%4u:%-3u %-14s '%.*s'\n",
                   toks.items[i].line, toks.items[i].col,
                   vex_token_kind_name(toks.items[i].kind),
                   (i32) toks.items[i].len, toks.items[i].start);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "parse") == 0) {
        char *src = VexCli_readFile(&arena, argv[2]);
        if (!src) {
            fprintf(stderr, "vexc: cannot open '%s'\n", argv[2]);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexTokenList toks;
        if (!vex_lex_all(&arena, src, argv[2], &toks)) {
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexFile file;
        bool ok = vex_parse_file(&arena, &toks, argv[2], src, &file);
        if (ok) {
            vex_file_dump_ast(&file);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    string outArg = nullptr;
    string emitDir = nullptr;
    string objDir = nullptr;
    string runtimeDir = VexCli_fileExists("language/runtime/vex_runtime.h")
                            ? "language/runtime"
                            : (VexCli_fileExists("../language/runtime/vex_runtime.h")
                               ? "../language/runtime" : "runtime");
    bool isDebug = false;
    bool isSanitize = false;
    bool isLib = false;

    VexStrVec stdlibDirs;
    VexStrVec incDirs;
    VexStrVec ccFiles;
    VexStrVec linkLibs;
    VexStrVec frameworks;
    VexStrVec inputPaths;
    memset(&stdlibDirs, 0, sizeof(VexStrVec));
    memset(&incDirs, 0, sizeof(VexStrVec));
    memset(&ccFiles, 0, sizeof(VexStrVec));
    memset(&linkLibs, 0, sizeof(VexStrVec));
    memset(&frameworks, 0, sizeof(VexStrVec));
    memset(&inputPaths, 0, sizeof(VexStrVec));

    for (i32 i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            i = i + 1;
            outArg = argv[i];
        } else if (strcmp(argv[i], "--emit-dir") == 0 && i + 1 < argc) {
            i = i + 1;
            emitDir = argv[i];
        } else if (strcmp(argv[i], "--obj-dir") == 0 && i + 1 < argc) {
            i = i + 1;
            objDir = argv[i];
        } else if (strcmp(argv[i], "-I") == 0 && i + 1 < argc) {
            i = i + 1;
            char rtCand[1024];
            snprintf(rtCand, sizeof(rtCand), "%s/vex_runtime.h", argv[i]);
            if (VexCli_fileExists(rtCand)) {
                runtimeDir = argv[i];
            } else {
                VexStrVec_push(&arena, &incDirs, argv[i]);
            }
        } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            i = i + 1;
            VexStrVec_push(&arena, &stdlibDirs, argv[i]);
        } else if (strcmp(argv[i], "--cc-file") == 0 && i + 1 < argc) {
            i = i + 1;
            VexStrVec_push(&arena, &ccFiles, argv[i]);
        } else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            i = i + 1;
            VexStrVec_push(&arena, &linkLibs, argv[i]);
        } else if (strcmp(argv[i], "-framework") == 0 && i + 1 < argc) {
            i = i + 1;
            VexStrVec_push(&arena, &frameworks, argv[i]);
        } else if (strcmp(argv[i], "--debug") == 0) {
            isDebug = true;
        } else if (strcmp(argv[i], "--sanitize") == 0) {
            isSanitize = true;
        } else if (strcmp(argv[i], "--lib") == 0) {
            isLib = true;
        } else {
            VexStrVec_push(&arena, &inputPaths, argv[i]);
        }
    }

    if (stdlibDirs.count == 0u) {
        string defStdlib = "core";
        if (VexCli_fileExists("core/lang/Console.vex")) {
            defStdlib = ".";
        } else if (VexCli_fileExists("../core/lang/Console.vex")) {
            defStdlib = "..";
        } else if (VexCli_fileExists("language/vex/lang/Console.vex")) {
            defStdlib = "language/vex";
        }
        VexStrVec_push(&arena, &stdlibDirs, defStdlib);
    }

    if (inputPaths.count == 0u) {
        VexCli_printUsage();
        VexCompilerArena_destroy(&arena);
        return 1;
    }

    VexFile *files = nullptr;
    bytes fileCount = 0u;
    bytes fileCap = 0u;
    bool ok = true;

    for (bytes idx = 0u; idx < inputPaths.count && ok; idx++) {
        string path = inputPaths.items[idx];
        char *src = VexCli_readFile(&arena, path);
        if (!src) {
            fprintf(stderr, "vexc: cannot open '%s'\n", path);
            ok = false;
            break;
        }
        VexTokenList toks;
        if (!vex_lex_all(&arena, src, path, &toks)) {
            ok = false;
            break;
        }
        if (fileCount == fileCap) {
            bytes next = fileCap > 0u ? fileCap * 2u : 32u;
            files = (VexFile*) VexCompilerArena_grow(
                &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
            fileCap = next;
        }
        if (!vex_parse_file(&arena, &toks, path, src, &files[fileCount])) {
            ok = false;
            break;
        }
        readonly VexFile *curFile = &files[fileCount];
        fileCount = fileCount + 1u;

        for (bytes impIdx = 0u; impIdx < (*curFile).importCount; impIdx++) {
            VexImport imp = (*curFile).imports[impIdx];
            if (VexCli_isBuiltinSkip(imp.className)) {
                continue;
            }
            bool alreadyLoaded = false;
            for (bytes k = 0u; k < fileCount; k++) {
                if (VexStr_equals(files[k].className, imp.className)) {
                    alreadyLoaded = true;
                    break;
                }
            }
            if (alreadyLoaded) {
                continue;
            }
            string resolved = nullptr;
            if (VexCli_resolveImportPath(&arena, path, &stdlibDirs, imp, &resolved)) {
                if (!VexStrVec_contains(&inputPaths, resolved)) {
                    VexStrVec_push(&arena, &inputPaths, resolved);
                }
            }
        }
    }

    if (ok) {
        ok = vex_check_program(&arena, files, fileCount);
    }

    if (ok && strcmp(cmd, "check") == 0) {
        printf("vexc: checked %zu file(s) -- OK\n", fileCount);
    } else if (ok && strcmp(cmd, "emit") == 0) {
        string dir = outArg ? outArg : (emitDir ? emitDir : "build/gen");
        VexCli_mkdirRecursive(dir);
        ok = vex_emit_c_program(&arena, files, fileCount, dir, isDebug);
        if (ok) {
            printf("vexc: emitted C23 for %zu file(s) into '%s'\n", fileCount, dir);
        }
    } else if (ok && (strcmp(cmd, "build") == 0 || strcmp(cmd, "run") == 0)) {
        string bin = outArg ? outArg : (isLib ? "build/libvex.a" : "build/vex_out");
        string genDir = emitDir ? emitDir : "build/gen";
        string defaultODir = "build/obj/rel";
        if (isDebug && isSanitize) {
            defaultODir = "build/obj/dbg_san";
        } else if (isDebug) {
            defaultODir = "build/obj/dbg";
        } else if (isSanitize) {
            defaultODir = "build/obj/rel_san";
        }
        string oDir = objDir ? objDir : defaultODir;
        VexCli_mkdirRecursive(genDir);
        VexCli_mkdirRecursive(oDir);

        ok = vex_emit_c_program(&arena, files, fileCount, genDir, isDebug);
        if (ok) {
            VexStrVec objFiles;
            memset(&objFiles, 0, sizeof(VexStrVec));

            char rtSrc[1024];
            char rtHdr[1024];
            char rtObj[1024];
            snprintf(rtSrc, sizeof(rtSrc), "%s/vex_runtime.c", runtimeDir);
            snprintf(rtHdr, sizeof(rtHdr), "%s/vex_runtime.h", runtimeDir);
            snprintf(rtObj, sizeof(rtObj), "%s/vex_runtime.o", oDir);
            if (!VexCli_compileObj(&arena, VexCli_dupStr(&arena, rtSrc),
                                   VexCli_dupStr(&arena, rtHdr),
                                   VexCli_dupStr(&arena, rtObj),
                                   runtimeDir, genDir, &incDirs, isDebug, isSanitize)) {
                ok = false;
            } else {
                VexStrVec_push(&arena, &objFiles, VexCli_dupStr(&arena, rtObj));
            }

            for (bytes i = 0u; i < fileCount && ok; i++) {
                if (VexCli_isBuiltinSkip(files[i].className)) {
                    continue;
                }
                char cPath[1024];
                char hPath[1024];
                char oPath[1024];
                snprintf(cPath, sizeof(cPath), "%s/vex_gen_%.*s.c",
                         genDir, (i32) files[i].className.len, files[i].className.data);
                snprintf(hPath, sizeof(hPath), "%s/vex_gen_%.*s.h",
                         genDir, (i32) files[i].className.len, files[i].className.data);
                snprintf(oPath, sizeof(oPath), "%s/vex_gen_%.*s.o",
                         oDir, (i32) files[i].className.len, files[i].className.data);
                string cDup = VexCli_dupStr(&arena, cPath);
                string hDup = VexCli_dupStr(&arena, hPath);
                string oDup = VexCli_dupStr(&arena, oPath);
                if (!VexCli_compileObj(&arena, cDup, hDup, oDup, runtimeDir, genDir,
                                       &incDirs, isDebug, isSanitize)) {
                    ok = false;
                    break;
                }
                VexStrVec_push(&arena, &objFiles, oDup);
            }

            for (bytes i = 0u; i < ccFiles.count && ok; i++) {
                char oPath[1024];
                snprintf(oPath, sizeof(oPath), "%s/ext_%zu.o", oDir, i);
                string oDup = VexCli_dupStr(&arena, oPath);
                if (!VexCli_compileObj(&arena, ccFiles.items[i], nullptr, oDup, runtimeDir, genDir,
                                       &incDirs, isDebug, isSanitize)) {
                    ok = false;
                    break;
                }
                VexStrVec_push(&arena, &objFiles, oDup);
            }

            if (ok && isLib) {
                VexStrVec arArgs;
                memset(&arArgs, 0, sizeof(VexStrVec));
                VexStrVec_push(&arena, &arArgs, "ar");
                VexStrVec_push(&arena, &arArgs, "rcs");
                VexStrVec_push(&arena, &arArgs, bin);
                for (bytes i = 0u; i < objFiles.count; i++) {
                    VexStrVec_push(&arena, &arArgs, objFiles.items[i]);
                }
                VexStrVec_push(&arena, &arArgs, nullptr);
                if (VexCli_exec((char *const *) arArgs.items) != 0) {
                    fprintf(stderr, "vexc: ar archive failed\n");
                    ok = false;
                } else {
                    printf("vexc: built archive '%s'\n", bin);
                }
            } else if (ok) {
                VexStrVec ldArgs;
                memset(&ldArgs, 0, sizeof(VexStrVec));
                VexStrVec_push(&arena, &ldArgs, "cc");
                if (isSanitize) {
                    VexStrVec_push(&arena, &ldArgs, "-fsanitize=address,undefined");
                }
                VexStrVec_push(&arena, &ldArgs, "-o");
                VexStrVec_push(&arena, &ldArgs, bin);
                for (bytes i = 0u; i < objFiles.count; i++) {
                    VexStrVec_push(&arena, &ldArgs, objFiles.items[i]);
                }
                VexStrVec_push(&arena, &ldArgs, "-lm");
                for (bytes i = 0u; i < linkLibs.count; i++) {
                    char lbuf[256];
                    snprintf(lbuf, sizeof(lbuf), "-l%s", linkLibs.items[i]);
                    VexStrVec_push(&arena, &ldArgs, VexCli_dupStr(&arena, lbuf));
                }
                for (bytes i = 0u; i < frameworks.count; i++) {
                    VexStrVec_push(&arena, &ldArgs, "-framework");
                    VexStrVec_push(&arena, &ldArgs, frameworks.items[i]);
                }
                VexStrVec_push(&arena, &ldArgs, nullptr);

                i32 rc = VexCli_exec((char *const *) ldArgs.items);
                if (rc != 0) {
                    fprintf(stderr, "vexc: link failed (exit %d)\n", rc);
                    ok = false;
                } else if (strcmp(cmd, "run") == 0) {
                    char *const runArgs[] = { (char*) bin, nullptr };
                    i32 runRc = VexCli_exec(runArgs);
                    ok = (runRc == 0);
                } else {
                    printf("vexc: built '%s' (%s%s)\n", bin,
                           isDebug ? "debug" : "pure -O2",
                           isSanitize ? " +asan/ubsan" : "");
                }
            }
        }
    }

    VexCompilerArena_destroy(&arena);
    return ok ? 0 : 1;
}
