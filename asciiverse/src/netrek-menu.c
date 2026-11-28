/*
 * netrek: the Asciiverse front door to Netrek.
 *
 * A small menu in the terminal:
 *
 *   Play here     a game on this computer: the Vanilla server with its
 *                 pre-T robots, and you
 *   Host          the same game, open to your local network
 *   Join          a server by name or address
 *   Server list   the games on the Internet and the local network, as
 *                 the metaservers list them
 *
 * It runs the programs from the folder it lives in: netrek-client (the
 * COW client with its terminal backend) and the server under server/.
 * Everything it writes is in the state folder, $XDG_STATE_HOME/netrek
 * (by default ~/.local/state/netrek):
 *
 *   netrekrc           the client's options (made once, yours to edit)
 *   login              the name and password used on your own server
 *   server/etc/        the server's configuration (sysdef, ports, motd)
 *   server/var/        the server's players, scores and logs
 *   logs/              one log a session: this menu, the client
 *
 * Options:
 *   --play           straight into Play here
 *   --host           straight into Host
 *   --join HOST[:PORT]
 *   --list           straight into the server list
 *   --picture MODE   sextant, braille, half or chafa (the client's F2
 *                    cycles them while playing)
 *
 * This file is part of the Asciiverse packaging of Netrek, under the
 * same permission notice as the client and server (copyright.h).
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#define NETREK_PORT 2592        /* the robots know only this one */

static char exedir[PATH_MAX];
static char statedir[PATH_MAX];
static char logdir[PATH_MAX];
static char srvroot[PATH_MAX];  /* the installed server, beside us */
static char srvetc[PATH_MAX];
static char srvvar[PATH_MAX];
static char stamp[32];          /* this session, for log names */
static FILE *logf;
static const char *picture;

static pid_t server_group;      /* netrekd's process group, when running */

/* ------------------------------------------------------------------ */
/* logging */

static void logmsg(const char *fmt, ...)
{
  va_list ap;
  time_t now = time(NULL);
  char tbuf[32];

  if (!logf)
    return;
  strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&now));
  fprintf(logf, "%s ", tbuf);
  va_start(ap, fmt);
  vfprintf(logf, fmt, ap);
  va_end(ap);
  fputc('\n', logf);
  fflush(logf);
}

/* ------------------------------------------------------------------ */
/* folders and files */

static int mkdirs(const char *path)
{
  char tmp[PATH_MAX];

  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++)
    if (*p == '/')
      {
        *p = 0;
        if (mkdir(tmp, 0700) < 0 && errno != EEXIST)
          return -1;
        *p = '/';
      }
  if (mkdir(tmp, 0700) < 0 && errno != EEXIST)
    return -1;
  return 0;
}

static int exists(const char *path)
{
  struct stat st;

  return stat(path, &st) == 0;
}

static void find_exedir(const char *argv0)
{
  char path[PATH_MAX] = "", real[PATH_MAX];
  char *slash;

#if defined(__APPLE__)
  uint32_t size = sizeof(path);

  if (_NSGetExecutablePath(path, &size) != 0)
    path[0] = 0;
#else
  ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);

  path[n > 0 ? n : 0] = 0;
#endif
  if (!path[0])
    snprintf(path, sizeof(path), "%s", argv0);
  if (realpath(path, real))
    snprintf(path, sizeof(path), "%s", real);
  slash = strrchr(path, '/');
  if (slash)
    *slash = 0;
  else
    snprintf(path, sizeof(path), ".");
  snprintf(exedir, sizeof(exedir), "%s", path);
}

static void find_statedir(void)
{
  const char *x = getenv("XDG_STATE_HOME"), *home = getenv("HOME");

  if (x && *x == '/')
    snprintf(statedir, sizeof(statedir), "%s/netrek", x);
  else
    snprintf(statedir, sizeof(statedir), "%s/.local/state/netrek",
             home && *home ? home : ".");
  snprintf(logdir, sizeof(logdir), "%s/logs", statedir);
  snprintf(srvroot, sizeof(srvroot), "%s/server", exedir);
  snprintf(srvetc, sizeof(srvetc), "%s/server/etc", statedir);
  snprintf(srvvar, sizeof(srvvar), "%s/server/var", statedir);
}

/* Copies what is missing from the server's shipped etc/ into ours, so
 * that edits a player makes are kept. */
static int copy_missing_tree(const char *from, const char *to)
{
  char cmd[3 * PATH_MAX];

  /* cp -R -n: no clobbering, the same on Linux and macOS */
  snprintf(cmd, sizeof(cmd), "cp -R -n '%s/.' '%s/' 2>/dev/null", from, to);
  return system(cmd);
}

