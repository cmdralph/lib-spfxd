/* lib-spfxd test — audit regressions: wide numeric conversion, multibyte
 * state, mktime in leap-second zones, getdate, strftime/wcsftime, adjtime,
 * the services database, getaddrinfo/getnameinfo (with a private network
 * namespace and an in-process DNS server where the system allows one),
 * iconv //IGNORE, Unicode classes and widths, strfmon. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <monetary.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include "t.h"

static int emulated;

/* ------------------------------------------------------------ wcsto* */
static void test_wcsto(void)
{
	wchar_t *e;
	/* C10: non-ASCII white space before the numeral */
	const wchar_t a[] = L"\u3000" L"1.5", b[] = L" \u3000" L"3.14159", c[] = L"\t\u2003\u2003" L"2.25e3";
	CHECK(wcstod(a, &e) == 1.5 && e - a == 4, "wcstod(U+3000 1.5) consumed %d", (int)(e - a));
	CHECK(wcstod(b, &e) == 3.14159 && e - b == 9, "wcstod(sp U+3000 3.14159) consumed %d", (int)(e - b));
	CHECK(wcstod(c, &e) == 2250 && e - c == 9, "wcstod(U+2003 2.25e3) consumed %d", (int)(e - c));
	CHECK(wcstof(b, &e) == 3.14159f && e - b == 9, "wcstof");
	CHECK(wcstold(b, &e) == 3.14159L && e - b == 9, "wcstold");
	CHECK(wcstol(L"\u3000" L"77", &e, 10) == 77, "wcstol after U+3000");

	/* C11: integer numerals longer than the internal buffer */
	wchar_t big[700];
	for (int i = 0; i < 600; i++) big[i] = L'0';
	wcscpy(big + 600, L"42");
	errno = 0;
	CHECK(wcstol(big, &e, 10) == 42 && e - big == 602 && !errno, "wcstol 600 zeros: consumed %d", (int)(e - big));
	CHECK(wcstoull(big, &e, 16) == 0x42 && e - big == 602, "wcstoull base 16 long numeral");
	for (int i = 0; i < 600; i++) big[i] = L'9';
	wcscpy(big + 600, L"x");
	errno = 0;
	CHECK(wcstoll(big, &e, 10) == LLONG_MAX && errno == ERANGE && e - big == 600,
	      "wcstoll overflow long numeral: consumed %d", (int)(e - big));
}

/* ------------------------------------------------------- mbsrtowcs */
static void test_mbstate(void)
{
	/* C12: mbsrtowcs(..., NULL) has its own state, not mbrtowc's */
	if (!setlocale(LC_CTYPE, "C.UTF-8")) {
		SKIP("no C.UTF-8 locale");
		return;
	}
	wchar_t wc, buf[8];
	CHECK(mbrtowc(&wc, "\xc3", 1, 0) == (size_t)-2, "mbrtowc partial");
	const char *src = "AB";
	errno = 0;
	CHECK(mbsrtowcs(buf, &src, 8, 0) == 2 && !errno, "mbsrtowcs with mbrtowc mid-character");
	src = "CD";
	CHECK(mbsnrtowcs(buf, &src, 2, 8, 0) == 2, "mbsnrtowcs with mbrtowc mid-character");
	CHECK(mbrtowc(&wc, "\xa9", 1, 0) == 1 && wc == 0xe9, "mbrtowc state kept");
	setlocale(LC_CTYPE, "C");
}

/* ---------------------------------------------- leap-second zones */
static void be32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

/* A version 1 TZif file: types STD (+0) and DST (+1h), one transition to
 * DST at POSIX 1490000000, and two leap seconds (2015-06-30, 2016-12-31)
 * with corrections 26 and 27; times are on the leap-inclusive scale. */
static int write_right_zone(const char *path)
{
	unsigned char f[256], *p = f;
	memset(f, 0, sizeof f);
	memcpy(p, "TZif", 4);
	be32(p + 28, 2);   /* leapcnt */
	be32(p + 32, 1);   /* timecnt */
	be32(p + 36, 2);   /* typecnt */
	be32(p + 40, 8);   /* charcnt */
	p += 44;
	be32(p, 1490000000 + 27); p += 4;
	*p++ = 1;
	be32(p, 0); p[4] = 0; p[5] = 0; p += 6;
	be32(p, 3600); p[4] = 1; p[5] = 4; p += 6;
	memcpy(p, "STD\0DST\0", 8); p += 8;
	be32(p, 1435708800 + 25); be32(p + 4, 26); p += 8;
	be32(p, 1483228800 + 26); be32(p + 4, 27); p += 8;
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return -1;
	int ok = write(fd, f, (size_t)(p - f)) == p - f;
	close(fd);
	return ok ? 0 : -1;
}

