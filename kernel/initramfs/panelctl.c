// SPDX-License-Identifier: GPL-2.0-only
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define PANEL_PORT "/dev/ttySC1"

#define DLE 0x10
#define STX 0x02
#define ETX 0x03
#define ACK 0x06
#define NAK 0x15

#define ACK_TIMEOUT_MS 60
#define RETRY_PAUSE_MS 50
#define MAX_ATTEMPTS   2
#define REPLY_WAIT_MS  500
#define POLL_PERIOD_MS 1100

static struct timespec start_ts;

static long elapsed_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - start_ts.tv_sec) * 1000L +
	       (now.tv_nsec - start_ts.tv_nsec) / 1000000L;
}

static void delay_ms(unsigned int ms)
{
	struct timespec delay = {
		.tv_sec = ms / 1000,
		.tv_nsec = (long)(ms % 1000) * 1000000L,
	};

	while (nanosleep(&delay, &delay) && errno == EINTR)
		;
}

static int write_all(int fd, const uint8_t *data, size_t size)
{
	size_t sent = 0;

	while (sent < size) {
		ssize_t n = write(fd, data + sent, size - sent);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			perror("panelctl: write");
			return -1;
		}
		sent += (size_t)n;
	}
	return 0;
}

static void send_ack(int fd, uint8_t code)
{
	uint8_t buf[2] = { DLE, code };

	(void)write_all(fd, buf, sizeof(buf));
}

static void print_hex(const uint8_t *buf, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++)
		printf("%s%02x", i ? " " : "", buf[i]);
}

typedef enum {
	RX_IDLE,
	RX_DLE,
	RX_BODY,
	RX_BODY_DLE,
	RX_BCC,
} rx_state_t;

struct panel_ctx {
	int fd;
	rx_state_t state;
	uint8_t body[64];
	size_t body_len;
	uint8_t bcc;
	int got_ack;
	int got_nak;
	uint8_t last_cmd;
};

static void ctx_init(struct panel_ctx *ctx, int fd)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->fd = fd;
	ctx->state = RX_IDLE;
}

static void handle_rx_byte(struct panel_ctx *ctx, uint8_t b)
{
	switch (ctx->state) {
	case RX_IDLE:
		if (b == DLE)
			ctx->state = RX_DLE;
		break;

	case RX_DLE:
		if (b == STX) {
			ctx->body_len = 0;
			ctx->bcc = 0;
			ctx->state = RX_BODY;
		} else if (b == DLE) {
			ctx->state = RX_DLE;
		} else {
			if (b == ACK) {
				ctx->got_ack = 1;
				printf("[%6ld ms] RX: 10 06 (ACK)\n",
				       elapsed_ms());
			} else if (b == NAK) {
				ctx->got_nak = 1;
				printf("[%6ld ms] RX: 10 15 (NAK)\n",
				       elapsed_ms());
			}
			ctx->state = RX_IDLE;
		}
		break;

	case RX_BODY:
		ctx->bcc ^= b;
		if (b == DLE) {
			ctx->state = RX_BODY_DLE;
		} else if (ctx->body_len < sizeof(ctx->body)) {
			ctx->body[ctx->body_len++] = b;
		}
		break;

	case RX_BODY_DLE:
		ctx->bcc ^= b;
		if (b == DLE) {
			if (ctx->body_len < sizeof(ctx->body))
				ctx->body[ctx->body_len++] = DLE;
			ctx->state = RX_BODY;
		} else if (b == ETX) {
			ctx->state = RX_BCC;
		} else {
			ctx->state = RX_IDLE;
		}
		break;

	case RX_BCC:
		if (b == ctx->bcc) {
			send_ack(ctx->fd, ACK);
			printf("[%6ld ms] RX: ", elapsed_ms());
			print_hex(ctx->body, ctx->body_len);
			printf(" -> TX 10 06\n");
			if (ctx->body_len > 0)
				ctx->last_cmd = ctx->body[0];
		} else {
			send_ack(ctx->fd, NAK);
			printf("[%6ld ms] RX: bad BCC 0x%02x (expected 0x%02x) -> TX 10 15\n",
			       elapsed_ms(), b, ctx->bcc);
		}
		fflush(stdout);
		ctx->state = RX_IDLE;
		break;
	}
}

static void pump_rx(struct panel_ctx *ctx, int timeout_ms)
{
	struct pollfd pfd = { .fd = ctx->fd, .events = POLLIN };
	uint8_t buf[128];
	ssize_t n;
	int rc;

	rc = poll(&pfd, 1, timeout_ms);
	if (rc <= 0 || !(pfd.revents & POLLIN))
		return;

	while ((n = read(ctx->fd, buf, sizeof(buf))) > 0) {
		ssize_t i;
		for (i = 0; i < n; i++)
			handle_rx_byte(ctx, buf[i]);
	}
}

static size_t build_frame(uint8_t *out, const uint8_t *body, size_t len)
{
	size_t pos = 0;
	size_t i;
	uint8_t bcc = 0;

	out[pos++] = DLE;
	out[pos++] = STX;
	for (i = 0; i < len; i++) {
		uint8_t v = body[i];
		out[pos++] = v;
		bcc ^= v;
		if (v == DLE) {
			out[pos++] = v;
			bcc ^= v;
		}
	}
	out[pos++] = DLE;
	bcc ^= DLE;
	out[pos++] = ETX;
	bcc ^= ETX;
	out[pos++] = bcc;
	return pos;
}