static void write_text(const char *path, const char *text)
{
  FILE *f = fopen(path, "w");

  if (!f)
    {
      logmsg("cannot write %s: %s", path, strerror(errno));
      return;
    }
  fputs(text, f);
  fclose(f);
}

/* Sets KEY=VALUE in the sysdef file, replacing the line or adding it. */
static void sysdef_set(const char *key, const char *value)
{
  char path[PATH_MAX], tmp[PATH_MAX], line[1024];
  FILE *in, *out;
  size_t kl = strlen(key);
  int done = 0;

  snprintf(path, sizeof(path), "%s/sysdef", srvetc);
  snprintf(tmp, sizeof(tmp), "%s/sysdef.new", srvetc);
  in = fopen(path, "r");
  out = fopen(tmp, "w");
  if (!out)
    {
      if (in)
        fclose(in);
      return;
    }
  while (in && fgets(line, sizeof(line), in))
    {
      if (!strncmp(line, key, kl) && line[kl] == '=')
        {
          if (!done)
            fprintf(out, "%s=%s\n", key, value);
          done = 1;
          continue;
        }
      fputs(line, out);
    }
  if (!done)
    fprintf(out, "%s=%s\n", key, value);
  if (in)
    fclose(in);
  fclose(out);
  rename(tmp, path);
}

static const char default_netrekrc[] =
  "# Netrek client options.  The full list is in the client's help\n"
  "# (the 'O' key opens the options menu in the game).\n"
  "#\n"
  "# The picture: sextant, braille, half or chafa (F2 cycles them).\n"
  "termPicture: sextant\n"
  "# Leave mouse reporting to the terminal (for selecting text): off.\n"
  "termMouse: on\n"
  "# Words in messages from other players are blanked out.\n"
  "censorMessages: on\n"
  "# The text dashboard reads best in a terminal.\n"
  "newDashboard: 3\n";

static void make_state(void)
{
  char path[PATH_MAX];

  if (mkdirs(statedir) || mkdirs(logdir) || mkdirs(srvetc) ||
      mkdirs(srvvar))
    {
      fprintf(stderr, "netrek: cannot make %s: %s\n", statedir,
              strerror(errno));
      exit(1);
    }
  snprintf(path, sizeof(path), "%s/netrekrc", statedir);
  if (!exists(path))
    write_text(path, default_netrekrc);
}

/* ------------------------------------------------------------------ */
/* the terminal, for the menu */

static struct termios saved_tio;
static int raw_on;

static void raw_mode(int on)
{
  struct termios t;

  if (on && !raw_on)
    {
      if (tcgetattr(0, &saved_tio) != 0)
        return;
      t = saved_tio;
      t.c_lflag &= ~(tcflag_t) (ECHO | ICANON);
      t.c_cc[VMIN] = 1;
      t.c_cc[VTIME] = 0;
      tcsetattr(0, TCSAFLUSH, &t);
      printf("\033[?1049h\033[?25l");
      fflush(stdout);
      raw_on = 1;
    }
  else if (!on && raw_on)
    {
      printf("\033[0m\033[?25h\033[?1049l");
      fflush(stdout);
      tcsetattr(0, TCSAFLUSH, &saved_tio);
      raw_on = 0;
    }
}

static void term_size(int *cols, int *rows)
{
  struct winsize ws;

  *cols = 80;
  *rows = 24;
  if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row)
    {
      *cols = ws.ws_col;
      *rows = ws.ws_row;
    }
}

/* One key; arrows come back as 'U' and 'D' with code 1000+. */
#define KEY_UP 1001
#define KEY_DOWN 1002
static int read_key(void)
{
  unsigned char c, seq[4];

  if (read(0, &c, 1) != 1)
    return -1;
  if (c != 27)
    return c;
  {
    struct pollfd p = { 0, POLLIN, 0 };

    if (poll(&p, 1, 40) <= 0)
      return 27;
  }
  if (read(0, seq, 1) != 1)
    return 27;
  if (seq[0] == '[' || seq[0] == 'O')
    {
      if (read(0, seq + 1, 1) != 1)
        return 27;
      if (seq[1] == 'A')
        return KEY_UP;
      if (seq[1] == 'B')
        return KEY_DOWN;
    }
  return 0;
}

#define INK "\033[38;2;230;230;230m"
#define DIM "\033[38;2;140;150;170m"
#define GOLD "\033[38;2;255;214;90m"
#define CYAN "\033[38;2;80;210;255m"
#define RESET "\033[0m"

