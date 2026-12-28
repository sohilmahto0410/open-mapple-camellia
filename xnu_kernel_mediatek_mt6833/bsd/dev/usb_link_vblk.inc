/*
 * RAM-only USB block-streaming RPC (vblk) for bsd/dev/mapple_usbroot.c.
 * Spliced into bsd/dev/usb_link.c at build time so zero bytes touch phone flash.
 *
 * Framing (prevents ANY stale-packet desync or sector shift):
 *   Phone -> Mac ('B', 20 B): struct vl_blk_req { op, pad, flags, seq, off, len }
 *   Phone -> Mac ('D', <=508 B): raw write bytes for active 'W' request
 *   Mac -> Phone ('R' reply, 12 + payload B): { u32 seq, u32 off, u32 len, data }
 *   Mac -> Phone ('S' reply, 8 B): u64 image_size_bytes
 *   Mac -> Phone ('W' reply, 4 B): u32 ack_seq
 */
struct vl_blk_req {
	uint8_t  op;
	uint8_t  pad;
	uint16_t flags;
	uint32_t seq;
	uint64_t off;
	uint32_t len;
} __attribute__((packed));

struct vl_blk_hdr {
	uint32_t seq;
	uint32_t off;
	uint32_t len;
} __attribute__((packed));

LCK_GRP_DECLARE(vblk_grp, "mp_vblk");
LCK_MTX_DECLARE(vblk_mtx, &vblk_grp);

static struct {
	bool     active;
	bool     send_req;
	bool     done;
	uint8_t  op;
	uint32_t seq;
	uint64_t off;
	uint32_t len;
	uint32_t sent;
	uint32_t got;
	uint8_t *buf;
	uint8_t  ack[8];
	uint64_t size_out;
	int      err;
} vblk;

int usblink_blk_size(uint64_t *size_out);
int usblink_blk_rw(uint8_t op, uint64_t off, void *buf, uint32_t len);

static int
vblk_exec(uint8_t op, uint64_t off, void *buf, uint32_t len, uint64_t *size_out)
{
	if (!vl.musb) {
		return ENXIO;
	}
	int max_tries = (op == 'S') ? 1 : 6;
	for (int attempt = 0; attempt < max_tries; attempt++) {
		while (!vl.configured) {
			vl_sleep_ms(100);
		}
		lck_mtx_lock(&vblk_mtx);
		vblk.op = op;
		vblk.seq++;
		vblk.off = off;
		vblk.len = len;
		vblk.sent = 0;
		vblk.got = 0;
		vblk.buf = (uint8_t *)buf;
		vblk.err = 0;
		vblk.done = false;
		vblk.send_req = true;
		vblk.active = true;
		wakeup(&vl.sleep_chan);
		struct timespec ts = { .tv_sec = (op == 'S') ? 2 : 30, .tv_nsec = 0 };
		while (!vblk.done) {
			int werr = msleep(&vblk.done, &vblk_mtx, PRIBIO, "vblk", &ts);
			if (werr == EWOULDBLOCK) {
				vblk.active = false;
				vblk.send_req = false;
				vblk.err = ETIMEDOUT;
				vblk.done = true;
			}
		}
		int err = vblk.err;
		if (err == 0 && op == 'S' && size_out) {
			*size_out = vblk.size_out;
		}
		lck_mtx_unlock(&vblk_mtx);
		if (err == 0) {
			return 0;
		}
	}
	return EIO;
}

int
usblink_blk_size(uint64_t *size_out)
{
	return vblk_exec('S', 0, NULL, 0, size_out);
}

int
usblink_blk_rw(uint8_t op, uint64_t off, void *buf, uint32_t len)
{
	return vblk_exec(op, off, buf, len, NULL);
}