static int send_cmd(struct panel_ctx *ctx, const uint8_t *body, size_t len,
		    uint8_t wait_cmd)
{
	uint8_t wire[160];
	size_t wire_len;
	int attempt;
	int acked = 0;

	wire_len = build_frame(wire, body, len);

	for (attempt = 0; attempt < MAX_ATTEMPTS; attempt++) {
		long deadline;

		ctx->got_ack = 0;
		ctx->got_nak = 0;
		if (wait_cmd)
			ctx->last_cmd = 0;

		printf("[%6ld ms] TX: ", elapsed_ms());
		print_hex(body, len);
		if (attempt > 0)
			printf(" (retry %d)", attempt);
		printf("\n");
		fflush(stdout);

		if (write_all(ctx->fd, wire, wire_len) < 0)
			return -1;

		deadline = elapsed_ms() + ACK_TIMEOUT_MS;
		while (!ctx->got_ack && !ctx->got_nak) {
			long rem = deadline - elapsed_ms();
			if (rem <= 0)
				break;
			pump_rx(ctx, (int)rem);
		}

		if (ctx->got_ack) {
			acked = 1;
			break;
		}
		if (attempt + 1 < MAX_ATTEMPTS)
			delay_ms(RETRY_PAUSE_MS);
	}

	if (!acked) {
		printf("[%6ld ms] WARN: no ACK for cmd 0x%02x\n",
		       elapsed_ms(), body[0]);
		fflush(stdout);
	}

	if (wait_cmd) {
		long deadline = elapsed_ms() + REPLY_WAIT_MS;
		while (ctx->last_cmd != wait_cmd) {
			long rem = deadline - elapsed_ms();
			if (rem <= 0)
				break;
			pump_rx(ctx, (int)rem);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	static const uint8_t cmd_info[] = { 0x23 };
	static const uint8_t cmd_link[] = { 0x25 };
	static const uint8_t cmd_status[] = { 0x71 };
	static const uint8_t cmd_display[] = { 0x42, 0x31, 0x31, 0x31, 0x09, 0x31 };
	static const uint8_t cmd_backlight[] = {
		0x43, 0x30, 0x01, 0x10, 0x10, 0x10, 0x10
	};
	struct termios tio;
	struct panel_ctx ctx;
	int fd, polling = 0;

	if (argc == 2 && !strcmp(argv[1], "--poll"))
		polling = 1;
	else if (argc != 1) {
		fprintf(stderr, "Usage: panel-init [--poll]\n");
		return 2;
	}

	clock_gettime(CLOCK_MONOTONIC, &start_ts);

	fd = open(PANEL_PORT, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) {
		perror("panelctl: open " PANEL_PORT);
		return 1;
	}
	if (tcgetattr(fd, &tio)) {
		perror("panelctl: tcgetattr");
		close(fd);
		return 1;
	}
	cfmakeraw(&tio);
	tio.c_cflag &= ~(CSIZE | CSTOPB);
	tio.c_cflag |= CS8 | PARENB | PARODD | CLOCAL | CREAD;
	tio.c_cc[VMIN] = 0;
	tio.c_cc[VTIME] = 0;
	if (cfsetispeed(&tio, B9600) || cfsetospeed(&tio, B9600) ||
	    tcsetattr(fd, TCSANOW, &tio)) {
		perror("panelctl: configure 9600 8O1");
		close(fd);
		return 1;
	}
	tcflush(fd, TCIOFLUSH);
	ctx_init(&ctx, fd);

	printf("[%6ld ms] SCIF3 9600 8O1; starting handshake\n", elapsed_ms());
	fflush(stdout);

	/* Drain and ACK any residual panel frames left from the bootloader. */
	{
		long quiet_until = elapsed_ms() + 120;
		while (elapsed_ms() < quiet_until) {
			uint8_t prev_cmd = ctx.last_cmd;
			int prev_ack = ctx.got_ack;
			ctx.last_cmd = 0;
			ctx.got_ack = 0;
			pump_rx(&ctx, 30);
			if (ctx.last_cmd != prev_cmd || ctx.got_ack != prev_ack ||
			    ctx.last_cmd || ctx.got_ack) {
				quiet_until = elapsed_ms() + 120;
			}
		}
		ctx.last_cmd = 0;
		ctx.got_ack = 0;
		ctx.got_nak = 0;
	}

	if (send_cmd(&ctx, cmd_info, sizeof(cmd_info), 0x24) < 0 ||
	    send_cmd(&ctx, cmd_link, sizeof(cmd_link), 0x70) < 0 ||
	    send_cmd(&ctx, cmd_status, sizeof(cmd_status), 0x71) < 0 ||
	    send_cmd(&ctx, cmd_display, sizeof(cmd_display), 0x42) < 0 ||
	    send_cmd(&ctx, cmd_backlight, sizeof(cmd_backlight), 0x43) < 0) {
		close(fd);
		return 1;
	}

	while (polling) {
		long next_poll = elapsed_ms() + POLL_PERIOD_MS;
		while (1) {
			long rem = next_poll - elapsed_ms();
			if (rem <= 0)
				break;
			pump_rx(&ctx, (int)rem);
		}
		if (send_cmd(&ctx, cmd_status, sizeof(cmd_status), 0x71) < 0) {
			close(fd);
			return 1;
		}
	}

	close(fd);
	return 0;
}