static time_t mk(int y, int mo, int d, int h, int mi, int s, struct tm *out)
{
	struct tm tm = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h,
	                 .tm_min = mi, .tm_sec = s, .tm_isdst = -1 };
	time_t t = mktime(&tm);
	if (out) *out = tm;
	return t;
}

static void test_leap_mktime(void)
{
	char path[] = "/tmp/spfxd-right-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0 || (close(fd), write_right_zone(path))) {
		SKIP("cannot write a zone file");
		return;
	}
	char tz[64];
	snprintf(tz, sizeof tz, ":%s", path);
	setenv("TZ", tz, 1);
	tzset();
	struct tm tm;
	time_t t = 1483228826;
	localtime_r(&t, &tm);
	CHECK(tm.tm_sec == 60 && tm.tm_min == 59, "zone file loaded (leap second at :60, sec=%d)", tm.tm_sec);
	/* C45: leap correction against the right scale */
	CHECK(mk(2016, 12, 31, 23, 59, 59, 0) == 1483228825, "mktime 23:59:59 before the leap");
	CHECK((t = mk(2017, 1, 1, 0, 0, 0, &tm)) == 1483228827 && tm.tm_sec == 0 && tm.tm_year == 117,
	      "mktime 00:00:00 after the leap = %lld", (long long)t);
	CHECK((t = mk(2017, 1, 1, 0, 0, 5, 0)) == 1483228832, "mktime 00:00:05 = %lld", (long long)t);
	int bad = 0;
	for (t = 1483228790; t < 1483228900; t++) {
		localtime_r(&t, &tm);
		if (mktime(&tm) != t) bad++;
	}
	CHECK(!bad, "mktime(localtime(t)) != t for %d seconds around the leap", bad);
	/* the DST transition, stored on the leap-inclusive scale */
	bad = 0;
	for (t = 1490000027 - 60; t < 1490000027 + 60; t++) {
		localtime_r(&t, &tm);
		if (mktime(&tm) != t) bad++;
	}
	CHECK(!bad, "mktime(localtime(t)) != t for %d seconds around the DST start", bad);
	CHECK((t = mk(2017, 3, 20, 9, 53, 25, &tm)) == 1490000027 + 5 && tm.tm_isdst == 1,
	      "local time just after the DST start = %lld", (long long)t);
	unlink(path);
	setenv("TZ", "UTC0", 1);
	tzset();
}

/* --------------------------------------------------------- getdate */
static void test_getdate(void)
{
	char path[] = "/tmp/spfxd-datemsk-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		SKIP("mkstemp");
		return;
	}
	const char *tmpl = "%H:%M\n%A\n%Y-%m-%d\n%B\n%Y\n%Y %d\n";
	write(fd, tmpl, strlen(tmpl));
	close(fd);
	setenv("DATEMSK", path, 1);
	setenv("TZ", "UTC0", 1);
	tzset();
	static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
	static const char *months[] = { "January", "February", "March", "April", "May", "June", "July",
	                                "August", "September", "October", "November", "December" };
	for (int tries = 0; tries < 3; tries++) {
		time_t t0 = time(0);
		struct tm now, *r;
		gmtime_r(&t0, &now);
		if (now.tm_hour == 23 && now.tm_min == 59) { sleep(61 - now.tm_sec); continue; }
		int fails = t_fails;
		/* C47: a time alone is today (the hour is not before now) */
		r = getdate("23:59");
		CHECK(r && r->tm_year == now.tm_year && r->tm_mon == now.tm_mon && r->tm_mday == now.tm_mday &&
		      r->tm_hour == 23 && r->tm_min == 59 && r->tm_sec == 0, "getdate(23:59) is today");
		/* a weekday alone: tomorrow's name is tomorrow, at the current time */
		const char *tomorrow = days[(now.tm_wday + 1) % 7];
		r = getdate(tomorrow);
		time_t want = t0 + 86400;
		CHECK(r && labs((long)(mktime(r) - want)) <= 5, "getdate(%s) is tomorrow at this time", tomorrow);
		/* a date alone keeps the current time of day */
		r = getdate("2030-06-15");
		CHECK(r && r->tm_year == 130 && r->tm_mon == 5 && r->tm_mday == 15 && r->tm_hour == now.tm_hour &&
		      r->tm_min == now.tm_min, "getdate(2030-06-15) at the current time");
		/* a month alone: the first such month from now on, day 1 */
		int pm = (now.tm_mon + 11) % 12;
		r = getdate(months[pm]);
		CHECK(r && r->tm_mon == pm && r->tm_mday == 1 && r->tm_year == now.tm_year + (pm < now.tm_mon),
		      "getdate(%s) is the next one, on day 1", months[pm]);
		/* a year alone, or a year and a day: the current month (and day) */
		r = getdate("2030");
		CHECK(r && r->tm_year == 130 && ((r->tm_mon == now.tm_mon && r->tm_mday == now.tm_mday) ||
		      (now.tm_mon == 1 && now.tm_mday == 29)) && r->tm_hour == now.tm_hour,
		      "getdate(2030) = %d-%d-%d, expected the current month and day",
		      r ? r->tm_year + 1900 : -1, r ? r->tm_mon + 1 : -1, r ? r->tm_mday : -1);
		r = getdate("2030 20");
		CHECK(r && r->tm_year == 130 && r->tm_mon == now.tm_mon && r->tm_mday == 20,
		      "getdate(2030 20) = %d-%d-%d, expected the current month",
		      r ? r->tm_year + 1900 : -1, r ? r->tm_mon + 1 : -1, r ? r->tm_mday : -1);
		if (time(0) - t0 < 2 || t_fails > fails) break;
		t_fails = fails;   /* raced with the clock: try again */
	}
	unlink(path);
	unsetenv("DATEMSK");
}

