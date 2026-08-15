/**
 * aQuantia Corporation Network Driver
 * Copyright (C) 2014-2017 aQuantia Corporation. All rights reserved
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 *   (1) Redistributions of source code must retain the above
 *   copyright notice, this list of conditions and the following
 *   disclaimer.
 *
 *   (2) Redistributions in binary form must reproduce the above
 *   copyright notice, this list of conditions and the following
 *   disclaimer in the documentation and/or other materials provided
 *   with the distribution.
 *
 *   (3) The name of the author may not be used to endorse or promote
 *   products derived from this software without specific prior
 *   written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 * GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * @file aq_fw2x.c
 * Firmware v2.x specific functions.
 * @date 2017.12.11  @author roman.agafonov@aquantia.com
 */
#include <sys/errno.h>

#include "aq_common.h"


#include "aq_hw.h"
#include "aq_hw_llh.h"
#include "aq_hw_llh_internal.h"

#include "aq_fw.h"

#include "aq_dbg.h"

enum aq_fw2x_caps_lo {
	CAPS_LO_10BASET_HD = 0x00,
	CAPS_LO_10BASET_FD,
	CAPS_LO_100BASETX_HD,
	CAPS_LO_100BASET4_HD,
	CAPS_LO_100BASET2_HD,
	CAPS_LO_100BASETX_FD,
	CAPS_LO_100BASET2_FD,
	CAPS_LO_1000BASET_HD,
	CAPS_LO_1000BASET_FD,
	CAPS_LO_2P5GBASET_FD,
	CAPS_LO_5GBASET_FD,
	CAPS_LO_10GBASET_FD,
};

enum aq_fw2x_caps_hi {
	CAPS_HI_RESERVED1 = 0x00,
	CAPS_HI_10BASET_EEE,
	CAPS_HI_RESERVED2,
	CAPS_HI_PAUSE,
	CAPS_HI_ASYMMETRIC_PAUSE,
	CAPS_HI_100BASETX_EEE,
	CAPS_HI_RESERVED3,
	CAPS_HI_RESERVED4,
	CAPS_HI_1000BASET_FD_EEE,
	CAPS_HI_2P5GBASET_FD_EEE,
	CAPS_HI_5GBASET_FD_EEE,
	CAPS_HI_10GBASET_FD_EEE,
	CAPS_HI_RESERVED5,
	CAPS_HI_RESERVED6,
	CAPS_HI_RESERVED7,
	CAPS_HI_RESERVED8,
	CAPS_HI_RESERVED9,
	CAPS_HI_CABLE_DIAG,
	CAPS_HI_TEMPERATURE,
	CAPS_HI_DOWNSHIFT,
	CAPS_HI_PTP_AVB_EN,
	CAPS_HI_THERMAL_SHUTDOWN,
	CAPS_HI_LINK_DROP,
	CAPS_HI_SLEEP_PROXY,
	CAPS_HI_WOL,
	CAPS_HI_MAC_STOP,
	CAPS_HI_EXT_LOOPBACK,
	CAPS_HI_INT_LOOPBACK,
	CAPS_HI_EFUSE_AGENT,
	CAPS_HI_WOL_TIMER,
	CAPS_HI_STATISTICS,
	CAPS_HI_TRANSACTION_ID,
};

enum aq_fw2x_rate
{
	FW2X_RATE_100M = 0x20,
	FW2X_RATE_1G = 0x100,
	FW2X_RATE_2G5 = 0x200,
	FW2X_RATE_5G = 0x400,
	FW2X_RATE_10G = 0x800,
};


struct aq_fw2x_msm_statistics
{
	uint32_t uprc;
	uint32_t mprc;
	uint32_t bprc;
	uint32_t erpt;
	uint32_t uptc;
	uint32_t mptc;
	uint32_t bptc;
	uint32_t erpr;
	uint32_t mbtc;
	uint32_t bbtc;
	uint32_t mbrc;
	uint32_t bbrc;
	uint32_t ubrc;
	uint32_t ubtc;
	uint32_t ptc;
	uint32_t prc;
};

struct aq_fw2x_phy_cable_diag_data
{
	uint32_t lane_data[4];
};

struct aq_fw2x_capabilities {
	uint32_t caps_lo;
	uint32_t caps_hi;
};

struct aq_fw2x_mailbox // struct fwHostInterface
{
	uint32_t version;
	uint32_t transaction_id;
	int32_t error;
	struct aq_fw2x_msm_statistics msm; // msmStatistics_t msm;
	uint16_t phy_h_bit;
	uint16_t phy_fault_code;
	int16_t phy_temperature;
	uint8_t cable_len;
	uint8_t reserved1;
	struct aq_fw2x_phy_cable_diag_data diag_data;
	uint32_t reserved[8];

	struct aq_fw2x_capabilities caps;

	/* ... */
};


// EEE caps
#define FW2X_FW_CAP_EEE_100M (1ULL << (32 + CAPS_HI_100BASETX_EEE))
#define FW2X_FW_CAP_EEE_1G   (1ULL << (32 + CAPS_HI_1000BASET_FD_EEE))
#define FW2X_FW_CAP_EEE_2G5  (1ULL << (32 + CAPS_HI_2P5GBASET_FD_EEE))
#define FW2X_FW_CAP_EEE_5G   (1ULL << (32 + CAPS_HI_5GBASET_FD_EEE))
#define FW2X_FW_CAP_EEE_10G  (1ULL << (32 + CAPS_HI_10GBASET_FD_EEE))

// Flow Control
#define FW2X_FW_CAP_PAUSE      (1ULL << (32 + CAPS_HI_PAUSE))
#define FW2X_FW_CAP_ASYM_PAUSE (1ULL << (32 + CAPS_HI_ASYMMETRIC_PAUSE))

// Link Drop
#define FW2X_CAP_LINK_DROP  (1ull << (32 + CAPS_HI_LINK_DROP))

// MSM Statistics
#define FW2X_CAP_STATISTICS (1ull << (32 + CAPS_HI_STATISTICS))
#define FW2X_CAP_TEMPERATURE (1ull << (32 + CAPS_HI_TEMPERATURE))