static void at(int row, int col)
{
  printf("\033[%d;%dH", row, col);
}

static const char *const title[] = {
  " _   _      _            _    ",
  "| \\ | | ___| |_ _ __ ___| | __",
  "|  \\| |/ _ \\ __| '__/ _ \\ |/ /",
  "| |\\  |  __/ |_| | |  __/   < ",
  "|_| \\_|\\___|\\__|_|  \\___|_|\\_\\",
};

struct item {
  int key;
  const char *name, *what;
};

static const struct item items[] = {
  { 'p', "Play here", "you and seven robots, on this computer" },
  { 'h', "Host", "the same game, open to your local network" },
  { 'j', "Join", "a game at an address a friend gives you" },
  { 's', "Server list", "games on the Internet and nearby, right now" },
  { 'q', "Quit", "" },
};
#define NITEMS (int) (sizeof(items) / sizeof(items[0]))

static void draw_menu(int sel, const char *note)
{
  int cols, rows, top, left, i;

  term_size(&cols, &rows);
  printf("\033[0m\033[2J");
  top = rows > 24 ? (rows - 22) / 2 : 1;
  left = cols > 64 ? (cols - 62) / 2 : 1;
  for (i = 0; i < 5; i++)
    {
      at(top + i, left);
      printf(CYAN "%s" RESET, title[i]);
    }
  at(top + 6, left);
  printf(DIM "Four empires, forty planets, one galaxy. Since 1988." RESET);
  for (i = 0; i < NITEMS; i++)
    {
      at(top + 9 + i * 2, left);
      if (i == sel)
        printf(GOLD "> %c  %-12s" RESET DIM "%s" RESET, items[i].key,
               items[i].name, items[i].what);
      else
        printf(INK "  %c  %-12s" RESET DIM "%s" RESET, items[i].key,
               items[i].name, items[i].what);
    }
  at(top + 20, left);
  printf(DIM "Arrows and Enter, or the letter." RESET);
  if (note && *note)
    {
      at(top + 21, left);
      printf(GOLD "%s" RESET, note);
    }
  fflush(stdout);
}

/* A line of text typed at (row, col); 0 on Enter, -1 on Escape.  Text
 * already in buf is a suggestion, shown selected: Enter takes it, a
 * letter typed replaces it, Backspace edits it. */
static int read_line(int row, int col, const char *prompt, char *buf,
                     size_t cap)
{
  size_t n = strlen(buf);
  int suggested = n > 0;

  for (;;)
    {
      int k;

      at(row, col);
      printf("\033[K" INK "%s" GOLD "%s%s" RESET "\033[?25h", prompt,
             suggested ? "\033[7m" : "", buf);
      fflush(stdout);
      k = read_key();
      if (k == '\r' || k == '\n')
        break;
      if (k == 27 || k < 0)
        {
          printf("\033[?25l");
          return -1;
        }
      if (suggested && k >= 32 && k < 127)
        buf[n = 0] = 0;
      suggested = 0;
      if ((k == 127 || k == 8) && n > 0)
        buf[--n] = 0;
      else if (k >= 32 && k < 127 && n + 1 < cap)
        {
          buf[n++] = (char) k;
          buf[n] = 0;
        }
    }
  printf("\033[?25l");
  fflush(stdout);
  return 0;
}

