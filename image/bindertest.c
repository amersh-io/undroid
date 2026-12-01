// Minimal binder sanity test: context manager (parent) + client (child),
// one transaction "ping" -> reply "pong". Static aarch64 (zig cc).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <linux/android/binder.h>

#define MAPSZ (128 * 1024)

static int bopen(const char *dev, void **map) {
	int fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) { perror("open"); exit(1); }
	struct binder_version v;
	if (ioctl(fd, BINDER_VERSION, &v) < 0) { perror("BINDER_VERSION"); exit(1); }
	printf("[%d] binder protocol version %d\n", getpid(), v.protocol_version);
	*map = mmap(NULL, MAPSZ, PROT_READ, MAP_PRIVATE, fd, 0);
	if (*map == MAP_FAILED) { perror("mmap"); exit(1); }
	return fd;
}

static int bwr(int fd, void *w, size_t wl, void *r, size_t rl, size_t *got) {
	struct binder_write_read b = {0};
	b.write_buffer = (uintptr_t)w; b.write_size = wl;
	b.read_buffer = (uintptr_t)r; b.read_size = rl;
	int ret = ioctl(fd, BINDER_WRITE_READ, &b);
	if (ret < 0) perror("BINDER_WRITE_READ");
	if (got) *got = b.read_consumed;
	return ret;
}

int main(int argc, char **argv) {
	const char *dev = argc > 1 ? argv[1] : "/dev/binderfs/binder";
	int pfd[2]; pipe(pfd);
	pid_t pid = fork();
	if (pid == 0) {
		char c; read(pfd[0], &c, 1); // wait until the server is context manager
		void *map; int fd = bopen(dev, &map);
		struct { uint32_t cmd; struct binder_transaction_data t; } __attribute__((packed)) w = {0};
		w.cmd = BC_TRANSACTION;
		w.t.target.handle = 0; w.t.code = 1;
		static const char msg[] = "ping";
		w.t.data_size = sizeof msg; w.t.data.ptr.buffer = (uintptr_t)msg;
		uint32_t rbuf[256]; size_t got = 0;
		if (bwr(fd, &w, sizeof w, 0, 0, 0) < 0) return 2;
		for (int i = 0; i < 10; i++) {
			if (bwr(fd, 0, 0, rbuf, sizeof rbuf, &got) < 0) return 3;
			uint8_t *p = (uint8_t *)rbuf, *e = p + got;
			while (p < e) {
				uint32_t cmd = *(uint32_t *)p; p += 4;
				if (cmd == BR_REPLY) {
					struct binder_transaction_data *t = (void *)p;
					printf("[client] BR_REPLY: \"%s\" (%llu bytes)\n", (char *)(uintptr_t)t->data.ptr.buffer, (unsigned long long)t->data_size);
					puts("BINDER-TEST: PASS");
					return 0;
				} else if (cmd == BR_TRANSACTION_COMPLETE || cmd == BR_NOOP) {
					printf("[client] %s\n", cmd == BR_NOOP ? "BR_NOOP" : "BR_TRANSACTION_COMPLETE");
				} else { printf("[client] unexpected cmd 0x%x\n", cmd); return 4; }
				if (_IOC_SIZE(cmd)) p += _IOC_SIZE(cmd);
			}
		}
		return 5;
	}
	void *map; int fd = bopen(dev, &map);
	if (ioctl(fd, BINDER_SET_CONTEXT_MGR, 0) < 0) { perror("SET_CONTEXT_MGR"); return 1; }
	uint32_t enter = BC_ENTER_LOOPER; bwr(fd, &enter, 4, 0, 0, 0);
	write(pfd[1], "x", 1);
	uint32_t rbuf[256]; size_t got;
	for (int i = 0; i < 10; i++) {
		if (bwr(fd, 0, 0, rbuf, sizeof rbuf, &got) < 0) return 6;
		uint8_t *p = (uint8_t *)rbuf, *e = p + got;
		while (p < e) {
			uint32_t cmd = *(uint32_t *)p; p += 4;
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data *t = (void *)p;
				printf("[server] BR_TRANSACTION code=%u from pid %d: \"%s\"\n", t->code, t->sender_pid, (char *)(uintptr_t)t->data.ptr.buffer);
				struct { uint32_t c1; binder_uintptr_t buf; uint32_t c2; struct binder_transaction_data r; } __attribute__((packed)) w = {0};
				w.c1 = BC_FREE_BUFFER; w.buf = t->data.ptr.buffer;
				w.c2 = BC_REPLY;
				static const char rep[] = "pong";
				w.r.data_size = sizeof rep; w.r.data.ptr.buffer = (uintptr_t)rep;
				bwr(fd, &w, sizeof w, 0, 0, 0);
				int st; waitpid(pid, &st, 0);
				printf("[server] client exit %d\n", WEXITSTATUS(st));
				return WEXITSTATUS(st);
			}
			if (_IOC_SIZE(cmd)) p += _IOC_SIZE(cmd);
		}
	}
	return 7;
}
