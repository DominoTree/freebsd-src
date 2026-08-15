/*-
 * Atlantic 2 (AQC113/114/115/116) firmware operations for aq(4).
 *
 * Adapted from the OpenBSD/NetBSD if_aq driver:
 *
 * Copyright (c) 2021 Jonathan Matthew <jonathan@d14n.org>
 * Copyright (c) 2021 Mike Larkin <mlarkin@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/cdefs.h>

#include <sys/param.h>
#include <sys/malloc.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/endian.h>
#include <net/ethernet.h>

#include "aq_common.h"
#include "aq_hw.h"
#include "aq_hw_llh.h"
#include "aq2_hw.h"
#include "aq_fw.h"
#include "aq_dbg.h"

static int aq2_fw_reset(struct aq_hw *hw);
static int aq2_fw_set_mode(struct aq_hw *hw, enum aq_hw_fw_mpi_state mode,
    enum aq_fw_link_speed speed);
static int aq2_fw_get_mode(struct aq_hw *hw, enum aq_hw_fw_mpi_state *mode,
    enum aq_fw_link_speed *speed, enum aq_fw_link_fc *fc);
static int aq2_fw_get_link_info(struct aq_hw *hw, struct aq_hw_link_info *info);
static int aq2_fw_get_mac_addr(struct aq_hw *hw, uint8_t *mac);
static int aq2_fw_get_stats(struct aq_hw *hw, struct aq_hw_stats *stats);
static int aq2_fw_get_link_counters(struct aq_hw *hw, uint32_t *up,
    uint32_t *down);
static int aq2_fw_get_temp(struct aq_hw *hw, int *temp_mc);
static int aq2_fw_get_thermal_limit(struct aq_hw *hw, int *limit_mc);
static int aq2_fw_thermal_arm(struct aq_hw *hw, bool enable);
static int aq2_fw_get_phy_hot_warning(struct aq_hw *hw, bool *hot);
static bool aq2_fw_cable_diag_supported(struct aq_hw *hw);
static int aq2_fw_cable_diag_start(struct aq_hw *hw);
static int aq2_fw_cable_diag_finish(struct aq_hw *hw,
    struct aq_hw_cable_diag *cd);

/* Coherent OUT-window read, bracketed by the transaction id. */
static int
aq2_fw_interface_buffer_read(struct aq_hw *hw, uint32_t reg0, uint32_t *data0,
    uint32_t size0)
{
	uint32_t tid0, tid1, reg, *data, size;
	int timo;

	for (timo = 10000; timo > 0; timo--) {
		tid0 = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_REG);
		if (((tid0 & AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_A) >>
		    AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_A_S) !=
		    ((tid0 & AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_B) >>
		    AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_B_S)) {
			DELAY(10);
			continue;
		}

		/* size0 is a 4-byte multiple: full register-width reads. */
		for (reg = reg0, data = data0, size = size0;
		    size >= 4; reg += 4, data++, size -= 4)
			*data = AQ_READ_REG(hw, reg);

		tid1 = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_REG);
		if (tid0 == tid1)
			break;
	}
	if (timo == 0) {
		device_printf(hw->dev, "A2 interface buffer read timeout\n");
		return (ETIMEDOUT);
	}
	return (0);
}

/* Repack a version word into fw_version's major.minor.build layout. */
static uint32_t
aq2_fw_version_raw(uint32_t v)
{
	return ((((v & AQ2_FW_INTERFACE_OUT_VERSION_MAJOR) >>
	    AQ2_FW_INTERFACE_OUT_VERSION_MAJOR_S) << 24) |
	    (((v & AQ2_FW_INTERFACE_OUT_VERSION_MINOR) >>
	    AQ2_FW_INTERFACE_OUT_VERSION_MINOR_S) << 16) |
	    ((v & AQ2_FW_INTERFACE_OUT_VERSION_BUILD) >>
	    AQ2_FW_INTERFACE_OUT_VERSION_BUILD_S));
}