/* -------------------------------------------------------- strftime */
/* through a variable format: the compiler does not know POSIX's '+' flag */
static size_t sf(char *b, size_t n, const char *f, const struct tm *tm) { return strftime(b, n, f, tm); }

static void test_strftime(void)
{
	struct tm tm = { .tm_year = 120, .tm_mon = 8, .tm_mday = 13, .tm_wday = 0, .tm_yday = 256 };
	char buf[256];
	/* C49: POSIX '+' flag */
	CHECK(sf(buf, sizeof buf, "%+4Y", &tm) == 4 && !strcmp(buf, "2020"), "%%+4Y = '%s'", buf);
	CHECK(sf(buf, sizeof buf, "%+6Y", &tm) == 6 && !strcmp(buf, "+02020"), "%%+6Y = '%s'", buf);
	CHECK(sf(buf, sizeof buf, "%+10F", &tm) == 10 && !strcmp(buf, "2020-09-13"), "%%+10F = '%s'", buf);
	CHECK(sf(buf, sizeof buf, "%+12F", &tm) == 12 && !strcmp(buf, "+02020-09-13"), "%%+12F = '%s'", buf);
	CHECK(sf(buf, sizeof buf, "%+3C", &tm) == 3 && !strcmp(buf, "+20"), "%%+3C = '%s'", buf);
	tm.tm_year = 270 - 1900;
	CHECK(sf(buf, sizeof buf, "%+4Y|%+5Y|%+3C%y", &tm) && !strcmp(buf, "0270|+0270|+0270"), "year 270: '%s'", buf);
	tm.tm_year = 12345 - 1900;
	CHECK(sf(buf, sizeof buf, "%+4Y|%+6Y|%05Y|%06Y", &tm) && !strcmp(buf, "+12345|+12345|12345|012345"),
	      "year 12345: '%s'", buf);
	tm.tm_year = 120;
	CHECK(sf(buf, sizeof buf, "%+", &tm) && !strncmp(buf, "Sun Sep 13", 10), "%%+ conversion still works");
	/* C104: a width that overflows int must not wrap */
	CHECK(sf(buf, sizeof buf, "%4294967297Y", &tm) == 0, "huge width overflows the buffer");
	CHECK(sf(buf, sizeof buf, "%99999999999999999999d", &tm) == 0, "huge width (numeric)");

	/* C48/C103: wcsftime with long formats and results */
	static wchar_t wf[2000], ws[4096];
	for (int i = 0; i < 605; i++) wf[i] = L'a';
	wf[605] = 0;
	CHECK(wcsftime(ws, 4096, wf, &tm) == 605, "wcsftime 605-char literal format");
	for (int i = 0; i < 300; i++) wcscpy(wf + 2 * i, L"%Y");
	CHECK(wcsftime(ws, 4096, wf, &tm) == 1200 && !wcsncmp(ws, L"20202020", 8), "wcsftime 300 x %%Y");
	CHECK(wcsftime(ws, 1200, wf, &tm) == 0, "wcsftime result one too long");
	CHECK(wcsftime(ws, 1201, wf, &tm) == 1200 && ws[1200] == 0, "wcsftime result exactly fits");
	CHECK(wcsftime(ws, 4096, L"%2000Y", &tm) == 2000, "wcsftime %%2000Y");
	ws[0] = L'Q';
	tm.tm_zone = "";
	CHECK(wcsftime(ws, 16, L"%Z", &tm) == 0 && ws[0] == 0, "wcsftime empty result is terminated");
	tm.tm_zone = 0;
}