// Cable diagnostic
#define FW2X_CAP_CABLE_DIAG (1ull << (32 + CAPS_HI_CABLE_DIAG))


#define FW2X_RATE_MASK  (FW2X_RATE_100M | FW2X_RATE_1G | FW2X_RATE_2G5 | FW2X_RATE_5G | FW2X_RATE_10G)
#define FW2X_EEE_MASK  (FW2X_FW_CAP_EEE_100M | FW2X_FW_CAP_EEE_1G | FW2X_FW_CAP_EEE_2G5 | FW2X_FW_CAP_EEE_5G | FW2X_FW_CAP_EEE_10G)


#define FW2X_MPI_LED_ADDR           0x31c
#define FW2X_MPI_CONTROL_ADDR       0x368
#define FW2X_MPI_STATE_ADDR         0x370

#define FW2X_FW_MIN_VER_LED 0x03010026U

#define FW2X_LED_BLINK    0x2U
#define FW2X_LED_DEFAULT  0x0U

// Firmware v2-3.x specific functions.
static int aq_fw2x_reset(struct aq_hw* hw);

static int aq_fw2x_set_mode(struct aq_hw* hw, enum aq_hw_fw_mpi_state mode,
    enum aq_fw_link_speed speed);
static int aq_fw2x_get_mode(struct aq_hw* hw, enum aq_hw_fw_mpi_state* mode,
    enum aq_fw_link_speed* speed, enum aq_fw_link_fc* fc);

static int aq_fw2x_get_mac_addr(struct aq_hw* hw, uint8_t* mac);
static int aq_fw2x_get_stats(struct aq_hw* hw, struct aq_hw_stats* stats);


static uint64_t
read64(struct aq_hw* hw, uint32_t addr)
{
	uint64_t lo, hi, hi2;

	hi = AQ_READ_REG(hw, addr + 4);
	do {
		hi2 = hi;
		lo = AQ_READ_REG(hw, addr);
		hi = AQ_READ_REG(hw, addr + 4);
	} while (hi != hi2);

	return (lo | (hi << 32));
}

static uint64_t
get_mpi_ctrl(struct aq_hw* hw)
{
	return read64(hw, FW2X_MPI_CONTROL_ADDR);
}

static uint64_t
get_mpi_state(struct aq_hw* hw)
{
	return read64(hw, FW2X_MPI_STATE_ADDR);
}

static void
set_mpi_ctrl(struct aq_hw* hw, uint64_t value)
{
	AQ_WRITE_REG(hw, FW2X_MPI_CONTROL_ADDR, (uint32_t)value);
	AQ_WRITE_REG(hw, FW2X_MPI_CONTROL_ADDR + 4, (uint32_t)(value >> 32));
}


static int
aq_fw2x_reset(struct aq_hw* hw)
{
	struct aq_fw2x_capabilities caps = {0};
	hw->fw_log_off = 0;
	AQ_DBG_ENTER();
	mtx_lock(&hw->fw_mtx);
	int err = aq_hw_fw_downld_dwords(hw,
	    hw->mbox_addr + offsetof(struct aq_fw2x_mailbox, caps),
	    (uint32_t*)&caps, sizeof caps/sizeof(uint32_t));
	mtx_unlock(&hw->fw_mtx);
	if (err == 0) {
		hw->fw_caps = caps.caps_lo | ((uint64_t)caps.caps_hi << 32);
		trace(hw, dbg_init,
		     "fw2x> F/W capabilities mask = %llx",
		     (unsigned long long)hw->fw_caps);
	} else {
		trace_error(hw, dbg_init,
		     "fw2x> can't get F/W capabilities mask, error %d", err);
	}

	AQ_DBG_EXIT(err);
	return (err);
}


static enum aq_fw2x_rate
link_speed_mask_to_fw2x(uint32_t speed)
{
	uint32_t rate = 0;

	AQ_DBG_ENTER();
	if (speed & aq_fw_10G)
		rate |= FW2X_RATE_10G;

	if (speed & aq_fw_5G)
		rate |= FW2X_RATE_5G;

	if (speed & aq_fw_2G5)
		rate |= FW2X_RATE_2G5;

	if (speed & aq_fw_1G)
		rate |= FW2X_RATE_1G;

	if (speed & aq_fw_100M)
		rate |= FW2X_RATE_100M;

	AQ_DBG_EXIT(rate);
	return ((enum aq_fw2x_rate)rate);
}


static int
aq_fw2x_set_mode(struct aq_hw* hw, enum aq_hw_fw_mpi_state mode,
    enum aq_fw_link_speed speed)
{
	uint64_t mpi_ctrl;

	AQ_DBG_ENTERA("speed=%d", speed);

	mtx_lock(&hw->fw_mtx);
	mpi_ctrl = get_mpi_ctrl(hw);
	switch (mode) {
	case MPI_INIT:
		mpi_ctrl &= ~FW2X_RATE_MASK;
		mpi_ctrl |= link_speed_mask_to_fw2x(speed);
		mpi_ctrl &= ~FW2X_CAP_LINK_DROP;
		mpi_ctrl &= ~(FW2X_FW_CAP_PAUSE | FW2X_FW_CAP_ASYM_PAUSE);
#if 0 // #todo #flowcontrol #pause #eee
		if (pHal->pCfg->eee)
			mpi_ctrl |= FW2X_EEE_MASK;
#endif
		if (hw->fc.fc_rx)
			mpi_ctrl |= FW2X_FW_CAP_PAUSE | FW2X_FW_CAP_ASYM_PAUSE;
		else if (hw->fc.fc_tx)
			mpi_ctrl |= FW2X_FW_CAP_ASYM_PAUSE;
		break;

	case MPI_DEINIT:
		mpi_ctrl &= ~(FW2X_RATE_MASK | FW2X_EEE_MASK);
		mpi_ctrl &= ~(FW2X_FW_CAP_PAUSE | FW2X_FW_CAP_ASYM_PAUSE);
		break;

	default:
		mtx_unlock(&hw->fw_mtx);
		trace_error(hw, dbg_init, "fw2x> unknown MPI state %d", mode);
		return (EINVAL);
	}

	set_mpi_ctrl(hw, mpi_ctrl);
	mtx_unlock(&hw->fw_mtx);