/* Boot the A2 firmware and select the A2 firmware ops. */
int
aq2_fw_reboot(struct aq_hw *hw)
{
	uint32_t v, ver[2], filter_caps[3];
	int timo, err;
	const char *iface;

	hw->fw_ops = &aq2_fw_ops;

	AQ_WRITE_REG(hw, AQ2_MCP_HOST_REQ_INT_CLR_REG, 1);
	AQ_WRITE_REG(hw, AQ2_MIF_BOOT_REG, 1);	/* reboot request */
	for (timo = 20000; timo > 0; timo--) {
		v = AQ_READ_REG(hw, AQ2_MIF_BOOT_REG);
		if ((v & AQ2_MIF_BOOT_BOOT_STARTED) && v != 0xffffffff)
			break;
		DELAY(10);
	}
	if (timo <= 0) {
		device_printf(hw->dev, "A2 firmware reboot timeout\n");
		return (ETIMEDOUT);
	}
	trace(hw, dbg_init, "aq2> F/W boot started, %d ms", (20000 - timo) / 100);

	for (timo = 200000; timo > 0; timo--) {
		v = AQ_READ_REG(hw, AQ2_MIF_BOOT_REG);
		if (v & AQ2_MIF_BOOT_COMPLETE)
			break;
		v = AQ_READ_REG(hw, AQ2_MCP_HOST_REQ_INT_REG);
		if (v & AQ2_MCP_HOST_REQ_INT_READY)
			break;
		DELAY(10);
	}
	if (timo <= 0) {
		device_printf(hw->dev, "A2 firmware restart timeout\n");
		return (ETIMEDOUT);
	}
	trace(hw, dbg_init, "aq2> F/W boot complete, %d ms",
	    (200000 - timo) / 100);

	v = AQ_READ_REG(hw, AQ2_MIF_BOOT_REG);
	if (v & AQ2_MIF_BOOT_FAILED) {
		device_printf(hw->dev, "A2 firmware restart failed\n");
		return (EIO);
	}
	v = AQ_READ_REG(hw, AQ2_MCP_HOST_REQ_INT_REG);
	if (v & AQ2_MCP_HOST_REQ_INT_READY) {
		device_printf(hw->dev, "A2 firmware required but not present\n");
		return (ENXIO);
	}

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_VERSION_BUNDLE_REG, ver, sizeof(ver));
	if (err != 0)
		return (err);
	hw->fw_version.raw = aq2_fw_version_raw(ver[0]);
	hw->fw_mac_version.raw = aq2_fw_version_raw(ver[1]);

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_VERSION_IFACE_REG, &v, sizeof(v));
	if (err != 0)
		return (err);
	hw->aq2_iface = v & AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER;
	switch (hw->aq2_iface) {
	case AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_A0:
		iface = "A0";
		break;
	case AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_B0:
		iface = "B0";
		break;
	default:
		iface = "unknown";
		break;
	}
	hw->chip_family = "Atlantic 2";
	hw->chip_rev = iface;
	aq_fw_announce(hw);

	/* Base row added to every action-resolver-table index. */
	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_FILTER_CAPS_REG, filter_caps,
	    sizeof(filter_caps));
	if (err != 0)
		return (err);
	hw->art_filter_base_index = ((filter_caps[2] &
	    AQ2_FW_INTERFACE_OUT_FILTER_CAPS3_RESOLVER_BASE_INDEX) >>
	    AQ2_FW_INTERFACE_OUT_FILTER_CAPS3_RESOLVER_BASE_INDEX_SHIFT) * 8;
	trace(hw, dbg_init, "aq2> ART filter base index = %u",
	    hw->art_filter_base_index);

	return (0);
}

/* Commit an IN-window write; wait for the MCP ack. */
static int
aq2_fw_wait_shared_ack(struct aq_hw *hw)
{
	int err;

	AQ_WRITE_REG(hw, AQ2_MIF_HOST_FINISHED_STATUS_WRITE_REG,
	    AQ2_MIF_HOST_FINISHED_STATUS_ACK);
	err = AQ_HW_WAIT_FOR((AQ_READ_REG(hw,
	    AQ2_MIF_HOST_FINISHED_STATUS_READ_REG) &
	    AQ2_MIF_HOST_FINISHED_STATUS_ACK) == 0, 100, 1000);
	if (err != 0)
		trace_error(hw, dbg_fw, "aq2> shared buffer ack timed out");

	return (err);
}