/* ---------------------------------------------------------- adjtime */
static void test_adjtime(void)
{
	/* C50: the query reads the outstanding slew (ADJ_OFFSET_SS_READ) */
	struct { unsigned modes; long offset; long rest[24]; } tx = { 0xa001, 0, { 0 } };
	struct timeval o = { -7, -7 };
	if (syscall(SYS_adjtimex, &tx) < 0) {
		SKIP("adjtimex unavailable");
		return;
	}
	CHECK(!adjtime(0, &o), "adjtime query");
	long us = o.tv_sec * 1000000 + o.tv_usec;
	CHECK(labs(us - tx.offset) <= 100000, "adjtime(NULL) = %ld us, kernel slew %ld us", us, tx.offset);
}

/* ------------------------------------------------------ services db */
static void test_services(void)
{
	/* C51: the alignment of the alias array counts against buflen */
	static _Alignas(8) char area[1200];
	struct servent se, *res;
	char *buf = area + 1;
	memset(area, 0x5a, sizeof area);
	CHECK(getservbyname_r("ssh", "tcp", &se, buf, 640, &res) == ERANGE, "640-byte misaligned buffer is too small");
	int ok = 1;
	for (int i = 641; i < (int)sizeof area; i++) if (area[i] != 0x5a) ok = 0;
	CHECK(ok, "nothing written past the buffer");
	int r = getservbyname_r("ssh", "tcp", &se, buf, 1100, &res);
	CHECK(r != ERANGE, "1100-byte misaligned buffer is enough (%d)", r);
	if (!r && res) CHECK(ntohs(res->s_port) == 22, "ssh port");
}

/* ------------------------------------------------ getaddrinfo (local) */
static void test_gai_local(void)
{
	struct addrinfo h = { .ai_family = AF_INET, .ai_protocol = 132, .ai_flags = AI_NUMERICHOST }, *res, *p;
	/* C52: a protocol hint other than TCP/UDP with any socket type */
	int r = getaddrinfo("1.2.3.4", "80", &h, &res);
	if (!r) {
		int n = 0, bad = 0;
		for (p = res; p; p = p->ai_next, n++)
			if (p->ai_protocol != 132 || p->ai_socktype != SOCK_STREAM) bad++;
		CHECK(n == 1 && !bad, "SCTP hint: %d entries, %d of another protocol", n, bad);
		freeaddrinfo(res);
	} else {
		CHECK(r == EAI_SERVICE || r == EAI_SOCKTYPE, "SCTP hint: error %d", r);
	}
	h.ai_protocol = 200;
	r = getaddrinfo("1.2.3.4", "80", &h, &res);
	if (!r) {
		for (p = res; p; p = p->ai_next) CHECK(p->ai_protocol == 200, "protocol 200 entry has %d", p->ai_protocol);
		freeaddrinfo(res);
	}

	/* C54: numeric zone ids that do not fit in 32 bits are invalid */
	struct addrinfo h6 = { .ai_family = AF_INET6, .ai_flags = AI_NUMERICHOST };
	static const char *badz[] = { "fe80::1%4294967296", "fe80::1%4294967297", "fe80::1%18446744073709551617",
	                              "fe80::1%-1", "fe80::1%+1" };
	for (size_t i = 0; i < sizeof badz / sizeof *badz; i++) {
		r = getaddrinfo(badz[i], 0, &h6, &res);
		CHECK(r != 0, "%s accepted", badz[i]);
		if (!r) freeaddrinfo(res);
	}
	r = getaddrinfo("fe80::1%4294967295", 0, &h6, &res);
	CHECK(!r && ((struct sockaddr_in6 *)res->ai_addr)->sin6_scope_id == 4294967295u, "largest zone id");
	if (!r) freeaddrinfo(res);
	/* parsing the zone id does not clear errno on success (ISO C 7.5) */
	errno = EBADF;
	r = getaddrinfo("fe80::1%5", 0, &h6, &res);
	CHECK(!r && ((struct sockaddr_in6 *)res->ai_addr)->sin6_scope_id == 5 && errno == EBADF,
	      "getaddrinfo(fe80::1%%5) = %d, errno %d", r, errno);
	if (!r) freeaddrinfo(res);

	/* C115: undefined getnameinfo flags */
	struct sockaddr_in sin = { .sin_family = AF_INET };
	char host[64];
	CHECK(getnameinfo((void *)&sin, sizeof sin, host, sizeof host, 0, 0, NI_NUMERICHOST | 0x10000) == EAI_BADFLAGS,
	      "getnameinfo undefined flag");
	CHECK(getnameinfo((void *)&sin, sizeof sin, host, sizeof host, 0, 0, NI_NUMERICHOST) == 0, "getnameinfo ok");
}

