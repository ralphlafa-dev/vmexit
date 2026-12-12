/*
 * init.c - PID 1 for the Linux guest: mounts the basics and runs a tiny shell
 *
 * Linked statically, because the initramfs contains nothing but this program.
 */
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define MAX_ARGS         16
#define MAX_LINE         4096   /* the tty's own limit for one line */
#define POLL_INTERVAL_MS 500

static void mount_fs(const char *type, const char *dir)
{
    mkdir(dir, 0755);
    /* devtmpfs may already be mounted by the kernel, so errors are only reported */
    if (mount(type, dir, type, 0, NULL) < 0)
        perror(dir);
}

static void open_console(void)
{
    int fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    if (fd < 0) {
        perror("/dev/ttyS0");
        return;
    }
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2)
        close(fd);
}

/* Wait for a line of input. Returns 0 once the line has hung up, which is how
 * the VMM reports the end of its input, and everything buffered was read. */
static int wait_for_input(void)
{
    struct pollfd pfd = { .fd = 0, .events = POLLIN };
    for (;;) {
        int bits;
        int carrier = ioctl(0, TIOCMGET, &bits) < 0 || (bits & TIOCM_CD);
        /* Check the carrier before polling, so no late input is missed */
        if (poll(&pfd, 1, POLL_INTERVAL_MS) > 0)
            return 1;
        if (!carrier)
            return 0;
    }
}

static void cmd_ls(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) {
        perror(path);
        return;
    }
    struct dirent *e;
    while ((e = readdir(dir)))
        if (e->d_name[0] != '.')
            printf("%s%s\n", e->d_name, e->d_type == DT_DIR ? "/" : "");
    closedir(dir);
}

static void cmd_cat(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return;
    }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        fwrite(buf, 1, n, stdout);
    if (ferror(f))
        perror(path);
    fclose(f);
}

static void cmd_uname(void)
{
    struct utsname u;
    if (uname(&u) == 0)
        printf("%s %s %s %s\n", u.sysname, u.release, u.version, u.machine);
}

static void run_program(char **argv)
{
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        execv(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    waitpid(pid, NULL, 0);
}

/* Returns 0 when the shell should end */
static int run_command(char *line)
{
    char *argv[MAX_ARGS + 1];
    int argc = 0;
    for (char *tok = strtok(line, " \t\n"); tok && argc < MAX_ARGS; tok = strtok(NULL, " \t\n"))
        argv[argc++] = tok;
    argv[argc] = NULL;
    if (argc == 0)
        return 1;

    if (strcmp(argv[0], "poweroff") == 0 || strcmp(argv[0], "exit") == 0)
        return 0;
    else if (strcmp(argv[0], "help") == 0)
        puts("commands: help ls [dir] cat <file> echo uname poweroff, or /path/to/program");
    else if (strcmp(argv[0], "ls") == 0)
        cmd_ls(argc > 1 ? argv[1] : "/");
    else if (strcmp(argv[0], "cat") == 0 && argc > 1)
        cmd_cat(argv[1]);
    else if (strcmp(argv[0], "uname") == 0)
        cmd_uname();
    else if (strcmp(argv[0], "echo") == 0)
        for (int i = 1; i <= argc; i++)
            printf("%s%s", i < argc ? argv[i] : "\n", i + 1 < argc ? " " : "");
    else if (argv[0][0] == '/')
        run_program(argv);
    else
        printf("%s: unknown command, try help\n", argv[0]);
    return 1;
}

int main(void)
{
    mount_fs("devtmpfs", "/dev");
    mount_fs("proc", "/proc");
    mount_fs("sysfs", "/sys");
    open_console();

    printf("\nWelcome to Linux on your own hypervisor! Type help for commands.\n");
    char line[MAX_LINE];
    for (;;) {
        printf("guest# ");
        fflush(stdout);
        if (!wait_for_input() || !fgets(line, sizeof(line), stdin))
            break;
        if (!run_command(line))
            break;
    }

    fflush(stdout);
    tcdrain(1);
    sync();
    /* There is no ACPI to power off with. A reset ends the VM instead. */
    reboot(RB_AUTOBOOT);
    perror("reboot");
    return 1;
}
