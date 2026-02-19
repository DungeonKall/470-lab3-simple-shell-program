#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <ctype.h>
#include <errno.h>

#define MAX_LINE 1024
#define MAX_TOKENS 128

// tiny helper to duplicate a string
static char *xstrdup(const char *s) {
    char *p = malloc(strlen(s) + 1);
    if (!p) {
        perror("malloc");
        exit(1);
    }
    strcpy(p, s);
    return p;
}

// tokenize the input line
// split on whitespace, treat <, >, >> as their own tokens
static int tokenize(const char *line, char *tokens[], int max_tokens) {
    int count = 0;
    int i = 0;
    int n = (int)strlen(line);

    while (i < n) {
        // skip spaces/tabs/newlines
        while (i < n && isspace((unsigned char)line[i])) {
            i++;
        }
        if (i >= n) break;

        if (count >= max_tokens - 1) {
            // leave room for NULL later
            break;
        }

        // handle quoted string "hello world"
        if (line[i] == '"') {
            i++; // skip opening quote
            int start = i;
            while (i < n && line[i] != '"') {
                i++;
            }
            int len = i - start;

            char *tmp = malloc((size_t)len + 1);
            if (!tmp) {
                perror("malloc");
                exit(1);
            }
            memcpy(tmp, &line[start], (size_t)len);
            tmp[len] = '\0';

            tokens[count++] = tmp;

            if (i < n && line[i] == '"') {
                i++; // skip closing quote
            }
            continue;
        }

        // handle redirection tokens >>, >, <
        if (line[i] == '>') {
            if (i + 1 < n && line[i + 1] == '>') {
                tokens[count++] = xstrdup(">>");
                i += 2;
            } else {
                tokens[count++] = xstrdup(">");
                i += 1;
            }
            continue;
        }

        if (line[i] == '<') {
            tokens[count++] = xstrdup("<");
            i += 1;
            continue;
        }

        // normal word read until whitespace or special char
        int start = i;
        while (i < n &&
               !isspace((unsigned char)line[i]) &&
               line[i] != '<' &&
               line[i] != '>') {
            i++;
        }
        int len = i - start;

        char *tmp = malloc((size_t)len + 1);
        if (!tmp) {
            perror("malloc");
            exit(1);
        }
        memcpy(tmp, &line[start], (size_t)len);
        tmp[len] = '\0';

        tokens[count++] = tmp;
    }

    tokens[count] = NULL;
    return count;
}

static void free_tokens(char *tokens[], int count) {
    for (int i = 0; i < count; i++) {
        free(tokens[i]);
    }
}

// run cd in the parent
static void run_cd(char *argv[]) {
    const char *target = argv[1];

    if (!target) {
        target = getenv("HOME");
        if (!target) target = "/";
    }

    if (chdir(target) != 0) {
        // perror prints why it failed
        perror("cd");
    }
}

// set up i/o redirection in the child
static void setup_redirection(const char *in_file, const char *out_file, int append) {
    if (in_file) {
        int fd = open(in_file, O_RDONLY);
        if (fd < 0) {
            perror("open input");
            exit(1);
        }
        if (dup2(fd, STDIN_FILENO) < 0) {
            perror("dup2 input");
            close(fd);
            exit(1);
        }
        close(fd);
    }

    if (out_file) {
        int flags = O_WRONLY | O_CREAT;
        if (append) {
            flags |= O_APPEND;
        } else {
            flags |= O_TRUNC;
        }

        int fd = open(out_file, flags, 0644);
        if (fd < 0) {
            perror("open output");
            exit(1);
        }
        if (dup2(fd, STDOUT_FILENO) < 0) {
            perror("dup2 output");
            close(fd);
            exit(1);
        }
        close(fd);
    }
}

int main(void) {
    char line[MAX_LINE];

    while (1) {
        printf("myshell> ");
        fflush(stdout);

        if (!fgets(line, sizeof(line), stdin)) {
            // ctrl+d ends input
            break;
        }

        // strip trailing newline
        line[strcspn(line, "\n")] = 0;

        // ignore empty input
        if (line[0] == '\0') {
            continue;
        }

        // step 1 tokenize
        char *tokens[MAX_TOKENS];
        int token_count = tokenize(line, tokens, MAX_TOKENS);

        if (token_count == 0) {
            continue;
        }

        // step 2 build argv and find redirection info
        char *argv[MAX_TOKENS];
        int argc = 0;

        const char *in_file = NULL;
        const char *out_file = NULL;
        int append = 0;

        for (int i = 0; i < token_count; i++) {
            if (strcmp(tokens[i], "<") == 0) {
                if (i + 1 >= token_count) {
                    fprintf(stderr, "myshell: missing file after <\n");
                    argc = 0;
                    break;
                }
                in_file = tokens[i + 1];
                i++; // skip filename token
            } else if (strcmp(tokens[i], ">") == 0) {
                if (i + 1 >= token_count) {
                    fprintf(stderr, "myshell: missing file after >\n");
                    argc = 0;
                    break;
                }
                out_file = tokens[i + 1];
                append = 0;
                i++; // skip filename token
            } else if (strcmp(tokens[i], ">>") == 0) {
                if (i + 1 >= token_count) {
                    fprintf(stderr, "myshell: missing file after >>\n");
                    argc = 0;
                    break;
                }
                out_file = tokens[i + 1];
                append = 1;
                i++; // skip filename token
            } else {
                argv[argc++] = tokens[i];
            }
        }

        argv[argc] = NULL;

        // if parsing failed or user typed only redirection, skip
        if (argc == 0) {
            free_tokens(tokens, token_count);
            continue;
        }

        // step 3 built ins for parent operation
        if (strcmp(argv[0], "exit") == 0) {
            free_tokens(tokens, token_count);
            break;
        }

        if (strcmp(argv[0], "cd") == 0) {
            run_cd(argv);
            free_tokens(tokens, token_count);
            continue;
        }

        // step 4 external command fork and  execvp
        pid_t pid = fork();

        if (pid < 0) {
            perror("fork");
            free_tokens(tokens, token_count);
            continue;
        }

        if (pid == 0) {
            // child do redirection then exec
            setup_redirection(in_file, out_file, append);

            execvp(argv[0], argv);

            // execvp only returns on error
            perror("execvp");
            exit(1);
        } else {
            // parent wait for child to finish
            int status = 0;
            if (waitpid(pid, &status, 0) < 0) {
                perror("waitpid");
            }
        }

        // step 5 cleanup token memory
        free_tokens(tokens, token_count);
    }

    // prints to confirm exit
    printf("\nmyshell exiting with status 0\n");
    return 0;
}