/* -------------------------------- getaddrinfo with a private DNS server */
static size_t put_name(unsigned char *p, const char *name)
{
	size_t o = 0;
	while (*name) {
		const char *d = strchr(name, '.');
		size_t l = d ? (size_t)(d - name) : strlen(name);
		p[o++] = (unsigned char)l;
		memcpy(p + o, name, l);
		o += l;
		name += l + (d != 0);
	}
	p[o++] = 0;
	return o;
}

static void dns_server(int fd)
{
	unsigned char q[512], a[512];
	for (;;) {
		struct sockaddr_in from;
		socklen_t fl = sizeof from;
		ssize_t n = recvfrom(fd, q, sizeof q, 0, (void *)&from, &fl);
		if (n < 17) continue;
		char name[256];
		size_t i = 12, k = 0;
		while (i < (size_t)n && q[i] && k < 200) {
			if (k) name[k++] = '.';
			memcpy(name + k, q + i + 1, q[i]);
			k += q[i];
			i += q[i] + 1;
		}
		name[k] = 0;
		i++;
		if (i + 4 > (size_t)n) continue;
		int qtype = q[i] << 8 | q[i + 1];
		size_t qend = i + 4;
		memcpy(a, q, qend);
		a[2] = 0x81;
		a[3] = 0x80;
		a[6] = a[7] = a[8] = a[9] = a[10] = a[11] = 0;
		size_t o = qend;
		int an = 0, rcode = 0;
#define RR(type, len) (a[o++] = 0xc0, a[o++] = 12, a[o++] = 0, a[o++] = (type), a[o++] = 0, a[o++] = 1, \
	a[o++] = 0, a[o++] = 0, a[o++] = 0, a[o++] = 60, a[o++] = 0, a[o++] = (len), an++)
		if (!strcmp(name, "wrongtype.test") && qtype == 1) {
			/* an AAAA record in the answer to an A query */
			RR(28, 16);
			memcpy(a + o, "\x20\x01\x0d\xb8\0\0\0\0\0\0\0\0\0\0\0\x99", 16);
			o += 16;
			RR(1, 4);
			memcpy(a + o, "\x0a\0\0\x07", 4);
			o += 4;
		} else if (!strcmp(name, "wrongtype.test") || !strcmp(name, "v6only.test")) {
			if (qtype == 28) {
				RR(28, 16);
				memcpy(a + o, "\x20\x01\x0d\xb8\0\0\0\0\0\0\0\0\0\0\0\x42", 16);
				o += 16;
			}
		} else if (qtype == 12 && (!strcmp(name, "7.3.2.1.in-addr.arpa") || !strcmp(name, "8.3.2.1.in-addr.arpa"))) {
			unsigned char tmp[128];
			size_t l = put_name(tmp, name[0] == '7' ? "www.remote.example.org" : "host.example.test");
			RR(12, l);
			memcpy(a + o, tmp, l);
			o += l;
		} else {
			rcode = 3;
		}
#undef RR
		a[3] |= (unsigned char)rcode;
		a[7] = (unsigned char)an;
		sendto(fd, a, o, 0, (void *)&from, fl);
	}
}

static int bind_over(const char *content, const char *target)
{
	char path[] = "/tmp/spfxd-etc-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) return -1;
	write(fd, content, strlen(content));
	close(fd);
	int r = mount(path, target, 0, MS_BIND, 0);
	unlink(path);
	return r;
}

/* In a child with private mount, network and UTS namespaces: loopback up,
 * our own resolv.conf and hosts, and a DNS server on 127.0.0.1:53.
 * Returns 0 when the checks ran and passed, 1 when one failed, 2 when the
 * namespace could not be set up. */