static int
aq2_fw_reset(struct aq_hw *hw)
{
	uint32_t v;
	int err;

	AQ_WRITE_REG_BIT(hw, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG,
	    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE, 0,
	    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_ACTIVE);

	AQ_WRITE_REG(hw, AQ2_FW_INTERFACE_IN_MTU_REG, HW_ATL_B0_MTU_JUMBO);

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_REQUEST_POLICY_REG);
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_QUEUE_OR_TC;
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_RX_QUEUE_TC_INDEX;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_ACCEPT;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_QUEUE_OR_TC;
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_RX_QUEUE_TC_INDEX;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_ACCEPT;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_PROMISC_QUEUE_OR_TC;
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_PROMISC_RX_QUEUE_TX_INDEX;
	AQ_WRITE_REG(hw, AQ2_FW_INTERFACE_IN_REQUEST_POLICY_REG, v);

	trace(hw, dbg_init, "aq2> reset: mtu %u, request policy %#x",
	    HW_ATL_B0_MTU_JUMBO, v);

	err = aq2_fw_wait_shared_ack(hw);
	if (err != 0)
		device_printf(hw->dev, "A2 firmware reset timed out\n");
	return (err);
}

static int
aq2_fw_get_mac_addr(struct aq_hw *hw, uint8_t *mac)
{
	uint32_t mac_addr[2];

	mac_addr[0] = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_MAC_ADDRESS_REG);
	mac_addr[1] = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_MAC_ADDRESS_REG + 4);

	if (mac_addr[0] == 0 && mac_addr[1] == 0) {
		device_printf(hw->dev, "A2 mac address not found\n");
		return (ENXIO);
	}

	mac_addr[0] = htole32(mac_addr[0]);
	mac_addr[1] = htole32(mac_addr[1]);
	memcpy(mac, (uint8_t *)mac_addr, ETHER_ADDR_LEN);
	trace(hw, dbg_init, "aq2> MAC addr %6D", mac, ":");
	return (0);
}

/* No fw_mtx: iflib or a cable diagnostic run serialises IN window writers. */
static int
aq2_fw_set_mode(struct aq_hw *hw, enum aq_hw_fw_mpi_state mode,
    enum aq_fw_link_speed speed)
{
	uint32_t v;
	int err;

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG);
	v &= ~(AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N5G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_5G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N2G5 |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_2G5 |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G_HD |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M_HD |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M_HD);
	v &= ~AQ2_FW_INTERFACE_IN_LINK_OPTIONS_LINK_UP;

	if (mode == MPI_INIT) {
		if (speed & aq_fw_10G)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10G;
		if (speed & aq_fw_5G)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N5G |
			    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_5G;
		if (speed & aq_fw_2G5)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N2G5 |
			    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_2G5;
		if (speed & aq_fw_1G)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G;
		if (speed & aq_fw_100M)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M;
		if (speed & aq_fw_10M)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M;

		v &= ~(AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_TX |
		    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_RX);
		if (hw->fc.fc_tx)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_TX;
		if (hw->fc.fc_rx)
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_RX;

		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_LINK_UP;
	} else {
		AQ_WRITE_REG_BIT(hw, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG,
		    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE, 0,
		    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_SHUTDOWN);
	}

	trace(hw, dbg_init, "aq2> set mode %d, speed mask %#x, link options %#x",
	    mode, speed, v);

	/* Options acked before ACTIVE so bring-up negotiates the new mask. */
	AQ_WRITE_REG(hw, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG, v);
	if (mode == MPI_INIT) {
		err = aq2_fw_wait_shared_ack(hw);
		if (err != 0)
			return (err);
		AQ_WRITE_REG_BIT(hw, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG,
		    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE, 0,
		    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_ACTIVE);
	}
	return (aq2_fw_wait_shared_ack(hw));
}

static int
aq2_fw_get_mode(struct aq_hw *hw, enum aq_hw_fw_mpi_state *modep,
    enum aq_fw_link_speed *speedp, enum aq_fw_link_fc *fcp)
{
	uint32_t v;
	enum aq_fw_link_speed speed;
	enum aq_fw_link_fc fc = aq_fw_fc_none;

