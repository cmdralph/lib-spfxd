/* lib-spfxd test — regressions from the process/signal/timer audit:
 * popen with many streams, posix_spawnp's script fallback with a huge
 * argv, system() without a shell, robust mutexes across fork, fork and
 * timer_create racing set*id, pthread_atfork racing fork, failing
 * SIGEV_THREAD timers, and sigtimedwait interrupted by caught signals.
 *
 * Every case runs in its own child process under a watchdog, so a hang
 * (the failure mode of several of these bugs) is reported, not waited
 * out. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "t.h"

extern char **environ;

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Run fn in a child process; 0 when it exits 0 within secs seconds. */
static int sub(int (*fn)(void), int secs)
{
	fflush(stdout);
	pid_t p = fork();
	if (p == 0) {
		int r = fn();
		fflush(stdout);
		_exit(r);
	}
	if (p < 0) return -2;
	int st;
	double end = now() + secs;
	for (;;) {
		pid_t w = waitpid(p, &st, WNOHANG);
		if (w == p) break;
		if (now() > end) {
			kill(p, SIGKILL);
			waitpid(p, &st, 0);
			printf("  (timed out after %d s)\n", secs);
			return -1;
		}
		usleep(5000);
	}
	if (WIFSIGNALED(st)) printf("  (killed by signal %d)\n", WTERMSIG(st));
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

#define FAILIF(c, ...) do { if (c) { printf("  " __VA_ARGS__); printf("\n"); return 1; } } while (0)

/* ---- popen: more than 64 open streams ---- */

static int t_popen_many(void)
{
	enum { N = 70 };
	FILE *f[N];
	for (int i = 0; i < N; i++) {
		f[i] = popen("cat >/dev/null", "w");
		FAILIF(!f[i], "popen #%d: %s", i, strerror(errno));
	}
	/* a new child must not hold any earlier stream's descriptor */
	char cmd[1024] = "n=0; for fd in";
	for (int i = 0; i < N; i++)
		snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), " %d", fileno(f[i]));
	strcat(cmd, "; do [ -e /proc/$$/fd/$fd ] && n=$((n+1)); done; echo $n");
	FILE *q = popen(cmd, "r");
	FAILIF(!q, "popen reader: %s", strerror(errno));
	char line[64] = "";
	FAILIF(!fgets(line, sizeof line, q), "no output from reader");
	FAILIF(pclose(q) != 0, "pclose reader");
	FAILIF(atoi(line) != 0, "new popen child inherited %d earlier popen descriptors", atoi(line));
	/* pclose of a late stream: no other child may keep its pipe open */
	int r = pclose(f[65]);
	FAILIF(r != 0, "pclose(f[65]) = %d", r);
	for (int i = 0; i < N; i++)
		if (i != 65) FAILIF(pclose(f[i]) != 0, "pclose(f[%d])", i);
	return 0;
}

/* ---- posix_spawnp: ENOEXEC script fallback with a huge argv ---- */

static char tmpdir[64];