static int dns_child(void)
{
	if (unshare(CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS) &&
	    unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS))
		return 2;
	if (mount("none", "/", 0, MS_REC | MS_PRIVATE, 0)) return 2;
	if (bind_over("nameserver 127.0.0.1\nsearch example.test\noptions ndots:1 timeout:1 attempts:1\n",
	              "/etc/resolv.conf") ||
	    bind_over("127.0.0.1 localhost\n", "/etc/hosts"))
		return 2;
	if (sethostname("vm", 2)) return 2;
	/* bring up lo: SIOCGIFFLAGS / SIOCSIFFLAGS with a struct ifreq */
	struct { char name[16]; short flags; char pad[22]; } ifr = { "lo", 0, { 0 } };
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0 || ioctl(s, 0x8913, &ifr)) return 2;
	ifr.flags |= 1;   /* IFF_UP */
	if (ioctl(s, 0x8914, &ifr)) return 2;
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(53) };
	sa.sin_addr.s_addr = htonl(0x7f000001);
	if (bind(s, (void *)&sa, sizeof sa)) return 2;
	pid_t srv = fork();
	if (srv < 0) return 2;
	if (!srv) {
		dns_server(s);
		_exit(0);
	}
	close(s);

	int f0 = t_fails, r;
	struct addrinfo h = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res, *p;
	/* C53: only addresses of the requested family */
	r = getaddrinfo("wrongtype.test", "80", &h, &res);
	CHECK(!r, "getaddrinfo(wrongtype.test) = %d", r);
	if (!r) {
		int n = 0, bad = 0;
		for (p = res; p; p = p->ai_next, n++)
			if (p->ai_family != AF_INET || p->ai_addrlen != sizeof(struct sockaddr_in)) bad++;
		CHECK(n == 1 && !bad, "AF_INET request: %d entries, %d of another family", n, bad);
		freeaddrinfo(res);
	}
	h.ai_family = AF_UNSPEC;
	r = getaddrinfo("wrongtype.test", "80", &h, &res);
	if (!r) {
		int n4 = 0, n6 = 0;
		for (p = res; p; p = p->ai_next) p->ai_family == AF_INET ? n4++ : n6++;
		CHECK(n4 == 1 && n6 == 1, "AF_UNSPEC: %d IPv4 and %d IPv6 entries", n4, n6);
		freeaddrinfo(res);
	}
	struct hostent *he = gethostbyname2("wrongtype.test", AF_INET6);
	CHECK(he && he->h_length == 16 && !he->h_addr_list[1] && (unsigned char)he->h_addr_list[0][15] == 0x42,
	      "gethostbyname2 AF_INET6 sees only the AAAA answer");

	/* C56: a name without addresses of the family is NO_DATA */
	he = gethostbyname("v6only.test");
	CHECK(!he && h_errno == NO_DATA, "gethostbyname(v6only.test) h_errno = %d", h_errno);
	he = gethostbyname("nx.test");
	CHECK(!he && h_errno == HOST_NOT_FOUND, "gethostbyname(nx.test) h_errno = %d", h_errno);
	h.ai_family = AF_INET;
	r = getaddrinfo("v6only.test", "80", &h, &res);
	CHECK(r == EAI_NONAME, "getaddrinfo(v6only.test, AF_INET) = %d", r);
	if (!r) freeaddrinfo(res);

	/* C55: NI_NOFQDN shortens only hosts of the local domain */
	struct sockaddr_in sin = { .sin_family = AF_INET };
	char host[256];
	inet_pton(AF_INET, "1.2.3.7", &sin.sin_addr);
	r = getnameinfo((void *)&sin, sizeof sin, host, sizeof host, 0, 0, NI_NOFQDN | NI_NAMEREQD);
	CHECK(!r && !strcmp(host, "www.remote.example.org"), "NI_NOFQDN remote host: %d '%s'", r, r ? "" : host);
	inet_pton(AF_INET, "1.2.3.8", &sin.sin_addr);
	r = getnameinfo((void *)&sin, sizeof sin, host, sizeof host, 0, 0, NI_NOFQDN | NI_NAMEREQD);
	CHECK(!r && !strcmp(host, "host"), "NI_NOFQDN local host: %d '%s'", r, r ? "" : host);
	r = getnameinfo((void *)&sin, sizeof sin, host, sizeof host, 0, 0, NI_NAMEREQD);
	CHECK(!r && !strcmp(host, "host.example.test"), "without NI_NOFQDN: '%s'", r ? "" : host);

	kill(srv, SIGKILL);
	waitpid(srv, 0, 0);
	return t_fails != f0;
}

static void test_dns(void)
{
	if (emulated) {
		SKIP("namespaces and a DNS server under emulation");
		return;
	}
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		int r = dns_child();
		fflush(stdout);
		_exit(r);
	}
	int st = 0;
	CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st), "DNS child status %#x", st);
	if (WIFEXITED(st) && WEXITSTATUS(st) == 2) SKIP("cannot create network/mount namespaces");
	else CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "DNS checks (see above)");
}

