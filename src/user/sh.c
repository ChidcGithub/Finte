/* Minimal user-space shell for the native Finte ABI.
 *
 * Supports simple pipelines, > and < redirection, and the builtins exit and
 * sync. Commands are native ELF apps in the initrd and are spawned with
 * fork/exec, so this exercises the same process and descriptor path as a
 * normal user shell rather than kernel shell code. */
#include <stdio.h>
#include <string.h>
#include <service.h>
#include <unistd.h>

#define MAX_STAGES 4
#define MAX_ARGS   8

typedef struct command {
    char *argv[MAX_ARGS + 1];
    int argc;
    char *in;
    char *out;
} command_t;

static int g_test_fork_fail_at = -1;
static int g_test_pipe_fail_at = -1;

static int sh_fork(void)
{
    if (g_test_fork_fail_at >= 0) {
        if (g_test_fork_fail_at == 0) {
            g_test_fork_fail_at = -1;
            return -1;
        }
        g_test_fork_fail_at--;
    }
    return fork();
}

static int sh_pipe(int fds[2])
{
    if (g_test_pipe_fail_at >= 0) {
        if (g_test_pipe_fail_at == 0) {
            g_test_pipe_fail_at = -1;
            return -1;
        }
        g_test_pipe_fail_at--;
    }
    return pipe(fds);
}

static void trim_line(char *line)
{
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
        line[--n] = 0;
    }
}

static int tokenize(char *line, char **tokens, int max)
{
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            break;
        }
        if (*p == '|' || *p == '>' || *p == '<') {
            char op = *p++;
            tokens[n++] = op == '|' ? (char *)"|"
                                    : (op == '>' ? (char *)">" : (char *)"<");
            continue;
        }
        char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '|' && *p != '>' &&
               *p != '<') {
            p++;
        }
        if (*p) {
            *p++ = 0;
        }
        tokens[n++] = start;
    }
    return n;
}

static int parse_line(char *line, command_t *cmds, int max_cmds)
{
    char *tokens[64];
    int nt = tokenize(line, tokens, 64);
    int nc = 1;
    for (int i = 0; i < max_cmds; i++) {
        cmds[i].argc = 0;
        cmds[i].in = NULL;
        cmds[i].out = NULL;
    }
    for (int i = 0; i < nt; i++) {
        char *t = tokens[i];
        if (strcmp(t, "|") == 0) {
            if (nc >= max_cmds) {
                return -1;
            }
            nc++;
        } else if (strcmp(t, ">") == 0 || strcmp(t, "<") == 0) {
            if (i + 1 >= nt) {
                return -1;
            }
            if (t[0] == '>') {
                cmds[nc - 1].out = tokens[++i];
            } else {
                cmds[nc - 1].in = tokens[++i];
            }
        } else {
            if (cmds[nc - 1].argc >= MAX_ARGS) {
                return -1;
            }
            cmds[nc - 1].argv[cmds[nc - 1].argc++] = t;
        }
    }
    for (int i = 0; i < nc; i++) {
        if (cmds[i].argc == 0) {
            return -1;
        }
        cmds[i].argv[cmds[i].argc] = NULL;
    }
    return nc;
}

static int resolve_app(const char *name, char *out, size_t cap)
{
    size_t n = strlen(name);
    if (n + 5 >= cap) {
        return -1;
    }
    if (strchr(name, '.')) {
        strcpy(out, name);
        return 0;
    }
    out[0] = 0;
    if (strcmp(name, "ucat") == 0) {
        strcpy(out, "ucat.elf");
    } else if (strcmp(name, "wc") == 0) {
        strcpy(out, "wc.elf");
    } else {
        strcpy(out, name);
        strcat(out, ".elf");
    }
    return 0;
}

static void close_pipe_set(int pipes[MAX_STAGES][2], int count)
{
    for (int i = 0; i < count; i++) {
        if (pipes[i][0] >= 0) {
            close(pipes[i][0]);
            pipes[i][0] = -1;
        }
        if (pipes[i][1] >= 0) {
            close(pipes[i][1]);
            pipes[i][1] = -1;
        }
    }
}

static void abort_children(int *pids, int count)
{
    for (int i = 0; i < count; i++) {
        if (pids[i] > 0) {
            kill(pids[i], SIGKILL);
        }
    }
    for (int i = 0; i < count; i++) {
        if (pids[i] > 0) {
            int status = 0;
            while (waitpid(pids[i], &status, 0) < 0) {
                if (kill(pids[i], SIGKILL) != 0) {
                    break;
                }
            }
            pids[i] = -1;
        }
    }
}