static void message_screen(const char *const *lines, int n)
{
  int cols, rows, top, left;

  term_size(&cols, &rows);
  printf("\033[0m\033[2J");
  top = rows > n + 4 ? (rows - n) / 2 : 1;
  left = cols > 64 ? (cols - 62) / 2 : 1;
  for (int i = 0; i < n; i++)
    {
      at(top + i, left);
      printf("%s" RESET, lines[i]);
    }
  fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* the login on our own server */

static char login_name[16], login_pass[16];

static void load_login(void)
{
  char path[PATH_MAX];
  FILE *f;

  snprintf(path, sizeof(path), "%s/login", statedir);
  f = fopen(path, "r");
  if (f)
    {
      if (fscanf(f, "%15s %15s", login_name, login_pass) != 2)
        login_name[0] = login_pass[0] = 0;
      fclose(f);
    }
  if (!login_pass[0])
    {
      /* A password only this machine's server knows, made once. */
      static const char abc[] = "abcdefghijkmnpqrstuvwxyz23456789";
      unsigned seed = (unsigned) time(NULL) ^ (unsigned) getpid();
      int fd = open("/dev/urandom", O_RDONLY);

      if (fd >= 0)
        {
          if (read(fd, &seed, sizeof(seed)) < 0)
            seed ^= 0x5a5a;
          close(fd);
        }
      srandom(seed);
      for (int i = 0; i < 10; i++)
        login_pass[i] = abc[random() % (sizeof(abc) - 1)];
      login_pass[10] = 0;
    }
}

static void save_login(void)
{
  char path[PATH_MAX];
  FILE *f;

  snprintf(path, sizeof(path), "%s/login", statedir);
  f = fopen(path, "w");
  if (!f)
    return;
  fprintf(f, "%s %s\n", login_name, login_pass);
  fclose(f);
  chmod(path, 0600);
}

/* Netrek names are up to 15 characters; spaces are fine to the server
 * but not to our file, so they become underscores. */
static int ask_name(void)
{
  int cols, rows, top, left;
  char buf[16];

  if (login_name[0])
    return 0;
  snprintf(buf, sizeof(buf), "%s", getenv("USER") ? getenv("USER") : "");
  if (buf[0] >= 'a' && buf[0] <= 'z')
    buf[0] = (char) (buf[0] - 'a' + 'A');
  term_size(&cols, &rows);
  printf("\033[0m\033[2J");
  top = rows / 2 - 3;
  left = cols > 64 ? (cols - 62) / 2 : 1;
  at(top, left);
  printf(INK "Your captain's name, as the galaxy will know it." RESET);
  at(top + 1, left);
  printf(DIM "Up to 15 letters.  It is kept for next time." RESET);
  if (read_line(top + 3, left, "Name: ", buf, sizeof(buf)) < 0 || !buf[0])
    return -1;
  for (char *p = buf; *p; p++)
    if (*p == ' ')
      *p = '_';
  snprintf(login_name, sizeof(login_name), "%s", buf);
  save_login();
  return 0;
}

/* ------------------------------------------------------------------ */
/* the server */

static void server_env(void)
{
  char path[PATH_MAX * 3], bin[PATH_MAX], lib[PATH_MAX];
  const char *old = getenv("PATH");

  snprintf(bin, sizeof(bin), "%s/bin", srvroot);
  snprintf(lib, sizeof(lib), "%s/lib", srvroot);
  setenv("BINDIR", bin, 1);
  setenv("LIBDIR", lib, 1);
  setenv("SYSCONFDIR", srvetc, 1);
  setenv("LOCALSTATEDIR", srvvar, 1);
  snprintf(path, sizeof(path), "%s:%s:%s/tools:%s", bin, lib, lib,
           old ? old : "/usr/bin:/bin");
  setenv("PATH", path, 1);
}

/* Is something already answering on the Netrek port? */
static int port_busy(void)
{
  struct sockaddr_in a;
  int s = socket(AF_INET, SOCK_STREAM, 0), r;

  if (s < 0)
    return 0;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(NETREK_PORT);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  r = connect(s, (struct sockaddr *) &a, sizeof(a));
  close(s);
  return r == 0;
}

static pid_t read_pidfile(void)
{
  char path[PATH_MAX];
  FILE *f;
  long pid = 0;

  snprintf(path, sizeof(path), "%s/netrekd.pid", srvvar);
  f = fopen(path, "r");
  if (!f)
    return 0;
  if (fscanf(f, "%ld", &pid) != 1)
    pid = 0;
  fclose(f);
  return (pid_t) pid;
}

static void stop_server(void)
{
  int i;

  if (server_group <= 0)
    return;
  logmsg("stopping the server, process group %d", (int) server_group);
  /* netrekd, the game daemon, ntserv and the robots share netrekd's
   * process group. */
  kill(-server_group, SIGTERM);
  for (i = 0; i < 30; i++)
    {
      if (kill(-server_group, 0) != 0)
        break;
      usleep(100000);
    }
  if (i == 30)
    {
      logmsg("the server did not stop, killing it");
      kill(-server_group, SIGKILL);
    }
  server_group = 0;
}

/* The message of the day on the team screen: how to fly in a terminal.
 * Lines short enough for the tactical picture of a 100x30 terminal. */
static const char motd_card[] =
  "\n"
  "  Right button   steer to the pointer\n"
  "  Left, middle   torpedo, phaser at it\n"
  "  Arrows < >     turn the aim marker\n"
  "  Arrow ^        steer along the marker\n"
  "  t  p           torpedo, phaser on it\n"
  "  0 to 9  speed     s  shields\n"
  "  h  all keys   F2  picture   ^Q  quit\n";

/* The whole of a small file, or NULL. */
static char *read_small(const char *path)
{
  FILE *f = fopen(path, "rb");
  char *buf;
  size_t n;

  if (!f)
    return NULL;
  buf = malloc(65536);
  if (!buf)
    {
      fclose(f);
      return NULL;
    }
  n = fread(buf, 1, 65535, f);
  buf[n] = 0;
  fclose(f);
  return buf;
}

/* Our card replaces the shipped sample motd, and itself when it changes;
 * a motd of the player's own is left alone. */
static void write_motd(const char *shipped_dir)
{
  char path[PATH_MAX], sample[PATH_MAX];
  char *have, *orig;
  int ours;

  snprintf(path, sizeof(path), "%s/motd", srvetc);
  snprintf(sample, sizeof(sample), "%s/motd", shipped_dir);
  have = read_small(path);
  orig = read_small(sample);
  ours = !have || (orig && strcmp(have, orig) == 0) ||
    strstr(have, "steer to the pointer") != NULL;
  if (ours && (!have || strcmp(have, motd_card) != 0))
    write_text(path, motd_card);
  free(have);
  free(orig);
}

/* Prepares etc/ for a game on this machine (lan 0) or the network. */
static int prepare_server(int lan)
{
  char shipped[PATH_MAX], path[PATH_MAX], ports[256];

  snprintf(shipped, sizeof(shipped), "%s/etc", srvroot);
  if (!exists(shipped))
    {
      fprintf(stderr, "netrek: the server is missing (%s)\n", shipped);
      return -1;
    }
  copy_missing_tree(shipped, srvetc);
  write_motd(shipped);
  /* Pre-T entertainment: robots until there are enough humans, and a
   * human on this machine is not taken for one (server/README.md). */
  sysdef_set("PRET", "1");
  sysdef_set("IS_ROBOT_BY_HOST", "0");
  /* Never listed on the public metaservers. */
  snprintf(path, sizeof(path), "%s/metaservers", srvetc);
  write_text(path, "# Not listed on any metaserver.\n");
  /* The name a hosted game has in the Server list of friends on the
   * network: the player's, in place of the shipped "Unnamed Vanilla
   * Server"; a comment of your own stays. */
  if (lan)
    {
      char *old, game[64];
      size_t j = 0;

      snprintf(path, sizeof(path), "%s/comment", srvetc);
      old = read_small(path);
      if (!old || !strncmp(old, "Unnamed Vanilla Server", 22) ||
          strstr(old, "'s game\n"))
        {
          /* commas separate the fields of the server's reply */
          for (const char *c = login_name[0] ? login_name : "Someone";
               *c && j < 40; c++)
            if (*c != ',')
              game[j++] = *c;
          snprintf(game + j, sizeof(game) - j, "'s game\n");
          write_text(path, game);
        }
      free(old);
    }
  snprintf(path, sizeof(path), "%s/ports", srvetc);
  if (lan)
    snprintf(ports, sizeof(ports),
             "# Written by the netrek menu for Host.\n"
             "%d ntserv \"ntserv\"\n"
             "%d ntserv \"ntservobs\" -q 6\n"
             "3521u tools/players \"players\" u\n",
             NETREK_PORT, NETREK_PORT + 1);
  else
    snprintf(ports, sizeof(ports),
             "# Written by the netrek menu for Play here.\n"
             "127.0.0.1:%d ntserv \"ntserv\"\n", NETREK_PORT);
  write_text(path, ports);
  return 0;
}

static int start_server(int lan)
{
  char netrekd[PATH_MAX], log[PATH_MAX];
  pid_t pid;
  int status, i;

  if (port_busy())
    {
      logmsg("port %d already answers", NETREK_PORT);
      return -2;
    }
  if (prepare_server(lan) != 0)
    return -1;
  snprintf(netrekd, sizeof(netrekd), "%s/bin/netrekd", srvroot);
  snprintf(log, sizeof(log), "%s/server-%s.log", logdir, stamp);
  logmsg("starting %s (%s)", netrekd, lan ? "host" : "play here");

  pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0)
    {
      int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0600);

      if (fd >= 0)
        {
          dup2(fd, 1);
          dup2(fd, 2);
          close(fd);
        }
      fd = open("/dev/null", O_RDONLY);
      if (fd >= 0)
        {
          dup2(fd, 0);
          close(fd);
        }
      server_env();
      execl(netrekd, "netrekd", (char *) NULL);
      perror(netrekd);
      _exit(127);
    }
  /* netrekd forks its listener, records its pid and returns. */
  if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 0)
    {
      logmsg("netrekd failed to start");
      return -1;
    }
  server_group = read_pidfile();
  logmsg("netrekd listening, pid %d", (int) server_group);
  for (i = 0; i < 50 && !port_busy(); i++)
    usleep(100000);
  if (!port_busy())
    {
      logmsg("nothing answers on port %d", NETREK_PORT);
      stop_server();
      return -1;
    }
  return 0;
}