static bool
vblk_tx(uint8_t *pkt, uint32_t room, uint8_t *type_out, uint32_t *n_out)
{
	if (!vblk.active) {
		return false;
	}
	lck_mtx_lock(&vblk_mtx);
	if (!vblk.active) {
		lck_mtx_unlock(&vblk_mtx);
		return false;
	}
	if (vblk.send_req) {
		struct vl_blk_req req;
		req.op = vblk.op;
		req.pad = 0;
		req.flags = 0;
		req.seq = vblk.seq;
		req.off = vblk.off;
		req.len = vblk.len;
		memcpy(pkt + 4, &req, sizeof(req));
		vblk.send_req = false;
		*type_out = 'B';
		*n_out = (uint32_t)sizeof(req);
		lck_mtx_unlock(&vblk_mtx);
		return true;
	}
	if (vblk.op == 'W' && vblk.sent < vblk.len) {
		uint32_t n = MIN(room, vblk.len - vblk.sent);
		memcpy(pkt + 4, vblk.buf + vblk.sent, n);
		vblk.sent += n;
		*type_out = 'D';
		*n_out = n;
		lck_mtx_unlock(&vblk_mtx);
		return true;
	}
	lck_mtx_unlock(&vblk_mtx);
	return false;
}

static bool
vblk_rx_one(void)
{
	if (!vblk.active) {
		return false;
	}
	uint32_t n = rd16(vl.musb, MUSB_RXCOUNT);
	lck_mtx_lock(&vblk_mtx);
	if (!vblk.active) {
		lck_mtx_unlock(&vblk_mtx);
		return false;
	}
	if (vblk.op == 'R') {
		uint8_t pkt[512];
		if (n > sizeof(pkt)) {
			n = sizeof(pkt);
		}
		if (n > 0) {
			vl_fifo_read(1, pkt, n);
		}
		wr16(vl.musb, MUSB_RXCSR, 0);
		vl.rx_pkts++;
		if (n >= sizeof(struct vl_blk_hdr)) {
			struct vl_blk_hdr hdr;
			memcpy(&hdr, pkt, sizeof(hdr));
			if (hdr.seq == vblk.seq && hdr.len <= n - sizeof(hdr) &&
			    hdr.off <= vblk.len && hdr.len <= vblk.len - hdr.off) {
				memcpy(vblk.buf + hdr.off, pkt + sizeof(hdr), hdr.len);
				vblk.got += hdr.len;
				if (vblk.got >= vblk.len) {
					vblk.active = false;
					vblk.err = 0;
					vblk.done = true;
					wakeup(&vblk.done);
				}
			}
		}
		lck_mtx_unlock(&vblk_mtx);
		return true;
	}
	if (vblk.op == 'S') {
		uint32_t take = MIN(n, 8u - vblk.got);
		if (take > 0) {
			vl_fifo_read(1, vblk.ack + vblk.got, take);
			vblk.got += take;
		}
		wr16(vl.musb, MUSB_RXCSR, 0);
		vl.rx_pkts++;
		if (vblk.got >= 8u) {
			memcpy(&vblk.size_out, vblk.ack, 8);
			vblk.active = false;
			vblk.err = 0;
			vblk.done = true;
			wakeup(&vblk.done);
		}
		lck_mtx_unlock(&vblk_mtx);
		return true;
	}
	if (vblk.op == 'W') {
		uint32_t take = MIN(n, 4u - vblk.got);
		if (take > 0) {
			vl_fifo_read(1, vblk.ack + vblk.got, take);
			vblk.got += take;
		}
		wr16(vl.musb, MUSB_RXCSR, 0);
		vl.rx_pkts++;
		if (vblk.got >= 4u) {
			uint32_t ack_seq = 0;
			memcpy(&ack_seq, vblk.ack, 4);
			vblk.active = false;
			vblk.err = (ack_seq == vblk.seq) ? 0 : EIO;
			vblk.done = true;
			wakeup(&vblk.done);
		}
		lck_mtx_unlock(&vblk_mtx);
		return true;
	}
	lck_mtx_unlock(&vblk_mtx);
	return false;
}