	AQ_DBG_EXIT(0);
	return (0);
}

static int
aq_fw2x_get_mode(struct aq_hw* hw, enum aq_hw_fw_mpi_state* mode,
    enum aq_fw_link_speed* link_speed, enum aq_fw_link_fc* fc)
{
	uint64_t mpi_state;
	uint32_t rates;

	mtx_lock(&hw->fw_mtx);
	mpi_state = get_mpi_state(hw);
	if (mode) {
		uint64_t mpi_ctrl = get_mpi_ctrl(hw);
		if (mpi_ctrl & FW2X_RATE_MASK)
		*mode = MPI_INIT;
		else
		*mode = MPI_DEINIT;
	}
	mtx_unlock(&hw->fw_mtx);

	rates = mpi_state & FW2X_RATE_MASK;

	enum aq_fw_link_speed speed = aq_fw_none;

	if (rates & FW2X_RATE_10G)
		speed = aq_fw_10G;
	else if (rates & FW2X_RATE_5G)
		speed = aq_fw_5G;
	else if (rates & FW2X_RATE_2G5)
		speed = aq_fw_2G5;
	else if (rates & FW2X_RATE_1G)
		speed = aq_fw_1G;
	else if (rates & FW2X_RATE_100M)
		speed = aq_fw_100M;

	if (link_speed)
		*link_speed = speed;

	*fc = (mpi_state & (FW2X_FW_CAP_PAUSE | FW2X_FW_CAP_ASYM_PAUSE)) >>
	    (32 + CAPS_HI_PAUSE);

	return (0);
}


static int
aq_fw2x_get_mac_addr(struct aq_hw* hw, uint8_t* mac)
{
	int err = EFAULT;
	uint32_t mac_addr[2];

	AQ_DBG_ENTER();

	uint32_t efuse_shadow_addr = AQ_READ_REG(hw, 0x364);
	if (efuse_shadow_addr == 0) {
		trace_error(hw, dbg_init, "couldn't read eFUSE Shadow Address");
		AQ_DBG_EXIT(EFAULT);
		return (EFAULT);
	}

	err = aq_hw_fw_downld_dwords(hw, efuse_shadow_addr + (40 * 4), mac_addr,
	    nitems(mac_addr));
	if (err != 0) {
		mac_addr[0] = 0;
		mac_addr[1] = 0;
		AQ_DBG_EXIT(err);
		return (err);
	}

	mac_addr[0] = bswap32(mac_addr[0]);
	mac_addr[1] = bswap32(mac_addr[1]);

	memcpy(mac, (uint8_t*)mac_addr, ETHER_ADDR_LEN);

	AQ_DBG_EXIT(0);
	return (0);
}

static inline void
aq_fw2x_stats_to_fw_stats(struct aq_hw_stats* dst,
    const struct aq_fw2x_msm_statistics* src)
{
	dst->uprc = src->uprc;
	dst->mprc = src->mprc;
	dst->bprc = src->bprc;
	dst->erpt = src->erpt;
	dst->uptc = src->uptc;
	dst->mptc = src->mptc;
	dst->bptc = src->bptc;
	dst->erpr = src->erpr;
	dst->mbtc = src->mbtc;
	dst->bbtc = src->bbtc;
	dst->mbrc = src->mbrc;
	dst->bbrc = src->bbrc;
	dst->ubrc = src->ubrc;
	dst->ubtc = src->ubtc;
	dst->ptc = src->ptc;
	dst->prc = src->prc;
}


static int
aq_fw2x_get_stats(struct aq_hw* hw, struct aq_hw_stats* stats)
{
	struct aq_fw2x_msm_statistics aq_fw2x_stats = {0};
	uint64_t mpi_ctrl;
	int err;

	if ((hw->fw_caps & FW2X_CAP_STATISTICS) == 0) {
		trace_warn(hw, dbg_fw, "fw2x> statistics not supported by F/W");
		return (ENOTSUP);
	}

	/* Kick-and-read: take the F/W's previous snapshot, request the next. */
	mtx_lock(&hw->fw_mtx);
	err = aq_hw_fw_downld_dwords(hw,
	    hw->mbox_addr + offsetof(struct aq_fw2x_mailbox, msm),
	    (uint32_t*)&aq_fw2x_stats, sizeof aq_fw2x_stats/sizeof(uint32_t));

	mpi_ctrl = get_mpi_ctrl(hw);
	mpi_ctrl ^= FW2X_CAP_STATISTICS;
	set_mpi_ctrl(hw, mpi_ctrl);
	mtx_unlock(&hw->fw_mtx);

	aq_fw2x_stats_to_fw_stats(stats, &aq_fw2x_stats);

	if (err != 0)
		trace_error(hw, dbg_fw,
		    "fw2x> download statistics data FAILED, error %d", err);

	return (err);
}

static int
aq_fw2x_get_temp(struct aq_hw* hw, int* temp_mc)
{
	uint64_t mpi_ctrl, req_bit;
	uint32_t raw;
	int err;

	if ((hw->fw_caps & FW2X_CAP_TEMPERATURE) == 0)
		return (ENOTSUP);

	/* Toggle the request bit and wait for the F/W to echo it back. */
	mtx_lock(&hw->fw_mtx);
	mpi_ctrl = get_mpi_ctrl(hw);
	req_bit = mpi_ctrl & FW2X_CAP_TEMPERATURE;
	set_mpi_ctrl(hw, mpi_ctrl ^ FW2X_CAP_TEMPERATURE);

	err = AQ_HW_WAIT_FOR((get_mpi_state(hw) & FW2X_CAP_TEMPERATURE) !=
	    req_bit, 1, 10000);
	if (err == 0)
		err = aq_hw_fw_downld_dwords(hw, hw->mbox_addr +
		    offsetof(struct aq_fw2x_mailbox, phy_temperature),
		    &raw, 1);
	mtx_unlock(&hw->fw_mtx);

	if (err != 0) {
		trace_error(hw, dbg_fw,
		    "fw2x> temperature read FAILED, error %d", err);
		return (err);
	}

	/* F/W reports 1/256 degree Celsius. */
	*temp_mc = (int)(int16_t)(raw & 0xffff) * 1000 / 256;

	return (0);
}