/* ------------------------------------------------------------ iconv */
static void test_iconv(void)
{
	/* C88: //IGNORE drops the whole invalid code unit */
	static const struct { const char *from; const char *in; size_t len; const char *want; } cs[] = {
		{ "UTF-16LE", "A\0\0\xdc" "B\0C\0", 8, "ABC" },
		{ "UTF-16BE", "\0A\xd8\0\0B\0C", 8, "ABC" },   /* high surrogate, then not a low one */
		{ "UTF-32LE", "A\0\0\0\0\0\x11\0B\0\0\0", 12, "AB" },
	};
	for (size_t i = 0; i < sizeof cs / sizeof *cs; i++) {
		iconv_t cd = iconv_open("UTF-8//IGNORE", cs[i].from);
		if (cd == (iconv_t)-1) {
			CHECK(0, "iconv_open %s", cs[i].from);
			continue;
		}
		char out[32] = { 0 }, *ip = (char *)cs[i].in, *op = out;
		size_t il = cs[i].len, ol = sizeof out - 1;
		errno = 0;
		size_t r = iconv(cd, &ip, &il, &op, &ol);
		*op = 0;
		CHECK(r == (size_t)-1 && errno == EILSEQ && il == 0 && !strcmp(out, cs[i].want),
		      "%s//IGNORE: errno %d left %zu out '%s'", cs[i].from, errno, il, out);
		iconv_close(cd);
	}
}

/* ---------------------------------------------------------- Unicode */
static void test_unicode(void)
{
	/* C89: stride-2 case runs */
	CHECK(towupper(0x1dd) == 0x18e && towupper(0x4cf) == 0x4c0 && towupper(0xa794) == 0xa7c4,
	      "towupper U+04CF -> %#x, U+A794 -> %#x", (unsigned)towupper(0x4cf), (unsigned)towupper(0xa794));
	CHECK(iswlower(0x4cf) && iswlower(0xa794) && iswlower(0x1dd), "iswlower U+04CF U+A794 U+01DD");
	CHECK(towupper(0x4ce) == 0x4cd && towupper(0x4cd) == 0x4cd && towlower(0x4c0) == 0x4cf, "neighbours unchanged");
	/* every mapping is a case pair: towlower(towupper(c)) for lower c */
	int bad = 0;
	for (wint_t c = 0; c < 0x20000; c++) {
		wint_t u = towupper(c);
		if (u != c && !iswlower(c)) bad++;
		if (iswupper(c) || iswlower(c)) {
			if (!iswalpha(c) || iswpunct(c)) bad++;
		}
	}
	CHECK(!bad, "%d case/class inconsistencies", bad);
	/* C91: circled letters are alphabetic, not punctuation */
	CHECK(iswalpha(0x24b6) && iswalnum(0x24d0) && !iswpunct(0x24b6) && !iswpunct(0x24e9), "circled letters");
	/* C92: information separators are not white space */
	CHECK(!iswspace(0x1c) && !iswspace(0x1f) && iswspace(0x20) && iswspace(0x3000), "U+001C..U+001F not space");
	wchar_t *e;
	const wchar_t *s = L"\x1c" L"42";
	CHECK(wcstol(s, &e, 10) == 0 && e == s, "wcstol does not skip U+001C");
	/* C93: wcwidth of non-printable code points */
	static const wchar_t np[] = { 0x378, 0x2028, 0x2029, 0xd800, 0xfffe, 0xfdd0, 0x10ffff, 0x3fffd, 0xe0080 };
	for (size_t i = 0; i < sizeof np / sizeof *np; i++)
		CHECK(wcwidth(np[i]) == -1, "wcwidth(U+%04X) = %d", (unsigned)np[i], wcwidth(np[i]));
	CHECK(wcwidth(L'a') == 1 && wcwidth(0x4e00) == 2 && wcwidth(0x301) == 0 && wcwidth(0x3000) == 2 &&
	      wcwidth(0x20000) == 2 && wcwidth(0) == 0, "printable widths");
	const wchar_t ls[] = L"a\u2028b";
	CHECK(wcswidth(ls, 3) == -1, "wcswidth with U+2028");
	int pb = 0;
	for (wint_t c = 0x20; c < 0x30000; c++) if (iswprint(c) != (wcwidth(c) >= 0) && c != 0x7f) pb++;
	CHECK(!pb, "%d code points where iswprint and wcwidth disagree", pb);
}