static int run_pipeline(command_t *cmds, int ncmds)
{
    int pipes[MAX_STAGES][2];
    for (int i = 0; i < MAX_STAGES; i++) {
        pipes[i][0] = -1;
        pipes[i][1] = -1;
    }
    for (int i = 0; i + 1 < ncmds; i++) {
        if (sh_pipe(pipes[i]) != 0) {
            fprintf(stderr, "sh: pipe failed\n");
            close_pipe_set(pipes, i);
            return 1;
        }
    }
    int pids[MAX_STAGES];
    for (int i = 0; i < MAX_STAGES; i++) {
        pids[i] = -1;
    }
    for (int i = 0; i < ncmds; i++) {
        int pid = sh_fork();
        if (pid < 0) {
            fprintf(stderr, "sh: fork failed\n");
            /* Close our pipe endpoints first so children waiting for EOF/space
             * cannot remain blocked, then terminate and reap every child that
             * already started. */
            close_pipe_set(pipes, ncmds - 1);
            abort_children(pids, i);
            return 1;
        }
        if (pid == 0) {
            if (i > 0 && dup2(pipes[i - 1][0], 0) < 0) {
                _exit(126);
            }
            if (i + 1 < ncmds && dup2(pipes[i][1], 1) < 0) {
                _exit(126);
            }
            if (cmds[i].in) {
                int fd = open(cmds[i].in, O_RDONLY);
                if (fd < 0 || dup2(fd, 0) < 0) {
                    fprintf(stderr, "sh: cannot open %s\n", cmds[i].in);
                    _exit(126);
                }
                close(fd);
            }
            if (cmds[i].out) {
                int fd = open(cmds[i].out,
                              O_WRONLY | O_CREAT | O_TRUNC);
                if (fd < 0) {
                    fprintf(stderr, "sh: cannot create %s\n", cmds[i].out);
                    _exit(126);
                }
                if (dup2(fd, 1) < 0) {
                    fprintf(stderr, "sh: cannot redirect %s\n", cmds[i].out);
                    _exit(126);
                }
                close(fd);
            }
            for (int j = 0; j + 1 < ncmds; j++) {
                if (pipes[j][0] >= 0) {
                    close(pipes[j][0]);
                }
                if (pipes[j][1] >= 0) {
                    close(pipes[j][1]);
                }
            }
            /* Children keep only read authority on their namespace view;
             * redirection opens were done above with the shell's rights. */
            (void)cap_mask_type(CAP_TYPE_NAMESPACE, 1u);
            char path[64];
            if (resolve_app(cmds[i].argv[0], path, sizeof(path)) != 0) {
                fprintf(stderr, "sh: %s: not found\n", cmds[i].argv[0]);
                _exit(127);
            }
            exec_args(path, cmds[i].argv, cmds[i].argc);
            fprintf(stderr, "sh: %s: exec failed\n", cmds[i].argv[0]);
            _exit(127);
        }
        pids[i] = pid;
    }
    close_pipe_set(pipes, ncmds - 1);
    int result = 0;
    for (int i = 0; i < ncmds; i++) {
        int status = 0;
        if (waitpid(pids[i], &status, 0) < 0) {
            result = 1;
        } else if (status != 0) {
            result = 1;
        }
    }
    return result;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    fputs("Finte user shell (native)\n", stdout);
    char line[256];
    int status = 0;
    for (;;) {
        fputs("sh> ", stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            break;
        }
        trim_line(line);
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p) {
            continue;
        }
        if (strcmp(p, "exit") == 0) {
            break;
        }
        if (strcmp(p, "sync") == 0) {
            if (sync() != 0) {
                fputs("sh: sync failed\n", stderr);
                status = 1;
            }
            continue;
        }
        if (strncmp(p, "__test-fork-fail ", 17) == 0 &&
            p[17] >= '0' && p[17] <= '9' && p[18] == 0) {
            g_test_fork_fail_at = p[17] - '0';
            continue;
        }
        if (strncmp(p, "__test-pipe-fail ", 17) == 0 &&
            p[17] >= '0' && p[17] <= '9' && p[18] == 0) {
            g_test_pipe_fail_at = p[17] - '0';
            continue;
        }
        command_t cmds[MAX_STAGES];
        int ncmds = parse_line(p, cmds, MAX_STAGES);
        if (ncmds < 0) {
            fputs("sh: syntax error\n", stderr);
            status = 2;
            continue;
        }
        status = run_pipeline(cmds, ncmds);
    }
    return status;
}