static int t_spawn_bigargv(void)
{
	enum { NARG = 20000 };
	char path[128];
	snprintf(path, sizeof path, "%s/noshebang", tmpdir);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	FAILIF(fd < 0, "create script: %s", strerror(errno));
	static const char script[] = "[ $# -eq 20000 ] && exit 7\nexit 1\n";
	FAILIF(write(fd, script, sizeof script - 1) != (ssize_t)sizeof script - 1, "write script");
	close(fd);
	char **av = calloc(NARG + 2, sizeof *av);
	av[0] = "noshebang";
	for (int i = 1; i <= NARG; i++) av[i] = "x";
	setenv("PATH", tmpdir, 1);
	/* [victim 1 MiB][hole 64 KiB][1 MiB]: a 64 KiB child stack lands in
	 * the hole, right above the victim */
	size_t big = 1 << 20, hole = 65536;
	unsigned char *blk = mmap(0, 2 * big + hole, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	FAILIF(blk == MAP_FAILED, "mmap");
	munmap(blk + big, hole);
	memset(blk, 0xAA, big);
	pid_t pid;
	int r = posix_spawnp(&pid, "noshebang", 0, 0, av, environ);
	int st = 0;
	if (!r) waitpid(pid, &st, 0);
	size_t bad = 0;
	for (size_t i = 0; i < big; i++) bad += blk[i] != 0xAA;
	unlink(path);
	FAILIF(bad, "the spawn child overwrote %zu bytes of parent memory", bad);
	FAILIF(r, "posix_spawnp = %d", r);
	FAILIF(!WIFEXITED(st) || WEXITSTATUS(st) != 7, "script status %#x, expected exit 7", st);
	return 0;
}

/* ---- system(): the shell cannot be executed ---- */

static int t_system127(void)
{
	if (chroot(tmpdir) && (unshare(CLONE_NEWUSER) || chroot(tmpdir))) {
		printf("SKIP system() without /bin/sh: cannot chroot (%s)\n", strerror(errno));
		return 0;
	}
	if (chdir("/")) return 1;
	errno = 0;
	int st = system("true");
	FAILIF(st == -1, "system(\"true\") without /bin/sh = -1 (%s), expected exit status 127", strerror(errno));
	FAILIF(!WIFEXITED(st) || WEXITSTATUS(st) != 127, "system(\"true\") without /bin/sh = %#x, expected exit status 127", st);
	return 0;
}

/* ---- fork: the child does not own the parent's robust mutexes ---- */

static pthread_mutex_t priv_robust;

static void robust_init(pthread_mutex_t *m, int shared)
{
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
	if (shared) pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
	pthread_mutex_init(m, &a);
	pthread_mutexattr_destroy(&a);
}

static int t_fork_robust(void)
{
	pthread_mutex_t *m = mmap(0, sizeof *m, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	FAILIF(m == MAP_FAILED, "mmap");
	robust_init(m, 1);
	robust_init(&priv_robust, 0);
	FAILIF(pthread_mutex_lock(m), "lock shared");
	pthread_mutex_t snap;
	memcpy(&snap, m, sizeof snap);
	pid_t p = fork();
	if (p == 0) {
		/* locking a private mutex must not write into a shared mutex
		 * that only the parent holds */
		if (pthread_mutex_lock(&priv_robust)) _exit(2);
		int changed = memcmp(&snap, m, sizeof snap) != 0;
		pthread_mutex_unlock(&priv_robust);
		_exit(changed ? 3 : 0);
	}
	int st;
	waitpid(p, &st, 0);
	FAILIF(!WIFEXITED(st) || WEXITSTATUS(st) == 2, "child lock failed (%#x)", st);
	FAILIF(WEXITSTATUS(st) == 3, "fork child's robust lock wrote into the parent's shared robust mutex");
	FAILIF(pthread_mutex_unlock(m), "unlock shared");
	return 0;
}

/* ---- fork / timer_create racing setgid in another thread ---- */

static volatile int race_done;
static volatile long race_count;

static void *setgid_loop(void *p)
{
	(void)p;
	while (!race_done) {
		if (setgid(getgid())) {
			printf("  setgid: %s\n", strerror(errno));
			exit(1);
		}
		race_count++;
	}
	return 0;
}

static int t_fork_setgid(void)
{
	pthread_t t;
	FAILIF(pthread_create(&t, 0, setgid_loop, 0), "pthread_create");
	double end = now() + 0.5;
	int n = 0;
	while (now() < end || n < 20) {
		pid_t p = fork();
		if (p == 0) _exit(0);
		FAILIF(p < 0, "fork: %s", strerror(errno));
		waitpid(p, 0, 0);
		n++;
	}
	race_done = 1;
	pthread_join(t, 0);
	return 0;
}

static void tfn(union sigval v) { (void)v; }

static int t_timer_setgid(void)
{
	struct sigevent sev;
	memset(&sev, 0, sizeof sev);
	sev.sigev_notify = SIGEV_THREAD;
	sev.sigev_notify_function = tfn;
	timer_t t;
	FAILIF(timer_create(CLOCK_MONOTONIC, &sev, &t), "timer_create: %s", strerror(errno));
	FAILIF(setgid(getgid()), "setgid: %s", strerror(errno));
	FAILIF(timer_delete(t), "timer_delete");

	/* creating helpers while set*id runs elsewhere */
	pthread_t th;
	race_done = 0;
	FAILIF(pthread_create(&th, 0, setgid_loop, 0), "pthread_create");
	double end = now() + 0.5;
	int n = 0;
	while (now() < end || n < 20) {
		FAILIF(timer_create(CLOCK_MONOTONIC, &sev, &t), "timer_create: %s", strerror(errno));
		timer_delete(t);
		n++;
	}
	race_done = 1;
	pthread_join(th, 0);
	return 0;
}

/* ---- pthread_atfork racing fork ---- */

static volatile int in_parent, registered, late_prepare_ran, late_parent_ran;

static void slow_parent(void)
{
	in_parent = 1;
	for (int i = 0; i < 5000 && !registered; i++) usleep(1000);
}
static void late_prepare(void) { late_prepare_ran = 1; }
static void late_parent(void) { late_parent_ran = 1; }

static void *registrar(void *p)
{
	(void)p;
	while (!in_parent) usleep(1000);
	pthread_atfork(late_prepare, late_parent, 0);
	registered = 1;
	return 0;
}

static int t_atfork_race(void)
{
	pthread_atfork(0, slow_parent, 0);
	pthread_t t;
	FAILIF(pthread_create(&t, 0, registrar, 0), "pthread_create");
	pid_t p = fork();
	if (p == 0) _exit(0);
	waitpid(p, 0, 0);
	pthread_join(t, 0);
	FAILIF(!registered, "registration did not happen during the fork");
	FAILIF(late_parent_ran && !late_prepare_ran,
		"parent handler registered during fork() ran without its prepare handler");
	/* it takes part in the next fork */
	late_prepare_ran = late_parent_ran = 0;
	p = fork();
	if (p == 0) _exit(0);
	waitpid(p, 0, 0);
	FAILIF(!late_prepare_ran || !late_parent_ran, "late handlers did not run on the next fork");
	return 0;
}

/* ---- failed SIGEV_THREAD timer_create ---- */

static int t_timer_bad_clock(void)
{
	/* a fresh process: this is kernel timer 0 */
	timer_t a;
	struct sigevent none;
	memset(&none, 0, sizeof none);
	none.sigev_notify = SIGEV_NONE;
	FAILIF(timer_create(CLOCK_MONOTONIC, &none, &a), "timer_create(SIGEV_NONE)");
	struct itimerspec its = { { 0, 0 }, { 100, 0 } }, cur;
	FAILIF(timer_settime(a, 0, &its, 0), "timer_settime");
	struct sigevent sev;
	memset(&sev, 0, sizeof sev);
	sev.sigev_notify = SIGEV_THREAD;
	sev.sigev_notify_function = tfn;
	timer_t b;
	errno = 0;
	FAILIF(timer_create((clockid_t)12345, &sev, &b) != -1 || errno != EINVAL,
		"timer_create(bad clock, SIGEV_THREAD) did not fail with EINVAL");
	/* the failed timer's helper exits asynchronously */
	for (int i = 0; i < 30; i++) {
		usleep(5000);
		FAILIF(timer_gettime(a, &cur), "timer_gettime(a): %s: the failed timer_create deleted another timer",
			strerror(errno));
	}
	FAILIF(cur.it_value.tv_sec < 90, "timer a: %lld s left", (long long)cur.it_value.tv_sec);
	return 0;
}

/* ---- sigtimedwait interrupted by a caught signal ---- */

static volatile int ticks;
static void on_alarm(int s) { (void)s; ticks++; }

static void *send_usr1(void *p)
{
	(void)p;
	usleep(200000);
	kill(getpid(), SIGUSR1);
	return 0;
}

static int t_sigtimedwait_eintr(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, 0);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigprocmask(SIG_BLOCK, &set, 0);
	struct itimerval it = { { 0, 50000 }, { 0, 50000 } };
	setitimer(ITIMER_REAL, &it, 0);

	struct timespec to = { 0, 300000000 };
	siginfo_t si;
	double t0 = now();
	errno = 0;
	int r = sigtimedwait(&set, &si, &to);
	double dt = now() - t0;
	FAILIF(r != -1 || (errno != EINTR && errno != EAGAIN), "sigtimedwait = %d (%s)", r, strerror(errno));
	FAILIF(dt > 1.5, "sigtimedwait with a 0.3 s timeout took %.2f s", dt);

	/* sigwait still never reports EINTR */
	pthread_t t;
	FAILIF(pthread_create(&t, 0, send_usr1, 0), "pthread_create");
	int sig = 0;
	r = sigwait(&set, &sig);
	pthread_join(t, 0);
	FAILIF(r != 0 || sig != SIGUSR1, "sigwait = %d, sig %d", r, sig);
	struct itimerval off = { { 0, 0 }, { 0, 0 } };
	setitimer(ITIMER_REAL, &off, 0);
	return 0;
}

int main(void)
{
	snprintf(tmpdir, sizeof tmpdir, "/tmp/spfxd-audit-proc-XXXXXX");
	if (!mkdtemp(tmpdir)) {
		printf("mkdtemp: %s\n", strerror(errno));
		return 1;
	}

	CHECK(sub(t_popen_many, 20) == 0, "popen with more than 64 streams");
	CHECK(sub(t_spawn_bigargv, 20) == 0, "posix_spawnp script fallback with a huge argv");
	CHECK(sub(t_system127, 10) == 0, "system() returns exit status 127 when the shell cannot run");
	CHECK(sub(t_fork_robust, 10) == 0, "robust mutex list after fork");
	CHECK(sub(t_fork_setgid, 15) == 0, "fork racing setgid");
	CHECK(sub(t_timer_setgid, 15) == 0, "SIGEV_THREAD timers and setgid");
	CHECK(sub(t_atfork_race, 15) == 0, "pthread_atfork racing fork");
	CHECK(sub(t_timer_bad_clock, 10) == 0, "failed SIGEV_THREAD timer_create");
	CHECK(sub(t_sigtimedwait_eintr, 10) == 0, "sigtimedwait interrupted by a caught signal");

	rmdir(tmpdir);
	return DONE();
}