static int
aq_fw2x_get_phy_fault(struct aq_hw* hw, uint16_t* fault)
{
	uint32_t raw;
	int err;

	mtx_lock(&hw->fw_mtx);
	err = aq_hw_fw_downld_dwords(hw, hw->mbox_addr +
	    offsetof(struct aq_fw2x_mailbox, phy_h_bit), &raw, 1);
	mtx_unlock(&hw->fw_mtx);

	if (err != 0)
		return (err);

	*fault = (uint16_t)(raw >> 16);

	return (0);
}

/* The firmware bumps transaction_id as it runs; error is its own code. */
static int
aq_fw2x_get_fw_health(struct aq_hw* hw, struct aq_hw_fw_health* h)
{
	uint32_t hdr[3];
	int err;

	mtx_lock(&hw->fw_mtx);
	err = aq_hw_fw_downld_dwords(hw, hw->mbox_addr, hdr, nitems(hdr));
	mtx_unlock(&hw->fw_mtx);

	if (err != 0)
		return (err);

	h->beat[0] = hdr[1];
	h->beat[1] = 0;
	h->ready[0] = true;
	h->ready[1] = false;
	h->fault = hdr[2];

	return (0);
}

/* PHY MDIO access: MMD register read/write via the MAC's MDIO controller. */
#define AQ_MDIO_IFACE(n)	(0x280 + (((n) - 1) * 4))
#define AQ_MDIO_BUSY		0x80000000u	/* iface2 bit 31 */
#define AQ_MDIO_EXECUTE		0x00008000u	/* iface2 bit 15 */
#define AQ_MDIO_OP_S		12		/* iface2 bits 13:12 */
#define AQ_MDIO_OP_ADDR		3
#define AQ_MDIO_OP_READ		1
#define AQ_MDIO_OP_WRITE	2
#define AQ_MDIO_PHYADDR_MSK	0x3ffu
#define AQ_FW_SM_MDIO		0		/* cpu semaphore index */

#define AQ_PHY_ID_MAX		32		/* MDIO port addresses to scan */
#define AQ_MDIO_MMD_PMAPMD	0x01		/* PMA/PMD MMD */
#define AQ_PHY_ID2_REG		0x0003		/* PMA/PMD Device Identifier 2 */

#define AQ_PHY_MMD_PCS		0x03
#define AQ_PHY_MMD_AN		0x07
#define AQ_PHY_MMD_GLOBAL	0x1e
#define AQ_PHY_RESET_REG	0x2681		/* 1E.2681.0 = PHY hard reset */
#define  AQ_PHY_RESET		0x0001
#define AQ_PHY_THERMAL_CTRL_REG	0xc478		/* 1E.C478 thermal control */
#define  AQ_PHY_THERMAL_SD_EN	0x0400		/* .A thermalShutdownEnable */

static int
aq_fw2x_mdio_op(struct aq_hw* hw, uint16_t mmd, uint16_t addr, int write,
    uint16_t data, uint16_t* val)
{
	uint32_t pa = (((uint32_t)hw->phy_id & 0x1f) << 5) | (mmd & 0x1f);
	int err;

	AQ_WRITE_REG(hw, AQ_MDIO_IFACE(4), addr);
	AQ_WRITE_REG(hw, AQ_MDIO_IFACE(2),
	    AQ_MDIO_EXECUTE | (AQ_MDIO_OP_ADDR << AQ_MDIO_OP_S) | pa);
	err = AQ_HW_WAIT_FOR((AQ_READ_REG(hw, AQ_MDIO_IFACE(2)) &
	    AQ_MDIO_BUSY) == 0, 10, 10000);
	if (err != 0)
		return (err);
	if (write) {
		AQ_WRITE_REG(hw, AQ_MDIO_IFACE(3), data);
		AQ_WRITE_REG(hw, AQ_MDIO_IFACE(2),
		    AQ_MDIO_EXECUTE | (AQ_MDIO_OP_WRITE << AQ_MDIO_OP_S) | pa);
	} else {
		AQ_WRITE_REG(hw, AQ_MDIO_IFACE(2),
		    AQ_MDIO_EXECUTE | (AQ_MDIO_OP_READ << AQ_MDIO_OP_S) | pa);
	}
	err = AQ_HW_WAIT_FOR((AQ_READ_REG(hw, AQ_MDIO_IFACE(2)) &
	    AQ_MDIO_BUSY) == 0, 10, 10000);
	if (err != 0)
		return (err);
	if (val != NULL)
		*val = (uint16_t)AQ_READ_REG(hw, AQ_MDIO_IFACE(5));

	return (0);
}

/* MDIO is serialized against the F/W by cpu semaphore 0. */
static int
aq_fw2x_phy_write(struct aq_hw* hw, uint16_t mmd, uint16_t addr, uint16_t data)
{
	int err;

	err = AQ_HW_WAIT_FOR(reg_glb_cpu_sem_get(hw, AQ_FW_SM_MDIO) == 1U,
	    10, 10000);
	if (err != 0)
		return (err);
	err = aq_fw2x_mdio_op(hw, mmd, addr, 1, data, NULL);
	reg_glb_cpu_sem_set(hw, 1U, AQ_FW_SM_MDIO);

	return (err);
}

static int
aq_fw2x_phy_read(struct aq_hw* hw, uint16_t mmd, uint16_t addr, uint16_t* val)
{
	int err;

	err = AQ_HW_WAIT_FOR(reg_glb_cpu_sem_get(hw, AQ_FW_SM_MDIO) == 1U,
	    10, 10000);
	if (err != 0)
		return (err);
	err = aq_fw2x_mdio_op(hw, mmd, addr, 0, 0, val);
	reg_glb_cpu_sem_set(hw, 1U, AQ_FW_SM_MDIO);

	return (err);
}