/* ------------------------------------------------------------------ */
/* the client */

/* The client's options for one session: the player's netrekrc, then the
 * name to fly under and, on our own server, its password.  (The client's
 * -C and -A options are cleared again in cowmain(), so they cannot be
 * used.)  Readable only by the player, and removed when the client ends. */
static int write_session_rc(const char *rc, int with_pass)
{
  char path[PATH_MAX], buf[4096];
  FILE *in, *out;
  size_t got;
  int fd;

  unlink(rc);
  fd = open(rc, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0 || !(out = fdopen(fd, "w")))
    {
      if (fd >= 0)
        close(fd);
      return -1;
    }
  snprintf(path, sizeof(path), "%s/netrekrc", statedir);
  in = fopen(path, "r");
  if (in)
    {
      while ((got = fread(buf, 1, sizeof(buf), in)) > 0)
        fwrite(buf, 1, got, out);
      fclose(in);
    }
  fprintf(out, "\n# Added by the netrek menu for this session.\n");
  /* The login is shown to everyone beside the name; without one the
   * client sends the account name on this machine. */
  if (login_name[0])
    fprintf(out, "name: %s\nlogin: %s\n", login_name, login_name);
  else
    fprintf(out, "login: player\n");
  if (with_pass && login_pass[0])
    fprintf(out, "password: %s\n", login_pass);
  return fclose(out) == 0 ? 0 : -1;
}