	if (modep != NULL)
		*modep = MPI_INIT;

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_LINK_STATUS_REG);
	switch ((v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE) >>
	    AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_S) {
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_10G:
		speed = aq_fw_10G;
		break;
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_5G:
		speed = aq_fw_5G;
		break;
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_2G5:
		speed = aq_fw_2G5;
		break;
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_1G:
		speed = aq_fw_1G;
		break;
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_100M:
		speed = aq_fw_100M;
		break;
	case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_10M:
		speed = aq_fw_10M;
		break;
	default:
		speed = aq_fw_none;
		break;
	}
	if (speedp != NULL)
		*speedp = speed;

	if (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_PAUSE_TX)
		fc |= aq_fw_fc_ENABLE_TX;
	if (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_PAUSE_RX)
		fc |= aq_fw_fc_ENABLE_RX;
	if (fcp != NULL)
		*fcp = fc;

	trace_detail(hw, dbg_init,
	    "aq2> get mode: link status %#x, speed %d, fc %d", v, speed, fc);

	return (0);
}

static int
aq2_fw_get_link_info(struct aq_hw *hw, struct aq_hw_link_info *info)
{
	uint32_t v;

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_LINK_STATUS_REG);

	info->full_duplex =
	    (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_DUPLEX) != 0;
	info->eee = (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_EEE) != 0;
	info->state = v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_STATE;
	info->has_state = true;
	info->state_name = NULL;

	return (0);
}

/* Allow for wraps of A0's 32-bit counters. */
#define AQ2_STAT(dst, src) do {						\
	if (cur.src < last->src &&					\
	    (sizeof(cur.src) == sizeof(uint64_t) ||			\
	    last->src - cur.src < (1U << 31)))				\
		stats->restart = true;					\
	stats->dst = cur.src;						\
} while (0)

static int
aq2_fw_get_stats(struct aq_hw *hw, struct aq_hw_stats *stats)
{
	union aq2_fw_statistics cur, *last = &hw->aq2_stats_last;
	int err;

	memset(stats, 0, sizeof(*stats));

	err = aq2_fw_interface_buffer_read(hw, AQ2_FW_INTERFACE_OUT_STATS_REG,
	    (uint32_t *)&cur, sizeof(cur));
	if (err != 0) {
		trace_error(hw, dbg_fw,
		    "aq2> statistics read FAILED, error %d", err);
		return (err);
	}

	if (hw->aq2_iface == AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_A0) {
		AQ2_STAT(uprc, a0.rx_unicast_frames);
		AQ2_STAT(mprc, a0.rx_multicast_frames);
		AQ2_STAT(bprc, a0.rx_broadcast_frames);
		AQ2_STAT(erpr, a0.rx_errors);
		AQ2_STAT(ubrc, a0.rx_unicast_octets);
		AQ2_STAT(mbrc, a0.rx_multicast_octets);
		AQ2_STAT(bbrc, a0.rx_broadcast_octets);
		AQ2_STAT(prc, a0.rx_good_frames);
		AQ2_STAT(uptc, a0.tx_unicast_frames);
		AQ2_STAT(mptc, a0.tx_multicast_frames);
		AQ2_STAT(bptc, a0.tx_broadcast_frames);
		AQ2_STAT(erpt, a0.tx_errors);
		AQ2_STAT(ubtc, a0.tx_unicast_octets);
		AQ2_STAT(mbtc, a0.tx_multicast_octets);
		AQ2_STAT(bbtc, a0.tx_broadcast_octets);
		AQ2_STAT(ptc, a0.tx_good_frames);
	} else if (hw->aq2_iface == AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_B0) {
		/* B0 reports aggregate octets only; per-cast stays zero. */
		AQ2_STAT(brc, b0.rx_good_octets);
		AQ2_STAT(btc, b0.tx_good_octets);
		AQ2_STAT(uprc, b0.rx_unicast_frames);
		AQ2_STAT(mprc, b0.rx_multicast_frames);
		AQ2_STAT(bprc, b0.rx_broadcast_frames);
		AQ2_STAT(erpr, b0.rx_errors);
		AQ2_STAT(prc, b0.rx_good_frames);
		AQ2_STAT(uptc, b0.tx_unicast_frames);
		AQ2_STAT(mptc, b0.tx_multicast_frames);
		AQ2_STAT(bptc, b0.tx_broadcast_frames);
		AQ2_STAT(erpt, b0.tx_errors);
		AQ2_STAT(ptc, b0.tx_good_frames);
	} else {
		trace_warn(hw, dbg_fw,
		    "aq2> unknown F/W interface version %u, no statistics",
		    hw->aq2_iface);
	}
	if (stats->restart)
		trace(hw, dbg_fw, "aq2> statistics restarted");
	*last = cur;

	return (0);
}
#undef AQ2_STAT