/* Discover the PHY's MDIO port address; it is strap-selectable, not fixed at 0. */
static bool
aq_fw2x_init_phy_id(struct aq_hw* hw)
{
	uint16_t val;
	uint8_t id;
	int err;

	for (id = 0; id < AQ_PHY_ID_MAX; id++) {
		hw->phy_id = id;
		err = aq_fw2x_phy_read(hw, AQ_MDIO_MMD_PMAPMD, AQ_PHY_ID2_REG,
		    &val);
		if (err == 0 && val != 0xffff)
			return (true);
		/* A timeout means the controller is wedged, not this port. */
		if (err == ETIMEDOUT)
			break;
	}
	hw->phy_id = 0;
	return (false);
}

/* Called with fw_mtx held; the port address is needed by every MDIO caller. */
static void
aq_fw2x_phy_id_probe(struct aq_hw* hw)
{
	if (!hw->phy_id_valid && aq_fw2x_init_phy_id(hw))
		hw->phy_id_valid = true;
}

/* PHY hard reset (1E.2681.0): clears a latched thermal shutdown a MAC reset cannot. */
static int
aq_fw2x_phy_reset(struct aq_hw* hw)
{
	int err;

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_write(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_RESET_REG,
	    AQ_PHY_RESET);
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

/* Arm/disarm thermal shutdown, cleared by any PHY reset. */
static int
aq_fw2x_thermal_arm(struct aq_hw* hw, bool enable)
{
	uint16_t ctrl, want;
	int err;

	if ((hw->fw_caps & FW2X_CAP_TEMPERATURE) == 0)
		return (ENOTSUP);

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_THERMAL_CTRL_REG,
	    &ctrl);
	if (err != 0)
		goto out;
	/* All ones is no PHY answering, not a control word. */
	if (ctrl == 0xffff) {
		err = ENXIO;
		goto out;
	}
	if (enable)
		want = ctrl | AQ_PHY_THERMAL_SD_EN;
	else
		want = ctrl & ~AQ_PHY_THERMAL_SD_EN;
	if (want != ctrl)
		err = aq_fw2x_phy_write(hw, AQ_PHY_MMD_GLOBAL,
		    AQ_PHY_THERMAL_CTRL_REG, want);
out:
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

/* 1E.C421 high-temp shutdown threshold, degrees C in Q8.8 fixed point. */
#define AQ_PHY_THERMAL_HIGH_REG	0xc421
static int
aq_fw2x_get_thermal_limit(struct aq_hw* hw, int* limit_mc)
{
	uint16_t raw;
	int err;

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_THERMAL_HIGH_REG,
	    &raw);
	mtx_unlock(&hw->fw_mtx);
	if (err != 0 || raw == 0 || raw == 0xffff)
		return (ENXIO);
	*limit_mc = (int)(int16_t)raw * 1000 / 256;

	return (0);
}

/*
 * Basic cable diagnostic.  1E.C470.F picks the normal routine over the
 * extended one, .4 starts it and reads back set while it runs.  Status is
 * three bits per pair in 1E.C800, pair A highest; the two reflection
 * distances share one register per pair from 1E.C801 upwards, in metres.
 */
#define AQ_PHY_DIAG_PROV_REG	0xc470
#define  AQ_PHY_DIAG_SELECT	0x8000		/* .F 0 = normal diagnostic */
#define  AQ_PHY_DIAG_INITIATE	0x0010		/* .4 start, reads 1 while busy */
#define AQ_PHY_CABLE_STATUS_REG	0xc800
#define  AQ_PHY_CABLE_STATUS	0x0007
#define AQ_PHY_CABLE_REFL_REG(n) (0xc801 + 2 * (n))

#define AQ_CABLE_DIAG_POLLS	40		/* at hz/4 each, ten seconds */

static bool
aq_fw2x_cable_diag_supported(struct aq_hw* hw)
{
	return ((hw->fw_caps & FW2X_CAP_CABLE_DIAG) != 0);
}

static int
aq_fw2x_cable_diag_start(struct aq_hw* hw)
{
	uint16_t v;
	int err;

	if (!aq_fw2x_cable_diag_supported(hw))
		return (ENOTSUP);

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_DIAG_PROV_REG, &v);
	if (err == 0 && v == 0xffff)
		err = ENXIO;
	/* .4 is self-clearing, so setting it again would start nothing. */
	if (err == 0 && (v & AQ_PHY_DIAG_INITIATE) != 0)
		err = EBUSY;
	if (err == 0) {
		v &= ~AQ_PHY_DIAG_SELECT;
		v |= AQ_PHY_DIAG_INITIATE;
		err = aq_fw2x_phy_write(hw, AQ_PHY_MMD_GLOBAL,
		    AQ_PHY_DIAG_PROV_REG, v);
	}
	/* A run lasts seconds, so .4 already clear means it never started. */
	if (err == 0)
		err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL,
		    AQ_PHY_DIAG_PROV_REG, &v);
	if (err == 0 && v == 0xffff)
		err = ENXIO;
	else if (err == 0 && (v & AQ_PHY_DIAG_INITIATE) == 0)
		err = EIO;
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

static int
aq_fw2x_cable_diag_finish(struct aq_hw* hw, struct aq_hw_cable_diag* cd)
{
	static const int status_shift[AQ_CABLE_PAIRS] = { 12, 8, 4, 0 };
	uint16_t refl, v;
	int err, i, timo;

	/* The run outlasts any spin, so wait for it without holding fw_mtx. */
	for (timo = AQ_CABLE_DIAG_POLLS; timo > 0; timo--) {
		pause("aqcdiag", hz / 4);
		mtx_lock(&hw->fw_mtx);
		err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL,
		    AQ_PHY_DIAG_PROV_REG, &v);
		mtx_unlock(&hw->fw_mtx);
		if (err == 0 && v == 0xffff)
			err = ENXIO;
		if (err != 0)
			return (err);
		if ((v & AQ_PHY_DIAG_INITIATE) == 0)
			break;
	}
	if (timo == 0) {
		trace_error(hw, dbg_fw, "fw2x> cable diagnostic timed out");
		return (ETIMEDOUT);
	}

	mtx_lock(&hw->fw_mtx);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_CABLE_STATUS_REG,
	    &v);
	if (err == 0 && v == 0xffff)
		err = ENXIO;
	for (i = 0; err == 0 && i < AQ_CABLE_PAIRS; i++) {
		err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL,
		    AQ_PHY_CABLE_REFL_REG(i), &refl);
		if (err == 0 && refl == 0xffff)
			err = ENXIO;
		if (err != 0)
			break;
		cd->pair[i].result = (v >> status_shift[i]) &
		    AQ_PHY_CABLE_STATUS;
		/* .F:8 is the worst reflection, 0 if none. */
		cd->pair[i].dist = refl >> 8;
		cd->pair[i].dist_valid = cd->pair[i].dist != 0;
		cd->pair[i].far_dist = 0;
		cd->pair[i].far_valid = false;
	}
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