/* with_pass: log in with the password made for our own server. */
/* Shown under the menu after a session that ended badly. */
static char menu_note[160];

/* Why the client gave up, from the last lines it wrote to its log:
 * "Connection refused", a server's "Sorry, but you cannot play xtrek
 * now.  Try again later.", and the like. */
static void client_reason(const char *log, const char *server)
{
  char buf[4096], *line[4], *p;
  FILE *f = fopen(log, "r");
  long size;
  size_t n;
  int k = 0;

  menu_note[0] = 0;
  if (!f)
    return;
  if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 0)
    {
      n = size > (long) sizeof(buf) - 1 ? sizeof(buf) - 1 : (size_t) size;
      fseek(f, size - (long) n, SEEK_SET);
      n = fread(buf, 1, n, f);
      buf[n] = 0;
      /* the last meaningful lines, newest first */
      while (k < 4 && (p = strrchr(buf, '\n')) != NULL)
        {
          char *l = p + 1;

          *p = 0;
          if (!*l || !strncmp(l, "termwindow:", 11) || !strncmp(l, "| ", 2) ||
              !strcmp(l, "|") || !strcmp(l, "connection failed") ||
              !strncmp(l, "reading defaults file", 21))
            continue;
          line[k++] = l;
        }
    }
  fclose(f);
  if (!k)
    return;
  if ((p = strstr(line[0], "failed in connect: ")) != NULL)
    snprintf(menu_note, sizeof(menu_note), "%s did not answer: %s.",
             server, p + 19);
  else if (!strncmp(line[0], "unable to resolve hostname", 26))
    snprintf(menu_note, sizeof(menu_note), "No server called %s was found.",
             server);
  else if (k > 1 && !strcmp(line[0], "Try again later."))
    snprintf(menu_note, sizeof(menu_note), "%.100s Try again later.", line[1]);
  else
    snprintf(menu_note, sizeof(menu_note), "%.140s", line[0]);
}