/* Only the A0 interface layout carries the link transition counters. */
static int
aq2_fw_get_link_counters(struct aq_hw *hw, uint32_t *up, uint32_t *down)
{
	union aq2_fw_statistics u;
	int err;

	if (hw->aq2_iface != AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_A0)
		return (ENOTSUP);

	err = aq2_fw_interface_buffer_read(hw, AQ2_FW_INTERFACE_OUT_STATS_REG,
	    (uint32_t *)&u, sizeof(u));
	if (err != 0) {
		trace_error(hw, dbg_fw,
		    "aq2> link counter read FAILED, error %d", err);
		return (err);
	}

	*up = u.a0.link_up;
	*down = u.a0.link_down;

	return (0);
}

static int
aq2_fw_get_temp(struct aq_hw *hw, int *temp_mc)
{
	uint32_t raw;
	int err;

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_REG, &raw, sizeof(raw));
	if (err != 0)
		return (err);

	/* The F/W zeroes the block until the PHY reports in. */
	if ((raw & AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_READY) == 0) {
		trace_detail(hw, dbg_fw, "aq2> PHY health monitor not ready");
		return (ENXIO);
	}

	/* F/W reports whole degrees Celsius, signed. */
	*temp_mc = (int)(int8_t)((raw &
	    AQ2_FW_INTERFACE_OUT_PHY_TEMPERATURE) >>
	    AQ2_FW_INTERFACE_OUT_PHY_TEMPERATURE_S) * 1000;

	return (0);
}

/* interface-in thermal_shutdown.enable; the F/W boots with it set. */
static int
aq2_fw_thermal_arm(struct aq_hw *hw, bool enable)
{
	uint32_t v, want;
	int err, limit_mc;

	/* No threshold means an unpopulated word or a departed adapter. */
	err = aq2_fw_get_thermal_limit(hw, &limit_mc);
	if (err != 0)
		return (err);

	mtx_lock(&hw->fw_mtx);
	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_REG);
	if (enable)
		want = v | AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_ENABLE;
	else
		want = v & ~AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_ENABLE;
	if (want != v) {
		AQ_WRITE_REG(hw, AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_REG,
		    want);
		err = aq2_fw_wait_shared_ack(hw);
		/* Unacked: put the word back so the next poll retries. */
		if (err != 0)
			AQ_WRITE_REG(hw,
			    AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_REG, v);
	}
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

/* interface-in thermal_shutdown.shutdown_temperature, whole degC. */
static int
aq2_fw_get_thermal_limit(struct aq_hw *hw, int *limit_mc)
{
	uint32_t v;
	int temp_c;

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_REG);
	temp_c = (v & AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_TEMP) >>
	    AQ2_FW_INTERFACE_IN_THERMAL_SHUTDOWN_TEMP_S;
	if (temp_c == 0 || temp_c == 0xff)
		return (ENXIO);
	*limit_mc = temp_c * 1000;

	return (0);
}

static int
aq2_fw_get_phy_fault(struct aq_hw *hw, uint16_t *fault)
{
	uint32_t health, code;
	int err;

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_REG, &health,
	    sizeof(health));
	if (err != 0)
		return (err);

	if ((health & AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_FAULT) == 0) {
		*fault = 0;
		return (0);
	}

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_PHY_FAULT_CODE_REG, &code, sizeof(code));
	if (err != 0)
		return (err);

	*fault = (uint16_t)(code & AQ2_FW_INTERFACE_OUT_PHY_FAULT_CODE);

	return (0);
}

static int
aq2_fw_get_phy_hot_warning(struct aq_hw *hw, bool *hot)
{
	uint32_t health;
	int err;

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_REG, &health,
	    sizeof(health));
	if (err != 0)
		return (err);

	if ((health & AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_READY) == 0)
		return (ENXIO);

	*hot = (health & AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_HOT) != 0;

	return (0);
}