static int
aq_fw2x_led_control(struct aq_hw* hw, uint32_t onoff)
{
	int err = 0;

	AQ_DBG_ENTER();

	struct aq_hw_fw_version ver_expected = { .raw = FW2X_FW_MIN_VER_LED};
	if (aq_hw_ver_match(&ver_expected, &hw->fw_version))
		AQ_WRITE_REG(hw, FW2X_MPI_LED_ADDR,
		    (onoff) ? ((FW2X_LED_BLINK) | (FW2X_LED_BLINK << 2) | (FW2X_LED_BLINK << 4)):
		    (FW2X_LED_DEFAULT));

	AQ_DBG_EXIT(err);
	return (err);
}

#define AQ_PHY_MDIO_PROVISION_REG	0xc441
#define  AQ_PHY_MDIO_MSW_FIRST		0x2000
#define AQ_PHY_CRC8_ERRORS_REG		0xe810
#define AQ_PHY_FRAMES_GOOD_REG		0xe812
#define AQ_PHY_FRAMES_ERRORED_REG	0xe814
#define AQ_PHY_LDPC_UNCORRECTED_REG	0xe820
#define AQ_PHY_LDPC_CORRECTED_REG	0xe840		/* 4 pairs of words */
#define AQ_PHY_SNR_MARGIN_REG		0x0085		/* 4 channels */
#define AQ_PHY_SNR_MARGIN_MIN_REG	0x0089		/* 4 channels */
#define AQ_PHY_SNR_ZERO			0x8000

/* The first read clears the counter and latches the other word. */
static int
aq_fw2x_phy_counter(struct aq_hw *hw, uint16_t reg, bool msw_first,
    uint32_t *val)
{
	uint16_t word[2];
	int err, i, index;

	err = AQ_HW_WAIT_FOR(reg_glb_cpu_sem_get(hw, AQ_FW_SM_MDIO) == 1U,
	    10, 10000);
	if (err != 0)
		return (err);
	for (i = 0; i < 2; i++) {
		index = msw_first ? 1 - i : i;
		err = aq_fw2x_mdio_op(hw, AQ_PHY_MMD_PCS, reg + index, 0, 0,
		    &word[index]);
		if (err != 0)
			break;
	}
	reg_glb_cpu_sem_set(hw, 1U, AQ_FW_SM_MDIO);
	if (err == 0)
		*val = ((uint32_t)word[1] << 16) | word[0];
	return (err);
}

static int
aq_fw2x_get_phy_stats(struct aq_hw* hw, struct aq_hw_phy_stats* st)
{
	uint16_t v;
	bool msw_first;
	int err, i;

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL,
	    AQ_PHY_MDIO_PROVISION_REG, &v);
	if (err == 0 && v == 0xffff)
		err = ENXIO;
	if (err != 0)
		goto out;
	msw_first = (v & AQ_PHY_MDIO_MSW_FIRST) != 0;
	for (i = 0; i < 4; i++) {
		err = aq_fw2x_phy_read(hw, AQ_MDIO_MMD_PMAPMD,
		    AQ_PHY_SNR_MARGIN_REG + i, &v);
		if (err != 0)
			goto out;
		st->snr_margin[i] = (int)v - AQ_PHY_SNR_ZERO;
	}
	for (i = 0; i < 4; i++) {
		err = aq_fw2x_phy_read(hw, AQ_MDIO_MMD_PMAPMD,
		    AQ_PHY_SNR_MARGIN_MIN_REG + i, &v);
		if (err != 0)
			goto out;
		st->snr_margin_min[i] = (int)v - AQ_PHY_SNR_ZERO;
	}
	err = aq_fw2x_phy_counter(hw, AQ_PHY_CRC8_ERRORS_REG, msw_first,
	    &st->crc8_errors);
	if (err == 0)
		err = aq_fw2x_phy_counter(hw, AQ_PHY_FRAMES_GOOD_REG,
		    msw_first, &st->frames_good);
	if (err == 0)
		err = aq_fw2x_phy_counter(hw, AQ_PHY_FRAMES_ERRORED_REG,
		    msw_first, &st->frames_errored);
	if (err == 0)
		err = aq_fw2x_phy_counter(hw, AQ_PHY_LDPC_UNCORRECTED_REG,
		    msw_first, &st->ldpc_uncorrected);
	for (i = 0; err == 0 && i < 4; i++)
		err = aq_fw2x_phy_counter(hw, AQ_PHY_LDPC_CORRECTED_REG + 2 * i,
		    msw_first, &st->ldpc_corrected[i]);
out:
	mtx_unlock(&hw->fw_mtx);

	return (err);
}

/*
 * F/W event log.  Register 0x320 publishes the end of an 8 KB ring in the
 * uP's address space; a control block of {tail, head, tail, size:used,
 * flags, base} precedes the ring, the tails at the base until the first
 * wrap.  Text records have a length in 16-bit words, a 0x80 tag and
 * newline-terminated text.  Binary records have other tags.
 */
#define FW2X_MPI_LOG_END_ADDR	0x320
#define FW2X_LOG_UP_BASE	0x80000000U	/* uP view of MIF offset 0 */
#define FW2X_LOG_SIZE		0x2000U
#define FW2X_LOG_CTL_WORDS	6
#define FW2X_LOG_WINDOW		1024		/* the newest records */

struct aq_fw2x_log {
	uint32_t base, end, head; /* uP addresses */
	uint32_t used;
};