static int run_client(char *const extra[], int with_pass)
{
  char client[PATH_MAX], rc[PATH_MAX], log[PATH_MAX];
  char *argv[24];
  int n = 0, status = 0;
  pid_t pid;

  snprintf(client, sizeof(client), "%s/netrek-client", exedir);
  snprintf(rc, sizeof(rc), "%s/session.rc", statedir);
  snprintf(log, sizeof(log), "%s/client-%s.log", logdir, stamp);
  if (write_session_rc(rc, with_pass) < 0)
    snprintf(rc, sizeof(rc), "%s/netrekrc", statedir);
  /* By its path: the server list runs the game it is given as this. */
  argv[n++] = client;
  argv[n++] = "-r";
  argv[n++] = rc;
  for (int i = 0; extra[i] && n < 22; i++)
    argv[n++] = extra[i];
  argv[n] = NULL;
  for (int i = 0; i < n; i++)
    logmsg("client arg: %s", argv[i]);

  raw_mode(0);
  pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0)
    {
      setenv("NETREK_LOG", log, 1);
      /* What the client prints before its screen is up goes to the log
       * too; it draws on the terminal (/dev/tty) all the same. */
      {
        int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);

        if (fd >= 0)
          {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
          }
      }
      if (picture)
        setenv("NETREK_PICTURE", picture, 1);
      /* The client finds pixmaps/ beside it. */
      if (chdir(exedir) != 0)
        _exit(127);
      execv(client, argv);
      perror(client);
      _exit(127);
    }
  signal(SIGINT, SIG_IGN);
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    ;
  signal(SIGINT, SIG_DFL);
  logmsg("client ended, status %d", status);
  menu_note[0] = 0;
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
      const char *server = "The server";

      for (int i = 0; extra[i] && extra[i + 1]; i++)
        if (!strcmp(extra[i], "--server"))
          server = extra[i + 1];
      client_reason(log, server);
      if (menu_note[0])
        logmsg("shown: %s", menu_note);
    }
  snprintf(rc, sizeof(rc), "%s/session.rc", statedir);
  unlink(rc);
  return status;
}

/* ------------------------------------------------------------------ */
/* the menu's choices */

/* Interfaces that lead only to containers and virtual machines on this
 * computer (Docker, libvirt, LXC), whose addresses are no use to a
 * friend. */
static int bridge_only(const char *name)
{
  static const char *const prefix[] = {
    "docker", "br-", "veth", "virbr", "lxcbr", "lxdbr", "cni", "podman"
  };

  for (size_t i = 0; i < sizeof(prefix) / sizeof(prefix[0]); i++)
    if (!strncmp(name, prefix[i], strlen(prefix[i])))
      return 1;
  return 0;
}

static int play_local(int lan)
{
  char *args[12];
  int n = 0, r;

  if (ask_name() < 0)
    return 0;
  r = start_server(lan);
  if (r == -2)
    {
      const char *l[] = {
        INK "Another Netrek server is already running here, on port 2592.",
        DIM "Choose Join and type localhost to play on it, or stop it first.",
        "",
        DIM "Press a key."
      };
      message_screen(l, 4);
      read_key();
      return 0;
    }
  if (r != 0)
    {
      const char *l[] = {
        INK "The server would not start.",
        DIM "Its log is in the logs folder of the state folder:",
        DIM "",
        "",
        DIM "Press a key."
      };
      char where[PATH_MAX + 8];

      snprintf(where, sizeof(where), DIM "%s", logdir);
      l[2] = where;
      message_screen(l, 5);
      read_key();
      return 0;
    }

  if (lan)
    {
      const char *l[16];
      char addr[8][96];
      int k = 0, na = 0;
      struct ifaddrs *ifa, *i;

      l[k++] = GOLD "Hosting.";
      l[k++] = "";
      l[k++] = INK "Friends on your network run netrek, choose Join and type";
      if (getifaddrs(&ifa) == 0)
        {
          for (i = ifa; i && na < 6; i = i->ifa_next)
            {
              char ip[INET_ADDRSTRLEN];

              if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET ||
                  (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP) ||
                  bridge_only(i->ifa_name))
                continue;
              inet_ntop(AF_INET,
                        &((struct sockaddr_in *) i->ifa_addr)->sin_addr, ip,
                        sizeof(ip));
              snprintf(addr[na], sizeof(addr[na]), CYAN "    %s%s", ip,
                       strncmp(i->ifa_name, "tailscale", 9) ? "" :
                       DIM "   (Tailscale)");
              l[k++] = addr[na++];
            }
          freeifaddrs(ifa);
        }
      if (!na)
        l[k++] = DIM "    (no network address found)";
      l[k++] = INK "or find this game in the Server list.";
      l[k++] = "";
      l[k++] = DIM "Robots hold the teams until enough people join.";
      l[k++] = DIM "The game ends when you quit.";
      l[k++] = "";
      l[k++] = INK "Enter to play.";
      raw_mode(1);
      message_screen(l, k);
      while ((r = read_key()) != '\r' && r != '\n' && r != 'q' && r != 27
             && r >= 0)
        ;
      if (r == 'q' || r == 27)
        {
          stop_server();
          return 0;
        }
    }

  args[n++] = "--server";
  args[n++] = "127.0.0.1";
  args[n++] = "--port";
  args[n++] = "2592";
  args[n] = NULL;
  run_client(args, 1);
  stop_server();
  raw_mode(1);
  return 0;
}