/* ---------------------------------------------------------- strfmon */
static void test_strfmon(void)
{
	char buf[8192];
	/* C90 */
	CHECK(strfmon(buf, sizeof buf, "%n", INFINITY) == 3 && !strcmp(buf, "inf"), "strfmon inf '%s'", buf);
	CHECK(strfmon(buf, sizeof buf, "%n", -INFINITY) == 4 && !strcmp(buf, "-inf"), "strfmon -inf '%s'", buf);
	CHECK(strfmon(buf, sizeof buf, "%n", NAN) == 3 && !strcmp(buf, "nan"), "strfmon nan '%s'", buf);
	CHECK(strfmon(buf, sizeof buf, "%.0n", INFINITY) == 3 && !strcmp(buf, "inf"), "strfmon %%.0n inf '%s'", buf);
	/* with a left precision, inf and nan take the whole column a finite
	 * value would (digits, separators, radix and fraction), padded with
	 * spaces whatever the fill character */
	static const struct { const char *fmt; double v; const char *want; } col[] = {
		{ "[%#5n]", 1.0, "[     1.00]" }, { "[%#5n]", INFINITY, "[      inf]" },
		{ "[%#5n]", -INFINITY, "[-     inf]" }, { "[%#5n]", NAN, "[      nan]" },
		{ "[%=*#5n]", INFINITY, "[      inf]" }, { "[%(#5n]", -INFINITY, "[(     inf)]" },
		{ "[%#7.3n]", INFINITY, "[         inf]" }, { "[%12#5n]", -INFINITY, "[   -     inf]" },
		{ "[%#2n]", NAN, "[   nan]" }, { "[%#7.0n]", INFINITY, "[     inf]" },
	};
	for (size_t i = 0; i < sizeof col / sizeof *col; i++) {
		ssize_t n = strfmon(buf, sizeof buf, col[i].fmt, col[i].v);
		CHECK(n == (ssize_t)strlen(col[i].want) && !strcmp(buf, col[i].want), "strfmon %s %g = '%s'",
		      col[i].fmt, col[i].v, n < 0 ? "" : buf);
	}
	locale_t us = newlocale(LC_ALL_MASK, "en_US.UTF-8", 0);
	if (us) {
		static const struct { const char *fmt; double v; const char *want; } gcol[] = {
			{ "[%#7.0n]", 1.0, "[ $        1]" }, { "[%#7.0n]", INFINITY, "[ $      inf]" },
			{ "[%#7.0n]", -INFINITY, "[-$      inf]" }, { "[%=*#5n]", NAN, "[ $      nan]" },
		};
		for (size_t i = 0; i < sizeof gcol / sizeof *gcol; i++) {
			ssize_t n = strfmon_l(buf, sizeof buf, us, gcol[i].fmt, gcol[i].v);
			CHECK(n == (ssize_t)strlen(gcol[i].want) && !strcmp(buf, gcol[i].want), "en_US strfmon %s %g = '%s'",
			      gcol[i].fmt, gcol[i].v, n < 0 ? "" : buf);
		}
		freelocale(us);
	} else {
		SKIP("en_US.UTF-8 locale");
	}
	/* C94/C105: no hidden limits on width and precisions */
	CHECK(strfmon(buf, sizeof buf, "%3000n", 1.0) == 3000 && !strcmp(buf + 2996, "1.00"), "%%3000n");
	CHECK(strfmon(buf, sizeof buf, "%-3000n", 1.0) == 3000 && !strncmp(buf, "1.00 ", 5), "%%-3000n");
	CHECK(strfmon(buf, sizeof buf, "%#400n", 1.0) == 404 && !strcmp(buf + 399, " 1.00"), "%%#400n");
	CHECK(strfmon(buf, sizeof buf, "%.150n", 1.0) == 152 && buf[151] == '0' && !buf[152], "%%.150n");
	CHECK(strfmon(buf, sizeof buf, "%.700n", 1.0) == 702, "%%.700n");
	errno = 0;
	CHECK(strfmon(buf, 100, "%.150n", 1.0) == -1 && errno == E2BIG, "too small is E2BIG");
	CHECK(strfmon(buf, sizeof buf, "%99999999999n", 1.0) == -1 && errno == E2BIG, "huge width is E2BIG");
}

int main(void)
{
	emulated = getenv("SPFXD_EMULATED") != 0;
	test_wcsto();
	test_mbstate();
	test_leap_mktime();
	test_getdate();
	test_strftime();
	test_adjtime();
	test_services();
	test_gai_local();
	test_dns();
	test_iconv();
	test_unicode();
	test_strfmon();
	return DONE();
}