static int
aq2_fw_get_fw_health(struct aq_hw *hw, struct aq_hw_fw_health *h)
{
	uint32_t mac[2], phy, v;
	int err;

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_MAC_HEALTH_MONITOR_REG, mac, sizeof(mac));
	if (err == 0)
		err = aq2_fw_interface_buffer_read(hw,
		    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_REG, &phy,
		    sizeof(phy));
	if (err == 0)
		err = aq_hw_err_from_flags(hw);
	if (err != 0)
		return (err);

	h->ready[0] = (mac[0] &
	    AQ2_FW_INTERFACE_OUT_MAC_HEALTH_MONITOR_READY) != 0;
	h->ready[1] = (phy &
	    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_READY) != 0;
	h->beat[0] = (mac[0] &
	    AQ2_FW_INTERFACE_OUT_HEALTH_MONITOR_HEART_BEAT) >>
	    AQ2_FW_INTERFACE_OUT_HEALTH_MONITOR_HEART_BEAT_S;
	h->beat[1] = (phy & AQ2_FW_INTERFACE_OUT_HEALTH_MONITOR_HEART_BEAT) >>
	    AQ2_FW_INTERFACE_OUT_HEALTH_MONITOR_HEART_BEAT_S;
	h->fault = (mac[0] & AQ2_FW_INTERFACE_OUT_MAC_HEALTH_MONITOR_FAULT) ?
	    (mac[1] & AQ2_FW_INTERFACE_OUT_MAC_FAULT_CODE) : 0;

	/* The PHY version appears once the PHY has booted. */
	if (h->ready[1] && hw->fw_phy_version.raw == 0 &&
	    aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_VERSION_PHY_REG, &v, sizeof(v)) == 0 &&
	    v != 0 && v != UINT32_MAX)
		hw->fw_phy_version.raw = aq2_fw_version_raw(v);

	return (0);
}

struct aq2_fw_log_record {
	uint8_t reserved;
	uint8_t size;		/* padded to a dword */
	uint16_t seq;
	uint16_t type;
	uint32_t timestamp;
	uint8_t len;
	uint8_t text[];
} __packed;

static bool
aq2_fw_log_valid(const struct aq2_fw_log_record *r, uint32_t left)
{
	uint32_t i;
	uint8_t c;

	if (r->type != 0x1800 || r->len == 0 || r->size > left ||
	    r->size != roundup2(sizeof(*r) + r->len, 4))
		return (false);
	for (i = 0; i < r->len; i++) {
		c = r->text[i];
		if ((c < 0x20 || c > 0x7e) && c != '\n')
			return (false);
	}
	return (true);
}

static void
aq2_fw_log_emit(const struct aq2_fw_log_record *r, aq_fw_log_emit_t *emit,
    void *arg)
{
	char text[128];
	uint32_t i, n;

	n = snprintf(text, sizeof(text), "%u ", r->timestamp);
	for (i = 0; i < r->len && n + i < sizeof(text) - 1; i++) {
		if (r->text[i] == '\n')
			break;
		text[n + i] = r->text[i];
	}
	text[n + i] = '\0';
	emit(arg, text);
}

static int
aq2_fw_log(struct aq_hw *hw, enum aq_fw_log_mode mode,
    aq_fw_log_emit_t *emit, void *arg)
{
	const uint32_t size = AQ2_FW_INTERFACE_OUT_TRACE_RING_SIZE;
	const struct aq2_fw_log_record *r;
	uint16_t offsets[AQ2_FW_INTERFACE_OUT_TRACE_RING_SIZE /
	    (sizeof(*r) + 1)];
	uint8_t *ring;
	uint32_t sync, end, off, count;
	uint16_t age;
	int err;

	/* Odd while a record is being written; take the finished ones. */
	sync = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_TRACE_REG) & ~1;
	err = aq_hw_err_from_flags(hw);
	if (err != 0)
		return (err);
	if (emit == NULL) {
		if (mode == AQ_FW_LOG_NEW)
			hw->fw_log_sync = sync;
		return (0);
	}
	if (mode == AQ_FW_LOG_NEW && sync == hw->fw_log_sync)
		return (0);
	ring = malloc(size, M_DEVBUF, M_NOWAIT);
	if (ring == NULL)
		return (ENOMEM);
	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_TRACE_RING_REG, (uint32_t *)ring, size);
	if (err != 0)
		goto out;
	end = AQ_READ_REG(hw, AQ2_FW_INTERFACE_OUT_TRACE_REG);
	err = aq_hw_err_from_flags(hw);
	if (err != 0)
		goto out;

	/* The writer increments sync twice per record, starting at seq 0. */
	count = nitems(offsets);
	if (mode == AQ_FW_LOG_NEW)
		count = MIN(count, (sync - hw->fw_log_sync) / 2);
	memset(offsets, 0xff, sizeof(offsets));
	for (off = 0; off + sizeof(*r) <= size;) {
		r = (const void *)(ring + off);
		if (!aq2_fw_log_valid(r, size - off)) {
			off += 4;
			continue;
		}
		age = (uint16_t)(sync / 2 - 1 - r->seq);
		if (age < count)
			offsets[age] = off;
		off += r->size;
	}
	while (count != 0) {
		off = offsets[--count];
		if (off == UINT16_MAX)
			continue;
		/* Skip a record the writer has since reused. */
		if (end != sync && AQ_READ_REG(hw,
		    AQ2_FW_INTERFACE_OUT_TRACE_RING_REG + off) !=
		    *(const uint32_t *)(ring + off))
			continue;
		aq2_fw_log_emit((const void *)(ring + off), emit, arg);
	}
	if (mode == AQ_FW_LOG_NEW)
		hw->fw_log_sync = sync;