static int
aq_fw2x_log_locate(struct aq_hw* hw, struct aq_fw2x_log* log)
{
	uint32_t ctl[FW2X_LOG_CTL_WORDS], end, tail;
	int err;

	end = AQ_READ_REG(hw, FW2X_MPI_LOG_END_ADDR);
	if ((end & 3) != 0 ||
	    end < FW2X_LOG_UP_BASE + FW2X_LOG_SIZE + sizeof(ctl))
		return (ENXIO);
	log->base = end - FW2X_LOG_SIZE;
	log->end = end;
	mtx_lock(&hw->fw_mtx);
	err = aq_hw_fw_downld_dwords(hw,
	    (log->base & ~FW2X_LOG_UP_BASE) - sizeof(ctl), ctl, nitems(ctl));
	mtx_unlock(&hw->fw_mtx);
	if (err != 0)
		return (err);
	log->head = ctl[1];
	tail = ctl[2];
	if (ctl[5] != log->base || (ctl[3] >> 16) != FW2X_LOG_SIZE ||
	    log->head < log->base || log->head >= end || tail < log->base ||
	    tail >= end || ((log->head | tail) & 1) != 0)
		return (ENXIO);
	log->used = (log->head - tail) % FW2X_LOG_SIZE;
	if (log->used == 0 && (ctl[3] & 0xffff) == FW2X_LOG_SIZE)
		log->used = FW2X_LOG_SIZE;
	return (0);
}

/* Ring bytes [off, off + n) into buf, wrapping at the end. */
static int
aq_fw2x_log_read(struct aq_hw* hw, const struct aq_fw2x_log* log,
    uint32_t off, uint32_t n, uint8_t *buf)
{
	uint32_t first;
	int err;

	KASSERT(((off | n) & 3) == 0, ("%s: unaligned read", __func__));
	off %= FW2X_LOG_SIZE;
	first = MIN(n, FW2X_LOG_SIZE - off);
	mtx_lock(&hw->fw_mtx);
	err = aq_hw_fw_downld_dwords(hw,
	    (log->base & ~FW2X_LOG_UP_BASE) + off, (uint32_t *)buf, first / 4);
	if (err == 0 && first < n)
		err = aq_hw_fw_downld_dwords(hw, log->base & ~FW2X_LOG_UP_BASE,
		    (uint32_t *)(buf + first), (n - first) / 4);
	mtx_unlock(&hw->fw_mtx);
	return (err);
}

static bool
aq_fw2x_log_record(const uint8_t *record, uint32_t size, uint32_t *len)
{
	uint32_t i;
	uint8_t c;
	bool nl;

	if (size < 4 || record[1] != 0x80 || record[0] == 0)
		return (false);
	*len = record[0] * 2;
	if (2 + *len > size)
		return (false);
	nl = false;
	for (i = 0; i < *len && !nl; i++) {
		c = record[2 + i];
		if (c == '\n')
			nl = true;
		else if ((c < 0x20 && c != '\t' && c != '\r') || c > 0x7e)
			return (false);
	}
	return (nl);
}

static void
aq_fw2x_log_emit(const uint8_t *data, uint32_t len, aq_fw_log_emit_t *emit,
    void *arg)
{
	char text[128];
	uint32_t i;
	uint8_t c;

	for (i = 0; i < len && i < sizeof(text) - 1; i++) {
		c = data[i];
		if (c == '\n' || c == '\0')
			break;
		text[i] = c < 0x20 ? ' ' : c;
	}
	text[i] = '\0';
	emit(arg, text);
}

static int
aq_fw2x_fw_log(struct aq_hw* hw, enum aq_fw_log_mode mode,
    aq_fw_log_emit_t *emit, void *arg)
{
	struct aq_fw2x_log log;
	uint8_t *ring;
	uint32_t used, start, off, head, size, len;
	int err;

	err = aq_fw2x_log_locate(hw, &log);
	if (err != 0)
		return (err);
	used = log.used;
	if (mode == AQ_FW_LOG_TAIL)
		used = MIN(used, FW2X_LOG_WINDOW);
	else if (mode == AQ_FW_LOG_NEW && hw->fw_log_off >= log.base &&
	    hw->fw_log_off < log.end)
		used = MIN(used, (log.head - hw->fw_log_off) % FW2X_LOG_SIZE);
	if (emit == NULL || used == 0) {
		if (mode == AQ_FW_LOG_NEW)
			hw->fw_log_off = log.head;
		return (0);
	}

	/* Read whole dwords, but walk only the occupied halfwords. */
	start = log.head - log.base + FW2X_LOG_SIZE - used;
	off = start & 3;
	head = off + used;
	size = roundup2(head, 4);
	ring = malloc(size, M_DEVBUF, M_NOWAIT);
	if (ring == NULL)
		return (ENOMEM);
	err = aq_fw2x_log_read(hw, &log, start - off, MIN(size, FW2X_LOG_SIZE),
	    ring);
	if (err != 0)
		goto out;
	/* A full lap can start and end in the same dword. */
	if (size > FW2X_LOG_SIZE)
		memcpy(ring + FW2X_LOG_SIZE, ring, size - FW2X_LOG_SIZE);

	while (off < head) {
		if (aq_fw2x_log_record(ring + off, head - off, &len)) {
			aq_fw2x_log_emit(ring + off + 2, len, emit, arg);
			off += 2 + len;
		} else
			off += 2;
	}
	if (mode == AQ_FW_LOG_NEW)
		hw->fw_log_off = log.head;
out:
	free(ring, M_DEVBUF);
	return (err);
}

/* 7.C810.D:9 connection state. */
static const char *aq_fw2x_an_state[] = {
	"inactive", "cable-diag", "autoneg", "training", "connected",
	"break-link", "test", "loopback", "low-power", "wol", "calibrating",
	"disconnected",
};

#define AQ_PHY_AN_VENDOR_STATUS	0xc800	/* 7.C800.0 full duplex */
#define AQ_PHY_AN_CONN_STATE	0xc810	/* 7.C810.D:9 state */
#define AQ_PHY_GEN_STATUS_REG	0xc830	/* 1E.C830 */
#define AQ_PHY_HOT_WARNING	(1 << 12)	/* 1E.C830.C, not latched */