static int join(const char *given)
{
  char host[256] = "", port[16] = "2592", *colon;
  char *args[8];
  int n = 0;

  if (given)
    snprintf(host, sizeof(host), "%s", given);
  else
    {
      int cols, rows, top, left;

      term_size(&cols, &rows);
      printf("\033[0m\033[2J");
      top = rows / 2 - 3;
      left = cols > 64 ? (cols - 62) / 2 : 1;
      at(top, left);
      printf(INK "The name or address of the server." RESET);
      at(top + 1, left);
      printf(DIM "A port goes after a colon, as in example.org:2592." RESET);
      if (read_line(top + 3, left, "Server: ", host, sizeof(host)) < 0 ||
          !host[0])
        return 0;
    }
  colon = strrchr(host, ':');
  if (colon && !strchr(colon + 1, ']'))
    {
      *colon = 0;
      snprintf(port, sizeof(port), "%s", colon + 1);
    }
  args[n++] = "--server";
  args[n++] = host;
  args[n++] = "--port";
  args[n++] = port;
  args[n] = NULL;
  logmsg("join %s port %s", host, port);
  run_client(args, 0);
  raw_mode(1);
  return 0;
}

static int server_list(void)
{
  char *args[] = { "-m", NULL };

  logmsg("server list");
  run_client(args, 0);
  raw_mode(1);
  return 0;
}

/* ------------------------------------------------------------------ */

static void on_exit_cleanup(void)
{
  char rc[PATH_MAX];

  stop_server();
  snprintf(rc, sizeof(rc), "%s/session.rc", statedir);
  unlink(rc);
  raw_mode(0);
}

static void on_signal(int sig)
{
  on_exit_cleanup();
  signal(sig, SIG_DFL);
  raise(sig);
}

static void usage(void)
{
  printf("Usage: netrek [--play | --host | --join HOST[:PORT] | --list]\n"
         "              [--picture sextant|braille|half|chafa]\n"
         "With no option, a menu.  State and logs: %s\n", statedir);
}

int main(int argc, char **argv)
{
  const char *direct = NULL, *joinhost = NULL;
  char path[PATH_MAX];
  time_t now = time(NULL);
  int sel = 0;

  find_exedir(argv[0]);
  find_statedir();
  for (int i = 1; i < argc; i++)
    {
      if (!strcmp(argv[i], "--play") || !strcmp(argv[i], "--host") ||
          !strcmp(argv[i], "--list"))
        direct = argv[i] + 2;
      else if (!strcmp(argv[i], "--join") && i + 1 < argc)
        {
          direct = "join";
          joinhost = argv[++i];
        }
      else if (!strcmp(argv[i], "--picture") && i + 1 < argc)
        picture = argv[++i];
      else
        {
          usage();
          return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }
  if (!isatty(0) || !isatty(1))
    {
      fprintf(stderr, "netrek: run it in a terminal\n");
      return 1;
    }

  make_state();
  strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
  snprintf(path, sizeof(path), "%s/netrek-%s.log", logdir, stamp);
  logf = fopen(path, "w");
  logmsg("netrek menu, programs in %s, state in %s", exedir, statedir);
  load_login();
  atexit(on_exit_cleanup);
  signal(SIGTERM, on_signal);
  signal(SIGHUP, on_signal);

  raw_mode(1);
  if (direct)
    {
      if (!strcmp(direct, "play"))
        play_local(0);
      else if (!strcmp(direct, "host"))
        play_local(1);
      else if (!strcmp(direct, "list"))
        server_list();
      else
        join(joinhost);
      return 0;
    }
  for (;;)
    {
      int k;

      draw_menu(sel, menu_note);
      k = read_key();
      menu_note[0] = 0;
      if (k < 0 || k == 'q' || k == 27)
        break;
      if (k == KEY_UP)
        sel = (sel + NITEMS - 1) % NITEMS;
      else if (k == KEY_DOWN)
        sel = (sel + 1) % NITEMS;
      else
        {
          int choice = -1;

          if (k == '\r' || k == '\n')
            choice = sel;
          for (int i = 0; i < NITEMS; i++)
            if (k == items[i].key)
              choice = i;
          if (choice < 0)
            continue;
          sel = choice;
          logmsg("menu: %s", items[choice].name);
          if (items[choice].key == 'q')
            break;
          if (items[choice].key == 'p')
            play_local(0);
          else if (items[choice].key == 'h')
            play_local(1);
          else if (items[choice].key == 'j')
            join(NULL);
          else if (items[choice].key == 's')
            server_list();
        }
    }
  return 0;
}