out:
	free(ring, M_DEVBUF);
	return (err);
}

static void
aq2_fw_trace_link(struct aq_hw *hw, int lvl)
{
	uint32_t opts, st, caps, lkp, mac[2], phy[2];

	if (!aq_trace_on(hw, lvl, dbg_fw))
		return;

	opts = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG);
	if (aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_LINK_STATUS_REG, &st, sizeof(st)) != 0 ||
	    aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_DEVICE_LINK_CAPS_REG, &caps,
	    sizeof(caps)) != 0 ||
	    aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_LKP_LINK_CAPS_REG, &lkp, sizeof(lkp)) != 0 ||
	    aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_MAC_HEALTH_MONITOR_REG, mac,
	    sizeof(mac)) != 0 ||
	    aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_PHY_HEALTH_MONITOR_REG, phy, sizeof(phy)) != 0)
		return;

	aq_trace_base(hw, lvl, dbg_fw, "aq2> link opts %08x st %08x caps %08x "
	    "lkp %08x mac %08x %08x phy %08x %08x", opts, st, caps, lkp,
	    mac[0], mac[1], phy[0], phy[1]);
}

/*
 * A run starts on the toggle's rising edge, not on any change of it, and the
 * firmware publishes each completed run under a fresh transaction id.  The
 * IN window is driver-owned, so nothing clears the bit on our behalf: drive
 * it low, then high, and lower it again once the run ends, leaving the next
 * request's edge unambiguous however this one finished.  A falling edge
 * starts nothing, so the extra writes cost only their acks.
 */
#define	AQ2_CABLE_DIAG_WAIT_SECS	10
#define	AQ2_CABLE_DIAG_POLLS		120	/* at hz/4 each, thirty seconds */

static void
aq2_fw_cable_diag_arm(struct aq_hw *hw, bool run)
{
	uint32_t v;

	v = AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_CABLE_DIAG_REG);
	v &= ~(AQ2_FW_INTERFACE_IN_CABLE_DIAG_TOGGLE |
	    AQ2_FW_INTERFACE_IN_CABLE_DIAG_WAIT);
	v |= AQ2_CABLE_DIAG_WAIT_SECS <<
	    AQ2_FW_INTERFACE_IN_CABLE_DIAG_WAIT_S;
	if (run)
		v |= AQ2_FW_INTERFACE_IN_CABLE_DIAG_TOGGLE;
	AQ_WRITE_REG(hw, AQ2_FW_INTERFACE_IN_CABLE_DIAG_REG, v);
}

static bool
aq2_fw_cable_diag_supported(struct aq_hw *hw)
{
	uint32_t caps;

	if (aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_DEVICE_CAPS_REG, &caps, sizeof(caps)) != 0 ||
	    aq_hw_err_from_flags(hw) != 0)
		return (false);
	return ((caps & AQ2_FW_INTERFACE_OUT_DEVICE_CAPS_CABLE_DIAG) != 0);
}

/* Lower the request whatever happened, so the next edge is real. */
static int
aq2_fw_cable_diag_disarm(struct aq_hw *hw, int err)
{
	int err2;

	aq2_fw_cable_diag_arm(hw, false);
	err2 = aq2_fw_wait_shared_ack(hw);
	/* After a run, an unrequested PHY ignores a link request for a while. */
	if (err2 == 0 && (AQ_READ_REG(hw, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG) &
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_LINK_UP) == 0) {
		err2 = aq2_fw_reboot(hw);
		if (err2 == 0)
			err2 = aq2_fw_reset(hw);
	}
	return (err != 0 ? err : err2);
}