/* Negotiated EEE comes from the F/W state word, the rest from the PHY. */
static int
aq_fw2x_get_link_info(struct aq_hw* hw, struct aq_hw_link_info* info)
{
	uint64_t state;
	uint16_t conn, vs;
	bool phy;

	mtx_lock(&hw->fw_mtx);
	state = get_mpi_state(hw);
	aq_fw2x_phy_id_probe(hw);
	phy = aq_fw2x_phy_read(hw, AQ_PHY_MMD_AN, AQ_PHY_AN_CONN_STATE,
	    &conn) == 0 && conn != 0xffff &&
	    aq_fw2x_phy_read(hw, AQ_PHY_MMD_AN, AQ_PHY_AN_VENDOR_STATUS,
	    &vs) == 0;
	mtx_unlock(&hw->fw_mtx);

	info->eee = (state & FW2X_EEE_MASK) != 0;
	info->full_duplex = !phy || (vs & 1) != 0;
	info->has_state = phy;
	info->state = phy ? (conn >> 9) & 0x1f : 0;
	info->state_name = phy && info->state < nitems(aq_fw2x_an_state) ?
	    aq_fw2x_an_state[info->state] : "?";

	return (0);
}

static int
aq_fw2x_get_phy_hot_warning(struct aq_hw* hw, bool* hot)
{
	uint16_t v;
	int err;

	if ((hw->fw_caps & FW2X_CAP_TEMPERATURE) == 0)
		return (ENOTSUP);

	mtx_lock(&hw->fw_mtx);
	aq_fw2x_phy_id_probe(hw);
	err = aq_fw2x_phy_read(hw, AQ_PHY_MMD_GLOBAL, AQ_PHY_GEN_STATUS_REG,
	    &v);
	mtx_unlock(&hw->fw_mtx);

	if (err != 0)
		return (err);
	if (v == 0xffff)
		return (ENXIO);
	*hot = (v & AQ_PHY_HOT_WARNING) != 0;

	return (0);
}

static void
aq_fw2x_trace_link(struct aq_hw* hw, int lvl)
{
	static const struct { uint16_t mmd, reg; } regs[] = {
		{ AQ_PHY_MMD_AN, 0xc810 }, { AQ_PHY_MMD_AN, 0xc800 },
		{ AQ_PHY_MMD_AN, 0xcc00 }, { AQ_PHY_MMD_AN, 0xcc01 },
		{ AQ_PHY_MMD_GLOBAL, 0xcc00 }, { AQ_PHY_MMD_GLOBAL, 0xcc01 },
		{ AQ_PHY_MMD_GLOBAL, 0xcc02 }, { AQ_MDIO_MMD_PMAPMD, 0xe800 },
		{ AQ_PHY_MMD_AN, 0xe830 },
		{ AQ_PHY_MMD_AN, 0x0013 }, { AQ_PHY_MMD_AN, 0x0021 },
		{ AQ_PHY_MMD_AN, 0xe820 },
		{ AQ_PHY_MMD_AN, 0x003c }, { AQ_PHY_MMD_AN, 0x003d },
		{ AQ_PHY_MMD_PCS, 0x0001 }, { AQ_PHY_MMD_PCS, 0xec00 },
	};
	uint64_t ctrl, state;
	uint16_t v[nitems(regs)];
	u_int i, st;

	if (!aq_trace_on(hw, lvl, dbg_fw))
		return;

	mtx_lock(&hw->fw_mtx);
	ctrl = get_mpi_ctrl(hw);
	state = get_mpi_state(hw);
	aq_fw2x_phy_id_probe(hw);
	/* No PHY answers on a cage; one all-ones word says so. */
	for (i = 0; i < nitems(regs); i++) {
		if (aq_fw2x_phy_read(hw, regs[i].mmd, regs[i].reg, &v[i]) != 0)
			v[i] = 0xffff;
		if (i == 0 && v[0] == 0xffff)
			break;
	}
	mtx_unlock(&hw->fw_mtx);

	aq_trace_base(hw, lvl, dbg_fw, "fw2x> link ctrl %#llx state %#llx "
	    "caps %#llx", (unsigned long long)ctrl, (unsigned long long)state,
	    (unsigned long long)hw->fw_caps);
	if (v[0] == 0xffff)
		return;
	st = (v[0] >> 9) & 0x1f;
	aq_trace_base(hw, lvl, dbg_fw, "phy> %s, an-rate %u, an-st %04x, "
	    "an-alarm %04x %04x, glb-alarm %04x %04x %04x, pma-rx %04x, "
	    "attempts %u",
	    st < nitems(aq_fw2x_an_state) ? aq_fw2x_an_state[st] : "?",
	    (v[1] >> 1) & 7, v[0], v[2], v[3], v[4], v[5], v[6], v[7],
	    v[8] >> 12);
	aq_trace_base(hw, lvl, dbg_fw, "phy> lp base %04x 10g %04x vendor "
	    "%04x, eee adv %04x lp %04x, pcs-st %04x, pcs-alarm %04x",
	    v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
}

const struct aq_firmware_ops aq_fw2x_ops =
{
	.reset = aq_fw2x_reset,

	.set_mode = aq_fw2x_set_mode,
	.get_mode = aq_fw2x_get_mode,
	.get_link_info = aq_fw2x_get_link_info,

	.get_mac_addr = aq_fw2x_get_mac_addr,
	.get_stats = aq_fw2x_get_stats,
	.get_temp = aq_fw2x_get_temp,
	.get_phy_fault = aq_fw2x_get_phy_fault,
	.get_phy_hot_warning = aq_fw2x_get_phy_hot_warning,
	.phy_reset = aq_fw2x_phy_reset,
	.thermal_arm = aq_fw2x_thermal_arm,
	.get_thermal_limit = aq_fw2x_get_thermal_limit,
	.trace_link = aq_fw2x_trace_link,
	.fw_log = aq_fw2x_fw_log,
	.get_phy_stats = aq_fw2x_get_phy_stats,
	.get_fw_health = aq_fw2x_get_fw_health,
	.cable_diag_supported = aq_fw2x_cable_diag_supported,
	.cable_diag_start = aq_fw2x_cable_diag_start,
	.cable_diag_finish = aq_fw2x_cable_diag_finish,

	.led_control = aq_fw2x_led_control,
};