static int
aq2_fw_cable_diag_start(struct aq_hw *hw)
{
	uint32_t v;
	int err;

	if (!aq2_fw_cable_diag_supported(hw))
		return (ENOTSUP);

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_TRANSACT_REG, &v, sizeof(v));
	if (err == 0)
		err = aq_hw_err_from_flags(hw);
	if (err != 0)
		return (err);
	hw->cable_diag_tid = v & AQ2_FW_INTERFACE_OUT_CABLE_DIAG_TRANSACT_ID;

	aq2_fw_cable_diag_arm(hw, false);
	err = aq2_fw_wait_shared_ack(hw);
	if (err != 0)
		return (err);

	aq2_fw_cable_diag_arm(hw, true);
	err = aq2_fw_wait_shared_ack(hw);
	/* The edge may have landed even unacked, so lower it on the way out. */
	if (err != 0)
		return (aq2_fw_cable_diag_disarm(hw, err));

	return (0);
}

static int
aq2_fw_cable_diag_finish(struct aq_hw *hw, struct aq_hw_cable_diag *cd)
{
	uint32_t lane[AQ_CABLE_PAIRS];
	uint32_t v, tid;
	int err, i, timo;

	for (timo = AQ2_CABLE_DIAG_POLLS; timo > 0; timo--) {
		pause("aqcdiag", hz / 4);
		err = aq2_fw_interface_buffer_read(hw,
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_TRANSACT_REG, &v,
		    sizeof(v));
		if (err == 0)
			err = aq_hw_err_from_flags(hw);
		if (err != 0)
			return (aq2_fw_cable_diag_disarm(hw, err));
		tid = v & AQ2_FW_INTERFACE_OUT_CABLE_DIAG_TRANSACT_ID;
		if (tid != hw->cable_diag_tid)
			break;
	}
	if (timo == 0) {
		trace_error(hw, dbg_fw, "aq2> cable diagnostic timed out");
		return (aq2_fw_cable_diag_disarm(hw, ETIMEDOUT));
	}

	err = aq2_fw_interface_buffer_read(hw,
	    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_REG, lane, sizeof(lane));
	if (err == 0)
		err = aq_hw_err_from_flags(hw);
	if (err != 0)
		return (aq2_fw_cable_diag_disarm(hw, err));

	for (i = 0; i < AQ_CABLE_PAIRS; i++) {
		cd->pair[i].result = lane[i] &
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_RESULT;
		cd->pair[i].dist = (lane[i] &
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_DIST) >>
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_DIST_S;
		cd->pair[i].far_dist = (lane[i] &
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_FAR_DIST) >>
		    AQ2_FW_INTERFACE_OUT_CABLE_DIAG_FAR_DIST_S;
		cd->pair[i].dist_valid = true;
		cd->pair[i].far_valid = true;
	}

	return (aq2_fw_cable_diag_disarm(hw, 0));
}

const struct aq_firmware_ops aq2_fw_ops = {
	.reset = aq2_fw_reset,
	.set_mode = aq2_fw_set_mode,
	.get_mode = aq2_fw_get_mode,
	.get_link_info = aq2_fw_get_link_info,
	.get_mac_addr = aq2_fw_get_mac_addr,
	.get_stats = aq2_fw_get_stats,
	.get_link_counters = aq2_fw_get_link_counters,
	.get_temp = aq2_fw_get_temp,
	.get_phy_fault = aq2_fw_get_phy_fault,
	.get_phy_hot_warning = aq2_fw_get_phy_hot_warning,
	.cable_diag_supported = aq2_fw_cable_diag_supported,
	.cable_diag_start = aq2_fw_cable_diag_start,
	.cable_diag_finish = aq2_fw_cable_diag_finish,
	.phy_reset = NULL,	/* A2 clears thermal shutdown on its own reset */
	.thermal_arm = aq2_fw_thermal_arm,
	.get_thermal_limit = aq2_fw_get_thermal_limit,
	.trace_link = aq2_fw_trace_link,
	.fw_log = aq2_fw_log,
	.get_fw_health = aq2_fw_get_fw_health,
	.led_control = NULL,
};
